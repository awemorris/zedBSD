#!/bin/sh
# Checks on the Linux host that an HTML <object> element showing an SVG document
# respects Content-Disposition attachment, parent frame-src, response
# X-Frame-Options, and response frame-ancestors, while an <img> element and a
# raster image in <object> remain governed only by their own image/object
# policies.
# Last line: browser-object-image-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-image-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-object-image-policy-host-test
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

RED_HTML = b"<!DOCTYPE html><body style='margin:0;background:rgb(255,0,0)'>red</body>"

# What each kind of file is sent as; "fake" is HTML that says it is a picture.
BODIES = {
    "svg": ("image/svg+xml", RED_SVG),
    "png": ("image/png", RED_PNG),
    "html": ("text/html", RED_HTML),
    "fake": ("image/png", RED_HTML),
}

port_a = [0]
port_b = [0]


def make_handler():
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def send_payload(self, mime, body, extra_headers=None):
            self.send_response(200)
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(len(body)))
            if extra_headers:
                for key, value in extra_headers:
                    self.send_header(key, value)
            try:
                self.end_headers()
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def do_GET(self):
            p = self.path
            kind = p[1:].split("-")[0]
            if kind in BODIES:
                mime, body = BODIES[kind]
                headers = []
                if "-attach" in p:
                    headers.append(("Content-Disposition", 'attachment; filename="a"'))
                elif "-xfo-deny" in p:
                    headers.append(("X-Frame-Options", "DENY"))
                elif "-xfo-same" in p:
                    headers.append(("X-Frame-Options", "SAMEORIGIN"))
                elif "-fa-none" in p:
                    headers.append(("Content-Security-Policy", "frame-ancestors 'none'"))
                self.send_payload(mime, body, headers)
                return

            if p.startswith("/case/"):
                _, _, elem, kind, variant = p.split("/")
                csp = None
                host = port_a[0]
                suffix = "normal"
                if variant == "attach":
                    suffix = "attach"
                elif variant == "xfo-deny":
                    suffix = "xfo-deny"
                elif variant == "xfo-same-cross":
                    host = port_b[0]
                    suffix = "xfo-same"
                elif variant == "fa-none":
                    suffix = "fa-none"
                elif variant == "frame-src-none":
                    csp = "frame-src 'none'; object-src 'self'; img-src 'self'"
                elif variant == "object-src-none":
                    csp = "object-src 'none'; frame-src 'self'; img-src 'self'"

                target = "http://127.0.0.1:%d/%s-%s" % (host, kind, suffix)
                if elem == "object":
                    tag = '<object data="%s" width="64" height="64"></object>' % target
                else:
                    tag = '<img src="%s" width="64" height="64">' % target
                html = (
                    "<!DOCTYPE html><body style='margin:0;background:white'>"
                    + tag
                    + "</body>"
                ).encode("utf-8")
                headers = [("Content-Security-Policy", csp)] if csp else []
                self.send_payload("text/html; charset=utf-8", html, headers)
                return

            self.send_response(404)
            self.end_headers()

    return Handler


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


sa = ThreadingHTTPServer(("127.0.0.1", 0), make_handler())
sb = ThreadingHTTPServer(("127.0.0.1", 0), make_handler())
port_a[0] = sa.server_port
port_b[0] = sb.server_port
threading.Thread(target=sa.serve_forever, daemon=True).start()
threading.Thread(target=sb.serve_forever, daemon=True).start()

# (element, kind, variant, expect_shown)
CASES = [
    # SVG document in <object>: governed by framing and attachment policies.
    ("object", "svg", "normal", True),
    ("object", "svg", "attach", False),
    ("object", "svg", "frame-src-none", False),
    ("object", "svg", "object-src-none", False),
    ("object", "svg", "xfo-deny", False),
    ("object", "svg", "xfo-same-cross", False),
    ("object", "svg", "fa-none", False),
    # SVG in <img>: unaffected by framing and attachment policies.
    ("img", "svg", "attach", True),
    ("img", "svg", "frame-src-none", True),
    ("img", "svg", "xfo-deny", True),
    ("img", "svg", "fa-none", True),
    # Raster PNG in <object>: governed by object-src, not framing or attachment policies.
    ("object", "png", "normal", True),
    ("object", "png", "attach", True),
    ("object", "png", "frame-src-none", True),
    ("object", "png", "object-src-none", False),
    ("object", "png", "xfo-deny", True),
    ("object", "png", "fa-none", True),
    # HTML in <object>: a document, governed by framing.
    ("object", "html", "normal", True),
    ("object", "html", "xfo-deny", False),
    ("object", "html", "fa-none", False),
    # HTML that says it is a picture is never shown as a document.
    ("object", "fake", "normal", False),
    ("object", "fake", "xfo-deny", False),
    ("object", "fake", "fa-none", False),
]

try:
    for elem, kind, variant, expect_shown in CASES:
        url = "http://127.0.0.1:%d/case/%s/%s/%s" % (port_a[0], elem, kind, variant)
        out = os.path.join(work, "%s-%s-%s.ppm" % (elem, kind, variant))
        res = subprocess.run(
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
        red = ppm_red_pixels(out) if os.path.exists(out) else -1
        shown = red > 10
        check(
            res.returncode == 0 and shown == expect_shown,
            "%s/%s/%s: shown=%s (red=%d), expected=%s%s"
            % (
                elem,
                kind,
                variant,
                shown,
                red,
                expect_shown,
                "" if res.returncode == 0 else " (exit %d)" % res.returncode,
            ),
        )
finally:
    sa.shutdown()
    sa.server_close()
    sb.shutdown()
    sb.server_close()

print("browser-object-image-policy-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
