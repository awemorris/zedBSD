#!/bin/sh
# Builds tests/libc-mktemp-in6-host-test.c against src/libc/tempnam.c for the
# host and runs it.
#
#   sh tests/libc-mktemp-in6-host-test.sh [TEMPNAM_C [IN_H_DIR [WORKDIR]]]
#
# TEMPNAM_C and a directory whose netinet/in.h is used (the mutation check
# gives them) default to those of the tree.  mktemp, lstat and arc4random are
# changed to zed_<name> so that the host's C library is left alone.  The last
# line is `libc-mktemp-in6-host-test: PASS` or `FAIL`; exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TEMPNAM_C=${1:-$ROOT/src/libc/tempnam.c}
IN_DIR=${2:-$ROOT/include/libc}
WORK=${3:-$ROOT/build/tmp/libc-mktemp-in6}
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fno-builtin -fno-pie -nostdinc -I$IN_DIR -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
RENAME="-Dmktemp=zed_mktemp -Dlstat=zed_lstat -Darc4random=zed_arc4random -Dmkostemps=zed_mkostemps -Dmkostemp=zed_mkostemp -Dmkstemp=zed_mkstemp -Dtempnam=zed_tempnam"

cc $CFLAGS $RENAME -c "$TEMPNAM_C" -o "$WORK/tempnam.o" || exit 2
cc $CFLAGS $RENAME -Wno-unused-function -c "$ROOT/tests/libc-mktemp-in6-host-test.c" -o "$WORK/test.o" || exit 2
cc -no-pie "$WORK/test.o" "$WORK/tempnam.o" -o "$WORK/test" || exit 2
"$WORK/test"
