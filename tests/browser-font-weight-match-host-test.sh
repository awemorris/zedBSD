#!/bin/sh
# Checks which face of a web font's family a weight takes (text_weight_distance
# of text/font.c) on the Linux host: from 400 to 500 the heavier faces up to
# 500 come first, below 400 the lighter faces, past 500 the heavier ones.
# Last line: browser-font-weight-match-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-weight-match-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-weight-match}
[ -x "$browser" ] || { echo "browser-font-weight-match-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Three fonts of other widths stand for the three weights of a family.
cp userland/desktop/fonts/mahora/Mahora-Regular.ttf "$work/a.ttf" || exit 1
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$work/b.ttf" || exit 1
cp userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf "$work/c.ttf" || exit 1

# The page: a family without 400, one without 400 and 500, and the faces alone, whose widths name them.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>weights</title>
<style>
@font-face { font-family: Three; font-weight: 300; src: url(a.ttf); }
@font-face { font-family: Three; font-weight: 500; src: url(b.ttf); }
@font-face { font-family: Three; font-weight: 700; src: url(c.ttf); }
@font-face { font-family: Two; font-weight: 300; src: url(a.ttf); }
@font-face { font-family: Two; font-weight: 700; src: url(c.ttf); }
@font-face { font-family: F300; src: url(a.ttf); }
@font-face { font-family: F500; src: url(b.ttf); }
@font-face { font-family: F700; src: url(c.ttf); }
span { font-size: 40px; white-space: nowrap; }
</style>
<script>
var names = ['F300', 'F500', 'F700'];
var weights = [200, 350, 400, 450, 500, 550, 600, 900];
var spans = {};
function add(family, weight) {
	var span = document.createElement('span');
	span.textContent = 'Hamburg illiWm';
	span.style.fontFamily = family;
	span.style.fontWeight = weight;
	document.body.appendChild(document.createElement('div')).appendChild(span);
	spans[family + weight] = span;
}
function width(key) {
	return spans[key].getBoundingClientRect().width;
}
function face(key) {
	return names.filter(function (name) { return Math.abs(width(name + 400) - width(key)) < 0.1; }).join('|');
}
onload = function () {
	names.forEach(function (name) { add(name, 400); });
	['Three', 'Two'].forEach(function (family) {
		weights.forEach(function (weight) { add(family, weight); });
	});
	document.body.offsetHeight;
	setTimeout(function () {
		['Three', 'Two'].forEach(function (family) {
			console.log('FACES ' + family + ' ' + weights.map(function (weight) { return face(family + weight); }).join(' '));
		});
	}, 1000);
};
</script>
<body></body>
PAGE

# The faces taken, against the ones CSS takes.
timeout 60 "$browser" --run --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'FACES .*' "$work/out" > "$work/taken"
printf 'FACES %s\n' 'Three F300 F300 F500 F500 F500 F700 F700 F700' 'Two F300 F300 F300 F300 F300 F700 F700 F700' > "$work/expected"
if diff "$work/expected" "$work/taken"; then
	echo "browser-font-weight-match-host-test: PASS"
	exit 0
fi
echo "browser-font-weight-match-host-test: FAIL"
exit 1
