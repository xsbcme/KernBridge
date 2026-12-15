/*
 * kb_check.hpp -- assertions that survive /DNDEBUG.
 *
 * build_user.bat configures CMAKE_BUILD_TYPE=Release, so Ninja passes /DNDEBUG
 * to every test target. The C library `assert()` is compiled out in that mode,
 * which turns the whole suite into a no-op. These macros use runtime branches
 * and are always active.
 */
#pragma once

#include <cstdio>
#include <cstdlib>

/* For use in main() / int-returning functions: report and fail this test. */
#define KB_CHECK(expr)                                                        \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "KB_CHECK %s:%d: %s\n",                      \
                         __FILE__, __LINE__, #expr);                          \
            return 1;                                                         \
        }                                                                     \
    } while (0)

/* For use inside helpers with non-int return types: report and abort. */
#define KB_REQUIRE(expr)                                                      \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "KB_REQUIRE %s:%d: %s\n",                    \
                         __FILE__, __LINE__, #expr);                          \
            std::abort();                                                     \
        }                                                                     \
    } while (0)

#define KB_CHECK_EQ(actual, expected)                                         \
    do {                                                                      \
        if (!((actual) == (expected))) {                                      \
            std::fprintf(stderr, "KB_CHECK_EQ %s:%d: %s == %s\n",              \
                         __FILE__, __LINE__, #actual, #expected);             \
            return 1;                                                         \
        }                                                                     \
    } while (0)
