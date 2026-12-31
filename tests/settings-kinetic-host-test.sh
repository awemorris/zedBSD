#!/bin/sh
# Builds and runs tests/settings-kinetic-host-test.c (a touch pad's and a
# finger's scrolling of Settings' panes and its flight past their ends), from
# the top of the tree.  Last line: PASS or FAIL.  TRACE=1 prints where the page shows in
# every frame.
#   sh tests/settings-kinetic-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/settings-kinetic}
mkdir -p "$out"

# Every object of the host renderer, the renderer's own main left out.
sh tests/settings-host-build.sh "$out" > "$out/build.log" 2>&1 ||
	{ echo "FAIL (build of Settings)"; exit 1; }
cc=${CC:-cc}
wl=userland/desktop/wayland
for file in tests/settings-kinetic-host-test.c $wl/touchpad.c $wl/pointer-accel.c; do
	$cc -O1 -g -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE \
	    -I"$out/include" -Iuserland/desktop/settings -Iuserland/desktop/libkeiland -I$wl -I. \
	    -c "$file" -o "$out/kinetic-$(basename "$file" .c).o" ||
		{ echo "FAIL (build)"; exit 1; }
done
objects=$(ls "$out"/obj/*.o | grep -v '/host-settings-host-render\.o$')
$cc -o "$out/test" "$out"/kinetic-*.o $objects -lm -pthread ||
	{ echo "FAIL (link)"; exit 1; }
timeout 120 "$out/test"
