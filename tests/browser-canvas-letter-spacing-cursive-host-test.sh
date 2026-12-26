#!/bin/sh
# Checks that canvas 2D letterSpacing is suppressed for cursive scripts
# (Arabic, Syriac, Mongolian, NKo, Mandaic, Phags-pa, Arabic-Indic digits)
# while still applying to Latin, Hebrew, Devanagari, spaces, punctuation,
# combining marks, and dynamic letterSpacing changes.
# Last line: browser-canvas-letter-spacing-cursive-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-letter-spacing-cursive-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-letter-spacing-cursive.XXXXXX") || exit 1
fi
name=browser-canvas-letter-spacing-cursive-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<canvas id="cv" width="400" height="100"></canvas>
<script>
var c = document.getElementById('cv').getContext('2d');
function r1(x) { return Math.round(x * 10) / 10; }
function dw(t, ls) {
  c.font = '20px sans-serif';
  c.letterSpacing = '0px';
  var a = c.measureText(t).width;
  c.letterSpacing = ls;
  var b = c.measureText(t).width;
  return r1(b - a);
}
var cases = [
  ['latin', 'abc', 30],
  ['arabic', '\u0645\u0631\u062d\u0628\u0627', 0],
  ['syriac', '\u0710\u0712\u0713', 0],
  ['mongolian', '\u1820\u1821\u1822', 0],
  ['nko', '\u07ca\u07cb\u07cc', 0],
  ['hebrew', '\u05d0\u05d1\u05d2', 30],
  ['mixed', 'ab\u0645\u0631', 20],
  ['arabic digits', '\u0661\u0662\u0663', 0],
  ['mandaic', '\u0840\u0841\u0842', 0],
  ['phags-pa', '\ua840\ua841\ua842', 0],
  ['devanagari', '\u0915\u0916\u0917', 30],
  ['arabic space', '\u0645 \u0631', 10],
  ['arabic punct', '\u0645!\u0631', 10],
  ['arabic combining', '\u0645\u064e\u0631', 0],
  ['combining', 'e\u0301a', 20],
  ['hanifi rohingya', '\ud803\udd00\ud803\udd01\ud803\udd02', 0],
  ['latin plus arabic mark', 'a\u064bb', 20],
  ['standalone arabic mark', '\u064e', 10],
  ['adlam non-suppressed', '\ud83a\udd00\ud83a\udd01\ud83a\udd02', 30],
  ['sogdian non-suppressed', '\ud803\udf30\ud803\udf31\ud803\udf32', 30],
  ['unassigned syriac slot', 'a\u070eb', 30],
  ['unassigned arabic math slot', 'a\ud83b\ude04b', 30],
];
var bad = 0;
for (var i = 0; i < cases.length; i++) {
  var got = dw(cases[i][1], '10px');
  if (Math.abs(got - cases[i][2]) > 0.1) {
    console.log('MISMATCH ' + cases[i][0] + ' got=' + got + ' want=' + cases[i][2]);
    bad++;
  }
}
setTimeout(function() {
  var dyn = dw('ab\u0645\u0631', '5px');
  if (Math.abs(dyn - 10) > 0.1) {
    console.log('MISMATCH dyn got=' + dyn + ' want=10');
    bad++;
  }
  console.log('DONE bad=' + bad);
}, 20);
</script>
HTML

out=$("$browser" --run --settle-ms=500 "$work/page.html" 2>&1)
if echo "$out" | grep -q "DONE bad=0"; then
	echo "$name: PASS"
	exit 0
else
	printf '%s\n' "$out"
	echo "$name: FAIL"
	exit 1
fi
