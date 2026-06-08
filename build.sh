#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -I."

# Optional: Address + Undefined Behavior sanitizers
[ "${SANITIZE:-0}" = "1" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"

# Optional: Treat warnings as errors
[ "${WERROR:-0}" = "1" ] && CFLAGS="$CFLAGS -Werror"

# Core: single unity translation unit (os.c includes markdown.c includes base.h),
# compiled freestanding — no hosted libc assumptions in the core.
$CC $CFLAGS -ffreestanding -c os.c -o core.o

# Test harness: a hosted consumer (uses libc behind the test boundary).
$CC $CFLAGS -c test/test.c -o test/test.o

$CC $CFLAGS core.o test/test.o -o markdown_test

./markdown_test
