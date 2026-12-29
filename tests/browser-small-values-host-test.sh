#!/bin/sh
# Checks small CSS and XML values: XHTML's named references, the width of a
# column, the values and the drawing of border-image, and local() in the src of
# @font-face.  On the Linux host, no other site.
# Last line: browser-small-values-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-small-values-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-small-values}
[ -x "$browser" ] || { echo "browser-small-values-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

# XHTML 1.1 declares the HTML names.
cat > "$work/names.xhtml" <<'PAGE'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.1//EN" "http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd">
<html xmlns="http://www.w3.org/1999/xhtml"><head><title>t</title></head><body>
<p id="p" title="x&eacute;">a&nbsp;&copy;&hearts;&NotEqualTilde;&amp;b</p>
<script>
var t = document.getElementById('p'), s = t.textContent, codes = [];
for (var i = 0; i &lt; s.length; i++)
	codes.push(s.charCodeAt(i).toString(16));
console.log('XH ' + codes.join(' ') + ' ' + t.title.charCodeAt(1).toString(16));
</script>
</body></html>
PAGE

cat > "$work/values.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><body><table style="table-layout:fixed;width:auto;border-spacing:0">
<colgroup width="33"></colgroup><col width="27"><tr><td id="g" style="padding:0"></td><td id="c" style="padding:0"></td></tr></table>
<div id="t"></div><script>
console.log('CO ' + document.getElementById('g').offsetWidth + ' ' + document.getElementById('c').offsetWidth);

var e = document.getElementById('t'), s = e.style;
function one(p, v) {
	s.cssText = '';
	s[p] = v;
	return s[p] + '/' + getComputedStyle(e)[p];
}
console.log('BI slice ' + one('borderImageSlice', 'fill 1 2% 3 4%'));
console.log('BI slice ' + one('borderImageSlice', '1 1 1 1'));
console.log('BI slice ' + one('borderImageSlice', 'calc(50% + 10%) fill'));
console.log('BI outset ' + one('borderImageOutset', '1px 2px 1px 2px'));
console.log('BI width ' + one('borderImageWidth', 'auto auto auto auto'));
console.log('BI repeat ' + one('borderImageRepeat', 'space space'));
console.log('BI repeat ' + one('borderImageRepeat', 'stretch repeat'));

function parts() {
	return [s.borderImageSource, s.borderImageSlice, s.borderImageWidth, s.borderImageOutset, s.borderImageRepeat].join('|');
}
s.cssText = '';
s.borderImage = 'url("a.png") 1 fill / 2px / 3 round';
console.log('SH ' + parts());
s.borderImageSlice = '2';
console.log('SH ' + s.borderImage + ' & ' + parts());
s.cssText = '';
s.borderImage = 'none';
console.log('SH ' + s.borderImage + ' & ' + parts());
s.cssText = '';
s.borderImage = 'url("a.png") 100% / / 2px stretch';
console.log('SH ' + s.borderImage);

var f = document.createElement('style');
f.textContent = '@font-face { font-family: a; src: local(x); }';
document.head.appendChild(f);
var r = f.sheet.cssRules[0];
['local(inherit)', 'local( )', 'local("")', 'local(a b)', 'local(1)', 'local(url)', 'local(a, b)', 'local("a" b)',
    'local(INITIAL)', 'local(default)', 'local(serif)', 'local(1), local(a\\ b)'].forEach(function (v) {
	r.style.cssText = '';
	r.style.setProperty('src', v);
	console.log('FF ' + v + ' => ' + r.style.getPropertyValue('src'));
});
</script>
PAGE

# A 10 pixel picture, red left and blue right, tiled in the middle at its own size.
cat > "$work/draw.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:white">
<div style="width:40px;height:40px;border:0 solid;border-image:url('data:image/svg+xml,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22 width=%2210%22 height=%2210%22%3E%3Crect width=%225%22 height=%2210%22 fill=%22red%22/%3E%3Crect x=%225%22 width=%225%22 height=%2210%22 fill=%22blue%22/%3E%3C/svg%3E') 0 fill repeat"></div>
PAGE

: > "$work/got"
timeout 60 "$browser" --run --width=800 --height=600 "file://$work/names.xhtml" > "$work/names.out" 2>&1
grep -o 'XH .*' "$work/names.out" >> "$work/got"
timeout 60 "$browser" --run --width=800 --height=600 "file://$work/values.html" > "$work/values.out" 2>&1
grep -o '\(CO\|BI\|SH\|FF\) .*' "$work/values.out" >> "$work/got"
timeout 60 "$browser" --render --width=100 --height=60 --output="$work/draw.ppm" "file://$work/draw.html" > "$work/draw.out" 2>&1
/usr/bin/python3 -I - "$work/draw.ppm" >> "$work/got" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
fields = data.split(b"\n", 3)
width = int(fields[1].split()[0])
pixels = fields[3]
def at(x, y):
    i = (y * width + x) * 3
    r, g, b = pixels[i], pixels[i + 1], pixels[i + 2]
    return "red" if r > 200 and b < 60 else "blue" if b > 200 and r < 60 else "other"
print("PX " + " ".join(at(x, 20) for x in (6, 11, 16, 26)))
PY
cat > "$work/expected" <<'WANT'
XH 61 a0 a9 2665 2242 338 26 62 e9
CO 33 27
BI slice 1 2% 3 4% fill/1 2% 3 4% fill
BI slice 1/1
BI slice calc(60%) fill/60% fill
BI outset 1px 2px/1px 2px
BI width auto/auto
BI repeat space/space
BI repeat stretch repeat/stretch repeat
SH url("a.png")|1 fill|2px|3|round
SH url("a.png") 2 / 2px / 3 round & url("a.png")|2|2px|3|round
SH none & none|100%|1|0|stretch
SH url("a.png") 100% / / 2px
FF local(inherit) => 
FF local( ) => 
FF local("") => local("")
FF local(a b) => local("a b")
FF local(1) => 
FF local(url) => local("url")
FF local(a, b) => 
FF local("a" b) => 
FF local(INITIAL) => 
FF local(default) => 
FF local(serif) => local("serif")
FF local(1), local(a\ b) => local("a\ b")
PX red blue red red
WANT
if diff "$work/expected" "$work/got"; then
	echo "browser-small-values-host-test: PASS"
	exit 0
fi
echo "browser-small-values-host-test: FAIL"
exit 1
