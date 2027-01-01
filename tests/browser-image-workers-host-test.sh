#!/bin/sh
# Checks that the threads that decode pictures end when they have no work:
# several run while a page's pictures come, only one is left after some seconds
# without a picture, and that one still decodes a picture added later.
# Last line: browser-image-workers-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-workers-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-workers}
name=browser-image-workers-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A picture of 500 by 500, and a page of 24 of it, small enough that all are on the viewport, with one more added after 13 seconds.
/usr/bin/python3 -I - "$work" <<'GEN' || exit 1
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


rows = (b"\0" + b"\0\xc0\0" * 500) * 500
with open(sys.argv[1] + "/picture.png", "wb") as out:
    out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 500, 500, 8, 2, 0, 0, 0)))
    out.write(chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

PAGE = """<!DOCTYPE html><style>body{margin:0}img{width:40px;height:40px}</style><div id=g>%s</div><script>
onload = function () {
	console.log('RES ' + Array.from(document.images).filter(function (m) { return m.complete && m.naturalWidth === 500; }).length);
	setInterval(function () {}, 500);
	setTimeout(function () {
		var m = new Image();
		m.onload = function () { console.log('LATE ' + m.naturalWidth); };
		m.src = 'picture.png?late';
		g.append(m);
	}, 13000);
};
</script>"""

with open(sys.argv[1] + "/page.html", "w") as out:
    out.write(PAGE % "".join('<img src="picture.png?%d">' % i for i in range(24)))
GEN

# A server of the test's own, on a port the system picks.
: > "$work/port"
/usr/bin/python3 -I - "$work" "$work/port" <<'SERVE' 2> /dev/null &
import functools
import http.server
import sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
with open(sys.argv[2], "w") as out:
    out.write("%d\n" % server.server_address[1])
server.serve_forever()
SERVE
server=$!
trap 'kill $server' EXIT
tries=0
while [ ! -s "$work/port" ] && [ $tries -lt 100 ]; do sleep 0.1; tries=$((tries + 1)); done
port=$(cat "$work/port")
result=PASS

# The program in the background, with its own process number written for the looks at its threads.
: > "$work/pid"
BROWSER_DECODE_WORKERS=6 timeout 60 sh -c 'echo $$ > "$1"; shift; exec "$@"' sh "$work/pid" \
	"$browser" --run --threads --settle-ms=14000 --width=1280 --height=800 "http://127.0.0.1:$port/page.html" > "$work/page.txt" 2>&1 &
run=$!
tries=0
while [ ! -s "$work/pid" ] && [ $tries -lt 100 ]; do sleep 0.1; tries=$((tries + 1)); done
pid=$(cat "$work/pid")

# threads: how many of the program's threads decode pictures now.
threads() {
	cat /proc/"$pid"/task/*/comm 2> /dev/null | grep -cx 'browser-decode'
}

# A look each second: the most in the first three, and the count after nine.
most=0
count=0
second=1
: > "$work/counts"
while [ $second -le 9 ]; do
	sleep 1
	count=$(threads)
	echo "$second $count" >> "$work/counts"
	if [ $second -le 3 ] && [ "$count" -gt "$most" ]; then
		most=$count
	fi
	second=$((second + 1))
done

# The program ends by itself.
wait $run
status=$?

[ "$most" -ge 2 ] || { echo "in the first 3 seconds: $most threads, want 2 or more"; result=FAIL; }
[ "$count" -eq 1 ] || { echo "after 9 seconds: $count threads, want 1"; result=FAIL; }
[ "$status" -eq 0 ] || { echo "the program ended with status $status"; result=FAIL; }
grep -qx 'RES 24' "$work/page.txt" || { echo "at the load: $(grep '^RES ' "$work/page.txt"), want RES 24"; result=FAIL; }
grep -qx 'LATE 500' "$work/page.txt" || { echo "the picture added later did not load"; result=FAIL; }

echo "$name: $result"
[ "$result" = PASS ]
