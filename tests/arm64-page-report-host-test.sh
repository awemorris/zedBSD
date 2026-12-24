#!/bin/sh
# Builds and runs tests/arm64-page-report-host-test.c, the host test of the
# line src/hal/arm64/page.c prints when a device placement finds no run.
#
#   sh tests/arm64-page-report-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default build/tmp).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/arm64-page-report}
CC=${CC:-clang}
mkdir -p "$WORK"

# The test includes page.c and runs under the sanitizers.
if ! "$CC" -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-type-limits \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src/hal/arm64" \
    -I"$ROOT/src/hal/arm64/bsp-rpi5" -I"$ROOT/src/hal/arm64/bsp-rpi-common" \
    "$ROOT/tests/arm64-page-report-host-test.c" -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	exit 1
fi

# Reports the test's own verdict.
timeout 300 "$WORK/test"
