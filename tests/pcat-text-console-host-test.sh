#!/bin/sh
# Host test of the PC/AT kernel text console.
#
#   sh tests/pcat-text-console-host-test.sh [WORKDIR]
#
# Builds tests/pcat-text-console-host-test.c (which includes the real text.c)
# with the real drawing module, fonts and record reader and the hardware
# layer's early console, under the address and undefined behaviour
# sanitizers, and runs each scene in its own process.  The last line is
# "pcat-text-console: PASS" or "pcat-text-console: FAIL (n)"; the exit status
# is 1 on a failure.
#
# Nothing is deleted: builds go under WORKDIR (default
# build/tmp/pcat-text-console, or under $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/pcat-text-console}
mkdir -p "$WORK"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
G=$ROOT/src/drivers/platform/pcat/graphics
CONS_INCLUDES="-I$ROOT/include -I$ROOT/src -I$ROOT/src/hal/x86_64 -I$ROOT/src/hal/x86_64/bsp-pcat -I$ROOT"

# The hardware layer's side, built with its own include paths.
for source in "$ROOT/src/hal/x86_64/bsp-pcat/cons.c" "$ROOT/src/hal/x86_64/bsp-pcat/early-log.c" \
    "$ROOT/src/hal/x86_64/bsp-pcat/handoff-validation.c" "$ROOT/tests/pcat-text-console-host-early.c"; do
	object="$WORK/$(basename "$source" .c).o"
	# shellcheck disable=SC2086
	if ! timeout 300 cc $FLAGS -DKERN_CONSOLE_OUTPUT_TEST $CONS_INCLUDES -c "$source" -o "$object"; then
		echo "pcat-text-console: FAIL (did not build $source)"
		exit 1
	fi
done

# The kernel's side.
# shellcheck disable=SC2086
if ! timeout 300 cc $FLAGS -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE \
    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/include/libc" -I"$ROOT" -I"$G" \
    "$ROOT/tests/pcat-text-console-host-test.c" \
    "$G/early-screen.c" "$G/vgafont.c" \
    "$ROOT/src/drivers/generic/text-draw.c" \
    "$ROOT/bootloader/common/gallant-font.c" \
    "$WORK/cons.o" "$WORK/early-log.o" "$WORK/handoff-validation.o" "$WORK/pcat-text-console-host-early.o" \
    -o "$WORK/test"; then
	echo "pcat-text-console: FAIL (did not build)"
	exit 1
fi

status=0
run() {
	if ! UBSAN_OPTIONS=halt_on_error=1 timeout 120 "$WORK/test" "$@"; then
		echo "FAIL $*"
		status=$((status + 1))
	fi
}

for size in 1920x1080 2880x1800 800x600 640x480 320x200; do
	run size $size
done
run kept 1920x1080
run kept 640x480
run other origin
run other rows
run messy 1920x1080
run messy 640x480
run resume
run continue
run continue-revealed
run quiet
for state in suspended self other quiet; do
	for position in first last scroll; do
		run fatal $state $position
	done
done
run end
run restart loud
run restart quiet
run restart reveal
run unmapped plain
run unmapped fatal
run snapshot x1
run snapshot x2
run snapshot vga
run snapshot quiet
run colour
run vga

if [ "$status" = 0 ]; then
	echo "pcat-text-console: PASS"
	exit 0
fi
echo "pcat-text-console: FAIL ($status)"
exit 1
