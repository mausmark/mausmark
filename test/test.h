#ifndef TEST_H
#define TEST_H

#include "../markdown.h"
#include <stdio.h>
#include <string.h>

// Test assertion
#define ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "ASSERTION FAILED: %s at %s:%d\n", #cond, __FILE__, __LINE__); \
        return 1; \
    } \
} while (0)

// Test case
#define TEST(name) int test_##name(void)

// Run all tests
int run_all_tests(void);

#endif // TEST_H
