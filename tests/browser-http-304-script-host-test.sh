#!/bin/sh
# Host test: HTTP 304 Not Modified (revalidated with If-None-Match, unrequested
# same-origin, CORS blocked without ACAO, and nosniff blocked) and 103 Early
# Hints on script fetches.

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER_BIN:-$root/build/browser-linux/bin/browser}"

if [ ! -x "$browser" ]; then
	printf 'browser-http-304-script-host-test: missing %s\n' "$browser" >&2
	exit 1
fi

/usr/bin/python3 - "$browser" <<'PY'
import http.server
import socketserver
import subprocess
import sys
import threading

browser = sys.argv[1]
reval_if_none_match = []
reval_hits = [0]


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        host = self.headers.get("Host", "")
        port = host.split(":")[-1] if ":" in host else "80"

        if self.path == "/reval-page":
            body = (
                b"<!doctype html><html><body>"
                b"<script src='/reval.js'></script>"
                b"<script>"
                b"setTimeout(function(){"
                b"  var s = document.createElement('script');"
                b"  s.src = '/reval.js';"
                b"  s.onload = function(){ console.log('REVAL=' + window.revalCount); };"
                b"  s.onerror = function(){ console.log('REVAL=ERR'); };"
                b"  document.body.appendChild(s);"
                b"}, 150);"
                b"</script></body></html>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/reval.js":
            reval_hits[0] += 1
            inm = self.headers.get("If-None-Match", "")
            reval_if_none_match.append(inm)
            if inm == '"v1"':
                self.send_response(304)
                self.send_header("ETag", '"v1"')
                self.send_header("Connection", "close")
                self.end_headers()
                return
            body = b"window.revalCount = (window.revalCount || 0) + 1;\n"
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript")
            self.send_header("ETag", '"v1"')
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/unreq-page":
            body = (
                "<!doctype html><html><body>"
                "<script src='/u304.js' onload=\"window.u304='load'\" onerror=\"window.u304='error'\"></script>"
                f"<script crossorigin='anonymous' src='http://localhost:{port}/cors304.js' onload=\"window.c304='load'\" onerror=\"window.c304='error'\"></script>"
                "<script src='/nosniff304.js' onload=\"window.n304='load'\" onerror=\"window.n304='error'\"></script>"
                "<script src='/s103.js' onload=\"window.s103='load'\" onerror=\"window.s103='error'\"></script>"
                "<script>"
                "setTimeout(function(){"
                "  console.log('UNREQ=' + window.u304 + ' CORS304=' + window.c304 + ' NOSNIFF304=' + window.n304 + ' S103=' + window.s103 + ':' + window.ran103);"
                "}, 200);"
                "</script></body></html>"
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path in ("/u304.js", "/cors304.js"):
            self.wfile.write(
                b"HTTP/1.1 304 Not Modified\r\n"
                b"Content-Type: text/javascript\r\n"
                b"Connection: close\r\n\r\n"
            )
            self.wfile.flush()
            return

        if self.path == "/nosniff304.js":
            self.wfile.write(
                b"HTTP/1.1 304 Not Modified\r\n"
                b"Content-Type: text/plain\r\n"
                b"X-Content-Type-Options: nosniff\r\n"
                b"Connection: close\r\n\r\n"
            )
            self.wfile.flush()
            return

        if self.path == "/s103.js":
            body = b"window.ran103 = 1;\n"
            self.wfile.write(
                b"HTTP/1.1 103 Early Hints\r\n"
                b"Link: </x>; rel=preload\r\n\r\n"
                b"HTTP/1.1 200 OK\r\n"
                b"Content-Type: text/javascript\r\n"
                b"Content-Length: " + str(len(body)).encode() + b"\r\n"
                b"Connection: close\r\n\r\n" + body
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
expected = "UNREQ=load CORS304=error NOSNIFF304=error S103=load:1"
try:
    # 1. Normal If-None-Match 304 revalidation (with loader via --threads).
    r1 = subprocess.run(
        [browser, "--threads", "--run", "--settle-ms=800",
         f"http://127.0.0.1:{port}/reval-page"],
        capture_output=True, text=True, timeout=20,
    )
    out1 = r1.stdout + "\n" + r1.stderr
    if "REVAL=2" in out1 and '"v1"' in reval_if_none_match:
        print(f"PASS reval If-None-Match 304 reuse (hits={reval_hits[0]}, inm={reval_if_none_match})")
    else:
        print(f"FAIL reval If-None-Match 304 reuse: rc={r1.returncode} hits={reval_hits[0]} inm={reval_if_none_match} out={out1.strip()!r}")
        failed += 1

    # 2. Unrequested 304 + CORS 304 block + nosniff 304 block + 103 Early Hints.
    for mode, extra in [("sync", []), ("threads", ["--threads"])]:
        r2 = subprocess.run(
            [browser] + extra + ["--run", "--settle-ms=800",
             f"http://127.0.0.1:{port}/unreq-page"],
            capture_output=True, text=True, timeout=20,
        )
        out2 = r2.stdout + "\n" + r2.stderr
        if expected in out2:
            print(f"PASS {mode}: {expected}")
        else:
            print(f"FAIL {mode}: rc={r2.returncode} out={out2.strip()!r}")
            failed += 1
finally:
    server.shutdown()
    server.server_close()

if failed:
    print("browser-http-304-script-host-test: FAIL")
    sys.exit(1)
print("browser-http-304-script-host-test: PASS")
PY
