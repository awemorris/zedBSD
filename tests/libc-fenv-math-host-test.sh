#!/bin/sh
# Builds src/libc/fenv.c and the directed-rounding math modules for the host's
# x86-64 CPU and runs tests/libc-fenv-math-host-test.c against them without
# linking the host's libm.
#
#   sh tests/libc-fenv-math-host-test.sh [WORKDIR]
#
# The last line is `libc-fenv-math-host-test: PASS` or `FAIL`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-fenv-math}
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

LIB_CFLAGS="-m64 -march=x86-64 -mno-red-zone -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DZEDBSD_STATIC_TLS -DFENV_DIRECTED_ROUNDING=1 -nostdinc -I$ROOT/include/libc -I$ROOT/include -I$ROOT/src -I$ROOT -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-common -fno-strict-aliasing -ffunction-sections -fdata-sections -Os -Wall -Wextra -Werror"

SOURCES="
	src/libc/fenv.c
	src/libc/math/support.c
	src/libc/math/rounding.c
	src/libc/math/remainder.c
	src/libc/math/fma.c
	src/libc/math/float.c
	src/libc/math/classify.c
"

cat > "$WORK/errno-stub.c" <<'EOF'
#include <errno.h>

static int stub_errno_cell;
const int zed_edom_value = EDOM;
const int zed_erange_value = ERANGE;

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

$LD -r $OBJS -o "$WORK/math-bundle.o" || exit 2
nm --defined-only -g "$WORK/math-bundle.o" | awk 'NF == 3 { print $3 " zed_" $3 }' | sort -u > "$WORK/redefine.map" || exit 2
$OBJCOPY --redefine-syms="$WORK/redefine.map" "$WORK/math-bundle.o" "$WORK/math-zed.o" || exit 2

$CC -std=c89 -O1 -g -Wall -Wextra -Werror -frounding-math -fno-builtin -fno-pie -I"$ROOT" \
    -c "$ROOT/tests/libc-fenv-math-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/math-zed.o" -o "$WORK/test" || exit 2

status=0
if readelf -d "$WORK/test" | grep -q 'libm\.so'; then
	echo "FAIL: test binary links host libm.so"
	status=1
fi
if [ $status -eq 0 ]; then
	"$WORK/test" || status=1
fi

if [ $status -eq 0 ]; then
	echo "libc-fenv-math-host-test: PASS"
else
	echo "libc-fenv-math-host-test: FAIL"
fi
exit $status
