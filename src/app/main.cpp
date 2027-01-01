#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <iostream>

#include "app/server.hpp"
#include "app/session.hpp"

namespace {

using namespace std::chrono_literals;

constexpr auto link_timeout = 1000ms;

std::filesystem::path default_data_directory() {
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data)
        return std::filesystem::path(data) / "craft-can";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".local/share/craft-can";
    return "craft-can-data";
}

int usage() {
    std::cerr << "Usage : craft-can [--port N] [--data DOSSIER]\n";
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t port = 8640;
    auto data = default_data_directory();
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) return usage();
        const std::string_view option = argv[i];
        const std::string_view value = argv[i + 1];
        if (option == "--port") {
            const auto end = value.data() + value.size();
            if (std::from_chars(value.data(), end, port).ptr != end) return usage();
        } else if (option == "--data") {
            data = value;
        } else {
            return usage();
        }
    }
    try {
        boost::asio::io_context io;
        std::optional<craftcan::Server> server;
        craftcan::Session session(io, data, {.link_timeout = link_timeout}, [&](std::string message, bool binary) {
            binary ? server->send_binary(std::move(message)) : server->send_text(std::move(message));
        });
        server.emplace(io, port, link_timeout,
                       craftcan::Server::Handlers{
                           [&] { session.connected(); },
                           [&](std::string_view m) { session.on_text(m); },
                           [&](std::string_view m) { session.on_binary(m); },
                           [&] { session.disconnected(); }});

        boost::asio::steady_timer timer(io);
        std::function<void()> tick = [&] {
            session.send_status();
            timer.expires_after(200ms);
            timer.async_wait([&](auto error) {
                if (!error) tick();
            });
        };
        tick();

        boost::asio::signal_set signals(io, SIGINT, SIGTERM);
        signals.async_wait([&](auto, int) { io.stop(); });
        std::cout << "Craft CAN : http://localhost:" << server->port() << std::endl;
        io.run();
        server.reset();
    } catch (const std::exception& e) {
        std::cerr << "Craft CAN ne peut pas démarrer : " << e.what() << "\n";
        return 1;
    }
}
