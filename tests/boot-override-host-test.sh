#!/bin/sh
# Builds and runs tests/boot-override-host-test.c against
# bootloader/common/boot-override.c.
#
#   sh tests/boot-override-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-override.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT"
$CC $FLAGS "$ROOT/bootloader/common/boot-override.c" "$ROOT/tests/boot-override-host-test.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 60 "$WORK/test" || { echo "test FAILED"; exit 1; }
