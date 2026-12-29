#!/bin/sh
# Checks a video's poster: its size and picture before the video plays, also
# with the media's size known; that a play, a seek and a removed attribute end
# it; that a poster that cannot be had leaves the default size; and that a click
# on the controls plays a video that has loaded nothing.
# Last line: browser-video-poster-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-video-poster-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-video-poster}
name=browser-video-poster-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
command -v ffmpeg > /dev/null || { echo "$name: FAIL (ffmpeg)"; exit 1; }
mkdir -p "$work" || exit 1

# Two seconds of a white video of 320 by 240, and a red poster of 160 by 90.
ffmpeg -v error -y -f lavfi -i color=white:size=320x240:rate=10 -t 2 -pix_fmt yuv420p -c:v libx264 "$work/v.mp4" < /dev/null || exit 1
/usr/bin/python3 -I - "$work/post.png" <<'GEN' || exit 1
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


rows = (b"\0" + b"\xff\0\0" * 160) * 90
with open(sys.argv[1], "wb") as out:
    out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 160, 90, 8, 2, 0, 0, 0)))
    out.write(chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
GEN

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><style>body{margin:0;background:#0000ff}video{vertical-align:top}</style>
<video id="b" poster="post.png" src="v.mp4?b" preload="none" controls></video><video id="c" poster="post.png" src="v.mp4" preload="metadata"></video><br>
<video id="d" poster="post.png" src="v.mp4" muted autoplay width="200"></video><video id="g" poster="post.png" src="v.mp4" width="100"></video><br>
<video id="a" poster="post.png"></video><video id="f" poster="nope.png"></video>
<script>
function sizes(when) {
	for (var id of 'abcdfg') {
		var v = document.getElementById(id);
		console.log('RES ' + when + ' ' + id + ' ' + v.offsetWidth + 'x' + v.offsetHeight + ' ' + v.videoWidth);
	}
}
b.addEventListener('play', function () { console.log('RES played'); });
onload = function () {
	setTimeout(function () { sizes('first'); g.currentTime = 1; a.removeAttribute('poster'); }, 1500);
	setTimeout(function () { sizes('then'); }, 2500);
};
</script>
PAGE
cat > "$work/want.txt" <<'WANT'
RES first a 160x90 0
RES first b 160x90 0
RES first c 160x90 320
RES first d 200x150 320
RES first f 300x150 0
RES first g 100x56 320
RES then a 300x150 0
RES then b 160x90 0
RES then c 160x90 320
RES then d 200x150 320
RES then f 300x150 0
RES then g 100x75 320
WANT
result=PASS

# A server of the test's own, on a port the system picks: a local file is loaded whatever preload says.
/usr/bin/python3 -I - "$work" "$work/port" <<'SERVE' 2> /dev/null &
import functools
import http.server
import sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
handler.log_message = lambda *a: None
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
open(sys.argv[2], "w").write("%d\n" % server.server_address[1])
server.serve_forever()
SERVE
server=$!
trap 'kill $server' EXIT
sleep 1
url=http://127.0.0.1:$(cat "$work/port")/page.html

timeout 60 "$browser" --run --threads --settle-ms=4000 --width=800 --height=600 --output="$work/page.ppm" "$url" > "$work/out.txt" 2>&1
grep '^RES ' "$work/out.txt" | diff - "$work/want.txt" || result=FAIL

# The colours in the middle of the pictures: the posters red, the ones that played or were sought white.
/usr/bin/python3 -I - "$work/page.ppm" <<'LOOK' || result=FAIL
import sys

data = open(sys.argv[1], "rb").read()
pixels = data[-800 * 600 * 3:]
bad = 0
for name, x, y, want in (("b", 80, 20, "red"), ("c", 240, 45, "red"), ("d", 100, 165, "white"), ("g", 250, 127, "white")):
    r, g, b = pixels[(y * 800 + x) * 3:(y * 800 + x) * 3 + 3]
    got = "red" if r > 200 and g < 50 and b < 50 else "white" if min(r, g, b) > 200 else "%d,%d,%d" % (r, g, b)
    if got != want:
        print("%s: %s, want %s" % (name, got, want))
        bad = 1
sys.exit(bad)
LOOK

# A click above the bar of the controls of a video with nothing loaded plays it.
timeout 60 "$browser" --run --threads --settle-ms=4000 --width=800 --height=600 --click=80,40 "$url" > "$work/click.txt" 2>&1
grep -q '^RES played' "$work/click.txt" || { echo "the click did not play the video"; result=FAIL; }

echo "$name: $result"
[ "$result" = PASS ]
