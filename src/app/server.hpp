#pragma once

#include <boost/asio/io_context.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace craftcan {

// Serveur HTTP et WebSocket, sur la boucle locale uniquement.
// Un seul client pilote à la fois : un second est refusé tant que le premier donne signe de vie.
// Tout s'exécute dans le fil de l'io_context, y compris les appels à send().
class Server {
public:
    struct Handlers {
        std::function<void()> connected;
        std::function<void(std::string_view)> text;
        std::function<void(std::string_view)> binary;
        std::function<void()> disconnected;
    };

    // port 0 : choisi par le système.
    Server(boost::asio::io_context& io, std::uint16_t port, std::chrono::milliseconds link_timeout,
           Handlers handlers);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    std::uint16_t port() const;
    // Sans effet s'il n'y a pas de client.
    void send_text(std::string message);
    void send_binary(std::string message);

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

// Vrai si une page servie par nous a ouvert la connexion. `host` et `origin` sont les en-têtes
// HTTP. Le port n'est pas imposé : un tunnel SSH peut en utiliser un autre.
bool is_local_host(std::string_view host);
bool is_same_origin(std::string_view host, std::string_view origin);

}  // namespace craftcan
