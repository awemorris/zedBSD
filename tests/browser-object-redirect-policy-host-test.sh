#!/bin/sh
# Checks on the Linux host that an HTML <object> element's redirect chain is
# checked against the embedding document's frame-src policy at intermediate
# hops across HTML, SVG, PNG, and unknown response types, matching <iframe>
# behavior and firing a single securitypolicyviolation event per blocked load
# without affecting <img>.
# Last line: browser-object-redirect-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-redirect-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-object-redirect-policy-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os
import struct
import subprocess
import sys
import threading
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0


def make_png(width, height, r, g, b):
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    raw = b"".join(b"\x00" + bytes([r, g, b]) * width for _ in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(raw))
        + chunk(b"IEND", b"")
    )


def ppm_red_pixels(path):
    with open(path, "rb") as f:
        data = f.read()
    idx = 0
    tokens = []
    while len(tokens) < 4:
        while idx < len(data) and data[idx] in b" \t\r\n":
            idx += 1
        if data[idx : idx + 1] == b"#":
            while idx < len(data) and data[idx] != 10:
                idx += 1
            continue
        start = idx
        while idx < len(data) and data[idx] not in b" \t\r\n":
            idx += 1
        tokens.append(data[start:idx])
    idx += 1
    rgb = data[idx:]
    red = 0
    for i in range(0, len(rgb) - 2, 3):
        if rgb[i] > 200 and rgb[i + 1] < 50 and rgb[i + 2] < 50:
            red += 1
    return red


RED_PNG = make_png(32, 32, 255, 0, 0)
RED_SVG = (
    b'<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">'
    b'<rect width="64" height="64" fill="rgb(255,0,0)"/></svg>'
)
RED_HTML = (
    b'<!DOCTYPE html><body style="margin:0;background:rgb(255,0,0);'
    b'width:64px;height:64px">OK</body>'
)
UNKNOWN_BODY = b"\x00\x01\x02\x03\x04\x05\x06\x07unknown"

port_a = [0]
port_b = [0]
reqs = []
lock = threading.Lock()


def make_handler(origin_name):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            with lock:
                reqs.append((origin_name, self.path))
            p = self.path
            if p.startswith("/hop1/"):
                kind = p[6:]
                self.send_response(302)
                self.send_header(
                    "Location", "http://127.0.0.1:%d/hop2/%s" % (port_b[0], kind)
                )
                self.end_headers()
                return
            if p.startswith("/hop2/"):
                kind = p[6:]
                self.send_response(302)
                self.send_header(
                    "Location", "http://127.0.0.1:%d/final/%s" % (port_a[0], kind)
                )
                self.end_headers()
                return
            if p.startswith("/final/"):
                kind = p[7:]
                self.send_response(200)
                if kind == "html":
                    self.send_header("Content-Type", "text/html; charset=utf-8")
                    body = RED_HTML
                elif kind == "svg":
                    self.send_header("Content-Type", "image/svg+xml")
                    body = RED_SVG
                elif kind == "png":
                    self.send_header("Content-Type", "image/png")
                    body = RED_PNG
                else:
                    body = UNKNOWN_BODY
                self.send_header("Content-Length", str(len(body)))
                try:
                    self.end_headers()
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            if p.startswith("/case/"):
                _, _, elem, mode, policy, kind = p.split("/")
                if policy == "block":
                    csp = "frame-src 'self'; object-src *"
                else:
                    csp = "frame-src *; object-src *"
                if mode == "redir":
                    target = "http://127.0.0.1:%d/hop1/%s" % (port_a[0], kind)
                else:
                    target = "http://127.0.0.1:%d/final/%s" % (port_a[0], kind)

                if elem == "object":
                    tag = '<object data="%s" width="64" height="64"></object>' % target
                elif elem == "embed":
                    tag = '<embed src="%s" width="64" height="64">' % target
                elif elem == "iframe":
                    tag = (
                        '<iframe src="%s" width="64" height="64" style="border:0"></iframe>'
                        % target
                    )
                else:
                    tag = '<img src="%s" width="64" height="64">' % target

                body = (
                    '<!DOCTYPE html><body style="margin:0;background:white">'
                    "<script>"
                    "window.__spv = [];"
                    'document.addEventListener("securitypolicyviolation", function(e) {'
                    '  window.__spv.push(e.effectiveDirective);'
                    "});"
                    "</script>"
                    + tag
                    + '<script>setTimeout(function() {'
                    '  var el = document.querySelector("object,embed,iframe");'
                    '  var txt = "";'
                    '  try { if (el && el.contentDocument && el.contentDocument.body) txt = el.contentDocument.body.textContent.trim(); } catch (e) {}'
                    '  console.log("DOC_TEXT " + txt);'
                    '  console.log("SPV_TOTAL " + window.__spv.length + " " + window.__spv.join(","));'
                    "}, 250);</script></body>"
                ).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", csp)
                self.send_header("Content-Length", str(len(body)))
                try:
                    self.end_headers()
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            self.send_response(404)
            self.end_headers()

    return Handler


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


sa = ThreadingHTTPServer(("127.0.0.1", 0), make_handler("A"))
sb = ThreadingHTTPServer(("127.0.0.1", 0), make_handler("B"))
port_a[0], port_b[0] = sa.server_port, sb.server_port
threading.Thread(target=sa.serve_forever, daemon=True).start()
threading.Thread(target=sb.serve_forever, daemon=True).start()

