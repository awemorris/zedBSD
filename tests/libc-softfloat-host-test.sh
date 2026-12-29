#!/bin/sh
# Builds src/libc/softfloat.c, src/libc/softfloat128.c, and src/libc/fenv.c
# for the host and runs tests/libc-softfloat-host-test.c against them.
#
#   sh tests/libc-softfloat-host-test.sh [WORKDIR]
#
# fenv.c is compiled with FENV_DIRECTED_ROUNDING=1 so all four IEEE 754
# rounding directions are exercised.  All global symbols in the merged tree
# object are prefixed with zed_ so internal calls stay inside the tree's
# objects and never collide with the host C library.
#
# The last line is `libc-softfloat-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-softfloat}
if [ -z "${CC:-}" ]; then
	if [ -x "$ROOT/build/llvm/bin/clang" ]; then
		CC="$ROOT/build/llvm/bin/clang"
	else
		CC=clang
	fi
fi
LD=${LD:-ld}
OBJCOPY=${OBJCOPY:-objcopy}
mkdir -p "$WORK/obj" || exit 2
export TMPDIR="$WORK"

LIB_CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -nostdinc -ffreestanding -fno-builtin -fno-pie -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DFENV_DIRECTED_ROUNDING=1 -I$ROOT/include/libc -I$ROOT/include -I$ROOT/src -I$ROOT"

SOURCES="
	src/libc/fenv.c
	src/libc/softfloat.c
	src/libc/softfloat128.c
"

OBJS=""
for src in $SOURCES; do
	base=$(echo "$src" | tr / _ | sed 's/\.c$/.o/')
	obj="$WORK/obj/$base"
	$CC $LIB_CFLAGS -c "$ROOT/$src" -o "$obj" || exit 2
	OBJS="$OBJS $obj"
done

# Merges the tree's objects and prefixes every global definition with zed_.
$LD -r $OBJS -o "$WORK/softfloat-bundle.o" || exit 2
nm --defined-only -g "$WORK/softfloat-bundle.o" | awk 'NF == 3 { print $3 " zed_" $3 }' | sort -u > "$WORK/redefine.map" || exit 2
$OBJCOPY --redefine-syms="$WORK/redefine.map" "$WORK/softfloat-bundle.o" "$WORK/softfloat-zed.o" || exit 2

# Builds and links the host test binary.
$CC -std=c89 -O1 -g -Wall -Wextra -Werror -fno-builtin -fno-pie -I"$ROOT" \
    -c "$ROOT/tests/libc-softfloat-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/softfloat-zed.o" -o "$WORK/test" || exit 2

status=0
"$WORK/test" || status=1

if [ $status -eq 0 ]; then
	echo "libc-softfloat-host-test: PASS"
else
	echo "libc-softfloat-host-test: FAIL"
fi
exit $status
