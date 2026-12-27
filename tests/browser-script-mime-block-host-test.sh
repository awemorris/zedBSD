#!/bin/sh
# Host test: classic scripts with blocked MIME types (image/*, audio/*,
# video/*, text/csv) are refused even without X-Content-Type-Options: nosniff,
# including comma-separated Content-Type values and iframe scripts, while
# JavaScript and non-blocked types run.

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER_BIN:-$root/build/browser-linux/bin/browser}"

if [ ! -x "$browser" ]; then
	printf 'browser-script-mime-block-host-test: missing %s\n' "$browser" >&2
	exit 1
fi

/usr/bin/python3 - "$browser" <<'PY'
import http.server
import socketserver
import subprocess
import sys
import threading

browser = sys.argv[1]

SCRIPTS = {
    "/img.js": ("image/png", b"window.ran.img = true;\n"),
    "/aud.js": ("audio/mpeg; charset=utf-8", b"window.ran.aud = true;\n"),
    "/vid.js": ("VIDEO/MP4", b"window.ran.vid = true;\n"),
    "/csv.js": ("text/csv; header=present", b"window.ran.csv = true;\n"),
    "/multi-block.js": ("text/javascript, image/png", b"window.ran.mb = true;\n"),
    "/multi-allow.js": ("image/png, text/javascript", b"window.ran.ma = true;\n"),
    "/empty-sub.js": ("image/", b"window.ran.es = true;\n"),
    "/ok.js": ("text/javascript", b"window.ran.ok = true;\n"),
    "/mod.js": ("application/x-javascript", b"window.ran.mod = true;\n"),
    "/frame-img.js": ("image/png", b"parent.ran.fimg = true;\n"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        if self.path == "/page":
            body = (
                b"<!doctype html><html><body>"
                b"<script>window.ran = { img: false, aud: false, vid: false, csv: false, mb: false, ma: false, es: false, ok: false, mod: false, fimg: false };</script>"
                b"<script src='/img.js'></script>"
                b"<script src='/aud.js'></script>"
                b"<script src='/vid.js'></script>"
                b"<script src='/csv.js'></script>"
                b"<script src='/multi-block.js'></script>"
                b"<script src='/multi-allow.js'></script>"
                b"<script src='/empty-sub.js'></script>"
                b"<script src='/ok.js'></script>"
                b"<script type='module' src='/mod.js'></script>"
                b"<iframe src='/frame'></iframe>"
                b"<script>"
                b"setTimeout(function(){"
                b"  var r = window.ran;"
                b"  console.log('RES img=' + r.img + ' aud=' + r.aud + ' vid=' + r.vid + ' csv=' + r.csv + ' mb=' + r.mb + ' ma=' + r.ma + ' es=' + r.es + ' ok=' + r.ok + ' mod=' + r.mod + ' fimg=' + r.fimg);"
                b"}, 250);"
                b"</script></body></html>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/frame":
            body = b"<!doctype html><html><body><script src='/frame-img.js'></script></body></html>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path in SCRIPTS:
            ctype, body = SCRIPTS[self.path]
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.send_header("Connection", "close")
        self.end_headers()


class Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True


server = Server(("127.0.0.1", 0), Handler)
port = server.server_address[1]
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()

failed = 0
expected = "RES img=false aud=false vid=false csv=false mb=false ma=true es=true ok=true mod=true fimg=false"
try:
    for mode, extra in [("sync", []), ("threads", ["--threads"])]:
        r = subprocess.run(
            [browser] + extra + ["--run", "--settle-ms=800",
             f"http://127.0.0.1:{port}/page"],
            capture_output=True, text=True, timeout=20,
        )
        out = r.stdout + "\n" + r.stderr
        if expected in out:
            print(f"PASS {mode}: {expected}")
        else:
            print(f"FAIL {mode}: rc={r.returncode} out={out.strip()!r}")
            failed += 1
finally:
    server.shutdown()
    server.server_close()

if failed:
    print("browser-script-mime-block-host-test: FAIL")
    sys.exit(1)
print("browser-script-mime-block-host-test: PASS")
PY
