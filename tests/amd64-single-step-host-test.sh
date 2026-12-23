#!/bin/sh
# Builds and runs tests/amd64-single-step-host-test.c (Linux on x86_64).
#
#   sh tests/amd64-single-step-host-test.sh [ROOT [BUILD_DIR]]
#
# The test and src/hal/x86_64/task.c, task.h and debug-policy.{c,h} are taken
# from ROOT (default: this tree), the other headers from this tree.  Only the
# names the tested paths reach are provided, so the link leaves the others
# unresolved.  The last line is PASS or FAIL.  Exits 1 when the test fails
# and 2 when it does not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
HERE=$(cd "$(dirname -- "$0")/.." && pwd)
ROOT=${1:-$HERE}
OUT=${2:-$HERE/build/tmp/amd64-single-step}
mkdir -p "$OUT"

# A crash of a mutated source leaves no core file behind.
ulimit -c 0

${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-builtin \
    -DHAL_ARCH_X86_64 -I"$HERE/src/hal/x86_64" -I"$HERE/include" \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/amd64-single-step-host-test.c" \
    "$ROOT/src/hal/x86_64/debug-policy.c" \
    -o "$OUT/test" ||
	{ echo "FAIL (build)"; exit 2; }
if timeout 60 "$OUT/test"; then
	exit 0
fi
echo FAIL
exit 1
