#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -I."

# Optional: Address + Undefined Behavior sanitizers
[ "${SANITIZE:-0}" = "1" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"

# Optional: Treat warnings as errors
[ "${WERROR:-0}" = "1" ] && CFLAGS="$CFLAGS -Werror"

$CC $CFLAGS -c markdown.c -o markdown.o
$CC $CFLAGS -c test/test.c -o test/test.o
$CC $CFLAGS markdown.o test/test.o -o markdown_test

./markdown_test
