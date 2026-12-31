#!/bin/sh
# Checks how much the pictures decoded ahead of the viewport may take, and
# which let their pixels go first: large ones of the next screen are not
# decoded past the limit until they are on the viewport, and in a long page the
# pictures far away go before the ones just passed, which are still there when
# the page scrolls back to them.
# Last line: browser-image-ahead-room-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-ahead-room-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-ahead-room}
name=browser-image-ahead-room-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A picture of 4000 by 3000 (48 MB of pixels) and one of 400 by 225, and a page of each.
/usr/bin/python3 -I - "$work" <<'GEN' || exit 1
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


for name, width, height in (("large", 4000, 3000), ("small", 400, 225)):
    rows = (b"\0" + b"\0\xc0\0" * width) * height
    with open("%s/%s.png" % (sys.argv[1], name), "wb") as out:
        out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        out.write(chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

HEAD = "<!DOCTYPE html><style>body{margin:0}img{display:block}#g{display:grid;grid-template-columns:repeat(3,400px)}</style><div id=g>"
SCROLL = """</div><script>
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
onload = async function () {
	var y = 0, to;
	for (to of PLACES) {
		while (y !== to) { y += to > y ? 700 : -700; scrollTo(0, y); await wait(60); }
		console.log('AT ' + y);
	}
	console.log('RES ' + Array.from(document.images).filter(function (m) { return m.complete && m.naturalWidth; }).length);
};
</script>"""
with open(sys.argv[1] + "/large.html", "w") as out:
    out.write(HEAD.replace("repeat(3,400px)", "400px"))
    out.write("".join('<img width=400 height=500 src="large.png?%d">' % i for i in range(12)))
    out.write(SCROLL.replace("PLACES", "[0]"))
with open(sys.argv[1] + "/small.html", "w") as out:
    out.write(HEAD)
    out.write("".join('<img width=400 height=225 src="small.png?%d">' % i for i in range(600)))
    out.write(SCROLL.replace("PLACES", "[42000, 25200, 32200]"))
GEN

# A server of the test's own, on a port the system picks.
: > "$work/port"
/usr/bin/python3 -I - "$work" "$work/port" <<'SERVE' 2> /dev/null &
import functools
import http.server
import sys
import time


class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        # A large one takes a while, so that the page knows where it is before it comes.
        if "large.png" in self.path:
            time.sleep(0.3)
        super().do_GET()


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, directory=sys.argv[1]))
open(sys.argv[2], "w").write("%d\n" % server.server_address[1])
server.serve_forever()
SERVE
server=$!
trap 'kill $server' EXIT
tries=0
while [ ! -s "$work/port" ] && [ $tries -lt 100 ]; do sleep 0.1; tries=$((tries + 1)); done
port=$(cat "$work/port")
result=PASS

# run PAGE SETTLE_MS: loads it; its lines are in PAGE.txt.
run() {
	BROWSER_WATCH=1 timeout 100 "$browser" --run --threads --stats --settle-ms="$2" --width=1280 --height=800 "http://127.0.0.1:$port/$1.html" > "$work/$1.txt" 2>&1
}

# The large ones: two are on the viewport (96 MB), and none of the next screen fits in the 128 MiB beside them.
run large 5000
grep -qx 'RES 12' "$work/large.txt" || { echo "large: $(grep '^RES ' "$work/large.txt")"; result=FAIL; }
large=$(grep -c 'WATCH decode' "$work/large.txt")
[ "$large" -eq 2 ] || { echo "large: $large pictures decoded, want 2"; result=FAIL; }

# The small ones, down, up and a little down again: those are still there (nearly none is decoded again).
run small 40000
grep -qx 'RES 600' "$work/small.txt" || { echo "small: $(grep '^RES ' "$work/small.txt")"; result=FAIL; }
count=$(awk '/^AT 25200/ { back = 1 } back && /WATCH decode/ { n++ } END { print n + 0 }' "$work/small.txt")
[ "$count" -le 20 ] || { echo "small: $count pictures decoded again, want 20 at most"; result=FAIL; }
echo "large $large decoded, small $count decoded again"

echo "$name: $result"
[ "$result" = PASS ]
