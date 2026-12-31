#!/bin/sh
# Host test of the arm64 and riscv64 HAL's early console on a framebuffer.
#
#   sh tests/hal-early-console-quiet-host-test.sh [WORKDIR]
#
# Builds tests/hal-early-console-quiet-host-test.c once for each architecture
# with the real console, drawing and command line sources of the HAL, under the
# address and undefined behaviour sanitizers, and runs each scene in its own
# process.  The sources are copied into WORKDIR with their processor
# instructions taken out.  The last line is "early-console: PASS" or
# "early-console: FAIL (n)"; the exit status is 1 on a failure.
#
# Nothing is deleted: builds go under WORKDIR (default
# build/tmp/early-console, or under $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/early-console}
CC=${CC:-cc}
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-type-limits -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
mkdir -p "$WORK/arm64" "$WORK/riscv64"

# copy FILE DIR: a source without its inline instructions.
copy() {
	sed -e 's/__asm__ volatile([^;]*);/;/' "$ROOT/$1" >"$WORK/$2/$(basename "$1")"
}

copy src/hal/arm64/cons.c arm64
copy src/hal/arm64/framebuffer.c arm64
copy src/hal/arm64/boot.c arm64
copy src/hal/arm64/font.c arm64
copy src/hal/riscv64/cons.c riscv64
copy src/hal/riscv64/fbcons.c riscv64
copy src/hal/riscv64/bootinfo.c riscv64
copy src/hal/riscv64/font.c riscv64

# The text drawing and its fonts, which both architectures and the test use.
SHARED="$ROOT/src/drivers/generic/text-draw.c $ROOT/src/drivers/platform/pcat/graphics/vgafont.c $ROOT/bootloader/common/gallant-font.c"

# The riscv64 console's lock, without the processor's instructions.
cat >"$WORK/riscv64/spin.h" <<'EOF'
#include <hal/hal.h>
static inline bool riscv64_spin_lock(volatile unsigned *lock) { (void)lock; return false; }
static inline void riscv64_spin_unlock(volatile unsigned *lock, bool enabled) { (void)lock; (void)enabled; }
EOF

# shellcheck disable=SC2086
if ! timeout 300 "$CC" $FLAGS -DTEST_ARM64 -DARM64_SERIAL_CONSOLE \
    -I"$WORK/arm64" -I"$ROOT/src" -I"$ROOT/include" -I"$ROOT" -I"$ROOT/src/hal/arm64" \
    -I"$ROOT/src/hal/arm64/bsp-rpi5" -I"$ROOT/src/hal/arm64/bsp-rpi-common" \
    "$ROOT/tests/hal-early-console-quiet-host-test.c" \
    "$WORK/arm64/cons.c" "$WORK/arm64/framebuffer.c" "$WORK/arm64/boot.c" "$WORK/arm64/font.c" \
    $SHARED \
    -o "$WORK/arm64/test"; then
	echo "early-console: FAIL (arm64 did not build)"
	exit 1
fi

# shellcheck disable=SC2086
if ! timeout 300 "$CC" $FLAGS -DTEST_RISCV64 \
    -I"$WORK/riscv64" -I"$ROOT/src" -I"$ROOT/include" -I"$ROOT" -I"$ROOT/src/hal/riscv64" \
    "$ROOT/tests/hal-early-console-quiet-host-test.c" \
    "$WORK/riscv64/cons.c" "$WORK/riscv64/fbcons.c" "$WORK/riscv64/bootinfo.c" "$WORK/riscv64/font.c" \
    $SHARED \
    -o "$WORK/riscv64/test"; then
	echo "early-console: FAIL (riscv64 did not build)"
	exit 1
fi

status=0
run() {
	program="$WORK/$1/test"
	label="$*"
	shift
	if ! UBSAN_OPTIONS=halt_on_error=1 timeout 300 "$program" "$@"; then
		echo "FAIL $label"
		status=$((status + 1))
	fi
}

for arch in arm64 riscv64; do
	run "$arch" quiet
	run "$arch" loud ""
	run "$arch" loud "kmsg=console"
	run "$arch" loud "kmsg=quietx"
	run "$arch" loud "login=graphical xkmsg=quiet"
	run "$arch" reveal
	run "$arch" handed
done

# The new look: several screen sizes in both pixel orders, the lines written
# before the screen, and the stall report's cells.
for arch in arm64; do
	for size in "640 480" "1280 720" "1920 1080" "2560 1440"; do
		for order in bgrx rgbx; do
			# shellcheck disable=SC2086
			run "$arch" look $size $order
		done
	done
	run "$arch" early 3
	run "$arch" early 60
done
run arm64 watch

if [ "$status" = 0 ]; then
	echo "early-console: PASS"
	exit 0
fi
echo "early-console: FAIL ($status)"
exit 1
