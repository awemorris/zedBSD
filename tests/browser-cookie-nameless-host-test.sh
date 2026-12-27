#!/bin/sh
# Host test: nameless Set-Cookie (without '=') is accepted per RFC 6265bis,
# empty pair is ignored, and name+value exceeding 4096 bytes is ignored.

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER_BIN:-$root/build/browser-linux/bin/browser}"

if [ ! -x "$browser" ]; then
	printf 'browser-cookie-nameless-host-test: missing %s\n' "$browser" >&2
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

    def do_GET(self):
        if self.path == "/page":
            body = (
                b"<!doctype html><html><body><script>"
                b"fetch('/echo').then(function(r){ return r.text(); }).then(function(hdr){"
                b"  var dc = document.cookie;"
                b"  console.log('HDR=' + hdr);"
                b"  console.log('DOC=' + dc);"
                b"});"
                b"</script></body></html>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Set-Cookie", "novalueonly; Path=/")
            self.send_header("Set-Cookie", "   ; Path=/")
            self.send_header("Set-Cookie", "big=" + ("x" * 4200) + "; Path=/")
            self.send_header("Set-Cookie", "ok=1; Path=/")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/echo":
            cookie_hdr = self.headers.get("Cookie", "").encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(cookie_hdr)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(cookie_hdr)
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
        hdr = ""
        doc = ""
        for line in out.splitlines():
            if line.startswith("HDR="):
                hdr = line[4:]
            elif line.startswith("DOC="):
                doc = line[4:]
        ok_hdr = ("novalueonly" in hdr) and ("ok=1" in hdr) and ("big=" not in hdr)
        ok_doc = ("novalueonly" in doc) and ("ok=1" in doc) and ("big=" not in doc)
        if ok_hdr and ok_doc:
            print(f"PASS {mode}: HDR={hdr!r} DOC={doc!r}")
        else:
            print(f"FAIL {mode}: rc={r.returncode} HDR={hdr!r} DOC={doc!r}")
            failed += 1
finally:
    server.shutdown()
    server.server_close()

if failed:
    print("browser-cookie-nameless-host-test: FAIL")
    sys.exit(1)
print("browser-cookie-nameless-host-test: PASS")
PY
