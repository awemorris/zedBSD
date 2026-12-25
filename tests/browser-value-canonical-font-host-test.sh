#!/bin/sh
# Checks canonical specified serialization of animation-timing-function steps(),
# rotate axis shorthands, and font-family quoting/escaping, plus computed font shorthand
# per CSSOM section 6.7.2, CSS Easing 1, CSS Transforms 2, and CSS Fonts 4.
# Also verifies unchanged controls and post-render dynamic mutation.
# Last line: browser-value-canonical-font-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-value-canonical-font-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-value-canonical-font.XXXXXX")}
name=browser-value-canonical-font-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<script>
var d = document.getElementById('box');
function check(prop, val) {
	d.style.cssText = '';
	d.style.setProperty(prop, val);
	var spec = d.style.getPropertyValue(prop);
	var comp = getComputedStyle(d).getPropertyValue(prop);
	var rt = 'SKIP';
	if (spec) {
		d.style.cssText = '';
		d.style.setProperty(prop, spec);
		rt = (d.style.getPropertyValue(prop) === spec && getComputedStyle(d).getPropertyValue(prop) === comp) ? 'OK' : 'MISMATCH';
	}
	console.log('CHK', prop, val, '[' + spec + ']', '[' + comp + ']', rt);
}
function checkFontSub(subProp, subVal) {
	d.style.cssText = 'font: 12px a;';
	d.style.setProperty(subProp, subVal);
	console.log('FSUB', subProp, subVal, '[' + getComputedStyle(d).getPropertyValue('font') + ']');
}
['steps(2, end)', 'steps(2, jump-end)', 'steps(2, start)', 'steps(2)', 'cubic-bezier(0.25, 0.1, 0.25, 1)'].forEach(function (v) {
	check('animation-timing-function', v);
});
['12px/normal a', 'normal 12px a', 'normal normal 12px/1 a', 'italic 700 12px/1.5 a', 'small-caps 12px a', 'italic small-caps 700 12px/1.5 a', 'condensed 12px a', 'ultra-condensed 12px a', 'expanded 12px a'].forEach(function (v) {
	check('font', v);
});
[
	['font-stretch', 'condensed'],
	['font-stretch', '75%'],
	['font-stretch', '90%'],
	['font-stretch', '100%'],
	['font-kerning', 'none'],
	['font-kerning', 'auto'],
	['font-variant-caps', 'small-caps'],
	['font-variant-caps', 'all-small-caps'],
	['font-variant-position', 'sub'],
	['font-variant-ligatures', 'none'],
	['font-variant-numeric', 'lining-nums'],
	['font-variant-east-asian', 'full-width'],
	['font-optical-sizing', 'none'],
	['font-variation-settings', '"wght" 500'],
	['font-feature-settings', '"liga" 0'],
	['font-size-adjust', '0.5'],
].forEach(function (p) {
	checkFontSub(p[0], p[1]);
});
['1 0 0 10deg', '0 1 0 10deg', '0 0 1 10deg', 'z 10deg', 'x 10deg', '1 1 0 10deg', '0 0 0 10deg', '2 0 0 10deg', '0 3 0 10deg', '0 0 4 10deg', '-1 0 0 10deg', '-1 0 0 -10deg', '0 -1 0 10deg', '0 0 -1 10deg'].forEach(function (v) {
	check('rotate', v);
});
['Mono Space', '\\6donospace', '"serif"', 'a, B c , sans-serif', '"Mono Space"', '-a b', '"x\\a y"', '"a\\d b"', '"a\\"b\\\\c"', '\\31 23', '-\\31 23', '--foo', 'a\\!b', '_foo', 'foo123', '-foo'].forEach(function (v) {
	check('font-family', v);
});
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="font: 12px a">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.rotate = '1 0 0 45deg';
	d.style.fontFamily = 'Mono Space';
	console.log('DYN', '[' + d.style.rotate + ']', '[' + d.style.fontFamily + ']', '[' + getComputedStyle(d).font + ']');
}, 300);
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run test)"
	exit 1
}
timeout 30 "$browser" --run --settle-ms=800 "$work/dyn.html" > "$work/dyn.out" 2>&1 || {
	echo "$name: FAIL (run dyn)"
	exit 1
}

/usr/bin/python3 - "$work/test.out" "$work/dyn.out" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

