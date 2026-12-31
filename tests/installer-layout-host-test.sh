#!/bin/sh
# Builds and runs tests/installer-layout-host-test.c with ASan and UBSan.
#   sh tests/installer-layout-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/installer-layout"}
CC=${CC:-clang}

cd "$ROOT"
mkdir -p "$OUT" "$ROOT/build/tmp"
TMPDIR="$ROOT/build/tmp"
export TMPDIR
"$CC" -std=c99 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iinclude \
	-o "$OUT/installer-layout-host-test" \
	tests/installer-layout-host-test.c \
	userland/desktop/installer/admin/plan.c \
	userland/desktop/installer/admin/layout.c \
	userland/base/diskpart/table.c \
	userland/desktop/installer/admin/index.c \
	userland/base/common/account.c \
	userland/base/passkey/request.c \
	userland/base/passkey/recovery.c \
	userland/base/common/sha256.c \
	-lcrypt
"$OUT/installer-layout-host-test" "$OUT"
