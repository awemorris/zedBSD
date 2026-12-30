#!/bin/sh
# Checks the order pictures are fetched and decoded in: the ones on the
# viewport first, then the ones of the next screen, and those further away
# last (their bodies kept undecoded), with every picture loaded all the same.
# Last line: browser-image-ahead-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-ahead-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-ahead}
name=browser-image-ahead-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A picture of 1200 by 675, and the pages: 120 of it, three in a row of 225 pixels, so that a viewport of 800 shows twelve.
/usr/bin/python3 -I - "$work" <<'GEN' || exit 1
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


rows = (b"\0" + b"\0\xc0\0" * 1200) * 675
with open(sys.argv[1] + "/picture.png", "wb") as out:
    out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1200, 675, 8, 2, 0, 0, 0)))
    out.write(chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

HEAD = """<!DOCTYPE html><style>body{margin:0}#g{display:grid;grid-template-columns:repeat(3,400px);grid-auto-rows:225px}
img{display:block;width:400px;height:225px}</style><script>
var told = 0;
function tell(when) {
	setTimeout(function () {
		var good = Array.from(document.images).filter(function (m) { return m.complete && m.naturalWidth === 1200; }).length;
		console.log('RES ' + good + ' ' + told);
	}, when);
}
</script><div id=g>"""


def page(name, attributes, script, path="picture.png"):
    images = "".join('<img onload="told++" %s src="%s?%d">' % (attributes(i), path if i == 4 else "picture.png", i) for i in range(120))
    with open("%s/%s.html" % (sys.argv[1], name), "w") as out:
        out.write(HEAD + images + "</div><script>" + script + "</script>")


page("eager", lambda i: {100: "fetchpriority=high", 8: "fetchpriority=LOW"}.get(i, ""), "onload = function () { tell(500); };")
page("lazy", lambda i: "loading=lazy", "onload = function () { setTimeout(function () { scrollTo(0, 1e6); }, 500); tell(4000); };")
page("hang", lambda i: "", "tell(5000);", "hang.png")
GEN

# A server of the test's own: each picture takes 60 ms (one named hang.png never comes), and its number is written when it is asked for.
: > "$work/port"
/usr/bin/python3 -I - "$work" <<'SERVE' 2> /dev/null &
import http.server
import sys
import time

work = sys.argv[1]


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        path, _, number = self.path[1:].partition("?")
        if number:
            with open(work + "/asked", "a") as out:
                out.write(number + "\n")
            time.sleep(60 if path == "hang.png" else 0.06)
        try:
            with open(work + "/" + path, "rb") as given:
                body = given.read()
        except OSError:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "image/png" if number else "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(work + "/port", "w") as out:
    out.write("%d\n" % server.server_address[1])
server.serve_forever()
SERVE
server=$!
trap 'kill $server' EXIT
tries=0
while [ ! -s "$work/port" ] && [ $tries -lt 100 ]; do sleep 0.1; tries=$((tries + 1)); done
port=$(cat "$work/port")
result=PASS

# run PAGE: loads it; its lines are in PAGE.txt, the numbers of the pictures in the order they were asked for in PAGE.asked.
run() {
	: > "$work/asked"
	BROWSER_WATCH=1 timeout 60 "$browser" --run --threads --settle-ms=7000 --width=1280 --height=800 "http://127.0.0.1:$port/$1.html" > "$work/$1.txt" 2>&1
	cp "$work/asked" "$work/$1.asked"
}

# want NAME VALUE LEAST MOST
want() {
	[ "$2" -ge "$3" ] && [ "$2" -le "$4" ] && return
	echo "$1: $2, want $3 to $4"
	result=FAIL
}

# last FILE FROM TO: the place in the file of the last asked for of the pictures FROM to TO.
last() {
	awk -v from="$2" -v to="$3" '$1 >= from && $1 <= to { at = NR } END { print at + 0 }' "$1"
}

decoded() {
	grep -c 'WATCH decode' "$work/$1.txt"
}

# Loaded without a scroll: every picture loads and tells it once, and only those of two screens are decoded (a few may come before their place is known).
run eager
grep '^RES ' "$work/eager.txt" | grep -qx 'RES 120 120' || { echo "eager: $(grep '^RES ' "$work/eager.txt")"; result=FAIL; }
want "eager: pictures decoded" "$(decoded eager)" 24 40
want "eager: the place of the last one on the viewport but for the low one" "$(sed 's/^8$/120/' "$work/eager.asked" | awk '$1 <= 11 { at = NR } END { print at }')" 11 14
want "eager: the place of the one with fetchpriority=high" "$(last "$work/eager.asked" 100 100)" 7 14
want "eager: the place of the one with fetchpriority=low" "$(last "$work/eager.asked" 8 8)" 13 30

# Scrolled to the end: the twelve there are asked for before the ones passed, which come too when they are near enough.
run lazy
sed -n '31,$p' "$work/lazy.asked" > "$work/lazy.after"
want "lazy: pictures asked for before the scroll and after it" "$(wc -l < "$work/lazy.asked")" 60 60
want "lazy: the place of the last one on the viewport after the scroll" "$(last "$work/lazy.after" 108 119)" 12 14
grep '^RES ' "$work/lazy.txt" | grep -qx 'RES 60 60' || { echo "lazy: $(grep '^RES ' "$work/lazy.txt")"; result=FAIL; }

# One on the viewport that never comes keeps nothing else: the next screen's are decoded.
run hang
grep '^RES ' "$work/hang.txt" | grep -qx 'RES 119 119' || { echo "hang: $(grep '^RES ' "$work/hang.txt")"; result=FAIL; }
want "hang: pictures decoded" "$(decoded hang)" 23 40

echo "$name: $result"
[ "$result" = PASS ]
