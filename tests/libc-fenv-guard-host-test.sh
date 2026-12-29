#!/bin/sh
# Builds src/libc/fenv.c and libm objects (with -frounding-math on libm) for
# the host's x86-64 CPU and runs tests/libc-fenv-guard-host-test.c without
# linking the host's libm.
#
#   sh tests/libc-fenv-guard-host-test.sh [WORKDIR]
#
# The last line is `libc-fenv-guard-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-fenv-guard}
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

LIB_CFLAGS="-m64 -march=x86-64 -mno-red-zone -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DZEDBSD_STATIC_TLS -nostdinc -I$ROOT/include/libc -I$ROOT/include -I$ROOT/src -I$ROOT -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-common -fno-strict-aliasing -Os -Wall -Wextra -Werror"

LIBC_SRCS="
	src/libc/fenv.c
	src/libc/fpformat.c
"

LIBM_SRCS="
	src/libc/math/support.c
	src/libc/math/classify.c
	src/libc/math/rounding.c
	src/libc/math/remainder.c
	src/libc/math/fma.c
	src/libc/math/sqrt.c
	src/libc/math/float.c
	src/libc/math/tables.c
	src/libc/math/exp.c
	src/libc/math/log.c
	src/libc/math/pow.c
	src/libc/math/trig.c
	src/libc/math/atrig.c
	src/libc/math/hyperbolic.c
	src/libc/math/cbrt-hypot.c
	src/libc/math/complex.c
	src/libc/math/complex-float.c
	src/libc/math/complex-hyperbolic.c
	src/libc/math/complex-inverse.c
	src/libc/math/erf.c
	src/libc/math/gamma.c
	src/libc/math/bessel.c
"

cat > "$WORK/errno-stub.c" <<'EOF'
#include <errno.h>

static int stub_errno_cell;
const int erange_value = ERANGE;

int *
__libc_errno_location(void)
{
	return &stub_errno_cell;
}
EOF

OBJS=""
for src in $LIBC_SRCS; do
	base=$(echo "$src" | tr / _ | sed 's/\.c$/.o/')
	obj="$WORK/obj/$base"
	$CC $LIB_CFLAGS -c "$ROOT/$src" -o "$obj" || exit 2
	OBJS="$OBJS $obj"
done
for src in $LIBM_SRCS; do
	base=$(echo "$src" | tr / _ | sed 's/\.c$/.o/')
	obj="$WORK/obj/$base"
	$CC $LIB_CFLAGS -frounding-math -c "$ROOT/$src" -o "$obj" || exit 2
	OBJS="$OBJS $obj"
done
$CC $LIB_CFLAGS -c "$WORK/errno-stub.c" -o "$WORK/obj/errno-stub.o" || exit 2
OBJS="$OBJS $WORK/obj/errno-stub.o"

$LD -r $OBJS -o "$WORK/guard-bundle.o" || exit 2
nm --defined-only -g "$WORK/guard-bundle.o" | awk 'NF == 3 { print $3 " zed_" $3 }' | sort -u > "$WORK/redefine.map" || exit 2
$OBJCOPY --redefine-syms="$WORK/redefine.map" "$WORK/guard-bundle.o" "$WORK/guard-zed.o" || exit 2

$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -frounding-math -fno-builtin -fno-pie -I"$ROOT" \
    -c "$ROOT/tests/libc-fenv-guard-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/guard-zed.o" -o "$WORK/test" || exit 2

status=0
if readelf -d "$WORK/test" | grep -q 'libm\.so'; then
	echo "FAIL: test binary links host libm.so"
	status=1
fi
if [ $status -eq 0 ]; then
	"$WORK/test" || status=1
fi

if [ $status -eq 0 ]; then
	echo "libc-fenv-guard-host-test: PASS"
else
	echo "libc-fenv-guard-host-test: FAIL"
fi
exit $status
