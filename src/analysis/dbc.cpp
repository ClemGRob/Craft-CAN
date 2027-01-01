#include "analysis/dbc.hpp"

#include <dbcppp/Network.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace craftcan {
namespace {

constexpr unsigned max_frame_size = 64;

bool is_utf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        const std::size_t length = c < 0x80                ? 1
                                   : c >= 0xC2 && c < 0xE0 ? 2
                                   : c >= 0xE0 && c < 0xF0 ? 3
                                   : c >= 0xF0 && c < 0xF5 ? 4
                                                           : 0;
        if (length == 0 || i + length > text.size()) return false;
        for (std::size_t k = 1; k < length; ++k)
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
        i += length;
    }
    return true;
}

std::string latin1_to_utf8(std::string_view text) {
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80) {
            out += ch;
        } else {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// dbcppp a un comportement indéfini si un signal a une taille absurde. On la contrôle avant lui.
// Seule la position d'un signal s'écrit « nombre | nombre @ » hors d'une chaîne.
void reject_impossible_signals(const std::string& text) {
    const auto is_space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
    bool quoted = false;
    int line = 1;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') ++line;
        if (text[i] == '"' && (i == 0 || text[i - 1] != '\\')) quoted = !quoted;
        if (quoted || text[i] != '|') continue;

        std::size_t end = i;  // nombre de gauche
        while (end > 0 && is_space(text[end - 1])) --end;
        std::size_t begin = end;
        while (begin > 0 && is_digit(text[begin - 1])) --begin;
        const std::string start = text.substr(begin, end - begin);
        begin = i + 1;  // nombre de droite
        while (begin < text.size() && is_space(text[begin])) ++begin;
        end = begin;
        while (end < text.size() && (is_digit(text[end]) || std::strchr("+-.eE", text[end]))) ++end;
        const std::string size = text.substr(begin, end - begin);
        while (end < text.size() && is_space(text[end])) ++end;
        if (end < text.size() && text[end] == ']') continue;  // « [minimum | maximum] »

        // Tout le reste est refusé, y compris un commentaire glissé au milieu.
        const auto value = [&](const std::string& digits) {
            return digits.empty() || digits.size() > 5 || !std::ranges::all_of(digits, is_digit)
                       ? 99'999
                       : std::stoi(digits);
        };
        if (value(start) > 511 || value(size) < 1 || value(size) > 64)
            throw std::runtime_error("DBC ligne " + std::to_string(line) +
                                     " : position ou taille de signal impossible");
    }
}

// Parcourt les bits du poids faible au poids fort : index dans la trame, puis index dans la valeur.
template <class Visit>
void for_each_bit(const Signal& s, Visit visit) {
    if (!s.big_endian) {
        for (unsigned i = 0; i < s.bit_size; ++i) visit(s.start_bit + i, i);
        return;
    }
    unsigned bit = s.start_bit;
    for (unsigned i = s.bit_size; i-- > 0;) {
        visit(bit, i);
        bit = bit % 8 == 0 ? bit + 15 : bit - 1;
    }
}

Signal convert(const dbcppp::ISignal& in) {
    using In = dbcppp::ISignal;
    Signal s;
    s.name = in.Name();
    s.unit = in.Unit();
    s.comment = in.Comment();
    s.start_bit = static_cast<unsigned>(in.StartBit());
    s.bit_size = static_cast<unsigned>(in.BitSize());
    s.big_endian = in.ByteOrder() == In::EByteOrder::BigEndian;
    s.factor = in.Factor();
    s.offset = in.Offset();
    s.minimum = in.Minimum();
    s.maximum = in.Maximum();
    switch (in.ExtendedValueType()) {
        case In::EExtendedValueType::Float: s.type = Signal::Type::Float; break;
        case In::EExtendedValueType::Double: s.type = Signal::Type::Double; break;
        case In::EExtendedValueType::Integer:
            s.type = in.ValueType() == In::EValueType::Signed ? Signal::Type::Signed
                                                              : Signal::Type::Unsigned;
    }
    s.is_mux_switch = in.MultiplexerIndicator() == In::EMultiplexer::MuxSwitch;
    if (in.MultiplexerIndicator() == In::EMultiplexer::MuxValue)
        s.mux_value = in.MultiplexerSwitchValue();
    for (const auto& value : in.ValueEncodingDescriptions())
        s.names[static_cast<std::int64_t>(value.Value())] = value.Description();
    return s;
}

// Raison pour laquelle un signal est inutilisable, ou chaîne vide.
std::string defect(const dbcppp::ISignal& in, const Signal& s, unsigned message_size) {
    if (s.bytes_needed() > message_size) return "dépasse la taille du message";
    if (s.type == Signal::Type::Float && s.bit_size != 32) return "flottant qui ne fait pas 32 bits";
    if (s.type == Signal::Type::Double && s.bit_size != 64) return "double qui ne fait pas 64 bits";
    if (s.factor == 0 || !std::isfinite(s.factor) || !std::isfinite(s.offset))
        return "facteur ou décalage invalide";
    if (in.SignalMultiplexerValues_Size() != 0) return "multiplexage étendu non géré";
    return {};
}

}  // namespace

