#!/bin/sh
# Host test: selective layout invalidation on web font subset arrival, failure,
# and removal (verifies BROWSER_LAYOUT_CACHE=verify 0 mismatches, byte-for-byte
# PPM equality vs BROWSER_LAYOUT_CACHE=off, and reduced box rebuild count).

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER:-$root/build/browser-linux/bin/browser}"

if [ ! -x "$browser" ]; then
	printf 'browser-font-subset-reuse-host-test: missing %s\n' "$browser" >&2
	exit 1
fi

/usr/bin/python3 - "$browser" <<'PY'
import base64
import glob
import http.server
import os
import re
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time

browser = sys.argv[1]


def has_cp(path, cp):
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError:
        return False
    if len(data) < 12 or data[:4] not in (b"\x00\x01\x00\x00", b"true"):
        return False
    num = struct.unpack(">H", data[4:6])[0]
    cmap_off = None
    for i in range(num):
        tag, _, off, _ = struct.unpack(">4sIII", data[12 + i * 16:28 + i * 16])
        if tag == b"cmap":
            cmap_off = off
            break
    if cmap_off is None:
        return False
    ntab = struct.unpack(">H", data[cmap_off + 2:cmap_off + 4])[0]
    for i in range(ntab):
        _, _, suboff = struct.unpack(">HHI", data[cmap_off + 4 + i * 8:cmap_off + 12 + i * 8])
        off = cmap_off + suboff
        fmt = struct.unpack(">H", data[off:off + 2])[0]
        if fmt == 4:
            segx2 = struct.unpack(">H", data[off + 6:off + 8])[0]
            segs = segx2 // 2
            ends = struct.unpack(f">{segs}H", data[off + 14:off + 14 + segx2])
            starts = struct.unpack(f">{segs}H", data[off + 16 + segx2:off + 16 + 2 * segx2])
            for s, e in zip(starts, ends):
                if s <= cp <= e and s != 0xFFFF:
                    return True
    return False


with_cyr_path = None
no_cyr_path = None
bold_cyr_path = None
for p in sorted(glob.glob("/usr/share/fonts/**/*.ttf", recursive=True)):
    if bold_cyr_path is None and "Bold" in os.path.basename(p) and has_cp(p, 0x41) and has_cp(p, 0x0410):
        bold_cyr_path = p
    if with_cyr_path is None and "Bold" not in os.path.basename(p) and has_cp(p, 0x41) and has_cp(p, 0x0410):
        with_cyr_path = p
    elif no_cyr_path is None and has_cp(p, 0x41) and not has_cp(p, 0x0410):
        no_cyr_path = p
    if with_cyr_path and no_cyr_path and bold_cyr_path:
        break
if bold_cyr_path is None:
    bold_cyr_path = with_cyr_path

if not with_cyr_path or not no_cyr_path:
    print("SKIP: required system TTF fonts not found")
    sys.exit(0)

with open(with_cyr_path, "rb") as f:
    font_cyr = f.read()
with open(no_cyr_path, "rb") as f:
    font_nocyr = f.read()
with open(bold_cyr_path, "rb") as f:
    font_bold = f.read()

font_bold_b64 = base64.b64encode(font_bold).decode("ascii")
corrupt_sfnt = b"\x00\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" + b"\x00" * 64

requested_paths = set()


