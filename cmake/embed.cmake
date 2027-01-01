# Génère un fichier C++ qui contient les fichiers de l'interface web.
# Usage : cmake -DOUT=... -DROOT=... -DFILES=a,b,c -P embed.cmake
string(REPLACE "," ";" FILES "${FILES}")
set(code "#include \"app/assets.hpp\"\n\nnamespace craftcan {\nnamespace {\n")
set(table "")
set(index 0)
foreach(file IN LISTS FILES)
  file(READ "${ROOT}/${file}" hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  string(APPEND code "constexpr unsigned char file_${index}[] = {${bytes}0};\n")
  string(APPEND table "    {\"/${file}\", {reinterpret_cast<const char*>(file_${index}), sizeof file_${index} - 1}},\n")
  math(EXPR index "${index} + 1")
endforeach()
file(WRITE "${OUT}" "${code}}  // namespace\n\nconst std::map<std::string_view, std::string_view>& assets() {\n  static const std::map<std::string_view, std::string_view> files{\n${table}  };\n  return files;\n}\n}  // namespace craftcan\n")
