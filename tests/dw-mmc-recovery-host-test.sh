#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds and runs the dw-mmc recovery host test with ASan and UBSan.
#   sh tests/dw-mmc-recovery-host-test.sh [OUTDIR]
set -eu

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cc=${CC:-gcc}
out=${1:-$(mktemp -d "${TMPDIR:-/tmp}/dw-mmc-recovery.XXXXXX")}
mkdir -p "$out"

"$cc" -std=gnu99 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$root/include" -I"$root/src" \
	"$root/tests/dw-mmc-recovery-host-test.c" \
	-o "$out/dw-mmc-recovery-host-test"

"$out/dw-mmc-recovery-host-test"
