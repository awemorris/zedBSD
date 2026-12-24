#!/bin/sh
# Builds tests/libc-regex-host-test.c over the regcomp and regexec of the tree
# and runs it under AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/libc-regex-host-test.sh [WORKDIR]
#
# The matcher is also built with a wchar_t of 16 bits, as the Windows vi builds
# it, and run over tests/libc-regex-short-wchar-host-test.c.
#
# The sources of the matcher are compiled with the zedBSD headers and with the
# public names changed to zed_<name>.  REGEX_SOURCES names other sources (paths
# from the top of the tree) to test instead.  A build of its own gives the
# counts of rounds 14 bits (REGEX_ROUND_BITS), which the patterns here fit in,
# so that the matcher numbers the counts again every few characters; it aborts
# when a count does not fit.  The same build has the matcher of back
# references remember its paths from the first step, with a small table.
# Then tests/libc-regex-backref-host-test.c compares that matcher with and
# without its memory, within 2 minutes, and tests/libc-regex-count-host-test.c
# checks the limit on the size of an expression, with a limit of 1000
# and with the real one.  The last line is
# `libc-regex-host-test: PASS` or a failure; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-regex}
CC=${CC:-cc}
REGEX_SOURCES=${REGEX_SOURCES:-src/libc/regex/regcomp.c src/libc/regex/regexec.c src/libc/regex/regerror.c src/libc/regex/tre-mem.c}
mkdir -p "$WORK" || exit 2

SAN="-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
WARN="-Wall -Wextra -Werror"
RENAME="-Dregcomp=zed_regcomp -Dregfree=zed_regfree -Dregexec=zed_regexec -Dregerror=zed_regerror -Dwctype=zed_wctype -Diswctype=zed_iswctype"
ZED="-std=gnu11 $SAN $WARN $RENAME -fno-builtin -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"

# build NAME [FLAG...]: makes $WORK/NAME, the sources compiled with the flags.
build() {
	name=$1
	shift
	mkdir -p "$WORK/$name.d" || exit 2
	objects=
	for source in $REGEX_SOURCES tests/libc-regex-host-test.c tests/libc-regex-oracle.c; do
		object=$WORK/$name.d/$(basename -- "$source" .c).o
		$CC $ZED "$@" -c "$ROOT/$source" -o "$object" || exit 2
		objects="$objects $object"
	done
	$CC -std=c11 $SAN $WARN -c "$ROOT/tests/libc-regex-host-shim.c" -o "$WORK/$name.d/shim.o" || exit 2
	$CC $SAN -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $objects "$WORK/$name.d/shim.o" -o "$WORK/$name" || exit 2
}

build test-few-bits -DROUND_VALUE_BITS="${REGEX_ROUND_BITS:-14}" \
	-DMEMO_STEPS=0 -DMEMO_SLOTS=8 -DMEMO_REPLACED=4
"$WORK/test-few-bits" 3 || { echo "libc-regex-host-test: FAIL (with few bits)"; exit 1; }
build test
"$WORK/test" || exit 1

# tests/libc-regex-short-wchar-host-test.c: the matcher with a wchar_t of 16
# bits and the UTF-8 mbtowc of the Windows vi, with the host's headers.
directory=$WORK/short.d
mkdir -p "$directory/inc" || exit 2
cp "$ROOT/include/libc/regex.h" "$directory/inc/regex.h" || exit 2
SHORT="-std=gnu11 $SAN $WARN -fshort-wchar -D_GNU_SOURCE -Dmbtowc=vi_tre_mbtowc -I$directory/inc -I$ROOT -I$ROOT/include -idirafter $ROOT/include/libc"
objects=
for source in $REGEX_SOURCES apps/terminal/win32/vi-tre-win32.c tests/libc-regex-short-wchar-host-test.c; do
	object=$directory/$(basename -- "$source" .c).o
	$CC $SHORT -c "$ROOT/$source" -o "$object" || exit 2
	objects="$objects $object"
done
$CC $SAN $objects -o "$WORK/short-wchar" || exit 2
timeout 60 "$WORK/short-wchar" || { echo "libc-regex-host-test: FAIL (16-bit wchar_t)"; exit 1; }

# tests/libc-regex-backref-host-test.c: the matcher of back references with
# regexec.c compiled twice, with and without remembering its paths.
directory=$WORK/backref.d
mkdir -p "$directory" || exit 2
objects=
for source in $REGEX_SOURCES tests/libc-regex-backref-host-test.c; do
	object=$directory/$(basename -- "$source" .c).o
	case $source in
	*/regexec.c)
		$CC $ZED -DMEMO_STEPS=0 -DMEMO_SLOTS=8 -DMEMO_REPLACED=4 -c "$ROOT/$source" -o "$object" || exit 2
		$CC $ZED -Uregexec -Dregexec=zed_regexec_plain -DMEMO_STEPS=-1 -c "$ROOT/$source" -o "$directory/plain.o" || exit 2
		objects="$objects $directory/plain.o"
		;;
	*)
		$CC $ZED -c "$ROOT/$source" -o "$object" || exit 2
		;;
	esac
	objects="$objects $object"
done
$CC -std=c11 $SAN $WARN -c "$ROOT/tests/libc-regex-host-shim.c" -o "$directory/shim.o" || exit 2
$CC $SAN -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $objects "$directory/shim.o" -o "$WORK/backref" || exit 2
timeout 120 "$WORK/backref" || { echo "libc-regex-host-test: FAIL (back references)"; exit 1; }

# count NAME [FLAG...]: tests/libc-regex-count-host-test.c with the sources
# compiled with the flags.
count() {
	directory=$WORK/$1.d
	shift
	mkdir -p "$directory" || exit 2
	objects=
	for source in $REGEX_SOURCES tests/libc-regex-count-host-test.c; do
		object=$directory/$(basename -- "$source" .c).o
		$CC $ZED "$@" -c "$ROOT/$source" -o "$object" || exit 2
		objects="$objects $object"
	done
	$CC -std=c11 $SAN $WARN -c "$ROOT/tests/libc-regex-host-shim.c" -o "$directory/shim.o" || exit 2
	$CC $SAN -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $objects "$directory/shim.o" -o "$directory/count" || exit 2
	timeout 120 "$directory/count" || { echo "libc-regex-host-test: FAIL (counts)"; exit 1; }
}

count count-small -DCOUNT_MAX=1000
count count
echo "libc-regex-host-test: PASS"
