#pragma once

#include <array>
#include <chrono>
#include <compare>
#include <cstdint>

namespace craftcan {

// Trame CAN ou CAN FD, identique pour la capture, l'analyse et le rejeu.
struct Frame {
    enum Flag : std::uint8_t {
        Extended = 1 << 0,  // ID de 29 bits
        Fd = 1 << 1,
        Brs = 1 << 2,
        Esi = 1 << 3,
        Remote = 1 << 4,
        Tx = 1 << 5,     // émise par Craft CAN
        Error = 1 << 6,  // trame d'erreur : id contient la classe d'erreur du noyau
    };

    std::int64_t t_ns = 0;  // horloge monotone en direct, temps relatif dans un fichier importé
    std::uint32_t id = 0;
    std::uint8_t channel = 0;
    std::uint8_t len = 0;  // nombre d'octets utiles, 64 au maximum
    std::uint8_t flags = 0;
    std::array<std::uint8_t, 64> data{};

    bool has(Flag flag) const { return (flags & flag) != 0; }
    bool operator==(const Frame&) const = default;
};

// Un message est identifié par son canal, son ID et son type (11 ou 29 bits).
struct MessageKey {
    std::uint8_t channel = 0;
    bool extended = false;
    std::uint32_t id = 0;

    auto operator<=>(const MessageKey&) const = default;
};

inline MessageKey key_of(const Frame& frame) {
    return {frame.channel, frame.has(Frame::Extended), frame.id};
}

// Base de temps commune à tous les canaux. Elle ne suit pas les corrections de la date.
inline std::int64_t monotonic_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace craftcan
