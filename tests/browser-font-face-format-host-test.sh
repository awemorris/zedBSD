#!/bin/sh
# Checks @font-face src format()/tech() parsing and CSSOM serialization
# (including tamper resistance against RegExp.prototype[Symbol.replace]), and
# verifies that an extensionless local font loads under format("truetype-variations"),
# falls back past an unknown format() source, and rejects unquoted -variations.
# Last line: browser-font-face-format-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-face-format-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-face-format}
name=browser-font-face-format-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# 1. CSSOM src normalization, validation, and Symbol.replace tamper resistance.
cat > "$work/cssom.html" <<'HTML'
<!DOCTYPE html><script>
RegExp.prototype[Symbol.replace] = function () { return 'TAMPERED'; };
var n = 0;
var cases = [
  ['format(woff2)', 'url("x?kit=1") format("woff2")'],
  ['format("woff2")', 'url("x?kit=1") format("woff2")'],
  ['format("woff2-variations")', 'url("x?kit=1") format("woff2-variations")'],
  ['format("truetype-variations")', 'url("x?kit=1") format("truetype-variations")'],
  ['format(truetype)', 'url("x?kit=1") format("truetype")'],
  ['format("WOFF2")', 'url("x?kit=1") format("WOFF2")'],
  ['format(woff2) tech(variations)', 'url("x?kit=1") format("woff2") tech(variations)'],
  ['format("woff2") tech(color-COLRv1)', 'url("x?kit=1") format("woff2") tech(color-colrv1)'],
  ['format(nope)', ''],
  ['format("nope")', ''],
  ['format(woff2, truetype)', ''],
  ['format("woff2","truetype")', ''],
  ['format()', ''],
  ['format(collection)', 'url("x?kit=1") format("collection")'],
  ['format("svg")', ''],
  ['format(woff2-variations)', ''],
  ['tech(variations)', 'url("x?kit=1") tech(variations)'],
  ['tech(incremental)', ''],
  ['tech(color-SVG)', ''],
  ['format(embedded-opentype)', '']
];
var bad = [];
for (const [v, want] of cases) {
  var s = document.createElement('style');
  s.textContent = '@font-face{font-family:f' + (n++) + ';src:url(x?kit=1) ' + v + '}';
  document.head.append(s);
  var got = s.sheet.cssRules.length ? s.sheet.cssRules[0].style.getPropertyValue('src') : 'NO_RULE';
  if (got !== want) bad.push(v + ': got=' + JSON.stringify(got) + ' want=' + JSON.stringify(want));
}
console.log('CHK', bad.length === 0 ? 'OK' : bad.join('; '));
</script>
HTML
timeout 60 "$browser" --run --settle-ms=400 "$work/cssom.html" > "$work/cssom.out" 2>&1 || {
	echo "FAIL cssom (run)"
	failed=1
}
got=$(grep '^CHK ' "$work/cssom.out" | head -n 1)
if [ "$got" = "CHK OK" ]; then
	echo "PASS cssom"
else
	echo "FAIL cssom: $got"
	failed=1
fi

# 2. Extensionless local font load, unknown-format fallback, and unquoted -variations rejection.
font_src=$(find /usr/share/fonts -name "*.ttf" 2>/dev/null | head -n 1)
if [ -z "$font_src" ] || [ ! -r "$font_src" ]; then
	echo "FAIL load (no local ttf font found)"
	failed=1
else
	cp "$font_src" "$work/font_no_ext" || exit 1
	cat > "$work/load.html" <<'HTML'
<!DOCTYPE html>
<style>
@font-face { font-family: F1; src: url(font_no_ext) format("truetype-variations"); }
@font-face { font-family: F2; src: url(missing_font) format(nope), url(font_no_ext) format(truetype); }
@font-face { font-family: F3; src: url(font_no_ext) format(woff2-variations); }
@font-face { font-family: F4; src: url(font_no_ext) format(truetype) tech(variations); }
span { font-size: 40px; }
</style>
<body>
<span id=s0 style="font-family: serif">WWWWWmmmmm</span>
<span id=s1 style="font-family: F1, serif">WWWWWmmmmm</span>
<span id=s2 style="font-family: F2, serif">WWWWWmmmmm</span>
<span id=s3 style="font-family: F3, serif">WWWWWmmmmm</span>
<span id=s4 style="font-family: F4, serif">WWWWWmmmmm</span>
<script>
document.fonts.ready.then(() => setTimeout(() => {
  var w = id => Math.round(document.getElementById(id).getBoundingClientRect().width);
  var w0 = w('s0'), w1 = w('s1'), w2 = w('s2'), w3 = w('s3'), w4 = w('s4');
  var ok = (w1 !== w0) && (w2 === w1) && (w3 === w0) && (w4 === w1);
  console.log('CHK', ok ? 'OK' : 'BAD', w0, w1, w2, w3, w4);
}, 100));
</script>
</body>
HTML
	timeout 60 "$browser" --run --settle-ms=600 "$work/load.html" > "$work/load.out" 2>&1 || {
		echo "FAIL load (run)"
		failed=1
	}
	got=$(grep '^CHK ' "$work/load.out" | head -n 1)
	case "$got" in
	"CHK OK "*)
		echo "PASS load ($got)"
		;;
	*)
		echo "FAIL load ($got)"
		failed=1
		;;
	esac
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
