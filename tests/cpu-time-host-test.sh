#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Host test of the CPU time of a thread (include/kern/cpu-time.h), built for
# the host and, where the host compiler can, for 32 bits.
#
#   sh tests/cpu-time-host-test.sh [WORKDIR]
#
# The last line is "cpu-time-host-test: PASS (N checks)".
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/cpu-time.XXXXXX")}
mkdir -p "$WORK"
FLAGS="-std=gnu99 -O2 -Wall -Wextra -Werror -pthread -I$ROOT/include"

# The host's own build.
${CC:-cc} $FLAGS "$ROOT/tests/cpu-time-host-test.c" -o "$WORK/test64" || exit 2
timeout 20 "$WORK/test64" >"$WORK/test64.log"
status64=$?
cat "$WORK/test64.log"

# A 32-bit build, where a 64-bit field is read in two parts.
echo 'int main(void) { return 0; }' >"$WORK/probe.c"
if ${CC:-cc} -m32 -pthread "$WORK/probe.c" -o "$WORK/probe" 2>/dev/null; then
	${CC:-cc} -m32 $FLAGS "$ROOT/tests/cpu-time-host-test.c" -o "$WORK/test32" || exit 2
	timeout 20 "$WORK/test32" >"$WORK/test32.log"
	status32=$?
	cat "$WORK/test32.log"
else
	echo "no 32-bit build on this host"
	status32=0
fi

# The verdict of both builds comes last.
if [ "$status64" -eq 0 ] && [ "$status32" -eq 0 ]; then
	tail -n 1 "$WORK/test64.log"
	exit 0
fi
echo "cpu-time-host-test: FAIL"
exit 1