PAGES = {
    "/cards-592": (
        "<!doctype html><html><head><style>"
        "@font-face { font-family: 'SubFont'; src: url('/cyr-slow.ttf'); unicode-range: U+0400-04FF; }"
        "body { font-family: 'SubFont', sans-serif; margin: 0; font-size: 14px; }"
        ".card { padding: 2px; border: 1px solid #ccc; margin: 1px; }"
        "</style></head><body>"
        + "".join(f"<div class='card'><p>Card item {i} plain ASCII text</p></div>" for i in range(590))
        + "<div class='card'><p>Кириллица 1</p></div>"
        + "<div class='card'><p>Кириллица 2</p></div>"
        + "</body></html>"
    ).encode("utf-8"),

    "/metrics-5chars": (
        "<!doctype html><html><head><style>"
        "@font-face { font-family: 'FHyphen'; src: url('/cyr-slow.ttf'); unicode-range: U+002D; }"
        "@font-face { font-family: 'FEllip'; src: url('/cyr-slow.ttf'); unicode-range: U+2026; }"
        "@font-face { font-family: 'FX'; src: url('/cyr-slow.ttf'); unicode-range: U+0078; }"
        "@font-face { font-family: 'FSpace'; src: url('/cyr-slow.ttf'); unicode-range: U+0020; }"
        "@font-face { font-family: 'FZero'; src: url('/cyr-slow.ttf'); unicode-range: U+0030; }"
        "body { margin: 4px; font-size: 16px; }"
        ".hyp { font-family: 'FHyphen', sans-serif; width: 48px; }"
        ".ell { font-family: 'FEllip', sans-serif; width: 60px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }"
        ".clmp { font-family: 'FEllip', sans-serif; width: 60px; display: -webkit-box; -webkit-box-orient: vertical; -webkit-line-clamp: 2; overflow: hidden; }"
        ".fx { font-family: 'FX', sans-serif; height: 2ex; }"
        ".sp { font-family: 'FSpace', sans-serif; line-height: normal; }"
        ".fz input { font-family: 'FZero', sans-serif; }"
        "</style></head><body>"
        "<div class='hyp'>super&shy;califragilistic</div>"
        "<div class='ell'>very long overflowing line here</div>"
        "<div class='clmp'>first line second line third line fourth line</div>"
        "<div class='fx'>ex box</div>"
        "<div class='sp'>strut line</div>"
        "<div class='fz'><input size='10' value='abc'></div>"
        "</body></html>"
    ).encode("utf-8"),

    "/detached-gc": (
        "<!doctype html><html><head><style>"
        "@font-face { font-family: 'GCF'; src: url('/cyr-very-slow.ttf'); unicode-range: U+0400-04FF; }"
        "body { font-family: 'GCF', sans-serif; margin: 4px; }"
        "</style></head><body>"
        "<div id='gone'>Кириллица удалена</div>"
        "<div id='keep'>Кириллица осталась</div>"
        "<div id='plain'>Plain ASCII</div>"
        "<script>"
        "setTimeout(function(){"
        "  var g = document.getElementById('gone');"
        "  if (g) g.remove();"
        "  g = null;"
        "  var junk = [];"
        "  for (var i = 0; i < 4000; i++) junk.push({ a: i, s: 'x' + i });"
        "  junk = null;"
        "}, 30);"
        "</script></body></html>"
    ).encode("utf-8"),

    "/missing-glyph-async": (
        "<!doctype html><html><head><style>"
        "@font-face { font-family: 'ChainA'; src: url('/cyr-slow.ttf'); unicode-range: U+0400-04FF; }"
        "@font-face { font-family: 'ChainA'; src: url('/nocyr-fast.ttf'); unicode-range: U+0400-04FF; }"
        "body { font-family: 'ChainA', sans-serif; margin: 4px; font-size: 18px; }"
        "</style></head><body>"
        "<p>ASCII paragraph</p>"
        "<p>Кириллица fallback test</p>"
        "</body></html>"
    ).encode("utf-8"),

    "/missing-glyph-sync": (
        "<!doctype html><html><head><style>"
        "@font-face { font-family: 'ChainS'; src: url('/cyr-fast.ttf'); unicode-range: U+0400-04FF; }"
        "@font-face { font-family: 'ChainS'; src: url('/nocyr-fast.ttf'); unicode-range: U+0400-04FF; }"
        "body { font-family: 'ChainS', sans-serif; margin: 4px; font-size: 18px; }"
        "</style></head><body>"
        "<p>ASCII paragraph</p>"
        "<p>Кириллица sync fallback</p>"
        "</body></html>"
    ).encode("utf-8"),

    "/pseudo-svg-events": (
        "<!doctype html><html><head><style>"
        "@font-face { font-family: 'PEF'; src: url('/cyr-slow.ttf'); unicode-range: U+0400-04FF; }"
        "@font-face { font-family: 'FailF'; src: url('/missing-404.ttf'); font-display: fallback; unicode-range: U+0400-04FF; }"
        "body { font-family: 'PEF', sans-serif; margin: 4px; }"
        ".p::before { content: 'Б'; }"
        ".p::after { content: 'В'; }"
        ".up { text-transform: uppercase; }"
        "li::marker { content: 'Г '; }"
        ".fail { font-family: 'FailF', sans-serif; }"
        "</style></head><body>"
        "<div class='p'>plain</div>"
        "<div class='up'>абв</div>"
        "<ul><li>item</li></ul>"
        "<div class='fail'>Кириллица fail</div>"
        "<svg width='120' height='30'><text x='4' y='20' font-family='PEF'>Д</text></svg>"
        "<script>"
        "var log = [];"
        "document.fonts.addEventListener('loadingdone', function(){ log.push('done'); });"
        "document.fonts.ready.then(function(){ log.push('ready'); console.log('EV=' + log.join(',')); });"
        "</script></body></html>"
    ).encode("utf-8"),

    "/fallback-src-data": (
        "<!doctype html><html><head><meta charset=utf-8><style>"
        "@font-face { font-family: 'SubFont'; src: url('/corrupt1.ttf'), url('/corrupt2.ttf'), url('data:font/ttf;base64," + font_bold_b64 + "'); unicode-range: U+0400-04FF; }"
        "body { font-family: 'SubFont', sans-serif; margin: 0; font-size: 20px; }"
        ".card { border: 1px solid #ccc; padding: 2px; margin: 2px; }"
        "</style></head><body>"
        "<div class='card'><p id='cyr'>Кириллица Привет мир</p></div>"
        "<div style='content-visibility:auto;contain-intrinsic-size:20px'>auto</div>"
        + "".join(f"<div class='card'><p>Card item {i} plain ASCII text</p></div>" for i in range(10))
        + "</body></html>"
    ).encode("utf-8"),

    "/composite-add": (
        "<!doctype html><html><head><meta charset=utf-8><style>"
        "@font-face { font-family: 'CompF'; font-weight: 400; src: url('/cyr-fast.ttf'); }"
        "body { font-family: 'CompF', serif; margin: 0; font-size: 16px; }"
        ".card { border: 1px solid #ccc; padding: 2px; margin: 2px; }"
        ".b { font-weight: 700; }"
        "</style></head><body>"
        "<div class='card'><p>Regular full-range Latin text</p></div>"
        "<div class='card'><p class='b'>Bold plain Latin text only</p></div>"
        "<div class='card'><p class='b'>Кириллица жирная</p></div>"
        + "".join(f"<div class='card'><p>Plain item {i}</p></div>" for i in range(4))
        + "<script>"
        "setTimeout(function(){"
        "  var f = new FontFace('CompF', \"url('/bold-slow.ttf')\", { weight: '700', unicodeRange: 'U+0400-045F' });"
        "  document.fonts.add(f);"
        "}, 60);"
        "</script></body></html>"
    ).encode("utf-8"),

    "/composite-404": (
        "<!doctype html><html><head><meta charset=utf-8><style>"
        "@font-face { font-family: 'CompF'; font-weight: 400; src: url('/cyr-fast.ttf'); }"
        "@font-face { font-family: 'CompF'; font-weight: 700; src: url('/missing-slow.ttf'); unicode-range: U+0400-045F; }"
        "body { font-family: 'CompF', serif; margin: 0; font-size: 16px; }"
        ".card { border: 1px solid #ccc; padding: 2px; margin: 2px; }"
        ".b { font-weight: 700; }"
        "</style></head><body>"
        "<div class='card'><p>Regular full-range Latin text</p></div>"
        "<div class='card'><p class='b'>Bold plain Latin text only</p></div>"
        "<div class='card'><p class='b'>Кириллица жирная</p></div>"
        + "".join(f"<div class='card'><p>Plain item {i}</p></div>" for i in range(4))
        + "</body></html>"
    ).encode("utf-8"),

    "/composite-corrupt": (
        "<!doctype html><html><head><meta charset=utf-8><style>"
        "@font-face { font-family: 'CompF'; font-weight: 400; src: url('/cyr-fast.ttf'); }"
        "@font-face { font-family: 'CompF'; font-weight: 700; src: url('/corrupt-slow.ttf'); unicode-range: U+0400-045F; }"
        "body { font-family: 'CompF', serif; margin: 0; font-size: 16px; }"
        ".card { border: 1px solid #ccc; padding: 2px; margin: 2px; }"
        ".b { font-weight: 700; }"
        "</style></head><body>"
        "<div class='card'><p>Regular full-range Latin text</p></div>"
        "<div class='card'><p class='b'>Bold plain Latin text only</p></div>"
        "<div class='card'><p class='b'>Кириллица жирная</p></div>"
        + "".join(f"<div class='card'><p>Plain item {i}</p></div>" for i in range(4))
        + "</body></html>"
    ).encode("utf-8"),

    "/composite-delete": (
        "<!doctype html><html><head><meta charset=utf-8><style>"
        "@font-face { font-family: 'CompF'; font-weight: 400; src: url('/cyr-fast.ttf'); }"
        "body { font-family: 'CompF', serif; margin: 0; font-size: 16px; }"
        ".card { border: 1px solid #ccc; padding: 2px; margin: 2px; }"
        ".b { font-weight: 700; }"
        "</style></head><body>"
        "<div class='card'><p>Regular full-range Latin text</p></div>"
        "<div class='card'><p class='b'>Bold plain Latin text only</p></div>"
        "<div class='card'><p class='b'>Кириллица жирная</p></div>"
        + "".join(f"<div class='card'><p>Plain item {i}</p></div>" for i in range(4))
        + "<script>"
        "var f = new FontFace('CompF', \"url('/bold-fast.ttf')\", { weight: '700', unicodeRange: 'U+0400-045F' });"
        "document.fonts.add(f);"
        "setTimeout(function(){ document.fonts.delete(f); }, 120);"
        "</script></body></html>"
    ).encode("utf-8"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        requested_paths.add(self.path)
        if self.path in PAGES:
            body = PAGES[self.path]
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/cyr-slow.ttf":
            time.sleep(0.08)
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(font_cyr)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(font_cyr)
            return

        if self.path == "/cyr-very-slow.ttf":
            time.sleep(0.15)
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(font_cyr)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(font_cyr)
            return

        if self.path == "/cyr-fast.ttf":
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(font_cyr)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(font_cyr)
            return

        if self.path == "/nocyr-fast.ttf":
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(font_nocyr)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(font_nocyr)
            return

        if self.path in ("/corrupt1.ttf", "/corrupt2.ttf"):
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(corrupt_sfnt)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(corrupt_sfnt)
            return

        if self.path == "/corrupt-slow.ttf":
            time.sleep(0.08)
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(corrupt_sfnt)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(corrupt_sfnt)
            return

        if self.path == "/missing-slow.ttf":
            time.sleep(0.08)
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return

        if self.path == "/bold-slow.ttf":
            time.sleep(0.08)
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(font_bold)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(font_bold)
            return

        if self.path == "/bold-fast.ttf":
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(font_bold)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(font_bold)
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
with tempfile.TemporaryDirectory() as tmp:
    try:
        for path in [
            "/cards-592",
            "/metrics-5chars",
            "/detached-gc",
            "/missing-glyph-async",
            "/missing-glyph-sync",
            "/pseudo-svg-events",
            "/fallback-src-data",
            "/composite-add",
            "/composite-404",
            "/composite-corrupt",
            "/composite-delete",
        ]:
            url = f"http://127.0.0.1:{port}{path}"
            if path == "/fallback-src-data":
                extra_flags = []
                render_flags = ["--render-frames=3", "--width=260", "--height=240", "--settle-ms=0"]
            elif path == "/missing-glyph-sync":
                extra_flags = []
                render_flags = ["--width=320", "--height=240", "--settle-ms=600"]
            else:
                extra_flags = ["--threads"]
                render_flags = ["--width=320", "--height=240", "--settle-ms=600"]

            # 1. Verify mode (0 layout mismatches).
            requested_paths.clear()
            env_v = os.environ.copy()
            env_v["BROWSER_LAYOUT_CACHE"] = "verify"
            if path == "/fallback-src-data":
                ppm_v = os.path.join(tmp, "fallback_v.ppm")
                rv = subprocess.run(
                    [browser, "--render", f"--output={ppm_v}"] + render_flags + [url],
                    env=env_v, capture_output=True, text=True, timeout=30,
                )
            else:
                rv = subprocess.run(
                    [browser] + extra_flags + ["--run", "--settle-ms=600", url],
                    env=env_v, capture_output=True, text=True, timeout=30,
                )
            combined_v = rv.stdout + "\n" + rv.stderr
            if rv.returncode != 0 or "mismatch" in combined_v.lower():
                print(f"FAIL {path} verify: rc={rv.returncode} out={combined_v.strip()!r}")
                failed += 1
                continue
            if path == "/missing-glyph-async" and not ("/nocyr-fast.ttf" in requested_paths and "/cyr-slow.ttf" in requested_paths):
                print(f"FAIL {path} missing expected font requests: {sorted(requested_paths)}")
                failed += 1
                continue
            if path == "/missing-glyph-sync" and not ("/nocyr-fast.ttf" in requested_paths and "/cyr-fast.ttf" in requested_paths):
                print(f"FAIL {path} missing expected font requests: {sorted(requested_paths)}")
                failed += 1
                continue
            if path == "/pseudo-svg-events" and "EV=done,ready" not in combined_v:
                print(f"FAIL {path} missing EV=done,ready: out={combined_v.strip()!r}")
                failed += 1
                continue

            # 2. Render ON vs OFF byte-for-byte PPM comparison.
            ppm_on = os.path.join(tmp, path.strip("/") + "_on.ppm")
            ppm_off = os.path.join(tmp, path.strip("/") + "_off.ppm")
            env_on = os.environ.copy()
            env_on.pop("BROWSER_LAYOUT_CACHE", None)
            env_off = os.environ.copy()
            env_off["BROWSER_LAYOUT_CACHE"] = "off"

            ron = subprocess.run(
                [browser] + extra_flags + ["--render", f"--output={ppm_on}", "--stats"] + render_flags + [url],
                env=env_on, capture_output=True, text=True, timeout=30,
            )
            roff = subprocess.run(
                [browser] + extra_flags + ["--render", f"--output={ppm_off}", "--stats"] + render_flags + [url],
                env=env_off, capture_output=True, text=True, timeout=30,
            )
            if ron.returncode != 0 or roff.returncode != 0:
                print(f"FAIL {path} render: rc_on={ron.returncode} rc_off={roff.returncode}")
                failed += 1
                continue

            with open(ppm_on, "rb") as f1, open(ppm_off, "rb") as f2:
                b1 = f1.read()
                b2 = f2.read()
            if b1 != b2 or len(b1) == 0:
                print(f"FAIL {path} ppm mismatch: len_on={len(b1)} len_off={len(b2)}")
                failed += 1
                continue

            # 3. For /cards-592, check selective reuse drastically reduces rebuilt boxes.
            if path == "/cards-592":
                m_on = re.search(r"layout\.boxes\.made\.count=(\d+)", ron.stdout + ron.stderr)
                m_off = re.search(r"layout\.boxes\.made\.count=(\d+)", roff.stdout + roff.stderr)
                made_on = int(m_on.group(1)) if m_on else 0
                made_off = int(m_off.group(1)) if m_off else 0
                if made_on == 0 or made_off == 0 or made_on >= made_off:
                    print(f"FAIL {path} reuse count: made_on={made_on} made_off={made_off}")
                    failed += 1
                    continue
                print(f"PASS {path}: verify=0 ppm=exact made_on={made_on} vs made_off={made_off}")
            else:
                print(f"PASS {path}: verify=0 ppm=exact")
    finally:
        server.shutdown()
        server.server_close()

if failed:
    print("browser-font-subset-reuse-host-test: FAIL")
    sys.exit(1)
print("browser-font-subset-reuse-host-test: PASS")
PY
