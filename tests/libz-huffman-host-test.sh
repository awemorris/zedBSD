#!/bin/sh
# Builds and runs tests/libz-huffman-host-test.c, the unit test of libz's Huffman
# decoding tables, with gcc and clang, for the host and, where the host allows
# it, for 32 bits, with the address and undefined behaviour sanitizers.
#
#   sh tests/libz-huffman-host-test.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/libz-huffman and is reused.  The four builds
# take about a minute together.  The last line is
# `libz-huffman-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libz-huffman}
LIB=$ROOT/userland/base/libz
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
TMPDIR=$WORK
export TMPDIR
fail=0

FLAGS="-std=gnu99 -Wall -Wextra -Wpedantic -Werror -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all"

echo 'int main(void) { return 0; }' >"$WORK/probe.c"

for cc in gcc clang; do
	for width in host 32; do
		extra=
		if [ "$width" = 32 ]; then
			extra=-m32
			if ! timeout 60 "$cc" -m32 -fsanitize=address,undefined "$WORK/probe.c" -o "$WORK/probe-$cc" 2>/dev/null ||
			    ! timeout 60 "$WORK/probe-$cc"; then
				echo "== $cc 32-bit: not run (no 32-bit support on this host)"
				continue
			fi
		fi

		echo "== $cc $width"
		# One limit of 300 seconds each for the build and the run.
		# shellcheck disable=SC2086
		if timeout 300 "$cc" $FLAGS $extra -I"$LIB" "$LIB/inflate-huffman.c" \
		    "$ROOT/tests/libz-huffman-host-test.c" -o "$WORK/t-$cc-$width" &&
		    timeout 300 "$WORK/t-$cc-$width"; then
			echo "ok   $cc $width"
		else
			echo "FAIL $cc $width"
			fail=1
		fi
	done
done

if [ "$fail" -eq 0 ]; then
	echo "libz-huffman-host-test: PASS"
else
	echo "libz-huffman-host-test: FAIL"
fi
exit "$fail"
