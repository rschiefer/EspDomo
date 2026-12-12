/* Minimal unit-test harness for host builds. */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int g_test_failures;
extern int g_test_checks;
extern const char *g_test_name;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        g_test_checks++;                                                             \
        if (!(cond)) {                                                               \
            g_test_failures++;                                                       \
            fprintf(stderr, "  FAIL %s:%d [%s]: %s\n", __FILE__, __LINE__, g_test_name, \
                    #cond);                                                          \
        }                                                                            \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        long long _a = (long long)(a), _b = (long long)(b);                             \
        g_test_checks++;                                                                \
        if (_a != _b) {                                                                 \
            g_test_failures++;                                                          \
            fprintf(stderr, "  FAIL %s:%d [%s]: %s == %s (%lld != %lld)\n", __FILE__,   \
                    __LINE__, g_test_name, #a, #b, _a, _b);                             \
        }                                                                               \
    } while (0)

#define CHECK_STR(a, b)                                                                  \
    do {                                                                                 \
        const char *_a = (a), *_b = (b);                                                 \
        g_test_checks++;                                                                 \
        if (!_a || !_b || strcmp(_a, _b) != 0) {                                         \
            g_test_failures++;                                                           \
            fprintf(stderr, "  FAIL %s:%d [%s]: %s == %s (\"%s\" != \"%s\")\n", __FILE__, \
                    __LINE__, g_test_name, #a, #b, _a ? _a : "(null)", _b ? _b : "(null)"); \
        }                                                                                \
    } while (0)

#define CHECK_MEM(a, b, n)                                                             \
    do {                                                                               \
        g_test_checks++;                                                               \
        if (memcmp((a), (b), (n)) != 0) {                                              \
            g_test_failures++;                                                         \
            fprintf(stderr, "  FAIL %s:%d [%s]: memcmp(%s, %s)\n", __FILE__, __LINE__, \
                    g_test_name, #a, #b);                                              \
        }                                                                              \
    } while (0)

typedef void (*test_fn)(void);
void test_register(const char *name, test_fn fn);

#define TEST(name)                                                              \
    static void name(void);                                                     \
    __attribute__((constructor)) static void name##_reg(void) { test_register(#name, name); } \
    static void name(void)

/* Parse "01 03 00 15 e9" into buf; returns length. */
size_t hex2bin(const char *hex, unsigned char *buf, size_t cap);
