#!/bin/sh
# Verifies on the Linux host that while a web font is loading, text falls back
# to the next open web font in the font-family chain rather than dropping to
# the default face:
#   - All five font-display values (auto, block, swap, fallback, optional) take
#     the next open web font's metrics while loading.
#   - font-display: block keeps glyphs invisible during the block period while
#     font-display: swap paints them visibly with the next open web font.
#   - unicode-range partial fonts apply waiting only to covered code points and
#     fall through partial loaded fallbacks for uncovered code points.
#   - Two consecutive waiting fonts do not trigger a fetch for the second while
#     the first is still loading, yet still use a third already-open web font.
# Last line: browser-font-waiting-fallback-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-waiting-fallback-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-waiting-fallback}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-waiting-fallback-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

cat >"$work/snap.c" <<'EOF'
#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SNAP_W 300
#define SNAP_H 240

int
main(int argc, char **argv)
{
	struct browser_callbacks cb;
	struct browser_view_options opt;
	struct browser_fonts fonts;
	struct browser_view *view;
	uint32_t *pixels;
	size_t band;
	size_t y;
	size_t x;
	size_t ink[4];
	int err;

	if (argc < 2)
		return 2;
	browser_threads_set(browser_threads_posix());
	memset(&cb, 0, sizeof(cb));
	memset(&fonts, 0, sizeof(fonts));
	memset(&opt, 0, sizeof(opt));
	opt.version = BROWSER_API_VERSION;
	opt.fonts = &fonts;
	opt.callbacks = &cb;
	opt.stack_base = __builtin_frame_address(0);
	opt.width = SNAP_W;
	opt.height = SNAP_H;
	opt.fetch = BROWSER_FETCH_BACKGROUND;
	opt.threading = BROWSER_THREADING_OWN;
	err = browser_view_create(&opt, &view);
	if (err != 0) {
		fprintf(stderr, "snap: create=%d\n", err);
		return 1;
	}
	err = browser_view_load(view, argv[1]);
	if (err != 0) {
		fprintf(stderr, "snap: load=%d\n", err);
		browser_view_destroy(view);
		return 1;
	}
	usleep(300000);
	pixels = malloc((size_t)SNAP_W * (size_t)SNAP_H * sizeof(*pixels));
	if (pixels == NULL) {
		browser_view_destroy(view);
		return 1;
	}
	memset(pixels, 0xff, (size_t)SNAP_W * (size_t)SNAP_H * sizeof(*pixels));
	err = browser_view_draw_pixels(view, pixels, SNAP_W, SNAP_H, (size_t)SNAP_W * sizeof(*pixels));
	if (err != 0) {
		fprintf(stderr, "snap: draw=%d\n", err);
		free(pixels);
		browser_view_destroy(view);
		return 1;
	}
	for (band = 0; band < 4; band++) {
		ink[band] = 0;
		for (y = band * 60; y < (band + 1) * 60; y++) {
			for (x = 0; x < SNAP_W; x++) {
				if ((pixels[y * SNAP_W + x] & 0x00ffffffU) != 0x00ffffffU)
					ink[band]++;
			}
		}
	}
	printf("RENDER_INK block=%zu swap=%zu partial_a=%zu partial_b=%zu\n",
	       ink[0], ink[1], ink[2], ink[3]);
	free(pixels);
	browser_view_destroy(view);
	return 0;
}
EOF

