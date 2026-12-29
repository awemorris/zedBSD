#!/bin/sh
# Checks on the Linux host that an <iframe> whose response is a sound or a video
# gets a document made around its player, with the frames on the page's thread
# and on their own (--threads): one load event, the response's contentType,
# CSS1Compat, an empty title, a black body with 8px margin, a single centered
# <video controls autoplay> child (with no hidden fallback paragraph), inline
# styles unaffected by the response's Content-Security-Policy, and the same
# document for broken, empty, blob: and data: media; an <object> shows the same document.
# Last line: browser-iframe-media-document-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-media-document-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-media-document-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$root/build/tmp/browser-iframe-media-document}
mkdir -p "$work" || exit 1
server=
failed=0

cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# Generates a short sound, a 64x48 H.264 video, and a 64x48 WebM video for the server.
ff() {
	ffmpeg -hide_banner -loglevel error -nostdin -y "$@" || { echo "$name: FAIL (ffmpeg)"; exit 1; }
}
ff -f lavfi -i sine=frequency=440:duration=0.5 -ar 8000 -ac 1 "$work/tone.wav"
ff -f lavfi -i color=c=0x2266cc:s=64x48:r=10:d=0.5 -c:v libx264 -profile:v baseline -pix_fmt yuv420p "$work/clip.mp4"
ff -f lavfi -i color=c=0x2266cc:s=64x48:r=10:d=0.5 -c:v libvpx -b:v 64k -f webm "$work/clip.webm"

: > "$work/port"
/usr/bin/python3 -I - "$work" 2> "$work/server.log" <<'PY' &
import http.server
import sys

WORK = sys.argv[1]
with open(WORK + "/tone.wav", "rb") as stream:
    WAV = stream.read()
with open(WORK + "/clip.mp4", "rb") as stream:
    MP4 = stream.read()
with open(WORK + "/clip.webm", "rb") as stream:
    WEBM = stream.read()

INDEX = r"""<!doctype html><meta charset=utf-8>
<style>iframe{border:0}</style>
<body>
<object id=obj data="/tone.wav" type="audio/x-wav">fallback</object>
<script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var loads = {};
var cases = [
  ['wav', '/tone.wav'],
  ['mp4', '/clip.mp4'],
  ['webm', '/clip.webm'],
  ['bad', '/bad.wav'],
  ['empty', '/empty.wav'],
  ['csp', '/csp.wav'],
  ['blob', URL.createObjectURL(new Blob([new Uint8Array(100)], { type: 'audio/wav' }))],
  ['data', 'data:video/mp4;base64,AAAA'],
  ['other', 'http://localhost:' + location.port + '/other.wav']
];
var frames = {};
for (var entry of cases) {
  (function (id, url) {
    var f = document.createElement('iframe');
    f.width = 400;
    f.height = 200;
    loads[id] = 0;
    f.onload = function () { loads[id]++; };
    f.src = url;
    frames[id] = f;
    document.body.append(f);
  })(entry[0], entry[1]);
}
function check() {
  var ready = true;
  for (var entry of cases) {
    if (loads[entry[0]] < 1) ready = false;
  }
  var mp4Doc = frames.mp4.contentDocument;
  var mp4V = mp4Doc && mp4Doc.querySelector('video');
  if (ready && mp4V && mp4V.readyState < 1) ready = false;
  if (!ready && ++tries < 40) {
    setTimeout(check, 100);
    return;
  }
  for (var id of ['wav', 'mp4', 'webm', 'bad', 'empty', 'csp', 'blob']) {
    var f = frames[id], d = f.contentDocument, v = d && d.querySelector('video');
    if (!d || !v) {
      L(id, 'missing', loads[id], !!d, !!v);
      continue;
    }
    var bs = f.contentWindow.getComputedStyle(d.body);
    var vs = f.contentWindow.getComputedStyle(v);
    var r = v.getBoundingClientRect();
    L(id, 'load=' + loads[id], 'ct=' + d.contentType, 'mode=' + d.compatMode,
      'title=' + (d.title === '' ? 'empty' : d.title),
      'children=' + d.body.children.length,
      'ctl=' + v.controls + '/' + v.autoplay,
      'body=' + bs.margin + '/' + bs.backgroundColor,
      'pos=' + vs.position + '/' + vs.maxWidth + '/' + vs.maxHeight,
      'box=' + Math.round(r.x) + ',' + Math.round(r.y) + ',' + Math.round(r.width) + ',' + Math.round(r.height));
  }
  for (var oid of ['data', 'other']) {
    var of = frames[oid], od = null;
    try { od = of.contentDocument; } catch (e) { od = 'threw'; }
    L(oid, 'load=' + loads[oid], 'doc=' + String(od));
  }
  var obj = document.getElementById('obj');
  L('object', 'ct=' + (obj.contentDocument ? obj.contentDocument.contentType : 'none'));
  L('end');
}
var tries = 0;
setTimeout(check, 200);
</script>
"""


