#!/bin/sh
# Checks that the boxes of a vertical line of upright-or-mixed text line up by the middles of their fonts, whatever their sizes,
# and that sideways text keeps the alphabetic baseline.
# Last line: browser-vertical-middles-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-vertical-middles-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-vertical-middles.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-vertical-middles-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>middles</title>
<style>
body{margin:0;font:16px/60px sans-serif}
div{height:300px}
p{margin:0}
small{font-size:10px}
big{font-size:40px}
</style>
<div style="writing-mode:vertical-rl"><p><span>a</span><small>b</small><big>c<small>d</small></big></p></div>
<div style="writing-mode:vertical-lr"><p><span>a</span><small>b</small><big>c<small>d</small></big></p></div>
<div style="writing-mode:vertical-rl;text-orientation:sideways"><p><span>a</span><small>b</small><big>c<small>d</small></big></p></div>
<div style="writing-mode:sideways-rl"><p><span>a</span><small>b</small><big>c<small>d</small></big></p></div>
<script>
let out = "MIDDLES";
for (const p of document.querySelectorAll("p")) {
	const middles = [];
	for (const e of p.querySelectorAll("span,small,big")) {
		const range = document.createRange();
		range.selectNode(e.firstChild);
		const b = range.getBoundingClientRect();
		middles.push((b.left + b.right) / 2);
	}
	out += " | " + middles.map(m => Math.abs(m - middles[0]) <= 1.5).join(" ");
}
console.log(out);
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'MIDDLES .*' "$work/out" > "$work/actual"
printf 'MIDDLES | true true true true | true true true true | true false false false | true false false false\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-vertical-middles-host-test: PASS"
	exit 0
fi
echo "browser-vertical-middles-host-test: FAIL"
exit 1
