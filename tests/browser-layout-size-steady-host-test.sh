#!/bin/sh
# Checks that a script's question of an element's size is answered from the
# layout that stands only when a new layout would give the same: each case
# changes something and asks, and says whether the answer may be kept.  The
# values read are the same with the kept sizes turned off, and the verify mode
# (every kept answer compared with a layout made whole) reports no difference.
# Last line: browser-layout-size-steady-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-size-steady-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-layout-size-steady.XXXXXX")}
name=browser-layout-size-steady-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# row NAME kept|laid STYLE BODY CHANGE READ
# (a query container's style inside E only: the sizes outside stay, so E's is kept)
row() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; width: 600px; font: 16px/20px monospace; }
$3
</style><body>$4<div id="o">other</div>
<script>
var out = [document.body.offsetHeight];
for (var i = 0; i < 3; i++) {
	$5;
	out.push($6);
}
console.log('VALUES ' + out.join());
</script>
HTML
	BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run "$work/$1.html" > "$work/$1.on" 2>&1
	BROWSER_LAYOUT_SIZES=off BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run "$work/$1.html" > "$work/$1.off" 2>&1
	BROWSER_LAYOUT_CACHE=verify timeout 60 "$browser" --run "$work/$1.html" > "$work/$1.verify" 2>&1
	on=$(grep '^VALUES' "$work/$1.on" || grep 'VALUES' "$work/$1.on")
	off=$(grep '^VALUES' "$work/$1.off" || grep 'VALUES' "$work/$1.off")
	kept=$(grep -o 'sizes_kept=[0-9]*' "$work/$1.on" | tail -n 1 | sed 's/.*=//')
	if [ -z "$on" ] || [ "$on" != "$off" ]; then
		echo "FAIL $1: values on '$on' off '$off'"
		failed=1
	elif grep -q 'size mismatch' "$work/$1.verify"; then
		echo "FAIL $1: $(grep 'size mismatch' "$work/$1.verify" | head -n 1)"
		failed=1
	elif [ "$2" = kept ] && [ "${kept:-0}" -eq 0 ]; then
		echo "FAIL $1: expected kept sizes"
		failed=1
	elif [ "$2" = laid ] && [ "${kept:-0}" -ne 0 ]; then
		echo "FAIL $1: kept $kept sizes where a layout is due"
		failed=1
	else
		echo "PASS $1 (kept ${kept:-0}) $on"
	fi
}

inner='c.textContent += " more words that wrap onto other lines"'
box='<div id="e"><span id="c">a</span></div>'

row pixels kept '#e { width: 200px; height: 50px; }' "$box" "$inner" 'e.offsetWidth + e.offsetHeight'
row fill-width kept '' "$box" "$inner" 'e.offsetWidth + e.clientWidth'
row percent-width kept '#e { width: 50%; padding: 0 5%; }' "$box" "$inner" 'e.offsetWidth'
row percent-height kept '#p { height: 400px; } #e { height: 25%; }' '<div id="p"><div id="e"><span id="c">a</span></div></div>' "$inner" 'e.offsetHeight'
row absolute-insets kept '#p { position: relative; height: 100px; } #e { position: absolute; left: 10px; right: 10px; top: 5px; bottom: 5px; }' \
	'<div id="p"><div id="e"><span id="c">a</span></div></div>' "$inner" 'e.offsetWidth + e.offsetHeight'
row root kept '' "$box" "$inner" 'document.documentElement.clientWidth + document.documentElement.clientHeight'
row auto-height laid '' "$box" "$inner" 'e.offsetHeight'
row flex-item laid '#p { display: flex; }' '<div id="p"><div id="e"><span id="c">a</span></div></div>' "$inner" 'e.offsetWidth'
row grid-item laid '#p { display: grid; grid-template-columns: auto 1fr; }' '<div id="p"><div id="e"><span id="c">a</span></div><div>b</div></div>' "$inner" 'e.offsetWidth'
row float-auto laid '#e { float: left; }' "$box" 'c.textContent += " x"' 'e.offsetWidth'
row inline-block-auto laid '#e { display: inline-block; }' "$box" 'c.textContent += " x"' 'e.offsetWidth'
row aspect-ratio laid '#e { width: 100px; aspect-ratio: 2; min-height: 0; }' "$box" "$inner" 'e.offsetHeight'
row min-content laid '#e { width: min-content; }' "$box" 'c.textContent += " abcdefghijkl"' 'e.offsetWidth'
row table-cell laid '' '<table><tr><td id="e"><span id="c">a</span></td></tr></table>' "$inner" 'e.offsetWidth'
row vertical-parent laid '#p { writing-mode: vertical-rl; height: 300px; } #e { writing-mode: horizontal-tb; }' \
	'<div id="p"><div id="e"><span id="c">a</span></div></div>' 'c.textContent += " x"' 'e.offsetWidth'
row columns laid '#p { columns: 2; }' '<div id="p"><div id="e"><span id="c">a</span></div></div>' "$inner" 'e.offsetWidth'
row outside-change laid '#e { width: 200px; height: 50px; }' "$box" 'o.textContent += " z"' 'e.offsetWidth'
row own-style laid '#e { width: 200px; }' "$box" 'e.style.width = (210 + i) + "px"' 'e.offsetWidth'
row ancestor-style laid '#p { width: 300px; }' '<div id="p"><div id="e"><span id="c">a</span></div></div>' 'p.style.width = (210 + i) + "px"' 'e.offsetWidth'
row sibling-rule laid '#e { width: 200px; } .big + #e { width: 90px; }' \
	'<div id="s"></div><div id="e"><span id="c">a</span></div>' 's.className = i % 2 ? "" : "big"' 'e.offsetWidth'
row has-rule laid '#e { width: 200px; } body:has(.big) #e { width: 120px; }' "$box" 'c.className = i % 2 ? "" : "big"' 'e.offsetWidth'
row transition laid '#e { width: 200px; height: 40px; } #c { transition: color 1s; }' "$box" 'c.style.color = i % 2 ? "red" : "blue"' 'e.offsetWidth'
row display-none laid '#e { width: 200px; }' "$box" 'e.style.display = i % 2 ? "" : "none"' 'e.offsetWidth'
row container-query kept '#p { container-type: inline-size; } @container (min-width: 1px) { #c { color: red; } } #e { width: 200px; }' \
	'<div id="p"><div id="e"><span id="c">a</span></div></div>' "$inner" 'e.offsetWidth'
row auto-visibility laid '#v { content-visibility: auto; height: 20px; } #e { width: 200px; }' '<div id="v">v</div><div id="e"><span id="c">a</span></div>' "$inner" 'e.offsetWidth'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
