#!/bin/sh
# Builds and runs tests/installer-free-space-host-test.c with ASan and UBSan:
# the installer's free ranges, its refusals and sizes.
#   sh tests/installer-free-space-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/installer-free-space"}
CC=${CC:-clang}

cd "$ROOT"
mkdir -p "$OUT" "$ROOT/build/tmp"
TMPDIR="$ROOT/build/tmp"
export TMPDIR
"$CC" -std=c99 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iinclude -Iapps/keiland/include \
	-o "$OUT/installer-free-space-host-test" \
	tests/installer-free-space-host-test.c \
	userland/desktop/installer/disk.c
"$OUT/installer-free-space-host-test"
