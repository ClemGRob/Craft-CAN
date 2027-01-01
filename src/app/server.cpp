#include "app/server.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <deque>
#include <optional>

#include "app/assets.hpp"

namespace craftcan {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;
using Clock = std::chrono::steady_clock;
using Error = beast::error_code;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;

constexpr std::size_t max_message = 1024 * 1024;  // taille maximale d'un bloc d'import
constexpr std::size_t max_queue = 1000;

std::string_view view(beast::string_view s) { return {s.data(), s.size()}; }

std::string_view mime_type(std::string_view path) {
    if (path.ends_with(".html")) return "text/html; charset=utf-8";
    if (path.ends_with(".js")) return "text/javascript; charset=utf-8";
    if (path.ends_with(".css")) return "text/css; charset=utf-8";
    return "text/plain; charset=utf-8";
}

Response respond(const Request& request) {
    Response response{http::status::ok, request.version()};
    // La page ne charge rien d'ailleurs et ne peut pas être affichée dans un autre site,
    // qui pourrait sinon y détourner un clic d'armement.
    response.set("Content-Security-Policy",
                 "default-src 'self'; style-src 'self' 'unsafe-inline'; connect-src 'self' ws:; "
                 "frame-ancestors 'none'");
    response.set("X-Content-Type-Options", "nosniff");
    response.set(http::field::cache_control, "no-cache");
    auto path = view(request.target());
    path = path.substr(0, path.find('?'));
    if (path == "/") path = "/index.html";
    const auto file = assets().find(path);
    if (!is_local_host(view(request[http::field::host]))) {
        response.result(http::status::forbidden);
        response.body() = "Craft CAN ne répond qu'à une adresse locale.";
    } else if (request.method() != http::verb::get) {
        response.result(http::status::method_not_allowed);
    } else if (file == assets().end()) {
        response.result(http::status::not_found);
        response.body() = "Page inconnue.";
    } else {
        response.set(http::field::content_type, std::string(mime_type(path)));
        response.body() = file->second;
    }
    response.keep_alive(request.keep_alive());
    response.prepare_payload();
    return response;
}

}  // namespace

bool is_local_host(std::string_view host) {
    const auto name = host.starts_with('[') ? host.substr(0, host.find(']') + 1)
                                            : host.substr(0, host.find(':'));
    return name == "localhost" || name == "127.0.0.1" || name == "[::1]";
}

bool is_same_origin(std::string_view host, std::string_view origin) {
    constexpr std::string_view scheme = "http://";
    return is_local_host(host) && origin.starts_with(scheme) &&
           origin.substr(scheme.size()) == host;
}

namespace {
class Connection;
class Client;
}  // namespace

struct Server::Impl : std::enable_shared_from_this<Server::Impl> {
    asio::io_context& io;
    tcp::acceptor acceptor;
    std::chrono::milliseconds link_timeout;
    Handlers handlers;
    std::shared_ptr<Client> client;
    bool closing = false;

    Impl(asio::io_context& context, std::uint16_t port, std::chrono::milliseconds timeout,
         Handlers h)
        : io(context),
          acceptor(context, tcp::endpoint(asio::ip::address_v4::loopback(), port)),
          link_timeout(timeout),
          handlers(std::move(h)) {}

    void accept();
    void adopt(std::shared_ptr<Client> candidate);
    void release(const Client* gone);
};

namespace {

class Client : public std::enable_shared_from_this<Client> {
public:
    Client(tcp::socket socket, std::shared_ptr<Server::Impl> server)
        : ws_(std::move(socket)), server_(std::move(server)) {}

    void start(const Request& request) {
        ws_.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
        ws_.read_message_max(max_message);
        ws_.async_accept(request, [self = shared_from_this()](Error error) {
            if (!error) self->server_->adopt(self);
        });
    }

    void read() {
        ws_.async_read(buffer_, [self = shared_from_this()](Error error, std::size_t) {
            self->on_read(error);
        });
    }

    void send(std::string message, bool binary) {
        if (closed_) return;
        // Le client ne lit plus : mieux vaut couper que de remplir la mémoire.
        if (queue_.size() >= max_queue) return drop();
        queue_.push_back({std::move(message), binary});
        if (queue_.size() == 1) write();
    }

    void refuse() {
        ws_.async_close({websocket::close_code::try_again_later, "busy"},
                        [self = shared_from_this()](Error) {});
    }

