cmake_minimum_required(VERSION 3.22)
project(craft-can VERSION 0.1.0 LANGUAGES CXX)

option(CRAFTCAN_SANITIZE "Compiler avec ASan et UBSan" OFF)
option(CRAFTCAN_WERROR "Traiter les avertissements comme des erreurs" OFF)
option(CRAFTCAN_FUZZ "Construire le fuzzer de traces avec Clang" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CRAFTCAN_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "CRAFTCAN_FUZZ nécessite Clang")
  endif()
  add_executable(fuzz_trace_file tests/fuzz/fuzz_trace_file.cpp src/service/trace_file.cpp)
  target_include_directories(fuzz_trace_file PRIVATE src)
  target_compile_options(fuzz_trace_file PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
  target_link_options(fuzz_trace_file PRIVATE -fsanitize=fuzzer,address,undefined)
  return()
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)

if(CRAFTCAN_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

# Dépendances : versions figées et vérifiées par empreinte. Licences dans docs/dependances.md.
include(FetchContent)
FetchContent_Declare(dbcppp
  URL https://github.com/xR3b0rn/dbcppp/archive/refs/tags/v3.2.6.tar.gz
  URL_HASH SHA256=e54829abf503abbc95513629e9318450224c1b22c0fcee4febc16cbfd73afafb)
FetchContent_GetProperties(dbcppp)
if(NOT dbcppp_POPULATED)
  # Le CMakeLists.txt de dbcppp impose libxml2 pour le format KCD, inutile ici.
  # On compile donc directement ses sources, avec le Boost du système.
  FetchContent_Populate(dbcppp)
endif()
file(GLOB DBCPPP_SOURCES ${dbcppp_SOURCE_DIR}/src/libdbcppp/*.cpp)
list(FILTER DBCPPP_SOURCES EXCLUDE REGEX "KCD2Network|CApi|Network2C|Network2Human")
add_library(dbcppp STATIC ${DBCPPP_SOURCES} src/analysis/dbcppp_no_kcd.cpp)
target_include_directories(dbcppp SYSTEM PUBLIC ${dbcppp_SOURCE_DIR}/include)
target_link_libraries(dbcppp PUBLIC Boost::headers)
target_compile_options(dbcppp PRIVATE -w)

FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
FetchContent_MakeAvailable(nlohmann_json)

add_library(craftcan_options INTERFACE)
target_compile_options(craftcan_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow
  $<$<BOOL:${CRAFTCAN_WERROR}>:-Werror>)
target_include_directories(craftcan_options INTERFACE src)

# Service : accès au bus. Il ne dépend pas de l'analyse et ne connaît donc aucun signal.
add_library(craftcan_service STATIC src/service/bus_socketcan.cpp src/service/channel.cpp
  src/service/trace_file.cpp)
target_link_libraries(craftcan_service PUBLIC craftcan_options Threads::Threads)

# Analyse : décodage et préparation, côté PC.
add_library(craftcan_analysis STATIC src/analysis/dbc.cpp src/analysis/edit.cpp)
target_link_libraries(craftcan_analysis PUBLIC craftcan_options PRIVATE dbcppp)

# Interface web, intégrée à l'exécutable.
file(GLOB_RECURSE WEB_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/web CONFIGURE_DEPENDS web/*)
list(TRANSFORM WEB_FILES PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/web/ OUTPUT_VARIABLE WEB_PATHS)
string(REPLACE ";" "," WEB_LIST "${WEB_FILES}")
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/assets.cpp
  COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_BINARY_DIR}/assets.cpp -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/web
          -DFILES=${WEB_LIST} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${WEB_PATHS} cmake/embed.cmake VERBATIM)

add_executable(craft-can src/app/main.cpp src/app/server.cpp src/app/session.cpp
  ${CMAKE_BINARY_DIR}/assets.cpp)
target_link_libraries(craft-can PRIVATE craftcan_service craftcan_analysis Boost::headers
  nlohmann_json::nlohmann_json)
install(TARGETS craft-can)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
