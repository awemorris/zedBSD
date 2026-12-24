#!/bin/sh
# Checks an element whose content is a picture (content: url()) on the Linux
# host: its box has the picture's size and none of its children, it paints the
# part of a sprite its place shows, and a control keeps what it is.  The same
# for the pictures of ::before and ::after, which stand in a line with their
# text, and for an <img> whose content is a picture, which keeps it after a
# script changed its opacity.
# Last line: browser-content-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-content-image}
name=browser-content-image-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# A sprite of three squares: red, green and blue.
cat > "$work/sprite.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="20" viewBox="0 0 60 20"><path fill="#c00" d="M0 0h20v20H0z"/><path fill="#0a0" d="M20 0h20v20H20z"/><path fill="#00c" d="M40 0h20v20H40z"/></svg>
SVG

# The boxes' sizes.
cat > "$work/size.html" <<'HTML'
<!DOCTYPE html><style>:root{--p:url(sprite.svg)} div,span,p,img,button{display:inline-block;margin:0}</style>
<div id=url style="content:url(sprite.svg)">a<b>b</b></div>
<div id=var style="content:var(--p)">a</div>
<div id=alt style="content:url(sprite.svg) / 'text'">a</div>
<div id=wide style="content:url(sprite.svg);width:120px">a</div>
<div id=missing style="content:url(missing.svg)">a</div>
<div id=out style="content:url(sprite.svg);position:absolute">a</div>
<script>
onload = function () {
	var url = document.getElementById('url'), b = url.firstElementChild, i, e, r, ids = ['url', 'var', 'alt', 'wide', 'missing', 'out'];
	function show(id) { r = document.getElementById(id).getBoundingClientRect(); console.log(id + ' ' + r.width + 'x' + r.height); }
	for (i = 0; i < ids.length; i++) show(ids[i]);
	console.log('child ' + b.getBoundingClientRect().width);
	url.style.content = 'normal';
	console.log('normal child ' + (b.getBoundingClientRect().width > 0));
	url.style.content = 'url(sprite.svg)';
	show('url');
	e = document.createElement('button'); e.textContent = 'a'; document.body.appendChild(e);
	r = e.getBoundingClientRect().width; e.style.content = 'url(sprite.svg)';
	console.log('button kept ' + (e.getBoundingClientRect().width === r));
};
</script>
HTML
cat > "$work/size.want" <<'TEXT'
url 60x20
var 60x20
alt 60x20
wide 120x40
missing 0x0
out 60x20
child 0
normal child true
url 60x20
button kept true
TEXT
timeout 60 "$browser" --run "$work/size.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/size.out"
if diff "$work/size.want" "$work/size.out"; then echo "PASS size"; else echo "FAIL size"; status=1; fi

# What is painted: the middle square alone, in a box that hides the rest.
cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff} .i{position:relative;width:20px;height:20px;overflow:hidden}
.i div{position:absolute;left:-20px;top:0;width:60px;height:20px;content:url(sprite.svg)}</style><div class=i><div>&nbsp;</div></div>
HTML
timeout 60 "$browser" --render --output="$work/paint.ppm" --width=100 --height=40 "$work/paint.html" || status=1
if /usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 100 * 40 * 3:]
at = lambda x, y: tuple(pixels[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3])
sys.exit(0 if at(10, 10) == (0, 170, 0) and at(30, 10) == (255, 255, 255) else 1)
PY
then echo "PASS paint"; else echo "FAIL paint"; status=1; fi

