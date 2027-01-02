#!/bin/sh
# Builds src/libc/wide.c for the host and runs
# tests/libc-wide-case-host-test.c against it: the upper and the lower case of
# every code point.  It also checks that src/libc/letters.h is what its
# generator writes.
#
#   sh tests/libc-wide-case-host-test.sh [WIDE_C [WORKDIR]]
#
# Every public name wide.c defines is changed to zed_<name> so that the host's C
# library is left alone.  The last line is `libc-wide-case-host-test: PASS` or
# `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WIDE_C=${1:-$ROOT/src/libc/wide.c}
WORK=${2:-$ROOT/build/tmp/libc-wide-case}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT/include -I$ROOT -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
BROWSER=$ROOT/userland/desktop/libbrowser

$CC $CFLAGS -c "$WIDE_C" -o "$WORK/wide-plain.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/wide-plain.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done
$CC $CFLAGS $defs -c "$WIDE_C" -o "$WORK/wide.o" || exit 2
# The test itself uses the host's headers.
$CC -std=gnu11 -O1 -g -Wall -Wextra -I"$BROWSER" -c "$ROOT/tests/libc-wide-case-host-test.c" -o "$WORK/test.o" || exit 2
$CC -std=gnu11 -O1 -g -Wall -Wextra -I"$BROWSER" -c "$BROWSER/base/unicode-case-table.c" -o "$WORK/table.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/table.o" "$WORK/wide.o" -Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2

# The table of the tree is the one the generator writes.
if [ -f "$ROOT/src/libc/letters-gen.py" ]; then
	/usr/bin/python3 "$ROOT/src/libc/letters-gen.py" >"$WORK/letters.h" || exit 2
	if ! cmp "$WORK/letters.h" "$ROOT/src/libc/letters.h"; then
		echo "libc-wide-case-host-test: FAIL (letters.h is not what letters-gen.py writes)"
		exit 1
	fi
fi

timeout 120 "$WORK/test"
status=$?
if [ "$status" -ne 0 ]; then
	exit 1
fi
exit 0
