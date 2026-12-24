#!/bin/sh
# Builds src/libc/wide.c for the host and runs
# tests/libc-wide-space-host-test.c against it: which characters are white space
# and blanks, over every code point.
#
#   sh tests/libc-wide-space-host-test.sh [WIDE_C [WORKDIR]]
#
# Every public name wide.c defines is changed to zed_<name> so that the host's C
# library is left alone.  The last line is `libc-wide-space-host-test: PASS` or
# `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WIDE_C=${1:-$ROOT/src/libc/wide.c}
WORK=${2:-$ROOT/build/tmp/libc-wide-space}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"

$CC $CFLAGS -c "$WIDE_C" -o "$WORK/wide-plain.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/wide-plain.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done
$CC $CFLAGS $defs -c "$WIDE_C" -o "$WORK/wide.o" || exit 2
# The test itself uses the host's headers.
$CC -std=gnu11 -O1 -g -Wall -Wextra -c "$ROOT/tests/libc-wide-space-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/wide.o" -Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2

timeout 60 "$WORK/test"
status=$?
if [ "$status" -ne 0 ]; then
	exit 1
fi
exit 0
