#!/bin/sh
# Builds and runs tests/i386-single-step-host-test.c (a 32-bit program).
#
#   sh tests/i386-single-step-host-test.sh [ROOT [BUILD_DIR]]
#
# The test and src/hal/i386/debug.c and task.h are taken from ROOT (default:
# this tree), the other headers from this tree.  The last line is PASS or
# FAIL.  Exits 1 when the test fails and 2 when it does not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
HERE=$(cd "$(dirname -- "$0")/.." && pwd)
ROOT=${1:-$HERE}
OUT=${2:-$HERE/build/tmp/i386-single-step}
mkdir -p "$OUT"

# A crash of a mutated source leaves no core file behind.
ulimit -c 0

${CC:-cc} -m32 -march=i686 -std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-builtin \
    -fno-pic -no-pie \
    -DHAL_ARCH_I386 -I"$HERE/src/hal/i386" -I"$HERE/src" -I"$HERE/include" \
    "$ROOT/tests/i386-single-step-host-test.c" \
    -o "$OUT/test" ||
	{ echo "FAIL (build)"; exit 2; }
if timeout 60 "$OUT/test"; then
	exit 0
fi
echo FAIL
exit 1
