#!/bin/sh
# Builds libz and its tests with gcc and clang, runs them, and prints PASS or
# FAIL.  The cases that need more than 4 GiB are in libz-huge-host-test.sh.
#
#   sh tests/libz-host-test.sh [WORKDIR]
#
# 1. inflate(), deflate(), the constant tables and the first compression from
#    several threads, built by gcc and clang for the host and, where the host
#    allows it, for 32 bits, and by gcc with the address and undefined
#    behaviour sanitizers.
# 2. The threads under the thread sanitizer.
# 3. The shared library of each compiler exports what exports.map lists and no
#    more, and the library's objects hold no writable data.
# 4. Round trips against the zlib module of the host's python.
#
# The build of tests/libz-bench.c is checked as well; it is not run here.
# WORKDIR defaults to build/tmp/libz and is reused.  The last line is
# `libz-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libz}
LIB=$ROOT/userland/base/libz
mkdir -p "$WORK/inc" "$WORK/run" || exit 2
WORK=$(cd "$WORK" && pwd)
ln -sfn "$ROOT/include/libc/zlib" "$WORK/inc/zlib" || exit 2
TMPDIR=$WORK
export TMPDIR

SOURCES="$LIB/inflate.c $LIB/inflate-huffman.c $LIB/deflate.c $LIB/checksum.c"
WARNINGS="-std=c99 -Wall -Wextra -Wpedantic -Werror -I$WORK/inc -I$LIB"
SANITIZE="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -DTEST_EXACT_BUFFERS"
failed=0

note() {
	echo "== $*"
}

# run SECONDS COMMAND...: a failure is counted, not fatal.
run() {
	seconds=$1
	shift
	timeout "$seconds" "$@" && return 0
	echo "FAILED: $*"
	failed=1
	return 1
}

# build DIRECTORY COMPILER FLAGS...
# The sources and flag lists are split into words on purpose.
# shellcheck disable=SC2086
build() {
	out=$WORK/run/$1
	cc=$2
	shift 2
	mkdir -p "$out" || exit 2
	note "build $out"
	run 300 "$cc" $WARNINGS "$@" "$ROOT/tests/libz-inflate-check.c" $SOURCES -o "$out/inflate-check"
	run 300 "$cc" $WARNINGS "$@" "$ROOT/tests/libz-deflate-check.c" $SOURCES -o "$out/deflate-check"
	run 300 "$cc" $WARNINGS "$@" "$ROOT/tests/libz-deflate-tables.c" "$LIB/checksum.c" -o "$out/deflate-tables"
	run 300 "$cc" $WARNINGS "$@" -pthread "$ROOT/tests/libz-threads-check.c" $SOURCES -o "$out/threads-check"
}

# trials DIRECTORY: the first compression from several threads, in 20 processes.
trials() {
	note "threads $1"
	trial=0
	while [ "$trial" -lt 20 ]; do
		run 60 "$1/threads-check"
		trial=$((trial + 1))
	done
}

# tests DIRECTORY
tests() {
	note "tests $1"
	run 900 "$1/inflate-check" "$ROOT/tests/libz-inflate-messages.txt" "$LIB/inflate.c"
	run 900 "$1/deflate-check"
	run 60 "$1/deflate-tables"
	trials "$1"
}

echo 'int main(void) { return 0; }' >"$WORK/probe.c"

for cc in gcc clang; do
	build "$cc" "$cc" -O2
	tests "$WORK/run/$cc"
	if timeout 60 "$cc" -m32 "$WORK/probe.c" -o "$WORK/probe-$cc" 2>/dev/null && timeout 60 "$WORK/probe-$cc"; then
		build "$cc-m32" "$cc" -m32 -O2
		tests "$WORK/run/$cc-m32"
	else
		note "$cc 32-bit: not run (no 32-bit support on this host)"
	fi
done

# shellcheck disable=SC2086
build gcc-sanitize gcc $SANITIZE
tests "$WORK/run/gcc-sanitize"

note "thread checker"
mkdir -p "$WORK/run/tsan" || exit 2
# shellcheck disable=SC2086
if run 300 gcc $WARNINGS -O1 -g -fsanitize=thread -pthread "$ROOT/tests/libz-threads-check.c" $SOURCES -o "$WORK/run/tsan/threads-check"; then
	trials "$WORK/run/tsan"
fi

for cc in gcc clang; do
	note "shared library ($cc)"
	mkdir -p "$WORK/run/so-$cc" || exit 2
	# -Bsymbolic keeps the library's calls inside it: the python of the last
	# test has the host's zlib loaded, whose names are the same.
	# shellcheck disable=SC2086
	run 300 "$cc" $WARNINGS -O2 -fPIC -shared -Wl,-Bsymbolic -Wl,--version-script="$LIB/exports.map" $SOURCES -o "$WORK/run/so-$cc/libz.so"
	nm -D --defined-only "$WORK/run/so-$cc/libz.so" | awk '{ print $3 }' | LC_ALL=C sort >"$WORK/run/so-$cc/exported"
	sed -n 's/^\t\t\([A-Za-z0-9_]*\);$/\1/p' "$LIB/exports.map" | LC_ALL=C sort >"$WORK/run/so-$cc/listed"
	run 60 diff "$WORK/run/so-$cc/listed" "$WORK/run/so-$cc/exported"
done

note "no writable data in the library's objects"
for source in $SOURCES; do
	object=$WORK/run/$(basename "$source" .c).o
	# shellcheck disable=SC2086
	run 300 gcc $WARNINGS -O2 -c "$source" -o "$object"
	writable=$(size -A "$object" | awk '$1 == ".data" || $1 == ".bss" || $1 == ".data.rel" || $1 == ".data.rel.local" { total += $2 } END { print total + 0 }')
	if [ "$writable" != 0 ]; then
		echo "FAILED: $source has $writable bytes of writable data"
		failed=1
	fi
done

note "against the host's zlib module"
run 900 "${PYTHON:-/usr/bin/python3}" -I "$ROOT/tests/libz-cross.py" "$WORK/run/so-gcc/libz.so"

note "benchmark build"
# shellcheck disable=SC2086
run 300 gcc $WARNINGS -O2 "$ROOT/tests/libz-bench.c" $SOURCES -o "$WORK/run/gcc/bench"

if [ "$failed" -ne 0 ]; then
	echo "libz-host-test: FAIL"
	exit 1
fi
echo "libz-host-test: PASS"
