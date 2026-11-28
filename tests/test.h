/* The tests' few tools: CHECK counts a failure and says where, and the test goes on. A test file's main ends with
 * `return test_result();`. */
#pragma once
#include <stdio.h>
#include <string.h>

static int test_checks, test_failures;

#define CHECK(condition)                                                                 \
    do {                                                                                 \
        test_checks++;                                                                   \
        if (!(condition)) {                                                              \
            test_failures++;                                                             \
            printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition);              \
        }                                                                                \
    } while (0)

#define CHECK_INT(got, want)                                                             \
    do {                                                                                 \
        const long test_got = (long)(got), test_want = (long)(want);                     \
        test_checks++;                                                                   \
        if (test_got != test_want) {                                                     \
            test_failures++;                                                             \
            printf("  FAILED %s:%d: %s is %ld, not %ld\n", __FILE__, __LINE__, #got, test_got, test_want); \
        }                                                                                \
    } while (0)

#define CHECK_STR(got, want)                                                             \
    do {                                                                                 \
        test_checks++;                                                                   \
        if (strcmp((got), (want)) != 0) {                                                \
            test_failures++;                                                             \
            printf("  FAILED %s:%d: %s is \"%s\", not \"%s\"\n", __FILE__, __LINE__, #got, (got), (want)); \
        }                                                                                \
    } while (0)

static int test_result(void)
{
    printf("  %d checks, %d failed\n", test_checks, test_failures);
    return test_failures ? 1 : 0;
}
