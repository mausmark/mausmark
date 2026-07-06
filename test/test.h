#ifndef TEST_H
#define TEST_H

// Requires base.h + os.h to be included first.
// static inline: consumers that include this without using ASSERT (bench)
// get no -Wunused-function noise, same convention as base.h.
static inline void test_fail(String cond, String file, i64 line) {
    u8 nb[21];
    os_write(OS_STDERR, S("ASSERTION FAILED: "));
    os_write(OS_STDERR, cond);
    os_write(OS_STDERR, S(" at "));
    os_write(OS_STDERR, file);
    os_write(OS_STDERR, S(":"));
    os_write(OS_STDERR, str_from_i64(nb, line));
    os_write(OS_STDERR, S("\n"));
}

// Test assertion
#define ASSERT(cond) do { \
    if (!(cond)) { \
        test_fail(S(#cond), S(__FILE__), __LINE__); \
        return 1; \
    } \
} while (0)

// Test case
#define TEST(name) int test_##name(void)

// Run all tests
int run_all_tests(void);

#endif // TEST_H
