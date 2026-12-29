#!/bin/sh
# Builds this tree's libm and fenv objects for x86-64 and runs
# tests/libm-fenv-flags-host-test.c against them on the host, verifying by
# symbol inspection that the host's libm is never linked or called.
#
#   sh tests/libm-fenv-flags-host-test.sh [WORKDIR]
#
# The library files are compiled with the same optimization and freestanding
# flags as the x86-64 static libc, merged with ld -r, and all their global
# definitions are prefixed with zed_ via objcopy so internal calls stay inside
# the tree's objects and the test binary links without -lm.
#
# The last line is `libm-fenv-flags-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libm-fenv-flags}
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

LIB_CFLAGS="-m64 -march=x86-64 -mno-red-zone -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DZEDBSD_STATIC_TLS -nostdinc -I$ROOT/include/libc -I$ROOT/include -I$ROOT/src -I$ROOT -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-common -fno-strict-aliasing -ffunction-sections -fdata-sections -Os -Wall -Wextra -Werror"

SOURCES="
	src/libc/fenv.c
	src/libc/fpformat.c
	src/libc/math/support.c
	src/libc/math/classify.c
	src/libc/math/rounding.c
	src/libc/math/remainder.c
	src/libc/math/fma.c
	src/libc/math/sqrt.c
	src/libc/math/float.c
	src/libc/math/long-double.c
	src/libc/math/long-double-support.c
	src/libc/math/long-double-classify.c
	src/libc/math/long-double-round.c
	src/libc/math/long-double-remainder.c
	src/libc/math/long-double-arith.c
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
	src/libc/math/complex-long-double.c
	src/libc/math/complex-hyperbolic.c
	src/libc/math/complex-inverse.c
	src/libc/math/erf.c
	src/libc/math/gamma.c
	src/libc/math/bessel.c
"

# Provides the errno cell that libm error paths write to.
cat > "$WORK/errno-stub.c" <<'EOF'
static int stub_errno_cell;

int *
__libc_errno_location(void)
{
	return &stub_errno_cell;
}
EOF

OBJS=""
for src in $SOURCES; do
	base=$(echo "$src" | tr / _ | sed 's/\.c$/.o/')
	obj="$WORK/obj/$base"
	$CC $LIB_CFLAGS -c "$ROOT/$src" -o "$obj" || exit 2
	OBJS="$OBJS $obj"
done
$CC $LIB_CFLAGS -c "$WORK/errno-stub.c" -o "$WORK/obj/errno-stub.o" || exit 2
OBJS="$OBJS $WORK/obj/errno-stub.o"

# Merges the tree's objects and prefixes every global definition with zed_.
$LD -r $OBJS -o "$WORK/libm-bundle.o" || exit 2
nm --defined-only -g "$WORK/libm-bundle.o" | awk 'NF == 3 { print $3 " zed_" $3 }' | sort -u > "$WORK/redefine.map" || exit 2
$OBJCOPY --redefine-syms="$WORK/redefine.map" "$WORK/libm-bundle.o" "$WORK/libm-zed.o" || exit 2

# Builds and links the host test binary without -lm.
$CC -std=c89 -O1 -g -Wall -Wextra -Werror -fno-builtin -fno-pie -I"$ROOT" \
    -c "$ROOT/tests/libm-fenv-flags-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/libm-zed.o" -o "$WORK/test" || exit 2

# Verifies that the test binary does not link or reference the host's libm or fenv.
status=0
if readelf -d "$WORK/test" | grep -q 'libm\.so'; then
	echo "FAIL: test binary links host libm.so"
	status=1
fi
if nm -u "$WORK/test" | awk '{ print $NF }' | sed 's/@.*//' | grep -Eq '^(sqrt|log|log2|log10|log1p|cbrt|asinh|acosh|floor|ceil|trunc|exp|fe[a-z]+)$'; then
	echo "FAIL: test binary has unresolved host math/fenv symbols:"
	nm -u "$WORK/test" | grep -E 'sqrt|log|cbrt|asinh|acosh|floor|ceil|trunc|exp|fe'
	status=1
fi
for sym in zed_feclearexcept zed_fetestexcept zed_fesetenv zed_sqrt zed_log zed_log2 zed_log10 zed_log1p zed_cbrt zed_asinh zed_acosh zed_floor zed_ceil zed_trunc zed_exp; do
	if ! nm --defined-only "$WORK/test" | awk 'NF == 3 && ($2 == "T" || $2 == "t") { print $3 }' | grep -qx "$sym"; then
		echo "FAIL: missing tree symbol $sym"
		status=1
	fi
done

if [ $status -eq 0 ]; then
	echo "symbol check: tree libm/fenv symbols verified, no host libm linked"
	"$WORK/test" || status=1
fi

if [ $status -eq 0 ]; then
	echo "libm-fenv-flags-host-test: PASS"
else
	echo "libm-fenv-flags-host-test: FAIL"
fi
exit $status
