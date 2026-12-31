#!/bin/sh
# Checks an <iframe> whose response is a picture, on the Linux host: it gets a
# document made around the picture, which shows it at the frame's corner in its
# own size on what is behind the frame, whatever the response's status and
# Content-Security-Policy; the picture is not fetched again.  A frame of
# another origin shows the same, and a response without a byte shows nothing.
# Last line: browser-iframe-picture-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-picture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-picture-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-iframe-picture.XXXXXX")}
mkdir -p "$work" || exit 1
status=0

cat > "$work/index.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>body{margin:0;background:#cfc}iframe{position:absolute;top:0;width:100px;height:80px;border:0}</style>
<script>
var loads = {};
function loaded(frame) { loads[frame.id] = (loads[frame.id] || 0) + 1; }
</script>
<iframe id=plain src="/a%20b.png" style="left:0" onload="loaded(this)"></iframe>
<iframe id=policy src="/policy.png" style="left:100px" onload="loaded(this)"></iframe>
<iframe id=missing src="/missing.png" style="left:200px" onload="loaded(this)"></iframe>
<iframe id=big src="/big.png" style="left:300px" onload="loaded(this)"></iframe>
<iframe id=bad src="/bad.png" style="left:400px" onload="loaded(this)"></iframe>
<iframe id=other style="left:0;top:100px"></iframe>
<iframe id=empty src="/empty.png" style="left:100px;top:100px"></iframe>
<script>
// The blank document the frame started with told its load before this script.
document.getElementById('other').onload = function () { loaded(this); };
document.getElementById('other').src = 'http://localhost:' + location.port + '/other.png';
var turns = 0;
function report() {
	if (Object.keys(loads).length < 6 && ++turns < 200) { setTimeout(report, 50); return; }
	['plain', 'policy', 'missing', 'big', 'bad'].forEach(function (id) {
		var frame = document.getElementById(id), d = frame.contentDocument, image = d && d.images[0], box;
		if (!d) { console.log(id + ' no document'); return; }
		console.log([id, loads[id], d.contentType, d.compatMode, d.characterSet, d.title, new URL(d.URL).pathname].join('|'));
		if (!image) { console.log(id + ' ' + d.body.textContent); return; }
		box = image.getBoundingClientRect();
		console.log([id, image.complete, image.naturalWidth, image.naturalHeight, box.left, box.top, box.width, box.height,
		    d.body.children.length, frame.contentWindow.getComputedStyle(d.body).backgroundColor].join(' '));
	});
	console.log('other ' + loads.other + ' ' + document.getElementById('other').contentDocument);
}
setTimeout(report, 200);
</script>
HTML
cat > "$work/index.want" <<'TEXT'
plain|1|image/png|CSS1Compat|UTF-8|a b.png (40×30)|/a%20b.png
plain true 40 30 0 0 40 30 1 rgba(0, 0, 0, 0)
policy|1|image/png|CSS1Compat|UTF-8|policy.png (40×30)|/policy.png
policy true 40 30 0 0 40 30 1 rgba(0, 0, 0, 0)
missing|1|image/png|CSS1Compat|UTF-8|missing.png (40×30)|/missing.png
missing true 40 30 0 0 40 30 1 rgba(0, 0, 0, 0)
big|1|image/png|CSS1Compat|UTF-8|big.png (300×200)|/big.png
big true 300 200 0 0 300 200 1 rgba(0, 0, 0, 0)
bad|1|image/png|CSS1Compat|UTF-8|bad.png|/bad.png
bad This picture cannot be shown: bad.png (image/png)
TEXT

# The pictures, and the count of the requests of each.
cat > "$work/server.py" <<'PY'
import http.server, socketserver, struct, sys, zlib

def picture(width, height):
    chunk = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    rows = (b'\0' + b'\xff\0\0' * width) * height
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass
    def do_GET(self):
        code, kind, extra = 200, 'image/png', {}
        if self.path == '/index.html':
            kind, body = 'text/html', open(sys.argv[2], 'rb').read()
        elif self.path == '/big.png':
            body = picture(300, 200)
        elif self.path == '/bad.png':
            body = b'not a picture'
        elif self.path == '/empty.png':
            body = b''
        elif self.path.endswith('.png'):
            body = picture(40, 30)
        else:
            code, kind, body = 404, 'text/plain', b''
        if self.path == '/policy.png':
            extra = {'Content-Security-Policy': "default-src 'none'"}
        if self.path == '/missing.png':
            code = 404
        with open(sys.argv[3], 'a') as log:
            log.write(self.path + '\n')
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        for name, value in extra.items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

with socketserver.ThreadingTCPServer(('127.0.0.1', 0), Handler) as httpd:
    with open(sys.argv[1], 'w') as file:
        file.write(str(httpd.server_address[1]))
    httpd.serve_forever()
PY
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/index.html" "$work/requests" &
server=$!
trap 'kill "$server" 2>/dev/null || true' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# The documents, and one request for each picture.
timeout 60 "$browser" --run --threads --settle-ms=15000 --width=500 --height=200 "http://127.0.0.1:$port/index.html" > "$work/index.all" 2>&1
sed 's/^console: //' "$work/index.all" | grep -E '^(plain|policy|missing|big|bad)[| ]' > "$work/index.out"
if diff "$work/index.want" "$work/index.out"; then echo "PASS documents"; else echo "FAIL documents"; status=1; fi
if grep -q '^other 1 null$' "$work/index.all"; then echo "PASS other origin"; else echo "FAIL other origin"; status=1; fi
again=$(grep '\.png$' "$work/requests" | sort | uniq -c | awk '$1 != 1' | wc -l)
count=$(grep -c '\.png$' "$work/requests")
if [ "$again" -eq 0 ] && [ "$count" -eq 7 ]; then echo "PASS one request"; else echo "FAIL one request"; cat "$work/requests"; status=1; fi

# What is painted.
timeout 60 "$browser" --render --threads --settle-ms=15000 --output="$work/paint.ppm" --width=500 --height=200 "http://127.0.0.1:$port/index.html" > /dev/null 2>&1 || status=1
if /usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 500 * 200 * 3:]
at = lambda x, y: tuple(pixels[(y * 500 + x) * 3:(y * 500 + x) * 3 + 3])
red, behind = (255, 0, 0), (204, 255, 204)
want = {(320, 40): red, (398, 78): red, (320, 82): behind, (120, 120): behind}
for left, top in ((0, 0), (100, 0), (200, 0), (0, 100)):
    want.update({(left + 1, top + 1): red, (left + 38, top + 28): red, (left + 42, top + 10): behind, (left + 10, top + 32): behind})
bad = [(p, at(*p)) for p, colour in want.items() if at(*p) != colour]
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
then echo "PASS paint"; else echo "FAIL paint"; status=1; fi

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
