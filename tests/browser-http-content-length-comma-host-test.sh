#!/bin/sh
# Host test: Content-Length with a trailing comma (e.g. "5,") is rejected as
# conflicting, while valid identical comma-separated lengths ("5, 5") and
# HEAD responses with extra bytes succeed.

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER_BIN:-$root/build/browser-linux/bin/browser}"

if [ ! -x "$browser" ]; then
	printf 'browser-http-content-length-comma-host-test: missing %s\n' "$browser" >&2
	exit 1
fi

/usr/bin/python3 - "$browser" <<'PY'
import http.server
import socketserver
import subprocess
import sys
import threading

browser = sys.argv[1]


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_HEAD(self):
        if self.path == "/head":
            self.wfile.write(
                b"HTTP/1.1 200 OK\r\n"
                b"Content-Type: text/plain\r\n"
                b"Content-Length: 5\r\n"
                b"Connection: close\r\n\r\n"
                b"HELLO"
            )
            self.wfile.flush()
            return
        self.send_response(404)
        self.send_header("Connection", "close")
        self.end_headers()

    def do_GET(self):
        if self.path == "/page":
            body = (
                b"<!doctype html><html><body><script>"
                b"Promise.all(["
                b"  fetch('/cl-trailing').then(function(r){ return r.text().then(function(t){ return 'ok:' + t; }); }, function(){ return 'err'; }),"
                b"  fetch('/cl-same').then(function(r){ return r.text().then(function(t){ return 'ok:' + t; }); }, function(){ return 'err'; }),"
                b"  fetch('/head', { method: 'HEAD' }).then(function(r){ return r.text().then(function(t){ return 'len=' + t.length; }); }, function(){ return 'err'; })"
                b"]).then(function(res){"
                b"  console.log('RES trailing=' + res[0] + ' same=' + res[1] + ' head=' + res[2]);"
                b"});"
                b"</script></body></html>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/cl-trailing":
            self.wfile.write(
                b"HTTP/1.1 200 OK\r\n"
                b"Content-Type: text/plain\r\n"
                b"Content-Length: 5,\r\n"
                b"Connection: close\r\n\r\n"
                b"HELLO"
            )
            self.wfile.flush()
            return

        if self.path == "/cl-same":
            self.wfile.write(
                b"HTTP/1.1 200 OK\r\n"
                b"Content-Type: text/plain\r\n"
                b"Content-Length: 5, 5\r\n"
                b"Connection: close\r\n\r\n"
                b"HELLO"
            )
            self.wfile.flush()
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
try:
    for mode, extra in [("sync", []), ("threads", ["--threads"])]:
        r = subprocess.run(
            [browser] + extra + ["--run", "--settle-ms=800",
             f"http://127.0.0.1:{port}/page"],
            capture_output=True, text=True, timeout=20,
        )
        out = r.stdout + "\n" + r.stderr
        if "RES trailing=err same=ok:HELLO head=len=0" in out:
            print(f"PASS {mode}: trailing=err same=ok:HELLO head=len=0")
        else:
            print(f"FAIL {mode}: rc={r.returncode} out={out.strip()!r}")
            failed += 1
finally:
    server.shutdown()
    server.server_close()

if failed:
    print("browser-http-content-length-comma-host-test: FAIL")
    sys.exit(1)
print("browser-http-content-length-comma-host-test: PASS")
PY
