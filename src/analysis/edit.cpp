#include "analysis/edit.hpp"

#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace craftcan {
namespace {

std::uint64_t crc(const std::uint8_t* data, std::size_t size, unsigned bits,
                  unsigned polynomial, unsigned initial, unsigned xorout) {
    const unsigned mask = (1U << bits) - 1;
    unsigned value = initial;
    for (std::size_t i = 0; i < size; ++i) {
        value ^= static_cast<unsigned>(data[i]) << (bits - 8);
        for (unsigned bit = 0; bit < 8; ++bit)
            value = ((value << 1) ^ ((value & (1U << (bits - 1))) ? polynomial : 0)) & mask;
    }
    return value ^ xorout;
}

const ChecksumAlgorithm& find_algorithm(std::string_view name) {
    for (const auto& algorithm : checksum_algorithms())
        if (algorithm.name == name) return algorithm;
    throw std::invalid_argument("algorithme de checksum inconnu : " + std::string(name));
}

const Message& find_message(const Dbc& dbc, const MessageKey& key) {
    const auto* message = dbc.find(key.id, key.extended);
    if (!message) throw std::invalid_argument("message absent du DBC");
    return *message;
}

const Signal& find_signal(const Message& message, const std::string& name) {
    const auto* signal = message.find(name);
    if (!signal) throw std::invalid_argument("signal inconnu : " + name);
    return *signal;
}

std::uint64_t integer_maximum(const Signal& signal, unsigned bits) {
    if ((signal.type != Signal::Type::Unsigned && signal.type != Signal::Type::Signed) ||
        signal.bit_size < bits)
        throw std::invalid_argument("signal entier de taille insuffisante : " + signal.name);
    return signal.bit_size == 64 ? std::numeric_limits<std::uint64_t>::max()
                                 : (std::uint64_t{1} << signal.bit_size) - 1;
}

std::uint64_t counter_maximum(const Signal& signal, const CounterRule& rule) {
    const auto limit = integer_maximum(signal, 1);
    if (rule.maximum > limit) throw std::invalid_argument("maximum du compteur trop grand");
    return rule.maximum ? rule.maximum : limit;
}

std::uint64_t next_counter(std::uint64_t value, std::uint64_t maximum) {
    return value >= maximum ? 0 : value + 1;
}

std::vector<unsigned> checksum_bytes(const Signal& signal, const ChecksumRule& rule) {
    integer_maximum(signal, find_algorithm(rule.algorithm).bits);
    if (rule.first_byte > rule.last_byte || rule.last_byte > 63)
        throw std::invalid_argument("plage d'octets invalide");
    Frame mask;
    signal.set_raw(mask, std::numeric_limits<std::uint64_t>::max());
    std::vector<unsigned> bytes;
    for (unsigned i = rule.first_byte; i <= rule.last_byte; ++i)
        if (mask.data[i] == 0) bytes.push_back(i);
    if (bytes.empty()) throw std::invalid_argument("aucun octet pour le checksum");
    return bytes;
}

std::uint64_t frame_checksum(const Frame& frame, const ChecksumRule& rule,
                             const std::vector<unsigned>& bytes) {
    std::array<std::uint8_t, 64> data{};
    std::size_t size = 0;
    for (const auto byte : bytes) data[size++] = frame.data[byte];
    return checksum(rule.algorithm, data.data(), size);
}

void mismatch(RuleCheck& result, std::size_t index) {
    ++result.mismatches;
    if (!result.first_mismatch) result.first_mismatch = index;
}

double edit_value(double previous, const Edit& edit) {
    switch (edit.operation) {
        case Operation::Set: return edit.value;
        case Operation::Add: return previous + edit.value;
        case Operation::Scale: return previous * edit.value;
    }
    throw std::invalid_argument("opération inconnue");
}

std::uint64_t key_number(const MessageKey& key) {
    return (std::uint64_t{key.channel} << 33) | (std::uint64_t{key.extended} << 32) | key.id;
}

struct ResolvedRules {
    const MessageRules* rules = nullptr;
    const Message* message = nullptr;
    std::vector<const Signal*> edits;
    const Signal* counter = nullptr;
    std::uint64_t maximum = 0;
    std::optional<std::uint64_t> previous;
    const Signal* checksum = nullptr;
    std::vector<unsigned> bytes;
    bool seen = false;
};

}  // namespace

const std::vector<ChecksumAlgorithm>& checksum_algorithms() {
    static const std::vector<ChecksumAlgorithm> algorithms{
        {"crc8_sae_j1850", "CRC-8 SAE J1850", 8},
        {"crc8_sae_j1850_zero", "CRC-8 SAE J1850 zéro", 8},
        {"crc8_autosar", "CRC-8 AUTOSAR", 8},
        {"crc8_smbus", "CRC-8 SMBus", 8},
        {"crc16_ccitt_false", "CRC-16 CCITT-FALSE", 16},
        {"xor8", "XOR sur 8 bits", 8},
        {"sum8", "Somme sur 8 bits", 8},
        {"sum8_complement", "Complément à un de la somme sur 8 bits", 8}};
    return algorithms;
}

