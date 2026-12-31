#!/bin/sh
# Builds and runs tests/installer-probe-firmware-host-test.c: how the
# installer's probe tells a start by UEFI from the loader's record.
#   sh tests/installer-probe-firmware-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/build/tmp/installer-probe-firmware"}
CC=${CC:-cc}

cd "$ROOT"
mkdir -p "$OUT/shim/sys"
TMPDIR="$ROOT/build/tmp"
export TMPDIR

# The two headers the host has not, or has with other contents, are the tree's.
printf '#include "include/libc/sys/sysctl.h"\n' > "$OUT/shim/sys/sysctl.h"
printf '#include "include/libc/sys/mount.h"\n' > "$OUT/shim/sys/mount.h"

"$CC" -std=c99 -D_DEFAULT_SOURCE -DKERN_UAPI_NATIVE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
	-I"$OUT/shim" -I. -Iinclude \
	-ffunction-sections -Wl,--gc-sections \
	-o "$OUT/installer-probe-firmware-host-test" \
	tests/installer-probe-firmware-host-test.c \
	userland/desktop/installer/admin/layout.c \
	userland/base/diskpart/table.c \
	userland/base/common/esp-path.c \
	userland/base/common/sha256.c
timeout 60 "$OUT/installer-probe-firmware-host-test"