unsigned Signal::bytes_needed() const {
    if (!big_endian) return (start_bit + bit_size + 7) / 8;
    return start_bit / 8 + (bit_size + 7 - start_bit % 8 + 7) / 8;
}

std::uint64_t Signal::raw(const Frame& frame) const {
    std::uint64_t value = 0;
    for_each_bit(*this, [&](unsigned from, unsigned to) {
        value |= static_cast<std::uint64_t>((frame.data[from / 8] >> (from % 8)) & 1) << to;
    });
    return value;
}

void Signal::set_raw(Frame& frame, std::uint64_t value) const {
    for_each_bit(*this, [&](unsigned to, unsigned from) {
        const auto mask = static_cast<std::uint8_t>(1U << (to % 8));
        auto& byte = frame.data[to / 8];
        byte = static_cast<std::uint8_t>((value >> from) & 1 ? byte | mask : byte & ~mask);
    });
}

double Signal::physical(const Frame& frame) const {
    const auto bits = raw(frame);
    double value = 0;
    switch (type) {
        case Type::Unsigned: value = static_cast<double>(bits); break;
        case Type::Signed: {
            const unsigned shift = 64 - bit_size;
            value = static_cast<double>(static_cast<std::int64_t>(bits << shift) >> shift);
            break;
        }
        case Type::Float: value = std::bit_cast<float>(static_cast<std::uint32_t>(bits)); break;
        case Type::Double: value = std::bit_cast<double>(bits); break;
    }
    return value * factor + offset;
}

void Signal::set_physical(Frame& frame, double value) const {
    const double scaled = (value - offset) / factor;
    const auto refuse = [&] {
        throw std::out_of_range("la valeur " + std::to_string(value) + " ne tient pas dans " + name);
    };
    if (!std::isfinite(scaled)) refuse();
    if (type == Type::Double) return set_raw(frame, std::bit_cast<std::uint64_t>(scaled));
    if (type == Type::Float) {
        const auto narrow = static_cast<float>(scaled);
        if (!std::isfinite(narrow)) refuse();
        return set_raw(frame, std::bit_cast<std::uint32_t>(narrow));
    }
    const double rounded = std::round(scaled);
    const bool is_signed = type == Type::Signed;
    const double limit = std::ldexp(1.0, static_cast<int>(is_signed ? bit_size - 1 : bit_size));
    if (rounded >= limit || rounded < (is_signed ? -limit : 0.0)) refuse();
    set_raw(frame, is_signed ? static_cast<std::uint64_t>(static_cast<std::int64_t>(rounded))
                             : static_cast<std::uint64_t>(rounded));
}

const Signal* Message::find(const std::string& signal_name) const {
    for (const auto& s : signals)
        if (s.name == signal_name) return &s;
    return nullptr;
}

bool Message::contains(const Signal& signal, const Frame& frame) const {
    if (frame.has(Frame::Remote) || frame.has(Frame::Error)) return false;
    if (signal.bytes_needed() > frame.len) return false;
    if (!signal.mux_value) return true;
    for (const auto& s : signals)
        if (s.is_mux_switch)
            return s.bytes_needed() <= frame.len && s.raw(frame) == *signal.mux_value;
    return false;
}

Dbc Dbc::parse(std::string text) {
    if (!is_utf8(text)) text = latin1_to_utf8(text);
    reject_impossible_signals(text);

    std::istringstream stream(text);
    const auto network = dbcppp::INetwork::LoadDBCFromIs(stream);
    if (!network) throw std::runtime_error("DBC illisible : erreur de syntaxe");

    Dbc dbc;
    for (const auto& in : network->Messages()) {
        Message m;
        // Bit 31 : ID de 29 bits. Bit 30 : pseudo-message de Vector, sans trame réelle.
        if (in.Id() & 0x4000'0000U) continue;
        m.extended = (in.Id() & 0x8000'0000U) != 0;
        m.id = static_cast<std::uint32_t>(in.Id() & 0x1FFF'FFFFU);
        m.name = in.Name();
        m.comment = in.Comment();
        if (in.Transmitter() != "Vector__XXX") m.transmitter = in.Transmitter();
        if (in.Id() > 0xFFFF'FFFFU || (!m.extended && m.id > 0x7FF) ||
            in.MessageSize() > max_frame_size) {
            dbc.warnings_.push_back(m.name + " : ID ou taille invalide, message ignoré");
            continue;
        }
        m.size = static_cast<unsigned>(in.MessageSize());
        for (const auto& raw_signal : in.Signals()) {
            auto s = convert(raw_signal);
            if (const auto why = defect(raw_signal, s, m.size); !why.empty())
                dbc.warnings_.push_back(m.name + "." + s.name + " : " + why + ", signal ignoré");
            else
                m.signals.push_back(std::move(s));
        }
        if (!dbc.index_.try_emplace({m.extended, m.id}, dbc.messages_.size()).second) {
            dbc.warnings_.push_back(m.name + " : ID déjà utilisé, message ignoré");
            continue;
        }
        dbc.messages_.push_back(std::move(m));
    }
    return dbc;
}

const Message* Dbc::find(std::uint32_t id, bool extended) const {
    const auto it = index_.find({extended, id});
    return it == index_.end() ? nullptr : &messages_[it->second];
}

}  // namespace craftcan
