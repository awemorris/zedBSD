#!/bin/sh
# Builds and runs tests/sudo-host-test.c (sudo's parts that work on their
# arguments, and its reading of the group file) under ASan and UBSan, from the
# top of the tree.  The compiler is $CC, cc by default.  The last line is
# `sudo-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/sudo-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sudo-host}
mkdir -p "$out" || exit 2
TMPDIR=$(cd "$out" && pwd) || exit 2
export TMPDIR

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

# groups.c reads the file the test names instead of /etc/group.
printf 'extern const char *sudo_test_group_file;\n' > "$out/group-path.h" || exit 2
${CC:-cc} $flags -DACCOUNT_GROUP_FILE=sudo_test_group_file -include "$out/group-path.h" \
    -c userland/base/sudo/groups.c -o "$out/groups.o" ||
	{ echo "sudo-host-test: FAIL (build)"; exit 2; }
${CC:-cc} $flags \
    userland/base/sudo/options.c userland/base/sudo/prompt.c \
    userland/base/sudo/environment.c userland/base/sudo/record.c \
    userland/base/common/account.c \
    tests/sudo-host-test.c "$out/groups.o" -o "$out/test" -lcrypt ||
	{ echo "sudo-host-test: FAIL (build)"; exit 2; }
# The test keeps its own strings to the end; the parts under test allocate nothing.
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" "$out"
