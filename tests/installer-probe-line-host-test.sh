#!/bin/sh
# Builds and runs tests/installer-probe-line-host-test.c with ASan and UBSan.
#   sh tests/installer-probe-line-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/installer-probe-line"}
CC=${CC:-clang}

cd "$ROOT"
mkdir -p "$OUT" "$ROOT/build/tmp"
TMPDIR="$ROOT/build/tmp"
export TMPDIR
"$CC" -std=c99 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iinclude -Iapps/keiland/include \
	-o "$OUT/installer-probe-line-host-test" \
	tests/installer-probe-line-host-test.c \
	userland/desktop/installer/disk.c \
	userland/base/passkey/request.c \
	userland/base/passkey/recovery.c \
	userland/base/common/account.c \
	-lcrypt
"$OUT/installer-probe-line-host-test"
