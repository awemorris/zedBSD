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
# from the top of the tree) to test instead.  Then
# tests/libc-regex-count-host-test.c checks the limits on the size of an
# expression.  The last line is `libc-regex-host-test: PASS` or a failure;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-regex}
CC=${CC:-cc}
REGEX_SOURCES=${REGEX_SOURCES:-src/libc/regex/rx-base.c src/libc/regex/rx-set.c src/libc/regex/rx-tree.c src/libc/regex/rx-parse.c src/libc/regex/rx-prog.c src/libc/regex/rx-text.c src/libc/regex/rx-nfa.c src/libc/regex/rx-scan.c src/libc/regex/rx-resolve.c src/libc/regex/rx-walk.c src/libc/regex/rx-memo.c src/libc/regex/rx-search.c src/libc/regex/rx-chain.c src/libc/regex/rx-api.c src/libc/regex/rx-error.c}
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

build test
"$WORK/test" || exit 1

# tests/libc-regex-short-wchar-host-test.c: the matcher with a wchar_t of 16
# bits and the UTF-8 mbrtowc of the Windows vi, with the host's headers.
directory=$WORK/short.d
mkdir -p "$directory/inc" || exit 2
cp "$ROOT/include/libc/regex.h" "$directory/inc/regex.h" || exit 2
SHORT="-std=gnu11 $SAN $WARN -fshort-wchar -D_GNU_SOURCE -Dmbrtowc=vi_tre_mbrtowc -I$directory/inc -I$ROOT -I$ROOT/include -idirafter $ROOT/include/libc"
objects=
for source in $REGEX_SOURCES apps/terminal/win32/vi-tre-win32.c tests/libc-regex-short-wchar-host-test.c; do
	object=$directory/$(basename -- "$source" .c).o
	$CC $SHORT -c "$ROOT/$source" -o "$object" || exit 2
	objects="$objects $object"
done
$CC $SAN $objects -o "$WORK/short-wchar" || exit 2
timeout 60 "$WORK/short-wchar" || { echo "libc-regex-host-test: FAIL (16-bit wchar_t)"; exit 1; }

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

count count
echo "libc-regex-host-test: PASS"
