#!/bin/sh
# Builds and runs tests/browser-paint-pack-host-test.c, the host test that the
# browser's display shaders, reading packed items, draw the pixels of the ones
# that read whole instances, and that its composition shader draws the pixels of
# the one that loops over the filter functions, on the host's Vulkan (Mesa's
# software device, lavapipe, when it is installed), and that the boxes images
# and rounded rectangles are cut into draw each pixel once.
#
#   sh tests/browser-paint-pack-host-test.sh [WORKDIR]
#
# Nothing is removed: the program stays in WORKDIR (default
# build/tmp/browser-paint-pack).  It also runs the program with --skew, which
# must find differences, and with --dim, which must find too many pixels
# differing by 1.  The last line is `browser-paint-pack-host-test: PASS`
# or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/browser-paint-pack}
CC=${CC:-clang}
ICD=/usr/share/vulkan/icd.d/lvp_icd.json
mkdir -p "$WORK"

if ! "$CC" -std=c11 -O1 -Wall -Wextra -Werror -Wno-unused-const-variable \
    -I"$ROOT" -I"$ROOT/userland/desktop/libbrowser" -I"$ROOT/tests" \
    "$ROOT/tests/browser-paint-pack-host-test.c" -lvulkan -lm -o "$WORK/test"; then
	echo "the test DID NOT BUILD"
	echo "browser-paint-pack-host-test: FAIL"
	exit 1
fi

# The software device, the same on every host.
if [ -f "$ICD" ]; then
	VK_ICD_FILENAMES=$ICD
	VK_DRIVER_FILES=$ICD
	export VK_ICD_FILENAMES VK_DRIVER_FILES
fi

status=0
timeout 900 "$WORK/test" || status=1

# The negative control: values moved after packing must show.
if timeout 900 "$WORK/test" --skew > "$WORK/skew.log"; then
	echo "the skewed items were not seen"
	status=1
else
	echo "skewed items differ: $(tail -n 1 "$WORK/skew.log")"
fi
if ! grep -q '^composition: max [0-9]*, [1-9][0-9]* pixels' "$WORK/skew.log"; then
	echo "the skewed filter functions were not seen"
	status=1
fi

# The second: every red one step less, which only the count of pixels off by 1 tells apart from rounding.
if timeout 900 "$WORK/test" --dim > "$WORK/dim.log"; then
	echo "the dimmed items were not seen"
	status=1
elif ! grep -q 'too many pixels differ by 1' "$WORK/dim.log"; then
	cat "$WORK/dim.log"
	echo "the dimmed items failed for another reason"
	status=1
else
	grep 'too many pixels differ by 1' "$WORK/dim.log"
fi

# The test's own verdict.
if [ $status -eq 0 ]; then
	echo "browser-paint-pack-host-test: PASS"
else
	echo "browser-paint-pack-host-test: FAIL"
fi
exit $status
