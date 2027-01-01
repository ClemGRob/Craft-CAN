#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "service/frame.hpp"

namespace craftcan {

struct Signal {
    enum class Type { Unsigned, Signed, Float, Double };

    std::string name;
    std::string unit;
    std::string comment;
    unsigned start_bit = 0;  // convention DBC : bit de poids fort pour un signal Motorola
    unsigned bit_size = 0;
    bool big_endian = false;
    Type type = Type::Unsigned;
    double factor = 1;
    double offset = 0;
    double minimum = 0;
    double maximum = 0;
    bool is_mux_switch = false;
    std::optional<std::uint64_t> mux_value;      // présent seulement pour cette valeur du sélecteur
    std::map<std::int64_t, std::string> names;  // valeurs nommées

    // Longueur minimale de la trame, en octets.
    unsigned bytes_needed() const;

    // La trame doit contenir le signal, voir Message::contains.
    std::uint64_t raw(const Frame& frame) const;  // sans extension de signe
    void set_raw(Frame& frame, std::uint64_t value) const;
    double physical(const Frame& frame) const;
    // Arrondit au pas du signal. Lève std::out_of_range si la valeur n'y tient pas.
    void set_physical(Frame& frame, double value) const;
};

struct Message {
    std::uint32_t id = 0;
    bool extended = false;
    std::string name;
    std::string transmitter;  // vide si le DBC ne l'indique pas
    std::string comment;
    unsigned size = 0;
    std::vector<Signal> signals;

    const Signal* find(const std::string& signal_name) const;
    // Faux si la trame est trop courte ou si le multiplexage exclut ce signal.
    bool contains(const Signal& signal, const Frame& frame) const;
};

class Dbc {
public:
    // Lève std::runtime_error si le texte n'est pas un DBC valide.
    // Le texte est en UTF-8, ou à défaut en latin-1 comme la plupart des DBC.
    static Dbc parse(std::string text);

    const Message* find(std::uint32_t id, bool extended) const;
    const std::vector<Message>& messages() const { return messages_; }
    // Éléments écartés, à montrer à l'utilisateur.
    const std::vector<std::string>& warnings() const { return warnings_; }

private:
    std::vector<Message> messages_;
    std::vector<std::string> warnings_;
    std::map<std::pair<bool, std::uint32_t>, std::size_t> index_;
};

}  // namespace craftcan