# (elem, mode, policy, kind, expect_b_req, expect_shown, expect_spv_count, expect_directive)
CASES = [
    # 4 types with redirect blocked by frame-src 'self'
    ("object", "redir", "block", "html", False, False, 1, "frame-src"),
    ("object", "redir", "block", "svg", False, False, 1, "frame-src"),
    ("object", "redir", "block", "png", False, False, 1, "frame-src"),
    ("object", "redir", "block", "unknown", False, False, 1, "frame-src"),
    # 4 types with redirect allowed by frame-src *
    ("object", "redir", "allow", "html", True, True, 0, ""),
    ("object", "redir", "allow", "svg", True, True, 0, ""),
    ("object", "redir", "allow", "png", True, True, 0, ""),
    ("object", "redir", "allow", "unknown", True, False, 0, ""),
    # Direct (no redirect) under frame-src 'self'
    ("object", "direct", "block", "html", False, True, 0, ""),
    ("object", "direct", "block", "svg", False, True, 0, ""),
    ("object", "direct", "block", "png", False, True, 0, ""),
    # embed: 4 types with redirect blocked by frame-src 'self'
    ("embed", "redir", "block", "html", False, False, 1, "frame-src"),
    ("embed", "redir", "block", "svg", False, False, 1, "frame-src"),
    ("embed", "redir", "block", "png", False, False, 1, "frame-src"),
    ("embed", "redir", "block", "unknown", False, False, 1, "frame-src"),
    # embed: 4 types with redirect allowed by frame-src *
    ("embed", "redir", "allow", "html", True, False, 0, ""),
    ("embed", "redir", "allow", "svg", True, True, 0, ""),
    ("embed", "redir", "allow", "png", True, True, 0, ""),
    ("embed", "redir", "allow", "unknown", True, False, 0, ""),
    # embed: direct (no redirect) under frame-src 'self'
    ("embed", "direct", "block", "svg", False, True, 0, ""),
    ("embed", "direct", "block", "png", False, True, 0, ""),
    # iframe parity on blocked and allowed redirect
    ("iframe", "redir", "block", "html", False, False, 1, "frame-src"),
    ("iframe", "redir", "allow", "html", True, True, 0, ""),
    # img remains unaffected by frame-src
    ("img", "redir", "block", "png", True, True, 0, ""),
]

try:
    for elem, mode, policy, kind, exp_b, exp_shown, exp_spv, exp_dir in CASES:
        url = "http://127.0.0.1:%d/case/%s/%s/%s/%s" % (
            port_a[0],
            elem,
            mode,
            policy,
            kind,
        )
        # 1. Check violation event count & B requests via --run
        with lock:
            reqs.clear()
        run_res = subprocess.run(
            [browser, "--threads", "--run", "--settle-ms=500", url],
            cwd=work,
            capture_output=True,
            text=True,
            errors="replace",
            timeout=60,
        )
        with lock:
            hit_b_run = any(o == "B" for o, _ in reqs)
        spv_lines = [
            l for l in run_res.stdout.splitlines() if l.startswith("SPV_TOTAL ")
        ]
        got_spv = -1
        got_dir = ""
        if spv_lines:
            parts = spv_lines[-1].split(" ", 2)
            got_spv = int(parts[1])
            got_dir = parts[2] if len(parts) > 2 else ""

        doc_lines = [
            l for l in run_res.stdout.splitlines() if l.startswith("DOC_TEXT ")
        ]
        doc_text = doc_lines[-1][9:] if doc_lines else ""

        # 2. Check rendered display & B requests via --render
        with lock:
            reqs.clear()
        out = os.path.join(work, "%s-%s-%s-%s.ppm" % (elem, mode, policy, kind))
        ren_res = subprocess.run(
            [
                browser,
                "--threads",
                "--render",
                "--width=128",
                "--height=128",
                "--settle-ms=500",
                "--output=" + out,
                url,
            ],
            cwd=work,
            capture_output=True,
            text=True,
            errors="replace",
            timeout=60,
        )
        with lock:
            hit_b_ren = any(o == "B" for o, _ in reqs)
        red = ppm_red_pixels(out) if os.path.exists(out) else -1
        if (elem == "object" or elem == "embed") and kind == "html":
            shown = doc_text == "OK"
        else:
            shown = red > 10
        hit_b = hit_b_run or hit_b_ren
        ok = (
            run_res.returncode == 0
            and ren_res.returncode == 0
            and hit_b == exp_b
            and shown == exp_shown
            and got_spv == exp_spv
            and (exp_spv == 0 or got_dir == exp_dir)
        )
        check(
            ok,
            "%s/%s/%s/%s: hit_b=%s(exp %s) shown=%s(red=%d,exp %s) spv=%d:%s(exp %d:%s)"
            % (
                elem,
                mode,
                policy,
                kind,
                hit_b,
                exp_b,
                shown,
                red,
                exp_shown,
                got_spv,
                got_dir,
                exp_spv,
                exp_dir,
            ),
        )
finally:
    sa.shutdown()
    sa.server_close()
    sb.shutdown()
    sb.server_close()

print(
    "browser-object-redirect-policy-host-test: %s"
    % ("PASS" if failures == 0 else "FAIL")
)
sys.exit(0 if failures == 0 else 1)
PY