${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I"$root/apps/keiland/include" -I"$root" \
	"$work/snap.c" \
	"$root/userland/tests/browser-threads/threads-posix.c" \
	-L"$root/build/browser-linux/lib" -lbrowser -lpthread \
	-Wl,-rpath,"$root/build/browser-linux/lib" -Wl,-rpath-link,"$root/build/browser-linux/lib" \
	-o "$work/snap" || { echo "browser-font-waiting-fallback-host-test: FAIL (snap build)"; exit 1; }

"$python" -I - "$work" "$browser" "$work/snap" <<'PY'
import base64, http.server, os, subprocess, sys, threading, time
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

work, browser, snap = sys.argv[1], sys.argv[2], sys.argv[3]

def make_ttf(path, advance, glyphs):
    builder = FontBuilder(1000, isTTF=True)
    order = [".notdef", "space"] + list(glyphs)
    cmap = {32: "space"}
    glyf = {".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph()}
    hmtx = {".notdef": (500, 0), "space": (advance, 0)}
    for ch in glyphs:
        pen = TTGlyphPen(None)
        pen.moveTo((20, 0))
        pen.lineTo((20, 700))
        pen.lineTo((advance - 20, 700))
        pen.lineTo((advance - 20, 0))
        pen.closePath()
        cmap[ord(ch)] = ch
        glyf[ch] = pen.glyph()
        hmtx[ch] = (advance, 20)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap(cmap)
    builder.setupGlyf(glyf)
    builder.setupHorizontalMetrics(hmtx)
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "TestFont", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    full = os.path.join(work, path)
    builder.font.save(full)
    with open(full, "rb") as fp:
        return fp.read()

fast_bytes = make_ttf("fast.ttf", 900, ["a", "b"])
partial_bytes = make_ttf("partial.ttf", 1300, ["a"])
slow_bytes = make_ttf("slow.ttf", 500, ["a", "b"])

fast_b64 = base64.b64encode(fast_bytes).decode("ascii")
partial_b64 = base64.b64encode(partial_bytes).decode("ascii")

layout_html = f"""<!DOCTYPE html>
<html><head><meta charset="utf-8"><style>
@font-face {{
  font-family: "FastFont";
  src: url("data:font/ttf;base64,{fast_b64}") format("truetype");
}}
@font-face {{
  font-family: "FastPartial";
  src: url("data:font/ttf;base64,{partial_b64}") format("truetype");
  unicode-range: U+0061;
}}
@font-face {{ font-family: "SlowAuto"; src: url("/slow-auto.ttf") format("truetype"); font-display: auto; }}
@font-face {{ font-family: "SlowBlock"; src: url("/slow-block.ttf") format("truetype"); font-display: block; }}
@font-face {{ font-family: "SlowSwap"; src: url("/slow-swap.ttf") format("truetype"); font-display: swap; }}
@font-face {{ font-family: "SlowFallback"; src: url("/slow-fallback.ttf") format("truetype"); font-display: fallback; }}
@font-face {{ font-family: "SlowOptional"; src: url("/slow-optional.ttf") format("truetype"); font-display: optional; }}
@font-face {{ font-family: "SlowPartial"; src: url("/slow-partial.ttf") format("truetype"); font-display: block; unicode-range: U+0061; }}
@font-face {{ font-family: "SlowOne"; src: url("/slow-one.ttf") format("truetype"); font-display: swap; }}
@font-face {{ font-family: "SlowTwo"; src: url("/slow-two.ttf") format("truetype"); font-display: swap; }}
span {{ font-size: 40px; white-space: nowrap; }}
</style></head><body>
<span id="ref_def" style="font-family: sans-serif;">aaaaa</span>
<span id="ref_fast" style="font-family: 'FastFont', sans-serif;">aaaaa</span>
<span id="ref_part" style="font-family: 'FastPartial', sans-serif;">aaaaa</span>
<span id="t_auto" style="font-family: 'SlowAuto', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_block" style="font-family: 'SlowBlock', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_swap" style="font-family: 'SlowSwap', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_fallback" style="font-family: 'SlowFallback', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_optional" style="font-family: 'SlowOptional', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_part_a" style="font-family: 'SlowSwap', 'FastPartial', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_part_b" style="font-family: 'SlowSwap', 'FastPartial', 'FastFont', sans-serif;">bbbbb</span>
<span id="t_spart_a" style="font-family: 'SlowPartial', 'FastFont', sans-serif;">aaaaa</span>
<span id="t_spart_b" style="font-family: 'SlowPartial', 'FastFont', sans-serif;">bbbbb</span>
<span id="t_two" style="font-family: 'SlowOne', 'SlowTwo', 'FastFont', sans-serif;">aaaaa</span>
<script>
function measure(tag) {{
  var ids = [
    "ref_def", "ref_fast", "ref_part",
    "t_auto", "t_block", "t_swap", "t_fallback", "t_optional",
    "t_part_a", "t_part_b", "t_spart_a", "t_spart_b", "t_two"
  ];
  var parts = [];
  for (var i = 0; i < ids.length; i++) {{
    parts.push(ids[i] + "=" + document.getElementById(ids[i]).getBoundingClientRect().width.toFixed(1));
  }}
  console.log(tag + " " + parts.join(" "));
}}
setTimeout(function () {{ measure("T50"); }}, 50);
setTimeout(function () {{ measure("T250"); }}, 250);
</script></body></html>""".encode("utf-8")

render_html = f"""<!DOCTYPE html>
<html><head><meta charset="utf-8"><style>
body {{ margin: 0; background: #fff; color: #000; }}
@font-face {{
  font-family: "FastFont";
  src: url("data:font/ttf;base64,{fast_b64}") format("truetype");
}}
@font-face {{ font-family: "SlowBlock"; src: url("/slow-rblock.ttf") format("truetype"); font-display: block; }}
@font-face {{ font-family: "SlowSwap"; src: url("/slow-rswap.ttf") format("truetype"); font-display: swap; }}
@font-face {{ font-family: "SlowPartial"; src: url("/slow-rpart.ttf") format("truetype"); font-display: block; unicode-range: U+0061; }}
div {{ height: 60px; line-height: 60px; font-size: 40px; white-space: nowrap; }}
</style></head><body>
<div style="font-family: 'SlowBlock', 'FastFont', sans-serif;">aaaaa</div>
<div style="font-family: 'SlowSwap', 'FastFont', sans-serif;">aaaaa</div>
<div style="font-family: 'SlowPartial', 'FastFont', sans-serif;">aaaaa</div>
<div style="font-family: 'SlowPartial', 'FastFont', sans-serif;">bbbbb</div>
</body></html>""".encode("utf-8")

requested = []
req_lock = threading.Lock()
stop_event = threading.Event()

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass
    def do_GET(self):
        with req_lock:
            requested.append(self.path)
        if self.path.startswith("/slow-r"):
            stop_event.wait(3.0)
            return
        if self.path.startswith("/slow-"):
            stop_event.wait(1.5)
            self.send_response(200)
            self.send_header("Content-Type", "font/ttf")
            self.send_header("Content-Length", str(len(slow_bytes)))
            self.end_headers()
            try:
                self.wfile.write(slow_bytes)
            except BrokenPipeError:
                pass
        elif self.path == "/layout.html":
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(layout_html)))
            self.end_headers()
            self.wfile.write(layout_html)
        elif self.path == "/render.html":
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(render_html)))
            self.end_headers()
            self.wfile.write(render_html)
        else:
            self.send_response(404)
            self.end_headers()

