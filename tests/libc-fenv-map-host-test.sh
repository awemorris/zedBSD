#!/bin/sh
# Builds tests/libc-fenv-map-host-test.c, which checks the encoding tables of
# src/libc/fenv-map.h for x86-64, AArch64 and RISC-V, and runs it.
#
#   sh tests/libc-fenv-map-host-test.sh [WORKDIR]
#
# The last line is `libc-fenv-map-host-test: PASS` or `FAIL`; exits 2 if the
# test cannot be built.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-fenv-map}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2
$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -I"$ROOT" "$ROOT/tests/libc-fenv-map-host-test.c" -o "$WORK/test" || exit 2
"$WORK/test"
