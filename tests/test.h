/* A tiny test harness: no dependencies, one line per test, exit code 1 when
 * anything failed. Run a program with part of a test's name to filter. */
#ifndef PF_TEST_H
#define PF_TEST_H

#include "core/util.h"

#include <stdlib.h>
#include <string.h>

typedef struct pf_test {
    const char *name;
    void (*fn)(void);
} pf_test;

extern const pf_test pf_tests[]; /* defined by each program, ends with NULL */

void test_fail(const char *file, int line, const char *fmt, ...) PF_PRINTF(3, 4);
void test_skip(const char *why);
/* An empty folder that is removed after the test. */
const char *test_dir(void);
/* Path of a helper program built next to the tests. */
const char *test_program(const char *name);

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) test_fail(__FILE__, __LINE__, "%s", #x);                                                             \
    } while (0)
#define CHECK_INT(have, want)                                                                                          \
    do {                                                                                                               \
        long long h_ = (long long)(have), w_ = (long long)(want);                                                      \
        if (h_ != w_) test_fail(__FILE__, __LINE__, "%s is %lld, expected %lld", #have, h_, w_);                       \
    } while (0)
#define CHECK_STR(have, want)                                                                                          \
    do {                                                                                                               \
        const char *h_ = (have), *w_ = (want);                                                                         \
        if (strcmp(h_, w_) != 0) test_fail(__FILE__, __LINE__, "%s is \"%.300s\", expected \"%.300s\"", #have, h_, w_); \
    } while (0)
#define CHECK_HAS(text, part)                                                                                          \
    do {                                                                                                               \
        const char *h_ = (text), *w_ = (part);                                                                         \
        if (!strstr(h_, w_)) test_fail(__FILE__, __LINE__, "\"%s\" is missing in \"%.500s\"", w_, h_);                 \
    } while (0)

#endif
