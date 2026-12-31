#!/bin/sh
# Host test of the boot logo's and the spinner's condition on x86_64 PC/AT.
#
#   sh tests/pcat-boot-splash-host-test.sh [WORKDIR]
#
# Builds tests/pcat-boot-splash-host-test.c with the real early console
# (src/hal/x86_64/bsp-pcat/cons.c) and the real spinner (splash.c) and runs
# it.  The last line is "pcat-boot-splash: PASS" or "pcat-boot-splash: FAIL";
# the exit status is 1 on a failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/pcat-boot-splash}
mkdir -p "$WORK"

# Builds the test.
if ! cc -std=gnu11 -O1 -g -Wall -Wextra -DKERN_CONSOLE_OUTPUT_TEST \
    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/src/hal/x86_64" \
    -I"$ROOT/src/hal/x86_64/bsp-pcat" -I"$ROOT" \
    "$ROOT/tests/pcat-boot-splash-host-test.c" \
    "$ROOT/src/drivers/platform/pcat/graphics/splash.c" \
    "$ROOT/src/hal/x86_64/bsp-pcat/early-log.c" \
    "$ROOT/src/hal/x86_64/bsp-pcat/handoff-validation.c" \
    "$ROOT/src/drivers/generic/text-draw.c" \
    "$ROOT/bootloader/common/gallant-font.c" \
    -o "$WORK/test"; then
	echo "pcat-boot-splash: FAIL (did not build)"
	exit 1
fi

# Runs it.
timeout 20 "$WORK/test"