    void drop() {
        if (closed_) return;
        closed_ = true;
        beast::get_lowest_layer(ws_).close();
        server_->release(this);
    }

    Clock::time_point last_sign() const { return last_sign_; }

private:
    struct Outgoing {
        std::string data;
        bool binary;
    };

    void on_read(Error error) {
        if (closed_) return;
        if (error) return drop();
        last_sign_ = Clock::now();
        const auto data = buffer_.cdata();
        const std::string_view message(static_cast<const char*>(data.data()), data.size());
        (ws_.got_binary() ? server_->handlers.binary : server_->handlers.text)(message);
        buffer_.consume(buffer_.size());
        if (!closed_) read();
    }

    void write() {
        ws_.binary(queue_.front().binary);
        ws_.async_write(asio::buffer(queue_.front().data),
                        [self = shared_from_this()](Error error, std::size_t) {
                            if (self->closed_) return;
                            if (error) return self->drop();
                            self->queue_.pop_front();
                            if (!self->queue_.empty()) self->write();
                        });
    }

    websocket::stream<beast::tcp_stream> ws_;
    std::shared_ptr<Server::Impl> server_;
    beast::flat_buffer buffer_;
    std::deque<Outgoing> queue_;
    Clock::time_point last_sign_ = Clock::now();
    bool closed_ = false;
};

class Connection : public std::enable_shared_from_this<Connection> {
public:
    Connection(tcp::socket socket, std::shared_ptr<Server::Impl> server)
        : stream_(std::move(socket)), server_(std::move(server)) {}

    void read() {
        request_ = {};
        stream_.expires_after(std::chrono::seconds(30));
        http::async_read(stream_, buffer_, request_,
                         [self = shared_from_this()](Error error, std::size_t) {
                             if (!error) self->handle();
                         });
    }

private:
    void handle() {
        if (websocket::is_upgrade(request_) && request_.target() == "/ws" &&
            is_same_origin(view(request_[http::field::host]),
                           view(request_[http::field::origin]))) {
            stream_.expires_never();
            return std::make_shared<Client>(stream_.release_socket(), server_)->start(request_);
        }
        if (websocket::is_upgrade(request_)) {
            response_ = Response{http::status::forbidden, request_.version()};
            response_.body() = "Origine refusée.";
            response_.keep_alive(false);
            response_.prepare_payload();
        } else {
            response_ = respond(request_);
        }
        http::async_write(stream_, response_,
                          [self = shared_from_this()](Error error, std::size_t) {
                              if (!error && self->response_.keep_alive()) self->read();
                          });
    }

    beast::tcp_stream stream_;
    std::shared_ptr<Server::Impl> server_;
    beast::flat_buffer buffer_;
    Request request_;
    Response response_;
};

}  // namespace

void Server::Impl::accept() {
    acceptor.async_accept([self = shared_from_this()](Error error, tcp::socket socket) {
        if (self->closing) return;
        if (!error) std::make_shared<Connection>(std::move(socket), self)->read();
        self->accept();
    });
}

void Server::Impl::adopt(std::shared_ptr<Client> candidate) {
    if (closing) return;
    if (client && Clock::now() - client->last_sign() <= link_timeout) return candidate->refuse();
    if (client) client->drop();  // liaison perdue sans fermeture, par exemple coupure du réseau
    client = std::move(candidate);
    handlers.connected();
    client->read();
}

void Server::Impl::release(const Client* gone) {
    if (client.get() != gone) return;
    const auto keep = std::exchange(client, nullptr);
    if (!closing) handlers.disconnected();
}

Server::Server(boost::asio::io_context& io, std::uint16_t port,
               std::chrono::milliseconds link_timeout, Handlers handlers)
    : impl_(std::make_shared<Impl>(io, port, link_timeout, std::move(handlers))) {
    impl_->accept();
}

Server::~Server() {
    impl_->closing = true;
    Error ignored;
    impl_->acceptor.close(ignored);
    if (impl_->client) impl_->client->drop();
}

std::uint16_t Server::port() const { return impl_->acceptor.local_endpoint().port(); }

void Server::send_text(std::string message) {
    if (impl_->client) impl_->client->send(std::move(message), false);
}

void Server::send_binary(std::string message) {
    if (impl_->client) impl_->client->send(std::move(message), true);
}

}  // namespace craftcan
