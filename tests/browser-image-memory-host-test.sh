#!/bin/sh
# Checks that the pixels of the pictures far from the viewport, or shown no
# more, are let go past a budget, with nothing of it seen by the page: the
# sizes, complete and one load event stay, a canvas and decode() have the pixels
# of one let go, and the picture is drawn again when the page scrolls back.
# The same for pictures a style names, for ones the size of a thumbnail, and for
# every way to show one that was let go (a background, a border, a mask, a list
# marker, content, a cross-fade, a frame, a poster, an object).
# And for pictures that move: one whose plays were over shows its last frame
# again, the others go on moving, and a canvas has the first frame of each.
# Last line: browser-image-memory-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-memory-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-memory}
name=browser-image-memory-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Green pictures of 1500 by 1500 (9 MB of pixels) and of 336 by 188 (252 KB), and a red one as large as the first.
/usr/bin/python3 -I - "$work" <<'GEN' || exit 1
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


for name, width, height, color in (("big", 1500, 1500, b"\0\xc0\0"), ("thumb", 336, 188, b"\0\xc0\0"), ("red", 1500, 1500, b"\xc0\0\0")):
    rows = (b"\0" + color * width) * height
    with open("%s/%s.png" % (sys.argv[1], name), "wb") as out:
        out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        out.write(chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
GEN

# Forty pictures one under the other, scrolled to the end and back.
cat > "$work/scroll.html" <<'PAGE'
<!DOCTYPE html><style>body{margin:0}img{display:block;width:400px;height:400px}</style><div id="h"></div>
<script>
function R(n, v) { console.log('RES ' + n + ' ' + v); }
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
var i, m;
for (i = 0; i < 40; i++) {
	m = new Image();
	m.src = 'big.png?' + i;
	m.told = 0;
	m.addEventListener('load', function () { this.told++; });
	h.append(m);
}
onload = async function () {
	var all = Array.from(document.images), y, c, x;
	var good = function () { return all.filter(function (m) { return m.complete && m.naturalWidth === 1500 && m.told === 1; }).length; };
	for (y = 0; y <= 15400; y += 550) { scrollTo(0, y); await wait(60); }
	R('end', good());
	c = document.createElement('canvas');
	c.width = c.height = 4;
	x = c.getContext('2d');
	x.drawImage(all[0], 0, 0, 4, 4);
	R('draw', x.getImageData(1, 1, 1, 1).data.join());
	await all[1].decode();
	R('decode', good());
	for (y = 15400; y >= 0; y -= 550) { scrollTo(0, y); await wait(60); }
	R('back', scrollY + ' ' + good());
};
</script>
PAGE

# Forty pictures one after the other in one place.
cat > "$work/swap.html" <<'PAGE'
<!DOCTYPE html><div id="h"></div>
<script>
(async function () {
	for (var i = 0; i < 40; i++) {
		h.innerHTML = '<img width="300" src="big.png?s' + i + '">';
		await new Promise(function (r) { h.firstChild.onload = r; });
		await new Promise(function (r) { setTimeout(r, 60); });
	}
	console.log('RES swapped ' + i);
})();
</script>
PAGE

# Thirty times, in one place: two backgrounds of 9 MB and 22 thumbnails.
cat > "$work/style.html" <<'PAGE'
<!DOCTYPE html><style>#h>*{width:160px;height:90px;display:inline-block}</style><div id="h"></div>
<script>
(async function () {
	for (var n = 0; n < 30; n++) {
		h.textContent = '';
		for (var i = 0; i < 24; i++) {
			var e = document.createElement(i < 2 ? 'div' : 'img');
			if (i < 2)
				e.style.background = 'url(big.png?b' + n + '_' + i + ') center/cover';
			else
				e.src = 'thumb.png?' + n + '_' + i;
			h.append(e);
		}
		await new Promise(function (r) { setTimeout(r, 200); });
	}
	console.log('RES styled ' + n);
})();
</script>
PAGE

# Each way to show a picture, then forty others, then the same ones again (or the way the query names alone).
cat > "$work/kinds.html" <<'PAGE'
<!DOCTYPE html><style>body{margin:0}.b{position:absolute;width:100px;height:100px}#z{position:absolute;top:300px}</style><div id="v"></div><div id="z"></div>
<script>
var U = function (n) { return 'url(big.png?k' + n + ')'; };
var K = [
	function (e, n) { e.style.background = U(n) + ' 0 0/100px 100px'; },
	function (e, n) { e.style.cssText += 'box-sizing:border-box;border:20px solid transparent;border-image:' + U(n) + ' 30 fill stretch'; },
	function (e, n) { e.style.background = '#00c000'; e.style.maskImage = U(n); },
	function (e, n) { e.innerHTML = '<ul style="margin:0;padding:0;list-style:inside ' + U(n) + '"><li></li></ul>'; e.style.overflow = 'hidden'; },
	function (e, n) { e.style.content = U(n); },
	function (e, n) { e.style.background = '-webkit-cross-fade(' + U(0) + ',' + U(9) + ',50%)'; },
	function (e, n) { e.innerHTML = '<iframe frameborder=0 width=100 height=100 srcdoc="<body style=&quot;margin:0;background:url(big.png?k' + n + ')&quot;>"></iframe>'; },
	function (e, n) { e.innerHTML = '<div style="font:100px/100px monospace;overflow:hidden;color:transparent;-webkit-background-clip:text;background-image:' + U(n) + '">&#9608;&#9608;</div>'; },
	function (e, n) { e.innerHTML = '<video width=100 height=100 style="object-fit:fill" poster="big.png?k' + n + '"></video>'; },
	function (e, n) { e.style.background = 'linear-gradient(transparent,transparent), ' + U(n); },
	function (e, n) { e.innerHTML = '<object width=100 height=100 data="big.png?k' + n + '"></object>'; },
	function (e, n) { e.innerHTML = '<img width=100 height=100 src="big.png?k' + n + '">'; }
];
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function show(only) {
	K.forEach(function (f, n) {
		if (only !== '' && n !== +only)
			return;
		var e = document.createElement('div');
		e.className = 'b';
		e.style.left = (n % 6) * 110 + 'px';
		e.style.top = (n / 6 | 0) * 110 + 'px';
		f(e, n);
		v.append(e);
	});
}
(async function () {
	show('');
	await wait(1500);
	v.textContent = '';
	for (var i = 0; i < 40; i++) {
		z.innerHTML = '<div style="width:200px;height:200px;background:url(red.png?' + i + ')"></div>';
		await wait(70);
	}
	z.textContent = '';
	await wait(200);
	show(location.search.slice(1));
})();
</script>
PAGE

# Forty pictures of two frames one under the other (the first is played once), scrolled to the end and back.
/usr/bin/python3 -I - "$work" <<'GEN' || exit 1
import sys

from PIL import Image

frames = []
for index in range(2):
    frame = Image.new("P", (1500, 1500), index)
    frame.putpalette([255, 0, 0, 0, 255, 0] + [0] * (254 * 3))
    frames.append(frame)
frames[0].save(sys.argv[1] + "/moving.gif", save_all=True, append_images=frames[1:], duration=300, loop=0, optimize=False)
frames[0].save(sys.argv[1] + "/ends.gif", save_all=True, append_images=frames[1:], duration=300, optimize=False)
GEN
cat > "$work/moving.html" <<'PAGE'
<!DOCTYPE html><style>body{margin:0}img{display:block;width:400px;height:400px}</style><div id="h"></div>
<script>
function R(n, v) { console.log('RES ' + n + ' ' + v); }
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
var i, m;
for (i = 0; i < 40; i++) {
	m = new Image();
	m.src = (i === 0 ? 'ends.gif?' : 'moving.gif?') + i;
	m.told = 0;
	m.addEventListener('load', function () { this.told++; });
	h.append(m);
}
onload = async function () {
	var all = Array.from(document.images), y, c, x;
	var good = function () { return all.filter(function (m) { return m.complete && m.naturalWidth === 1500 && m.told === 1; }).length; };
	await wait(700);
	for (y = 0; y <= 15400; y += 550) { scrollTo(0, y); await wait(60); }
	R('end', good());
	c = document.createElement('canvas');
	c.width = c.height = 4;
	x = c.getContext('2d');
	x.drawImage(all[0], 0, 0, 4, 4);
	R('ended', x.getImageData(1, 1, 1, 1).data.join());
	x.drawImage(all[3], 0, 0, 4, 4);
	R('moving', x.getImageData(1, 1, 1, 1).data.join());
	for (y = 15400; y >= 0; y -= 550) { scrollTo(0, y); await wait(60); }
	await wait(1500);
	R('back', scrollY + ' ' + good());
};
</script>
PAGE
printf 'RES end 40\nRES ended 255,0,0,255\nRES moving 255,0,0,255\nRES back 0 40\n' > "$work/moving.want"
printf 'RES end 40\nRES draw 0,192,0,255\nRES decode 40\nRES back 0 40\n' > "$work/scroll.want"
printf 'RES swapped 40\n' > "$work/swap.want"
printf 'RES styled 30\n' > "$work/style.want"

# A server of the test's own, on a port the system picks.
/usr/bin/python3 -I - "$work" "$work/port" <<'SERVE' 2> /dev/null &
import functools
import http.server
import sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
open(sys.argv[2], "w").write("%d\n" % server.server_address[1])
server.serve_forever()
SERVE
server=$!
trap 'kill $server' EXIT
sleep 1
port=$(cat "$work/port")
result=PASS
for page in scroll swap style; do
	timeout 100 "$browser" --run --threads --stats --settle-ms=9000 --width=800 --height=600 "http://127.0.0.1:$port/$page.html" > "$work/$page.txt" 2>&1
	grep '^RES ' "$work/$page.txt" | diff - "$work/$page.want" || result=FAIL
	bytes=$(tr ' ' '\n' < "$work/$page.txt" | sed -n 's/^mem\.image\.bytes=//p' | tail -1)
	[ "${bytes:-999999999}" -le 100000000 ] || { echo "$page: ${bytes:-no} bytes of pixels, want 100000000 at most"; result=FAIL; }
done

# The first picture is drawn again after the way back.
timeout 100 "$browser" --run --threads --settle-ms=9000 --width=800 --height=600 --output="$work/scroll.ppm" "http://127.0.0.1:$port/scroll.html" > /dev/null 2>&1
got=$(/usr/bin/python3 -I -c 'import sys; d = open(sys.argv[1], "rb").read()[-800 * 600 * 3:]; p = (200 * 800 + 200) * 3; print(*d[p:p + 3])' "$work/scroll.ppm")
[ "$got" = "0 192 0" ] || { echo "the first picture: $got, want 0 192 0"; result=FAIL; }

# The moving pictures: within twice the budget and what the ones on the viewport work with, the first one at its last
# frame again and the second one moving again after the way back.
timeout 100 "$browser" --run --threads --stats --settle-ms=9000 --width=800 --height=600 --output="$work/moving.ppm" "http://127.0.0.1:$port/moving.html" > "$work/moving.txt" 2>&1
grep '^RES ' "$work/moving.txt" | diff - "$work/moving.want" || result=FAIL
bytes=$(tr ' ' '\n' < "$work/moving.txt" | sed -n 's/^mem\.image\.bytes=//p' | tail -1)
[ "${bytes:-999999999}" -le 200000000 ] || { echo "moving: ${bytes:-no} bytes of pixels, want 200000000 at most"; result=FAIL; }
frames=$(tr ' ' '\n' < "$work/moving.txt" | sed -n 's/^image\.frames\.count=//p' | tail -1)
[ "${frames:-0}" -ge 6 ] || { echo "moving: ${frames:-no} frames shown, want 6 at least"; result=FAIL; }
got=$(/usr/bin/python3 -I -c 'import sys; d = open(sys.argv[1], "rb").read()[-800 * 600 * 3:]; p = (200 * 800 + 200) * 3; print(*d[p:p + 3])' "$work/moving.ppm")
[ "$got" = "0 255 0" ] || { echo "the picture whose plays are over: $got, want 0 255 0"; result=FAIL; }

# So is each picture of the ways to show one, and the cross-fade of two let go when it alone is shown.
for only in '' 5; do
	timeout 100 "$browser" --run --threads --settle-ms=9000 --width=800 --height=600 --output="$work/kinds.ppm" "http://127.0.0.1:$port/kinds.html?$only" > /dev/null 2>&1
	got=$(/usr/bin/python3 -I -c 'import sys; d = open(sys.argv[1], "rb").read()[-800 * 600 * 3:]; print(*[n for n in range(12) if sys.argv[2] in ("", str(n)) and d[((n // 6 * 110 + 50) * 800 + n % 6 * 110 + 50) * 3:][:3] != b"\0\xc0\0"])' "$work/kinds.ppm" "$only")
	[ -z "$got" ] || { echo "not drawn again: the ways $got"; result=FAIL; }
done

echo "$name: $result"
[ "$result" = PASS ]