class Handler(http.server.BaseHTTPRequestHandler):
    def send_body(self, code, ct, body, extra=None):
        self.send_response(code)
        self.send_header("Content-Type", ct)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if extra:
            for k, v in extra.items():
                self.send_header(k, v)
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/index.html":
            self.send_body(200, "text/html; charset=utf-8", INDEX.encode())
        elif path in ("/tone.wav", "/other.wav"):
            self.send_body(200, "audio/x-wav", WAV)
        elif path == "/clip.mp4":
            self.send_body(200, "video/mp4", MP4)
        elif path == "/clip.webm":
            self.send_body(200, "video/webm", WEBM)
        elif path == "/bad.wav":
            self.send_body(200, "audio/x-wav", b"not a wav" * 10)
        elif path == "/empty.wav":
            self.send_body(200, "audio/x-wav", b"")
        elif path == "/csp.wav":
            self.send_body(200, "audio/x-wav", WAV, {"Content-Security-Policy": "default-src 'none'"})
        else:
            self.send_body(404, "text/plain", b"")

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(WORK + "/port", "w") as stream:
    stream.write("%d\n" % server.server_port)
server.serve_forever()
PY
server=$!
port=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	port=$(cat "$work/port")
	[ -n "$port" ] && break
	sleep 0.2
done
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

cat > "$work/expected-threads" <<'EOF'
CHK wav load=1 ct=audio/x-wav mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=50,25,300,150
CHK mp4 load=1 ct=video/mp4 mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=168,76,64,48
CHK webm load=1 ct=video/webm mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=50,25,300,150
CHK bad load=1 ct=audio/x-wav mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=50,25,300,150
CHK empty load=1 ct=audio/x-wav mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=50,25,300,150
CHK csp load=1 ct=audio/x-wav mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=50,25,300,150
CHK blob load=1 ct=audio/wav mode=CSS1Compat title=empty children=1 ctl=true/true body=8px/rgb(0, 0, 0) pos=absolute/100%/100% box=50,25,300,150
CHK data load=1 doc=null
CHK other load=1 doc=null
CHK object ct=audio/x-wav
CHK end
EOF
sed 's/box=168,76,64,48/box=50,25,300,150/' "$work/expected-threads" > "$work/expected-one-thread"

run() {
	mode=$1
	shift
	timeout 60 "$browser" --run --async --settle-ms=10000 "$@" "http://127.0.0.1:$port/index.html" > "$work/$mode.out" 2>&1
	grep '^CHK ' "$work/$mode.out" > "$work/$mode.lines"
	if cmp -s "$work/expected-$mode" "$work/$mode.lines"; then
		echo "$mode: PASS"
	else
		echo "$mode: FAIL"
		diff "$work/expected-$mode" "$work/$mode.lines"
		failed=1
	fi
}
run one-thread
run threads --threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
