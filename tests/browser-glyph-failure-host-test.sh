#!/bin/sh
# Checks that a glyph the renderer cannot make is left out of the picture, not
# the whole page: a library loaded first refuses one font size to the
# renderer's faces, and the rest of the page is drawn as it is without that
# text, with the CPU and, where Mesa's software Vulkan (lavapipe) is, with the
# GPU.  The failure is said once.
# Last line: browser-glyph-failure-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-glyph-failure-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-glyph-failure-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -shared -fPIC -o "$work/preload.so" tests/browser-glyph-failure-preload.c -ldl || { echo "$name: FAIL (preload)"; exit 1; }

# The page with the text of the refused size, and with that text not showing.
printf '%s' '<!DOCTYPE html><meta charset=utf-8><style>body{font:18px sans-serif}b{font:37px sans-serif;COLOR}</style>before<div><b>abc</b></div>after' > "$work/page.in"
sed 's/;COLOR//' "$work/page.in" > "$work/page.html"
sed 's/COLOR/visibility:hidden/' "$work/page.in" > "$work/want.html"
icd=/usr/share/vulkan/icd.d/lvp_icd.json
modes=--render
[ -e "$icd" ] && modes='--render --render-gpu'
export VK_ICD_FILENAMES=$icd VK_DRIVER_FILES=$icd
failures=0
for mode in $modes; do
	timeout 100 "$browser" $mode --threads --output="$work/want$mode.ppm" --width=300 --height=200 --settle-ms=200 "$work/want.html" >/dev/null 2>&1
	LD_PRELOAD=$work/preload.so timeout 100 "$browser" $mode --threads --output="$work/page$mode.ppm" --width=300 --height=200 --settle-ms=200 \
	    "$work/page.html" >"$work/page$mode.log" 2>&1
	if [ $? -ne 0 ] || ! cmp -s "$work/page$mode.ppm" "$work/want$mode.ppm"; then
		echo "FAIL: $mode: $(tail -n 1 "$work/page$mode.log")"
		failures=$((failures + 1))
	fi
	if [ "$(grep -c 'a glyph cannot be drawn' "$work/page$mode.log")" -ne 1 ]; then
		echo "FAIL: $mode: the failure is not said once"
		failures=$((failures + 1))
	fi
done
if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