# The sizes of the elements whose ::before or ::after has a picture.  A line of
# font size 0 takes the pictures' height alone, so no font decides it.
cat > "$work/pseudo.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}.p{display:inline-block;margin:0;font:0/0 monospace}
.t{font:16px/20px monospace}
#one::before{content:url(sprite.svg)}
#after::after{content:url(sprite.svg)}
#two::before{content:url(sprite.svg) url(sprite.svg)}
#mixed::before{content:"a" url(sprite.svg) "b"}
#none::before{content:url(missing.svg)}
#block::before{content:url(sprite.svg);display:block;width:120px;height:50px}
#away::before{content:url(sprite.svg);position:absolute}
#zoom{zoom:2}#zoom::before{content:url(sprite.svg)}
#alt::before{content:url(sprite.svg) / "text"}
</style>
<div class=p id=one></div><br><div class=p id=after></div><br><div class=p id=two></div><br><div class="p t" id=mixed></div><br>
<span class=t id=ref>ab</span><br><div class="p t" id=none></div><br><div class=p id=block></div><br><div class=p id=away></div><br>
<div class=p id=zoom></div><br><div class=p id=alt></div>
<script>
onload = function () {
	var i, r, ids = ['one', 'after', 'two', 'none', 'block', 'away', 'zoom', 'alt'];
	for (i = 0; i < ids.length; i++) {
		r = document.getElementById(ids[i]).getBoundingClientRect();
		console.log(ids[i] + ' ' + r.width + 'x' + r.height);
	}
	r = document.getElementById('mixed').getBoundingClientRect().width - document.getElementById('ref').getBoundingClientRect().width;
	console.log('mixed ' + Math.round(r));
	console.log('hit ' + document.elementFromPoint(10, 10).id);
};
</script>
HTML
cat > "$work/pseudo.want" <<'TEXT'
one 60x20
after 60x20
two 120x20
none 0x20
block 120x50
away 0x0
zoom 120x40
alt 60x20
mixed 60
hit one
TEXT
timeout 60 "$browser" --run "$work/pseudo.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/pseudo.out"
if diff "$work/pseudo.want" "$work/pseudo.out"; then echo "PASS pseudo size"; else echo "FAIL pseudo size"; status=1; fi

# What the pseudo-elements paint: the whole picture, a clipped one, and the
# middle square of a sprite placed to the left of its box.
cat > "$work/pseudo-paint.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff;font:0/0 monospace}div{position:absolute;left:0}
#whole{top:0}#whole::before{content:url(sprite.svg)}
#cut{top:30px}#cut::before{content:url(sprite.svg);display:inline-block;width:20px;height:20px;overflow:hidden}
#middle{top:60px;width:20px;height:20px;overflow:hidden}
#middle::before{content:url(sprite.svg);position:absolute;left:-20px;top:0}</style>
<div id=whole></div><div id=cut></div><div id=middle></div>
HTML
timeout 60 "$browser" --render --output="$work/pseudo-paint.ppm" --width=100 --height=100 "$work/pseudo-paint.html" || status=1
if /usr/bin/python3 -I - "$work/pseudo-paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 100 * 100 * 3:]
at = lambda x, y: tuple(pixels[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3])
red, green, blue, white = (204, 0, 0), (0, 170, 0), (0, 0, 204), (255, 255, 255)
want = {(10, 10): red, (30, 10): green, (50, 10): blue, (70, 10): white,
        (10, 40): red, (30, 40): white,
        (10, 70): green, (30, 70): white}
bad = [(p, at(*p)) for p, colour in want.items() if at(*p) != colour]
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
then echo "PASS pseudo paint"; else echo "FAIL pseudo paint"; status=1; fi

# An <img> shows the picture of its content in place of its own, with a source,
# without one, or with one that cannot be had.
cat > "$work/img.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff;font:0/0 monospace}img{position:absolute;left:0;content:url(sprite.svg);opacity:.9}</style>
<img id=nosrc style="top:0"><img id=broken src=missing.png style="top:30px">
<script>
onload = function () {
	var i, r, ids = ['nosrc', 'broken'];
	for (i = 0; i < ids.length; i++) {
		r = document.getElementById(ids[i]).getBoundingClientRect();
		console.log(ids[i] + ' ' + r.width + 'x' + r.height);
	}
	document.getElementById('nosrc').style.opacity = '0.5';
};
</script>
HTML
cat > "$work/img.want" <<'TEXT'
nosrc 60x20
broken 60x20
TEXT
timeout 60 "$browser" --run "$work/img.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/img.out"
if diff "$work/img.want" "$work/img.out"; then echo "PASS img size"; else echo "FAIL img size"; status=1; fi

# The first picture is painted at half its opacity after the script (a change of
# painting only, which the tree that stands takes), the other at nine tenths.
timeout 60 "$browser" --render --output="$work/img.ppm" --width=100 --height=60 "$work/img.html" > "$work/img.render" 2>&1 || status=1
if /usr/bin/python3 -I - "$work/img.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 100 * 60 * 3:]
at = lambda x, y: tuple(pixels[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3])
want = {(10, 10): (230, 128, 128), (10, 40): (209, 26, 26)}
bad = [(p, at(*p)) for p, colour in want.items() if max(abs(a - b) for a, b in zip(at(*p), colour)) > 2]
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
then echo "PASS img paint"; else echo "FAIL img paint"; status=1; fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
