#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "service/frame.hpp"

namespace craftcan {

// Seul point d'accès au bus. SocketCAN l'implémente sous Linux (bus_socketcan.cpp).
// PCAN-Basic fournira une autre implémentation de cet en-tête sous Windows (V2b).

struct Interface {
    std::string name;
    bool is_virtual = false;  // vcan : aucun matériel derrière
    bool is_up = false;
};

std::vector<Interface> list_interfaces();

class Bus {
public:
    // Lève std::system_error si l'interface n'existe pas ou ne s'ouvre pas.
    Bus(const std::string& interface, std::uint8_t channel);
    ~Bus();
    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;

    // Attend une trame au plus `timeout`, puis ajoute à `out` toutes celles disponibles.
    // Renvoie false s'il en reste peut-être.
    bool receive(std::vector<Frame>& out, std::chrono::milliseconds timeout);

    // Émet sans attendre. Renvoie false si la file d'émission est pleine : rien n'est parti.
    // Lève std::system_error pour toute autre erreur. Seul Channel doit appeler cette fonction.
    bool send(const Frame& frame);

    bool is_virtual() const;
    bool is_up() const;
    bool supports_fd() const;

    // Trames perdues par le noyau parce que le programme lisait trop lentement.
    std::uint64_t lost_frames() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace craftcan
