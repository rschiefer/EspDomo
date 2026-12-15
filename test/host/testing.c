#include "testing.h"

#include <ctype.h>

int g_test_failures;
int g_test_checks;
const char *g_test_name;

#define MAX_TESTS 512
static struct {
    const char *name;
    test_fn fn;
} s_tests[MAX_TESTS];
static int s_count;

void test_register(const char *name, test_fn fn)
{
    if (s_count < MAX_TESTS) {
        s_tests[s_count].name = name;
        s_tests[s_count].fn = fn;
        s_count++;
    }
}

size_t hex2bin(const char *hex, unsigned char *buf, size_t cap)
{
    size_t n = 0;
    while (*hex && n < cap) {
        while (*hex && !isxdigit((unsigned char)*hex)) hex++;
        if (!*hex) break;
        unsigned v;
        if (sscanf(hex, "%2x", &v) != 1) break;
        buf[n++] = (unsigned char)v;
        hex += 2;
    }
    return n;
}

#ifndef TESTING_NO_MAIN
int main(int argc, char **argv)
{
    const char *filter = argc > 1 ? argv[1] : NULL;
    int failed_tests = 0, run = 0;
    for (int i = 0; i < s_count; i++) {
        if (filter && !strstr(s_tests[i].name, filter)) continue;
        g_test_name = s_tests[i].name;
        if (getenv("TEST_TRACE")) fprintf(stderr, "> %s\n", g_test_name); /* which one crashed */
        int before = g_test_failures;
        s_tests[i].fn();
        run++;
        if (g_test_failures != before) {
            failed_tests++;
            fprintf(stderr, "FAILED %s\n", s_tests[i].name);
        }
    }
    printf("%d tests, %d checks, %d failed tests\n", run, g_test_checks, failed_tests);
    return failed_tests ? 1 : 0;
}
#endif
