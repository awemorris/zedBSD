#!/bin/sh
# Checks that the pixels of the pictures far from the viewport, or shown no
# more, are let go past a budget, with nothing of it seen by the page: the
# sizes, complete and one load event stay, a canvas and decode() have the pixels
# of one let go, and the picture is drawn again when the page scrolls back.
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

# A green picture of 1500 by 1500 (9 MB of pixels).
/usr/bin/python3 -I - "$work/big.png" <<'GEN' || exit 1
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


rows = (b"\0" + b"\0\xc0\0" * 1500) * 1500
with open(sys.argv[1], "wb") as out:
    out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1500, 1500, 8, 2, 0, 0, 0)))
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
printf 'RES end 40\nRES draw 0,192,0,255\nRES decode 40\nRES back 0 40\n' > "$work/scroll.want"
printf 'RES swapped 40\n' > "$work/swap.want"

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
for page in scroll swap; do
	timeout 100 "$browser" --run --threads --stats --settle-ms=9000 --width=800 --height=600 "http://127.0.0.1:$port/$page.html" > "$work/$page.txt" 2>&1
	grep '^RES ' "$work/$page.txt" | diff - "$work/$page.want" || result=FAIL
	bytes=$(tr ' ' '\n' < "$work/$page.txt" | sed -n 's/^mem\.image\.bytes=//p' | tail -1)
	[ "${bytes:-999999999}" -le 100000000 ] || { echo "$page: ${bytes:-no} bytes of pixels, want 100000000 at most"; result=FAIL; }
done

# The first picture is drawn again after the way back.
timeout 100 "$browser" --run --threads --settle-ms=9000 --width=800 --height=600 --output="$work/scroll.ppm" "http://127.0.0.1:$port/scroll.html" > /dev/null 2>&1
got=$(/usr/bin/python3 -I -c 'import sys; d = open(sys.argv[1], "rb").read()[-800 * 600 * 3:]; p = (200 * 800 + 200) * 3; print(*d[p:p + 3])' "$work/scroll.ppm")
[ "$got" = "0 192 0" ] || { echo "the first picture: $got, want 0 192 0"; result=FAIL; }

echo "$name: $result"
[ "$result" = PASS ]
