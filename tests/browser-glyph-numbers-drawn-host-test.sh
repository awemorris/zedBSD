#!/bin/sh
# Checks that glyphs a page takes by their numbers are drawn by the renderer's
# own text system, which opens a font only when it first needs it: stretched
# signs of a formula, and the joined letters of a script.  The picture of the
# page on its own threads is the picture drawn in the program's calls, with the
# CPU and, where Mesa's software Vulkan (lavapipe) is, with the GPU.
# Last line: browser-glyph-numbers-drawn-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-glyph-numbers-drawn-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-glyph-numbers-drawn-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

# The first glyph drawn of each page's font is one by its number.
printf '%s' '<!DOCTYPE html><meta charset=utf-8><style>body{font:18px sans-serif}</style>words <math display=block><mo>(</mo><mfrac><mi>x</mi><mfrac><mi>y</mi><mi>z</mi></mfrac></mfrac><mo>)</mo></math>' > "$work/sign.html"
printf '%s' '<!DOCTYPE html><meta charset=utf-8><style>body{font:18px sans-serif}</style>words <p>لا مرحبا</p><p>क्षत्रिय</p><p>ﬁ กี่</p>' > "$work/letters.html"
icd=/usr/share/vulkan/icd.d/lvp_icd.json
modes=--render
[ -e "$icd" ] && modes='--render --render-gpu'
failures=0
for page in sign letters; do
	for mode in $modes; do
		for threads in '' --threads; do
			# shellcheck disable=SC2086
			VK_ICD_FILENAMES=$icd VK_DRIVER_FILES=$icd timeout 100 "$browser" $mode $threads --output="$work/$page$mode$threads.ppm" \
			    --width=400 --height=300 --settle-ms=200 "$work/$page.html" >"$work/$page$mode$threads.log" 2>&1
			if [ $? -ne 0 ]; then
				echo "FAIL: $page $mode $threads: $(tail -n 1 "$work/$page$mode$threads.log")"
				failures=$((failures + 1))
			fi
		done
		if ! cmp -s "$work/$page$mode.ppm" "$work/$page$mode--threads.ppm"; then
			echo "FAIL: $page $mode: the pictures differ"
			failures=$((failures + 1))
		fi
	done
done
if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
