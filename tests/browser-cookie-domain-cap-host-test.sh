#!/bin/sh
# Host test: per-domain cookie cap trims a domain exceeding 180 cookies down
# to 150 in RFC 6265bis order without affecting other domains.

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER:-$root/build/browser-linux/bin/browser}"

if [ ! -x "$browser" ]; then
	printf 'browser-cookie-domain-cap-host-test: missing %s\n' "$browser" >&2
	exit 1
fi

/usr/bin/python3 - "$browser" <<'PY'
import http.server
import socketserver
import subprocess
import sys
import threading

browser = sys.argv[1]
seen = {}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        host = self.headers.get("Host", "")
        port = host.split(":")[-1] if ":" in host else "80"

        if self.path == "/start":
            self.send_response(302)
            self.send_header("Set-Cookie", "other=keep; Path=/; Max-Age=3600")
            self.send_header("Location", f"http://127.1.0.1:{port}/near")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/near":
            self.send_response(302)
            self.send_header("Set-Cookie", "near=keep; Path=/; Max-Age=3600")
            self.send_header("Location", f"http://127.0.0.1:{port}/flood")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/flood":
            self.send_response(302)
            for i in range(195):
                self.send_header("Set-Cookie", f"c{i}={i}; Path=/; Max-Age=3600")
            self.send_header("Location", f"http://127.0.0.1:{port}/check-127")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/check-127":
            seen["127"] = self.headers.get("Cookie", "")
            self.send_response(302)
            self.send_header("Location", f"http://127.1.0.1:{port}/check-near")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/check-near":
            seen["near"] = self.headers.get("Cookie", "")
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{port}/check-localhost")
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/check-localhost":
            seen["localhost"] = self.headers.get("Cookie", "")
            body = b"<!doctype html><html><body>done</body></html>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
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

# Another loopback address on the same port, whose last two numbers are the first one's: a site of its own.
near_server = Server(("127.1.0.1", port), Handler)
threading.Thread(target=near_server.serve_forever, daemon=True).start()

failed = 0
try:
    for mode, extra in [("sync", []), ("threads", ["--threads"])]:
        seen.clear()
        r = subprocess.run(
            [browser] + extra + ["--run", "--settle-ms=500",
             f"http://localhost:{port}/start"],
            capture_output=True, text=True, timeout=20,
        )
        hdr127 = seen.get("127", "")
        parts = hdr127.split("; ") if hdr127 else []
        ok_cnt = (len(parts) == 164)
        ok_evict = ("c0=0" not in parts) and ("c30=30" not in parts) and ("c31=31" in parts) and ("c194=194" in parts)
        ok_other = (seen.get("localhost", "") == "other=keep") and (seen.get("near", "") == "near=keep")
        if r.returncode == 0 and ok_cnt and ok_evict and ok_other:
            print(f"PASS {mode}: count={len(parts)} evicted=c0..c30 kept=c31..c194 other={seen.get('localhost')!r} near={seen.get('near')!r}")
        else:
            print(f"FAIL {mode}: rc={r.returncode} count={len(parts)} other={seen.get('localhost')!r} near={seen.get('near')!r}")
            failed += 1
finally:
    server.shutdown()
    server.server_close()
    near_server.shutdown()
    near_server.server_close()

if failed:
    print("browser-cookie-domain-cap-host-test: FAIL")
    sys.exit(1)
print("browser-cookie-domain-cap-host-test: PASS")
PY
