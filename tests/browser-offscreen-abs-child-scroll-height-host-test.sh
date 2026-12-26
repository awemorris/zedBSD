#!/bin/sh
# Checks that an absolutely positioned descendant inside an offscreen
# absolutely positioned box (before the scroll start edge) does not enlarge
# document scrollHeight when it stays before the scroll start, DOES enlarge
# scrollHeight when it comes back into view, and handles RTL pages with
# reversed left/right scroll start.
# Last line: browser-offscreen-abs-child-scroll-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-offscreen-abs-child-scroll-height-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-offscreen-abs-child-scroll-height}
name=browser-offscreen-abs-child-scroll-height-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

run_case() {
	label=$1
	html=$2
	expected=$3
	printf '%s\n' "$html" > "$work/$label.html"
	timeout 30 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/$label.html" > "$work/$label.out" 2>&1
	got=$(grep '^RES ' "$work/$label.out" | head -n 1 | sed 's/^RES //')
	if [ "$got" = "$expected" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label: expected '$expected', got '$got'"
		failed=1
	fi
}

# 1. LTR: abs parent at left:-9999px, abs child at top:3000px (stays offscreen) -> scrollHeight stays viewport (300).
run_case ltr-offscreen-child \
	'<!DOCTYPE html><style>body{margin:0}</style><div style="position:absolute;left:-9999px"><div style="position:absolute;top:3000px;width:9px;height:9px"></div></div><script>console.log("RES "+document.scrollingElement.scrollHeight);</script>' \
	'300'

# 2. LTR: abs parent at left:-900px, abs child at left:950px;top:3000px (back in view) -> scrollHeight is 3009.
run_case ltr-child-back-in-view \
	'<!DOCTYPE html><style>body{margin:0}</style><div style="position:absolute;left:-900px;top:0"><div style="position:absolute;top:3000px;left:950px;width:9px;height:9px"></div></div><script>console.log("RES "+document.scrollingElement.scrollHeight);</script>' \
	'3009'

# 3. RTL: abs parent at left:9999px (before right scroll start), abs child stays offscreen -> scrollHeight stays 300.
run_case rtl-offscreen-child \
	'<!DOCTYPE html><html dir="rtl"><style>body{margin:0}</style><div style="position:absolute;left:9999px;top:0"><div style="position:absolute;top:3000px;width:9px;height:9px"></div></div><script>console.log("RES "+document.scrollingElement.scrollHeight);</script></html>' \
	'300'

# 4. RTL: abs parent at left:9999px, abs child at left:-9950px;top:3000px (back in view) -> scrollHeight is 3009.
run_case rtl-child-back-in-view \
	'<!DOCTYPE html><html dir="rtl"><style>body{margin:0}</style><div style="position:absolute;left:9999px;top:0"><div style="position:absolute;top:3000px;left:-9950px;width:9px;height:9px"></div></div><script>console.log("RES "+document.scrollingElement.scrollHeight);</script></html>' \
	'3009'

# 5. RTL: abs parent at left:-9999px (in scroll direction for RTL) -> scrollHeight is 3009.
run_case rtl-left-in-scroll-dir \
	'<!DOCTYPE html><html dir="rtl"><style>body{margin:0}</style><div style="position:absolute;left:-9999px;top:0"><div style="position:absolute;top:3000px;width:9px;height:9px"></div></div><script>console.log("RES "+document.scrollingElement.scrollHeight);</script></html>' \
	'3009'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
