#!/bin/sh
# Builds src/libc/fenv.c for the host's x86-64 CPU and runs
# tests/libc-fenv-host-test.c against it, then checks the symbol the library's
# <float.h> uses from C++.
#
#   sh tests/libc-fenv-host-test.sh [FENV_C [WORKDIR]]
#
# FENV_C can be given (the mutation check does) and defaults to the tree's
# file.  Every public name the library defines is changed to zed_<name> (and
# zedg_<name> for the second build, which holds the directed rounding modes
# back as the library does by default) so that the host's C library is left
# alone.  The compiler must be clang, because the test compares __flt_rounds
# with the compiler's own FLT_ROUNDS.  The last line is
# `libc-fenv-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
FENV_C=${1:-$ROOT/src/libc/fenv.c}
WORK=${2:-$ROOT/build/tmp/libc-fenv}
CC=${CC:-clang}
CXX=${CXX:-clang++}
mkdir -p "$WORK" || exit 2

LIB_CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Werror -nostdinc -ffreestanding -fno-builtin -fno-pie -I$ROOT/include/libc -I$ROOT/src/libc"

# The names the library defines.
$CC $LIB_CFLAGS -c "$FENV_C" -o "$WORK/fenv-plain.o" || exit 2
names=$(nm --defined-only -g "$WORK/fenv-plain.o" | awk 'NF == 3 { print $3 }' | sort -u)
zed_defs=
zedg_defs=
for name in $names; do
	zed_defs="$zed_defs -D$name=zed_$name"
	zedg_defs="$zedg_defs -D$name=zedg_$name"
done

# The build under test turns the directed rounding modes on; the second keeps the default.
$CC $LIB_CFLAGS -DFENV_DIRECTED_ROUNDING=1 $zed_defs -c "$FENV_C" -o "$WORK/fenv.o" || exit 2
$CC $LIB_CFLAGS $zedg_defs -c "$FENV_C" -o "$WORK/fenv-gate.o" || exit 2

# The test names the library's functions by their prefixed names and uses the host's stdio.
$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -frounding-math -fno-builtin -I"$ROOT" $zed_defs \
    -c "$ROOT/tests/libc-fenv-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/fenv.o" "$WORK/fenv-gate.o" -o "$WORK/test" || exit 2

status=0
"$WORK/test" || status=1

# M1: a C++ translation unit that calls __flt_rounds must refer to the C name.
cat > "$WORK/cxx.cpp" <<'CXX'
#include <float.h>

int
read_rounds(void)
{
	return __flt_rounds();
}
CXX
$CXX -std=c++11 -nostdinc -nostdinc++ -ffreestanding -I"$ROOT/include/libc" -I"$ROOT/include" \
    -c "$WORK/cxx.cpp" -o "$WORK/cxx.o" 2> "$WORK/cxx.err"
if [ $? -ne 0 ]; then
	cat "$WORK/cxx.err"
	echo "FAIL: M1 C++ translation unit does not compile"
	status=1
elif nm "$WORK/cxx.o" | grep -q ' U __flt_rounds$'; then
	echo "M1: __flt_rounds is referenced unmangled"
else
	echo "FAIL: M1 __flt_rounds is not referenced unmangled:"
	nm "$WORK/cxx.o"
	status=1
fi

if [ $status -eq 0 ]; then
	echo "libc-fenv-host-test: PASS"
else
	echo "libc-fenv-host-test: FAIL"
fi
exit $status
