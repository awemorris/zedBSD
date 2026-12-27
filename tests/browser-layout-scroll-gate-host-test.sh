#!/bin/sh
# Checks that a change that is only painted, on a page scrolled since it was laid out, does not lay the page out again;
# that the fixed and sticky boxes then stand where a whole layout puts them (the layout made whole is compared with the
# one that stood, and the places the script reads with those of a browser that keeps no layout); and that a page with a
# box the sticky pass does not place for another scroll (one an anchor places) is still laid out.
# Last line: browser-layout-scroll-gate-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-scroll-gate-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-layout-scroll-gate.XXXXXX")}
name=browser-layout-scroll-gate-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0
steps=30

# Writes a page: NAME STYLE BODY.  Its script scrolls, changes a colour and reads the places, STEPS times.
page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset=utf-8>
<style>
body{margin:0} .tall{height:400px;width:3000px;border-bottom:1px solid} #dot{width:9px;height:9px;background:red}
$2
</style>
$3
<script>
onload = function() {
	var i, s = "";
	document.body.offsetWidth;
	for (i = 1; i <= $steps; i++) {
		scrollTo(i % 3 * 11, i % 2 ? i * 73 : i * 29);
		dot.style.background = i % 2 ? "blue" : "green";
		s += " " + i + ":";
		document.querySelectorAll(".watch").forEach(function(e) {
			var r = e.getBoundingClientRect();
			s += r.left.toFixed(1) + "," + r.top.toFixed(1) + "," + r.width.toFixed(1) + "," + r.height.toFixed(1) + ";";
		});
	}
	console.log("PLACES" + s);
};
</script>
HTML
}

tall='<div class=tall>a</div><div class=tall>b</div><div class=tall>c</div><div class=tall>d</div><div class=tall>e</div><div class=tall>f</div><div class=tall>g</div><div class=tall>h</div>'
page plain '' "<div id=dot></div><p class=watch>text</p>$tall"
page fixed '#a{position:fixed;top:10px;right:5px;width:80px}#b{position:fixed;width:50px}#c{position:absolute;top:5px;left:5px}#d{position:fixed;bottom:0;left:0;right:0;display:flex}' \
	"<div id=dot></div><div id=a class=watch>head<div id=c class=watch>in</div></div><p>before</p><div id=b class=watch>static</div><div id=d class=watch><p>x</p><p class=watch>y</p></div>$tall"
page sticky '#a{position:sticky;top:0;height:30px}#e{height:900px}#b{position:sticky;top:40px;height:50px}#c{position:sticky;bottom:0;height:20px}#g{display:grid;grid-template-columns:100px 1fr}th{position:sticky;top:30px}' \
	"<div id=a class=watch>head<div id=dot></div></div><div id=e><div id=b class=watch>part</div></div><div id=g><div><div id=b class=watch>toc</div></div><div>$tall</div></div><table><tr><th class=watch>h<tr><td style=height:700px>d</table>$tall<div id=c class=watch>foot</div>"
page anchor '#a{position:sticky;top:0;height:30px;width:90px;anchor-name:--a}#b{position:absolute;position-anchor:--a;top:anchor(bottom);left:anchor(right)}' \
	"<div id=dot></div><div id=a class=watch>head</div><div id=b class=watch>follows</div>$tall"

# Prints a counter of the final STATS line of a log (0: the line leaves a counter of zero out).
counter() {
	value=$(grep '^ZBROWSER STATS final ' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | tail -1)
	echo "${value:-0}"
}

# Runs a page with a mode of the layout cache: PAGE MODE.
run() {
	(cd "$work" && BROWSER_LAYOUT_CACHE=$2 BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --stats --settle-ms=200 "$work/$1.html" >"$work/$1.$2.log" 2>&1)
	grep -o 'PLACES.*' "$work/$1.$2.log" > "$work/$1.$2.places"
}

# check PAGE WANT: the layouts the steps made (none: at most a few for the load; each: one a step), the places, the comparison.
check() {
	run "$1" on
	run "$1" off
	run "$1" verify
	count=$(counter "$work/$1.on.log" layout.count)
	gated=$(counter "$work/$1.on.log" layout.gated.count)
	bad=
	[ -s "$work/$1.on.places" ] || bad="$bad run"
	cmp -s "$work/$1.on.places" "$work/$1.off.places" || bad="$bad places"
	cmp -s "$work/$1.on.places" "$work/$1.verify.places" || bad="$bad verify-places"
	grep -q 'layout-cache: mode=verify .* mismatches=0 ' "$work/$1.verify.log" || bad="$bad mismatch"
	if [ "$2" = none ]; then
		[ "$count" -lt 5 ] && [ "$gated" -ge "$steps" ] || bad="$bad layouts"
	else
		[ "$count" -ge "$steps" ] || bad="$bad layouts"
	fi
	if [ -z "$bad" ]; then
		echo "ok: $1 (layouts $count, gated $gated)"
	else
		echo "FAIL: $1 (layouts $count, gated $gated:$bad)"
		failures=$((failures + 1))
	fi
}
check plain none
check fixed none
check sticky none
check anchor each

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($failures)"
exit 1
