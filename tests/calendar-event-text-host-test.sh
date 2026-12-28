#!/bin/sh
# Builds tests/calendar-event-text-host-test.c over Calendar's reader of dates
# in text (userland/desktop/calendar/event-text.c and date.c) three times and
# runs each:
#
#   1  the host's regcomp and regexec, AddressSanitizer and UBSan, 3 s a text
#   2  the tree's libc regcomp and regexec, the same sanitizers, 3 s a text
#   3  the tree's, -O2 without the sanitizers, 200 ms a text
#
# It also compiles event-text.c and date.c with -std=c89 -pedantic.
#
#   sh tests/calendar-event-text-host-test.sh [WORKDIR]
#
# The last line is `calendar-event-text-host-test: PASS` or a failure; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-event-text}
CC=${CC:-cc}
CALENDAR=$ROOT/userland/desktop/calendar
REGEX_SOURCES="src/libc/regex/rx-base.c src/libc/regex/rx-set.c src/libc/regex/rx-tree.c src/libc/regex/rx-parse.c src/libc/regex/rx-prog.c src/libc/regex/rx-text.c src/libc/regex/rx-nfa.c src/libc/regex/rx-scan.c src/libc/regex/rx-resolve.c src/libc/regex/rx-walk.c src/libc/regex/rx-memo.c src/libc/regex/rx-search.c src/libc/regex/rx-chain.c src/libc/regex/rx-api.c src/libc/regex/rx-error.c"
mkdir -p "$WORK" || exit 2

SAN="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
FAST="-g -O2"
WARN="-Wall -Wextra -Werror"
RENAME="-Dregcomp=zed_regcomp -Dregfree=zed_regfree -Dregexec=zed_regexec -Dregerror=zed_regerror -Dwctype=zed_wctype -Diswctype=zed_iswctype"

# The host's clock, which the test built over the zedBSD headers cannot read itself.
cat > "$WORK/clock.c" <<'CLOCK' || exit 2
#define _POSIX_C_SOURCE 200809L
#include <time.h>
long test_now_ms(void);
long
test_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long)now.tv_sec * 1000L + now.tv_nsec / 1000000L;
}
CLOCK

# The reader and the days compile as C89.
for name in date event-text; do
	$CC -std=c89 -pedantic $WARN -c "$CALENDAR/$name.c" -o "$WORK/c89-$name.o" || exit 2
done
echo "c89: ok"

# build_host NAME FLAGS: over the host's headers and regular expressions.
build_host() {
	name=$1
	flags=$2
	mkdir -p "$WORK/$name.d" || exit 2
	$CC -std=c11 -D_POSIX_C_SOURCE=200809L $flags $WARN -I"$CALENDAR" -DTEST_LIMIT_MS=3000L \
		"$ROOT/tests/calendar-event-text-host-test.c" "$CALENDAR/event-text.c" "$CALENDAR/date.c" "$WORK/clock.c" \
		-o "$WORK/$name" || exit 2
}

# build_zed NAME FLAGS LIMIT [FLAG...]: over the zedBSD headers and the tree's matcher.
build_zed() {
	name=$1
	flags=$2
	limit=$3
	shift 3
	mkdir -p "$WORK/$name.d" || exit 2
	zed="-std=gnu11 $flags $WARN $RENAME -fno-builtin -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -I$CALENDAR -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DTEST_ZED -DTEST_LIMIT_MS=$limit"
	objects=
	for source in $REGEX_SOURCES userland/desktop/calendar/event-text.c userland/desktop/calendar/date.c tests/calendar-event-text-host-test.c; do
		object=$WORK/$name.d/$(basename -- "$source" .c).o
		$CC $zed "$@" -c "$ROOT/$source" -o "$object" || exit 2
		objects="$objects $object"
	done
	$CC -std=c11 $flags $WARN -c "$ROOT/tests/libc-regex-host-shim.c" -o "$WORK/$name.d/shim.o" || exit 2
	$CC -std=c11 $flags $WARN -c "$WORK/clock.c" -o "$WORK/$name.d/clock.o" || exit 2
	$CC $flags -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $objects "$WORK/$name.d/shim.o" "$WORK/$name.d/clock.o" -o "$WORK/$name" || exit 2
}

build_host host "$SAN"
build_zed zed-san "$SAN" 3000L
build_zed zed-fast "$FAST" 200L -DTEST_NO_ASAN

failed=0
for name in host zed-san zed-fast; do
	echo "== $name"
	timeout 300 "$WORK/$name" || failed=1
done
if [ "$failed" -ne 0 ]; then
	echo "calendar-event-text-host-test: FAIL"
	exit 1
fi
echo "calendar-event-text-host-test: PASS"
