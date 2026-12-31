#!/bin/sh
# Host test of the text console of the boards without a display driver.
#
#   sh tests/fb-console-host-test.sh [WORKDIR]
#
# Builds tests/fb-console-host-test.c (which includes the real fb-text.c and
# boot-fb.c) with the real drawing module and fonts, under the address and
# undefined behaviour sanitizers, and runs each scene in its own process.
# Pictures of the screens are written under WORKDIR as PPM files.  The last
# line is "fb-console: PASS" or "fb-console: FAIL (n)"; the exit status is 1
# on a failure.
#
# Nothing is deleted: builds go under WORKDIR (default build/tmp/fb-console,
# or under $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/fb-console}
mkdir -p "$WORK"
FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# shellcheck disable=SC2086
if ! timeout 300 cc $FLAGS -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE -DCONFIG_DRIVER_GRAPHICS_DEVICE=1 \
    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/include/libc" -I"$ROOT" \
    "$ROOT/tests/fb-console-host-test.c" \
    "$ROOT/src/drivers/generic/text-draw.c" \
    "$ROOT/src/drivers/platform/pcat/graphics/vgafont.c" \
    "$ROOT/bootloader/common/gallant-font.c" \
    -o "$WORK/test"; then
	echo "fb-console: FAIL (did not build)"
	exit 1
fi

status=0
run() {
	if ! UBSAN_OPTIONS=halt_on_error=1 timeout 300 "$WORK/test" "$@"; then
		echo "FAIL $*"
		status=$((status + 1))
	fi
}

run look 1920 1080 bgrx "$WORK/1920x1080.ppm"
run look 1280 720 rgbx "$WORK/1280x720-rgbx.ppm"
run look 640 480 opaque "$WORK/640x480.ppm"
run look 800 480 bgrx "$WORK/800x480.ppm"
run look 1024 768 xrgb "$WORK/1024x768-xrgb.ppm"
run look 1024 768 indexed "$WORK/1024x768-indexed.ppm"
run look 2560 1440 bgrx
run look 320 200 bgrx
run quiet 1280 720 bgrx
run quiet 640 480 indexed
for console in loud quiet; do
	for holder in free self other; do
		run fatal "$console" "$holder"
	done
done
run contrast
run kept 1280 720
run kept 640 480
for which in none version width rows left cell cursor quiet; do
	run other "$which"
done

if [ "$status" = 0 ]; then
	echo "fb-console: PASS"
	exit 0
fi
echo "fb-console: FAIL ($status)"
exit 1
