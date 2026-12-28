#!/bin/sh
# Checks <input type="image"> on the Linux host: its box is its picture's, as
# an <img> of the same attributes and style is, it follows a change of its
# source and of its type, it paints the picture without a button's frame, and
# one whose picture cannot be had keeps a label.
# Last line: browser-image-button-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-button-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-button}
name=browser-image-button-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# A picture with a size, and one with a ratio alone.
cat > "$work/size.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20"><path fill="#00c" d="M0 0h40v20H0z"/></svg>
SVG
cat > "$work/ratio.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 10"><path fill="#0a0" d="M0 0h10v10H0z"/></svg>
SVG

# The sizes, each beside those of an <img> of the same attributes.
cat > "$work/size.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}div{width:200px}</style><div id=root></div>
<iframe id=frame srcdoc="<!DOCTYPE html><input type=image id=in src=size.svg>"></iframe>
<script>
var cases = [
	['plain', 'src=size.svg'], ['upper', 'TYPE=IMAGE src=size.svg'],
	['both', 'src=size.svg width=30 height=30'], ['width', 'src=size.svg width=80'],
	['height', 'src=size.svg height=10'], ['percent', 'src=size.svg width=50%'],
	['css-width', 'src=size.svg style="width:100%"'], ['css-max', 'src=size.svg style="max-width:10px"'],
	['border', 'src=size.svg style="border:3px solid;padding:2px"'],
	['block', 'src=size.svg style="display:block"'], ['absolute', 'src=size.svg style="position:absolute"'],
	['ratio', 'src=ratio.svg'], ['ratio-width', 'src=ratio.svg width=50'],
	['missing-both', 'src=missing.svg width=90 height=45']
];
function size(e) { var r = e.getBoundingClientRect(); return r.width + 'x' + r.height; }
document.getElementById('root').innerHTML = cases.map(function (c) {
	return '<div><input type=image id="' + c[0] + '" ' + c[1] + '></div><div><img id="' + c[0] + '-img" ' + c[1] + '></div>';
}).join('');
onload = function () {
	var e, s;
	cases.forEach(function (c) {
		var input = size(document.getElementById(c[0])), image = size(document.getElementById(c[0] + '-img'));
		console.log(c[0] + ' ' + input + (input === image ? '' : ' img ' + image));
	});
	console.log('frame ' + size(document.getElementById('frame').contentDocument.getElementById('in')));
	e = document.getElementById('plain');
	s = getComputedStyle(e);
	console.log('style ' + s.borderTopWidth + ' ' + s.paddingLeft + ' ' + s.backgroundColor);
	e.src = 'missing.svg';
	setTimeout(function () {
		s = e.getBoundingClientRect();
		console.log('missing label ' + (s.width > 0 && s.height > 0 && size(e) !== '40x20'));
		e.src = 'ratio.svg'; e.width = 30;
		setTimeout(function () {
			console.log('changed ' + size(e));
			e.type = 'submit';
			console.log('submit ' + (size(e) !== '30x30'));
			e.type = 'image';
			setTimeout(function () { console.log('image ' + size(e)); }, 100);
		}, 100);
	}, 100);
};
</script>
HTML
cat > "$work/size.want" <<'TEXT'
plain 40x20
upper 40x20
both 30x30
width 80x40
height 20x10
percent 100x50
css-width 200x100
css-max 10x5
border 50x30
block 40x20
absolute 40x20
ratio 200x200
ratio-width 50x50
missing-both 90x45
frame 40x20
style 0px 0px rgba(0, 0, 0, 0)
missing label true
changed 30x30
submit true
image 30x30
TEXT
timeout 60 "$browser" --run "$work/size.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/size.out"
if diff "$work/size.want" "$work/size.out"; then echo "PASS size"; else echo "FAIL size"; status=1; fi

# What is painted: the whole picture and nothing around it, and one fitted into a taller box.
cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff}input{position:absolute;left:0}</style>
<input type=image src=size.svg style="top:0"><input type=image src=size.svg style="top:30px;height:40px;width:40px;object-fit:contain">
HTML
timeout 60 "$browser" --render --output="$work/paint.ppm" --width=100 --height=80 "$work/paint.html" || status=1
if /usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 100 * 80 * 3:]
at = lambda x, y: tuple(pixels[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3])
blue, white = (0, 0, 204), (255, 255, 255)
want = {(1, 1): blue, (20, 10): blue, (38, 18): blue, (42, 10): white, (20, 22): white,
        (20, 34): white, (20, 50): blue, (20, 66): white}
bad = [(p, at(*p)) for p, colour in want.items() if at(*p) != colour]
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
then echo "PASS paint"; else echo "FAIL paint"; status=1; fi

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
