#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "analysis/dbc.hpp"
#include "service/frame.hpp"

namespace craftcan {

enum class Operation { Set, Add, Scale };

// Porte sur un signal, ou sur un octet si `signal` est vide.
struct Edit {
    std::string signal;
    unsigned byte = 0;
    Operation operation = Operation::Set;
    double value = 0;
};

struct CounterRule {
    std::string signal;
    std::uint64_t maximum = 0;  // repasse à 0 après cette valeur ; 0 : maximum du signal sur ses bits
};

struct ChecksumAlgorithm {
    std::string_view name;   // identifiant stable, utilisé dans les fichiers et l'interface
    std::string_view label;  // texte affiché
    unsigned bits;
};
const std::vector<ChecksumAlgorithm>& checksum_algorithms();
// Lève std::invalid_argument si l'algorithme est inconnu.
std::uint64_t checksum(std::string_view algorithm, const std::uint8_t* data, std::size_t size);

// Calculé sur les octets first_byte à last_byte inclus, sans ceux que touche le signal de checksum.
struct ChecksumRule {
    std::string signal;
    std::string algorithm;
    unsigned first_byte = 0;
    unsigned last_byte = 7;
};

struct MessageRules {
    MessageKey key;
    std::vector<Edit> edits;
    std::optional<CounterRule> counter;
    std::optional<ChecksumRule> checksum;
};

struct RuleCheck {
    std::size_t checked = 0;
    std::size_t mismatches = 0;
    std::optional<std::size_t> first_mismatch;  // index dans la trace
};

// Vérifient une règle sur la trace d'origine, sans rien modifier.
RuleCheck verify_counter(const std::vector<Frame>& frames, const Dbc& dbc, const MessageKey& key,
                         const CounterRule& rule);
RuleCheck verify_checksum(const std::vector<Frame>& frames, const Dbc& dbc, const MessageKey& key,
                          const ChecksumRule& rule);

// Renvoie une copie modifiée : modifications, puis compteur, puis checksum.
// Lève std::invalid_argument pour une règle incohérente (message, signal ou octet inconnu),
// et std::out_of_range si une valeur ne tient pas dans son signal. Rien n'est écrêté en silence.
std::vector<Frame> apply_rules(const std::vector<Frame>& origin, const Dbc& dbc,
                               const std::vector<MessageRules>& rules);

}  // namespace craftcan
