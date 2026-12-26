#!/bin/sh
# Builds and runs tests/sudo-remember-host-test.c (sudo's memory of an
# authentication, remember.c) under ASan and UBSan, from the top of the tree.
# The compiler is $CC, cc by default.  The last line is
# `sudo-remember-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
#   sh tests/sudo-remember-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/sudo-remember-host}
mkdir -p "$out" || exit 2
TMPDIR=$(cd "$out" && pwd) || exit 2
export TMPDIR

flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I."

# remember.c's directory, its owner, the clock and the log are the test's.
cat > "$out/remember-stand-ins.h" <<'EOF' || exit 2
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
extern const char *sudo_test_memory;
extern uid_t sudo_test_owner;
int test_clock_gettime(clockid_t, struct timespec *);
void test_syslog(int, const char *, ...);
#define clock_gettime(clock, time) test_clock_gettime(clock, time)
#define syslog test_syslog
EOF
# shellcheck disable=SC2086
${CC:-cc} $flags -DREMEMBER_DIRECTORY=sudo_test_memory -DREMEMBER_OWNER=sudo_test_owner \
    -include "$out/remember-stand-ins.h" -c userland/base/sudo/remember.c -o "$out/remember.o" &&
    ${CC:-cc} $flags -include "$out/remember-stand-ins.h" tests/sudo-remember-host-test.c "$out/remember.o" \
    -o "$out/test" ||
	{ echo "sudo-remember-host-test: FAIL (build)"; exit 2; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" "$TMPDIR" || exit 1
