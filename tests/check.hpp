#pragma once

// Le strict nécessaire pour des tests lancés par ctest : un code de retour non nul à l'échec.
#include <cstdio>
#include <exception>

inline int failures = 0;

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            ++failures;                                                           \
            std::fprintf(stderr, "%s:%d: échec : %s\n", __FILE__, __LINE__, #condition); \
        }                                                                         \
    } while (false)

#define CHECK_THROWS(expression)      \
    do {                              \
        bool thrown = false;          \
        try {                         \
            (void)(expression);       \
        } catch (const std::exception&) { \
            thrown = true;            \
        }                             \
        CHECK(thrown);                \
    } while (false)

inline int report() {
    if (failures == 0) std::puts("ok");
    return failures == 0 ? 0 : 1;
}