def count_band_ink(ppm_path, y0, y1):
    with open(ppm_path, "rb") as fp:
        magic = fp.readline().strip()
        assert magic == b"P6", magic
        line = fp.readline()
        while line.startswith(b"#"):
            line = fp.readline()
        w, h = map(int, line.split())
        maxv = int(fp.readline().strip())
        assert maxv == 255
        data = fp.read()
    ink = 0
    for y in range(y0, y1):
        row_off = y * w * 3
        for x in range(w):
            p = row_off + x * 3
            if data[p] < 250 or data[p + 1] < 250 or data[p + 2] < 250:
                ink += 1
    return ink

server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
port = server.server_address[1]
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()

failures = []

try:
    res = subprocess.run(
        [browser, "--run", "--threads", "--settle-ms=400", f"http://127.0.0.1:{port}/layout.html"],
        capture_output=True, text=True, timeout=15
    )
    print(res.stdout, end="")
    if res.stderr:
        print(res.stderr, file=sys.stderr, end="")

    parsed = {}
    for line in res.stdout.splitlines():
        toks = line.strip().split()
        if toks and toks[0] in ("T50", "T250"):
            d = {}
            for kv in toks[1:]:
                if "=" in kv:
                    k, v = kv.split("=", 1)
                    d[k] = float(v)
            parsed[toks[0]] = d

    for tag in ("T50", "T250"):
        if tag not in parsed:
            failures.append(f"missing {tag} output")
            continue
        d = parsed[tag]
        ref_fast = d["ref_fast"]
        ref_part = d["ref_part"]
        for key in ("t_auto", "t_block", "t_swap", "t_fallback", "t_optional", "t_part_b", "t_spart_a", "t_spart_b", "t_two"):
            if abs(d[key] - ref_fast) > 1.0:
                failures.append(f"{tag} {key}={d[key]} expected ref_fast={ref_fast}")
        if abs(d["t_part_a"] - ref_part) > 1.0:
            failures.append(f"{tag} t_part_a={d['t_part_a']} expected ref_part={ref_part}")

    with req_lock:
        reqs_snapshot = list(requested)
    print("REQUESTS", " ".join(sorted(set(reqs_snapshot))))
    if "/slow-one.ttf" not in reqs_snapshot:
        failures.append("expected /slow-one.ttf to be requested")
    if "/slow-two.ttf" in reqs_snapshot:
        failures.append("unexpected /slow-two.ttf request while /slow-one.ttf is waiting")

    rres = subprocess.run(
        [snap, f"http://127.0.0.1:{port}/render.html"],
        capture_output=True, text=True, timeout=15
    )
    print(rres.stdout, end="")
    if rres.returncode != 0:
        failures.append(f"snap failed rc={rres.returncode}")
    else:
        inks = {}
        for line in rres.stdout.splitlines():
            toks = line.strip().split()
            if toks and toks[0] == "RENDER_INK":
                for kv in toks[1:]:
                    k, v = kv.split("=", 1)
                    inks[k] = int(v)
        if not inks:
            failures.append("missing RENDER_INK output")
        else:
            if inks.get("block", -1) != 0:
                failures.append(f"block period should be hidden (ink={inks.get('block')})")
            if inks.get("swap", 0) < 4000:
                failures.append(f"swap period should paint FastFont visibly (ink={inks.get('swap')})")
            if inks.get("partial_a", -1) != 0:
                failures.append(f"unicode-range covered 'a' should be hidden during block (ink={inks.get('partial_a')})")
            if inks.get("partial_b", 0) < 4000:
                failures.append(f"unicode-range uncovered 'b' should paint FastFont visibly (ink={inks.get('partial_b')})")
finally:
    stop_event.set()
    server.shutdown()

if failures:
    for f in failures:
        print("FAIL:", f)
    print("browser-font-waiting-fallback-host-test: FAIL")
    sys.exit(1)

print("browser-font-waiting-fallback-host-test: PASS")
PY
