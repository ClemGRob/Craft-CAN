#pragma once

#include <cstddef>
#include <iosfwd>
#include <string>
#include <vector>

#include "service/frame.hpp"

namespace craftcan {

struct TraceFile {
    std::vector<Frame> frames;          // dans l'ordre du fichier
    std::vector<std::string> channels;  // nom du canal dans le fichier, indexé par Frame::channel
    std::size_t rejected_lines = 0;     // lignes de trame illisibles
    std::vector<std::string> errors;    // les 10 premières, avec leur numéro de ligne
};

// Format reconnu au contenu : journal candump (`candump -l` ou `-L`) ou ASC de Vector.
// Une ligne invalide est comptée et la lecture continue, y compris sur la dernière ligne coupée.
// Lève std::runtime_error si le format n'est pas reconnu, ou s'il y a plus de 256 canaux.
TraceFile read_trace(std::istream& in);

// Ajoute à `out` une ligne de journal candump, terminée par '\n'.
// Le suffixe " T" marque une trame émise par Craft CAN, " R" une trame reçue.
void append_candump(std::string& out, const Frame& frame, const std::string& channel);

}  // namespace craftcan