std::uint64_t checksum(std::string_view algorithm, const std::uint8_t* data, std::size_t size) {
    find_algorithm(algorithm);
    if (algorithm == "crc8_sae_j1850") return crc(data, size, 8, 0x1D, 0xFF, 0xFF);
    if (algorithm == "crc8_sae_j1850_zero") return crc(data, size, 8, 0x1D, 0, 0);
    if (algorithm == "crc8_autosar") return crc(data, size, 8, 0x2F, 0xFF, 0xFF);
    if (algorithm == "crc8_smbus") return crc(data, size, 8, 0x07, 0, 0);
    if (algorithm == "crc16_ccitt_false") return crc(data, size, 16, 0x1021, 0xFFFF, 0);
    unsigned value = 0;
    for (std::size_t i = 0; i < size; ++i)
        value = algorithm == "xor8" ? value ^ data[i] : (value + data[i]) & 0xFF;
    return algorithm == "sum8_complement" ? 0xFF - value : value;
}

RuleCheck verify_counter(const std::vector<Frame>& frames, const Dbc& dbc, const MessageKey& key,
                         const CounterRule& rule) {
    const auto& message = find_message(dbc, key);
    const auto& signal = find_signal(message, rule.signal);
    const auto maximum = counter_maximum(signal, rule);
    RuleCheck result;
    std::optional<std::uint64_t> previous;
    bool seen = false;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto& frame = frames[i];
        if (key_of(frame) != key) continue;
        seen = true;
        if (!message.contains(signal, frame)) continue;
        const auto value = signal.raw(frame);
        if (previous) {
            ++result.checked;
            if (value != next_counter(*previous, maximum)) mismatch(result, i);
        }
        previous = value;
    }
    if (!seen) throw std::invalid_argument("message absent de la trace");
    return result;
}

RuleCheck verify_checksum(const std::vector<Frame>& frames, const Dbc& dbc, const MessageKey& key,
                          const ChecksumRule& rule) {
    const auto& message = find_message(dbc, key);
    const auto& signal = find_signal(message, rule.signal);
    const auto bytes = checksum_bytes(signal, rule);
    RuleCheck result;
    bool seen = false;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const auto& frame = frames[i];
        if (key_of(frame) != key) continue;
        seen = true;
        if (!message.contains(signal, frame)) continue;
        ++result.checked;
        if (frame.len <= rule.last_byte || signal.raw(frame) != frame_checksum(frame, rule, bytes))
            mismatch(result, i);
    }
    if (!seen) throw std::invalid_argument("message absent de la trace");
    return result;
}

std::vector<Frame> apply_rules(const std::vector<Frame>& origin, const Dbc& dbc,
                               const std::vector<MessageRules>& rules) {
    std::unordered_map<std::uint64_t, ResolvedRules> resolved;
    for (const auto& rule : rules) {
        auto [it, inserted] = resolved.try_emplace(key_number(rule.key));
        if (!inserted) throw std::invalid_argument("règles dupliquées pour un message");
        auto& entry = it->second;
        entry.rules = &rule;
        entry.message = dbc.find(rule.key.id, rule.key.extended);
        for (const auto& edit : rule.edits) {
            if (edit.signal.empty()) {
                if (edit.byte > 63) throw std::invalid_argument("octet inconnu");
                entry.edits.push_back(nullptr);
            } else {
                entry.edits.push_back(&find_signal(find_message(dbc, rule.key), edit.signal));
            }
        }
        if (rule.counter) {
            entry.counter = &find_signal(find_message(dbc, rule.key), rule.counter->signal);
            entry.maximum = counter_maximum(*entry.counter, *rule.counter);
        }
        if (rule.checksum) {
            entry.checksum = &find_signal(find_message(dbc, rule.key), rule.checksum->signal);
            entry.bytes = checksum_bytes(*entry.checksum, *rule.checksum);
        }
    }
    auto result = origin;
    for (auto& frame : result) {
        const auto it = resolved.find(key_number(key_of(frame)));
        if (it == resolved.end()) continue;
        auto& entry = it->second;
        entry.seen = true;
        if (frame.has(Frame::Remote) || frame.has(Frame::Error)) continue;
        const auto& rule = *entry.rules;
        for (std::size_t i = 0; i < rule.edits.size(); ++i) {
            const auto& edit = rule.edits[i];
            if (const auto* signal = entry.edits[i]) {
                if (entry.message->contains(*signal, frame))
                    signal->set_physical(frame, edit_value(signal->physical(frame), edit));
            } else if (edit.byte < frame.len) {
                const auto value = std::round(edit_value(frame.data[edit.byte], edit));
                if (!std::isfinite(value) || value < 0 || value > 255)
                    throw std::out_of_range("la valeur ne tient pas dans un octet");
                frame.data[edit.byte] = static_cast<std::uint8_t>(value);
            }
        }
        if (entry.counter && entry.message->contains(*entry.counter, frame)) {
            const auto value = entry.previous ? next_counter(*entry.previous, entry.maximum)
                                               : entry.counter->raw(frame);
            entry.counter->set_raw(frame, value);
            entry.previous = value;
        }
        if (entry.checksum && entry.message->contains(*entry.checksum, frame)) {
            if (frame.len <= rule.checksum->last_byte)
                throw std::invalid_argument("trame trop courte pour la plage du checksum");
            entry.checksum->set_raw(frame, frame_checksum(frame, *rule.checksum, entry.bytes));
        }
    }
    for (const auto& [key, entry] : resolved)
        if (!entry.seen) throw std::invalid_argument("message absent de la trace");
    return result;
}

}  // namespace craftcan
