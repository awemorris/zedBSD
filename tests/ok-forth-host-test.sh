#!/bin/sh
# Builds and runs tests/ok-forth-host-test.c against
# bootloader/common/ok-forth.c and bootloader/common/ok-forth-run.c.
#
#   sh tests/ok-forth-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ok-forth.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT"
timeout 60 $CC $FLAGS "$ROOT/bootloader/common/ok-forth.c" "$ROOT/bootloader/common/ok-forth-run.c" \
    "$ROOT/tests/ok-forth-host-test.c" -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 110 "$WORK/test" || { echo "test FAILED"; exit 1; }
