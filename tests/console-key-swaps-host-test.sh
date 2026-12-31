#!/bin/sh
# Host test of the keys the text console swaps, in
# src/kern/tty/console-device.c with the keymap of src/drivers/generic/input.c.
#
#   sh tests/console-key-swaps-host-test.sh [ROOT]
#
# The console driver is built with KERN_INPUT_OWNERSHIP_TEST, which leaves out
# the devices and the dispatcher thread, and only the sections the test reaches
# are linked.
#
# Environment: CONSOLE_C names a copy of console-device.c to test and WORK a
# directory for the build.  The last line is `console-key-swaps-host-test: ok`
# or a failure line; the status is 0 when it passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
CONSOLE_C=${CONSOLE_C:-$ROOT/src/kern/tty/console-device.c}
WORK=${WORK:-$ROOT/build/tmp/console-key-swaps-host}
mkdir -p "$WORK"

# include/ is given as a system directory: its limits repeat the host's.  The
# keymap's file is not instrumented, since the sanitizer would keep the parts
# of it that need the rest of the kernel.
FLAGS="-std=gnu99 -O1 -DKERN_INPUT_OWNERSHIP_TEST -DKERN_UAPI_NATIVE
    -ffunction-sections -fdata-sections -isystem $ROOT/include -I$ROOT/src -I$ROOT"
CHECK="-fsanitize=address,undefined -fno-sanitize-recover=all"

: >"$WORK/build.log"
cc $FLAGS -w -c "$ROOT/src/drivers/generic/input.c" -o "$WORK/input.o" >>"$WORK/build.log" 2>&1 &&
cc $FLAGS $CHECK -Wall -Wextra -Werror -DCONSOLE_SOURCE="\"$CONSOLE_C\"" \
    -c "$ROOT/tests/console-key-swaps-host-test.c" -o "$WORK/test.o" >>"$WORK/build.log" 2>&1 &&
cc $CHECK -Wl,--gc-sections "$WORK/test.o" "$WORK/input.o" -o "$WORK/test" >>"$WORK/build.log" 2>&1 ||
	{ cat "$WORK/build.log"; echo "console-key-swaps-host-test: FAIL (does not build)"; exit 1; }
"$WORK/test"
