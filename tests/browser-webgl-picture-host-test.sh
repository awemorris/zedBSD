#!/bin/sh
# Checks WebGL's texImage2D and texSubImage2D of pictures (bind/webgl-picture.c
# over webgl/) on the Linux host, with the software Vulkan of Mesa.
# tests/browser-webgl/picture.html is served with its pictures by two servers
# of the test's own on 127.0.0.1, one origin each, and rendered with
# BROWSER_WEBGL=1 and a GPU.  It is repeated as the collector moves every young
# cell.  The page prints WEBGL PASS name or WEBGL FAIL name why on the console
# and WEBGL DONE when it ran to the end.  The Khronos validation layer is
# turned on when the host has it, and a validation message fails the test.  The
# files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-picture-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-picture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-picture}
python=/usr/bin/python3
name=browser-webgl-picture-host-test
server=0
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
command -v ffmpeg >/dev/null || { echo "$name: FAIL (ffmpeg)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

# Ends the servers this script started.
stop() {
	if [ "$server" -gt 0 ] && kill -0 "$server" 2>/dev/null; then
		kill "$server"
	fi
}
trap stop EXIT

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
VK_INSTANCE_LAYERS=
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
else
	echo "note: the host has no Khronos validation layer"
fi
export VK_INSTANCE_LAYERS

# A red video of one second.
ffmpeg -v error -y -f lavfi -i color=red:size=64x64:rate=10 -t 1 -pix_fmt yuv420p -c:v libx264 "$work/red.mp4" </dev/null || exit 1
cp "$root/tests/browser-webgl/picture.html" "$work/picture.html" || exit 1

# The pictures (the function pixel of the page) and the two servers: the first
# serves the page, the second is another origin, which allows /cors.png.
cat >"$work/server.py" <<'PY'
import http.server
import struct
import sys
import threading
import zlib

folder = sys.argv[1]
port_file = sys.argv[2]


def pixel(x, y):
    return ((x * 60 + 10) % 256, (y * 60 + 20) % 256, (x + y) * 30 + 5, (255, 128, 0, 64)[x])


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png():
    rows = b"".join(b"\0" + bytes(c for x in range(4) for c in pixel(x, y)) for y in range(4))
    head = struct.pack(">IIBBBBB", 4, 4, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


IMAGE = png()


def handler(second):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, form, *args):
            pass

        def do_GET(self):
            path = self.path.split("?")[0]
            kinds = {"/picture.html": "text/html", "/red.mp4": "video/mp4"}
            body = None
            if path in kinds:
                with open(folder + path, "rb") as source:
                    body = source.read()
                kind = kinds[path]
            elif path == "/picture.png" or (second and path in ("/other.png", "/cors.png")):
                body = IMAGE
                kind = "image/png"
            if body is None:
                self.send_response(404)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            if path == "/cors.png":
                self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(body)

    return Handler


first = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler(False))
other = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler(True))
with open(port_file, "w") as out:
    out.write("%d %d\n" % (first.server_port, other.server_port))
threading.Thread(target=other.serve_forever, daemon=True).start()
first.serve_forever()
PY
: >"$work/ports"
"$python" -I "$work/server.py" "$work" "$work/ports" &
server=$!
tries=0
while [ ! -s "$work/ports" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
read -r first other <"$work/ports"
[ -n "${other:-}" ] || { echo "$name: FAIL (server)"; exit 1; }

# Counts the lines of one run; each word after the run's status names a group of checks that must have passed at least
# once.
judge() {
	run=$1
	status=$2
	shift 2
	log=$work/$run.log
	fails=$(grep -c '^console: WEBGL FAIL ' "$log")
	passes=$(grep -c '^console: WEBGL PASS ' "$log")
	done=$(grep -c '^console: WEBGL DONE' "$log")
	invalid=$(grep -cE 'VUID-|Validation Error' "$log")
	missing=
	for group in "$@"; do
		grep -q "^console: WEBGL PASS $group " "$log" || missing="$missing [$group]"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ] || [ "$invalid" -ne 0 ] || [ -n "$missing" ]; then
		echo "FAIL: $run (status $status, $passes passed, $fails failed, done $done, $invalid validation)$missing"
		grep '^console: WEBGL FAIL ' "$log" | head -30
		failures=$((failures + 1))
	else
		echo "ok: $run ($passes checks)"
	fi
}

for gc in usual moving; do
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		cd "$work" && timeout 600 "$browser" --render --gpu-first --settle-ms=3000 --output="picture-$gc.ppm" --width=200 --height=120 \
			"http://127.0.0.1:$first/picture.html?other=$other" >"picture-$gc.out" 2>"picture-$gc.log"
	)
	judge "picture-$gc" $? image svg data canvas bitmap video none limits origin float
done

if [ "$failures" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