got = lines(sys.argv[1], 'CHK ')
want = [
	'CHK animation-timing-function steps(2, end) [steps(2)] [steps(2)] OK',
	'CHK animation-timing-function steps(2, jump-end) [steps(2)] [steps(2)] OK',
	'CHK animation-timing-function steps(2, start) [steps(2, start)] [steps(2, start)] OK',
	'CHK animation-timing-function steps(2) [steps(2)] [steps(2)] OK',
	'CHK animation-timing-function cubic-bezier(0.25, 0.1, 0.25, 1) [cubic-bezier(0.25, 0.1, 0.25, 1)] [cubic-bezier(0.25, 0.1, 0.25, 1)] OK',
	'CHK font 12px/normal a [12px a] [12px a] OK',
	'CHK font normal 12px a [12px a] [12px a] OK',
	'CHK font normal normal 12px/1 a [12px / 1 a] [12px / 12px a] OK',
	'CHK font italic 700 12px/1.5 a [italic 700 12px / 1.5 a] [italic 700 12px / 18px a] OK',
	'CHK font small-caps 12px a [small-caps 12px a] [small-caps 12px a] OK',
	'CHK font italic small-caps 700 12px/1.5 a [italic small-caps 700 12px / 1.5 a] [italic small-caps 700 12px / 18px a] OK',
	'CHK font condensed 12px a [condensed 12px a] [condensed 12px a] OK',
	'CHK font ultra-condensed 12px a [ultra-condensed 12px a] [ultra-condensed 12px a] OK',
	'CHK font expanded 12px a [expanded 12px a] [expanded 12px a] OK',
	'CHK rotate 1 0 0 10deg [x 10deg] [x 10deg] OK',
	'CHK rotate 0 1 0 10deg [y 10deg] [y 10deg] OK',
	'CHK rotate 0 0 1 10deg [10deg] [10deg] OK',
	'CHK rotate z 10deg [10deg] [10deg] OK',
	'CHK rotate x 10deg [x 10deg] [x 10deg] OK',
	'CHK rotate 1 1 0 10deg [1 1 0 10deg] [1 1 0 10deg] OK',
	'CHK rotate 0 0 0 10deg [0 0 0 10deg] [0 0 0 10deg] OK',
	'CHK rotate 2 0 0 10deg [x 10deg] [x 10deg] OK',
	'CHK rotate 0 3 0 10deg [y 10deg] [y 10deg] OK',
	'CHK rotate 0 0 4 10deg [10deg] [10deg] OK',
	'CHK rotate -1 0 0 10deg [x -10deg] [x -10deg] OK',
	'CHK rotate -1 0 0 -10deg [x 10deg] [x 10deg] OK',
	'CHK rotate 0 -1 0 10deg [y -10deg] [y -10deg] OK',
	'CHK rotate 0 0 -1 10deg [-10deg] [-10deg] OK',
	'CHK font-family Mono Space ["Mono Space"] ["Mono Space"] OK',
	'CHK font-family \\6donospace [monospace] [monospace] OK',
	'CHK font-family "serif" ["serif"] ["serif"] OK',
	'CHK font-family a, B c , sans-serif [a, "B c", sans-serif] [a, "B c", sans-serif] OK',
	'CHK font-family "Mono Space" ["Mono Space"] ["Mono Space"] OK',
	'CHK font-family -a b ["-a b"] ["-a b"] OK',
	'CHK font-family "x\\a y" ["x\\a y"] ["x\\a y"] OK',
	'CHK font-family "a\\d b" ["a\\d b"] ["a\\d b"] OK',
	'CHK font-family "a\\"b\\\\c" ["a\\"b\\\\c"] ["a\\"b\\\\c"] OK',
	'CHK font-family \\31 23 ["123"] ["123"] OK',
	'CHK font-family -\\31 23 ["-123"] ["-123"] OK',
	'CHK font-family --foo ["--foo"] ["--foo"] OK',
	'CHK font-family a\\!b ["a!b"] ["a!b"] OK',
	'CHK font-family _foo [_foo] [_foo] OK',
	'CHK font-family foo123 [foo123] [foo123] OK',
	'CHK font-family -foo [-foo] [-foo] OK',
]
fsub = lines(sys.argv[1], 'FSUB ')
want_fsub = [
	'FSUB font-stretch condensed [condensed 12px a]',
	'FSUB font-stretch 75% [condensed 12px a]',
	'FSUB font-stretch 90% []',
	'FSUB font-stretch 100% [12px a]',
	'FSUB font-kerning none []',
	'FSUB font-kerning auto [12px a]',
	'FSUB font-variant-caps small-caps [small-caps 12px a]',
	'FSUB font-variant-caps all-small-caps []',
	'FSUB font-variant-position sub []',
	'FSUB font-variant-ligatures none []',
	'FSUB font-variant-numeric lining-nums []',
	'FSUB font-variant-east-asian full-width []',
	'FSUB font-optical-sizing none []',
	'FSUB font-variation-settings "wght" 500 []',
	'FSUB font-feature-settings "liga" 0 []',
	'FSUB font-size-adjust 0.5 []',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [x 45deg] ["Mono Space"] [12px "Mono Space"]']

ok = True
if got != want:
	ok = False
	for a, b in zip(got, want):
		if a != b:
			print('MISMATCH got:', a, '| want:', b)
	if len(got) != len(want):
		print('COUNT got:', len(got), 'want:', len(want))
if fsub != want_fsub:
	ok = False
	for a, b in zip(fsub, want_fsub):
		if a != b:
			print('FSUB got:', a, '| want:', b)
	if len(fsub) != len(want_fsub):
		print('FSUB COUNT got:', len(fsub), 'want:', len(want_fsub))
if dyn != want_dyn:
	ok = False
	print('DYN got:', dyn, '| want:', want_dyn)
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
