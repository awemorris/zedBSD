#!/bin/sh
# Builds and runs tests/rpi5-mip-host-test.c against
# src/drivers/platform/rpi5/rpi5-mip.c under ASan and UBSan.
#
#   sh tests/rpi5-mip-host-test.sh [WORKDIR]
#
# Nothing is removed: temporary files stay in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/rpi5-mip}
CC=${CC:-cc}
mkdir -p "$WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/src" \
    "$ROOT/tests/rpi5-mip-host-test.c" -o "$WORK/test"; then
	echo "rpi5-mip-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"
