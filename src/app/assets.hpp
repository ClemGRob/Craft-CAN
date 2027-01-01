#pragma once

#include <map>
#include <string_view>

namespace craftcan {

// Fichiers de web/, intégrés à l'exécutable. La clé est le chemin dans l'URL.
const std::map<std::string_view, std::string_view>& assets();

}  // namespace craftcan
