#!/bin/sh
# Checks that margins on the root (html) element are accounted for in the
# document's scrollable overflow size (scrollWidth and scrollHeight), including
# both auto-sized and fixed-height root elements, without inflating scrollWidth
# when content fits within the viewport.
# Last line: browser-root-margin-scroll-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-root-margin-scroll-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-root-margin-scroll-size}
name=browser-root-margin-scroll-size-host-test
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

# 1. html margin-left:50px with 100vw child -> scrollWidth = innerWidth + 50.
run_case left-overflow \
	'<!DOCTYPE html><style>html{margin-left:50px}body{margin:0}</style><div style="width:100vw;height:10px"></div><script>var s=document.scrollingElement;console.log("RES "+(s.scrollWidth-innerWidth)+" "+(s.scrollHeight-innerHeight));</script>' \
	'50 0'

# 2. html margin-left:50px with content fitting in viewport -> scrollWidth = innerWidth.
run_case left-fits \
	'<!DOCTYPE html><style>html{margin-left:50px}body{margin:0}</style><div style="width:100px;height:10px"></div><script>var s=document.scrollingElement;console.log("RES "+(s.scrollWidth-innerWidth)+" "+(s.scrollHeight-innerHeight));</script>' \
	'0 0'

# 3. html margin-top:50px with auto height and 100vh child -> scrollHeight = innerHeight + 50.
run_case top-auto \
	'<!DOCTYPE html><style>html{margin-top:50px}body{margin:0}</style><div style="width:10px;height:100vh"></div><script>var s=document.scrollingElement;console.log("RES "+(s.scrollWidth-innerWidth)+" "+(s.scrollHeight-innerHeight));</script>' \
	'0 50'

# 4. html margin-top:50px with fixed height:100px and 100vh child -> scrollHeight = innerHeight + 50.
run_case top-fixed \
	'<!DOCTYPE html><style>html{margin-top:50px;height:100px}body{margin:0}</style><div style="width:10px;height:100vh"></div><script>var s=document.scrollingElement;console.log("RES "+(s.scrollWidth-innerWidth)+" "+(s.scrollHeight-innerHeight));</script>' \
	'0 50'

# 5. html margin-left:0 with 100vw child -> scrollWidth = innerWidth (regression).
run_case no-margin \
	'<!DOCTYPE html><style>html,body{margin:0}</style><div style="width:100vw;height:10px"></div><script>var s=document.scrollingElement;console.log("RES "+(s.scrollWidth-innerWidth)+" "+(s.scrollHeight-innerHeight));</script>' \
	'0 0'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
