#!/bin/sh
# Checks that the wheel scrolls a page whose content reaches below a root or
# a body of a written height (height: 100%), also when it is text alone or in
# an inner box, and that a page that hides its overflow stays.
# Last line: browser-overflowing-root-scroll-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-overflowing-root-scroll-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-overflowing-root-scroll}
name=browser-overflowing-root-scroll-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
result=PASS

# try NAME WANT CSS BODY: the page goes to WANT after three turns of the wheel.
try() {
	printf '<!DOCTYPE html><style>body{margin:0}%s</style>%s<script>addEventListener("scroll",function(){console.log("RES "+scrollY)})</script>\n' "$3" "$4" > "$work/$1.html"
	timeout 60 "$browser" --run --threads --settle-ms=1000 --width=800 --height=600 --wheel=300,300,120,120,120 \
	    "$work/$1.html" > "$work/$1.txt" 2>&1
	got=$(grep '^RES ' "$work/$1.txt" | tail -1)
	[ "$got" = "$2" ] && return
	echo "$1: got '$got', want '$2'"
	result=FAIL
}

many=$(i=0; while [ $i -lt 400 ]; do printf '<p>x</p>'; i=$((i + 1)); done)
lines=$(i=0; while [ $i -lt 200 ]; do printf 'x<br>'; i=$((i + 1)); done)
try both 'RES 360' 'html,body{height:100%}' '<div style="height:2000px">x</div>'
try body 'RES 360' 'body{height:100px}' '<div style="height:2000px">x</div>'
try inner 'RES 360' 'html,body,#m{height:100%}' '<div id="m"><div id="m2" style="height:100%"><div style="height:2000px">x</div></div></div>'
try many 'RES 360' 'html,body{height:100%}' "$many"
try text 'RES 360' 'html,body{height:100%}' "$lines"
try sideways 'RES 360' 'html,body{height:100%}html{overflow-x:hidden}' '<div style="height:2000px">x</div>'
try end 'RES 100' 'html,body{height:100%}' '<div style="height:700px">x</div>'
try hidden '' 'html,body{height:100%;overflow:hidden}' '<div style="height:2000px">x</div>'
try clipped '' 'html,body{height:100%}#m{height:100px;overflow:hidden}' '<div id="m"><div style="height:2000px">x</div></div>'
echo "$name: $result"
[ "$result" = PASS ]
