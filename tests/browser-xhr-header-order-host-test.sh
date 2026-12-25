#!/bin/sh
# Checks on the Linux host that XMLHttpRequest.getAllResponseHeaders() returns
# response headers sorted in legacy-uppercased-byte ascending order, with
# duplicate header names combined by ", ", unaffected by page mutations of
# Array.prototype.sort or String.prototype.toUpperCase.
# Last line: browser-xhr-header-order-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xhr-header-order-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xhr-header-order}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-xhr-header-order-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import json, subprocess, sys, threading
from http.server import BaseHTTPRequestHandler, HTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def send_raw_response(self, headers, body):
        payload = body.encode("utf-8")
        lines = ["HTTP/1.1 200 OK"]
        for name, value in headers:
            lines.append("%s: %s" % (name, value))
        lines.append("Content-Length: %d" % len(payload))
        lines.append("Connection: close")
        raw = ("\r\n".join(lines) + "\r\n\r\n").encode("ascii") + payload
        self.wfile.write(raw)
        self.wfile.flush()

    def do_GET(self):
        if self.path == "/page":
            html = """<!DOCTYPE html><meta charset="utf-8"><script>
function fetchHeaders(path) {
  var x = new XMLHttpRequest();
  x.open('GET', path, false);
  x.send();
  return x.getAllResponseHeaders();
}
var r1 = fetchHeaders('/case1');
var r2 = fetchHeaders('/case2');
var r3 = fetchHeaders('/case3');
var x4 = new XMLHttpRequest();
x4.open('GET', '/case1', false);
x4.send();
Array.prototype.sort = function () { throw new Error('broken sort'); };
String.prototype.toUpperCase = function () { throw new Error('broken toUpperCase'); };
var r4 = x4.getAllResponseHeaders();
console.log('RESULT ' + JSON.stringify({ r1: r1, r2: r2, r3: r3, r4: r4 }));
</script>"""
            self.send_raw_response([("Content-Type", "text/html; charset=utf-8")], html)
        elif self.path == "/case1":
            self.send_raw_response([
                ("X-B", "2"),
                ("X-A", "1"),
                ("Content-Type", "text/plain"),
            ], "ok")
        elif self.path == "/case2":
            self.send_raw_response([
                ("x_b", "under"),
                ("xab", "alpha"),
                ("Content-Type", "text/plain"),
            ], "ok")
        elif self.path == "/case3":
            self.send_raw_response([
                ("X-Dup", "a"),
                ("X-Dup", "b"),
                ("Content-Type", "text/plain"),
            ], "ok")
        else:
            self.send_response(404)
            self.end_headers()


server = HTTPServer(("127.0.0.1", 0), Handler)
port = server.server_port
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()

try:
    url = "http://127.0.0.1:%d/page" % port
    result = subprocess.run([browser, "--run", url], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=30)
finally:
    server.shutdown()
    server.server_close()

if result.returncode != 0:
    print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))

data = None
for line in result.stdout.splitlines():
    if line.startswith("RESULT "):
        data = json.loads(line[len("RESULT "):])
        break

check(data is not None, "page printed RESULT JSON")

if data is not None:
    def header_names(raw):
        return [line.split(": ", 1)[0] for line in raw.split("\r\n") if line]

    def header_lines(raw):
        return [line for line in raw.split("\r\n") if line]

    # (1) X-B, X-A, Content-Type -> sorted by name ascending
    names1 = header_names(data["r1"])
    exp1 = ["content-length", "content-type", "x-a", "x-b"]
    # Filter to the headers we sent so any transport header does not mask order.
    got1 = [n for n in names1 if n in exp1]
    check(got1 == exp1, "(1) X-B, X-A, Content-Type sorted by name (got %s, expected %s)" % (got1, exp1))

    # (2) x_b and xab -> legacy-uppercased-byte order puts xab ('XAB') before x_b ('X_B')
    names2 = header_names(data["r2"])
    got2 = [n for n in names2 if n in ("x_b", "xab")]
    check(got2 == ["xab", "x_b"], "(2) xab before x_b in legacy-uppercased-byte order (got %s)" % (got2,))

    # (3) duplicate header combined into one "a, b" line
    lines3 = header_lines(data["r3"])
    dup_lines = [l for l in lines3 if l.startswith("x-dup:")]
    check(dup_lines == ["x-dup: a, b"], "(3) duplicate header combined as 'x-dup: a, b' (got %s)" % (dup_lines,))

    # (4) same result after page mutates Array.prototype.sort and String.prototype.toUpperCase
    check(data["r4"] == data["r1"], "(4) unaffected by broken Array.prototype.sort and String.prototype.toUpperCase")

print("browser-xhr-header-order-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
