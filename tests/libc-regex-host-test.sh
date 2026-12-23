#!/bin/sh
# Builds tests/libc-regex-host-test.c over the regcomp and regexec of the tree
# and runs it under AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/libc-regex-host-test.sh [WORKDIR]
#
# The sources of the matcher are compiled with the zedBSD headers and with the
# public names changed to zed_<name>.  REGEX_SOURCES names other sources (paths
# from the top of the tree) to test instead.  A build of its own gives the
# counts of rounds 14 bits (REGEX_ROUND_BITS), which the patterns here fit in,
# so that the matcher numbers the counts again every few characters; it aborts
# when a count does not fit.  The last line is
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

build test-few-bits -DROUND_VALUE_BITS="${REGEX_ROUND_BITS:-14}"
"$WORK/test-few-bits" 3 || { echo "libc-regex-host-test: FAIL (with few bits)"; exit 1; }
build test
"$WORK/test"
