#!/bin/sh
# Builds and runs tests/cmos-clock-host-test.c against
# src/drivers/platform/pcat/cmos-clock.c and src/hal/x86/rtc.c.
#
#   sh tests/cmos-clock-host-test.sh [WORKDIR]
#
# It is built for the host's own word size and, where the compiler can,
# for 32 bits, as the i386 kernel is.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default cc) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/cmos-clock.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT/src"

# build_and_run NAME FLAG...: one build of the test, and its run.
build_and_run() {
	name=$1
	shift
	# shellcheck disable=SC2086
	$CC $FLAGS "$@" "$ROOT/tests/cmos-clock-host-test.c" \
	    "$ROOT/src/drivers/platform/pcat/cmos-clock.c" "$ROOT/src/hal/x86/rtc.c" \
	    -o "$WORK/test-$name" || { echo "$name: BUILD FAILED"; exit 1; }
	timeout 60 "$WORK/test-$name" || { echo "$name: test FAILED"; exit 1; }
}

# The 32-bit build first, so that the last line is the host's own.
printf 'int main(void) { return 0; }\n' >"$WORK/probe.c"
if $CC -m32 -fsanitize=address,undefined "$WORK/probe.c" -o "$WORK/probe" >/dev/null 2>&1; then
	build_and_run m32 -m32
else
	echo "32-bit build not available, skipped"
fi

build_and_run host
