#!/bin/sh
# End-to-end host test of the browser window's find bar, with headless weston
# and the windowed browser drawing with the CPU (BROWSER_AUTOPILOT): Ctrl+F
# brings the bar out, an input method's words are searched and counted, the
# places are marked and the bar is drawn at the top right, Esc takes it off;
# a page loaded anew is searched again with the bar still out; a page that
# keeps Ctrl+F for itself gets no bar.  The words are not written to the log.
# Last line: browser-find-window-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-find-window-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
PYTHON=${PYTHON:-/usr/bin/python3}

if [ ! -x "$BROWSER" ]; then
	echo "browser-find-window-host-test: FAIL (missing $BROWSER)"
	exit 1
fi
if [ ! -x /usr/bin/weston ]; then
	echo "browser-find-window-host-test: FAIL (missing /usr/bin/weston)"
	exit 1
fi

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	WORK=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	WORK=$(mktemp -d "$ROOT/build/tmp/browser-find-window.XXXXXX") || exit 1
fi

export TMPDIR="$WORK"
timeout 300 "$PYTHON" -I - "$WORK" "$BROWSER" <<'PY'
import http.server
import os
import socketserver
import struct
import subprocess
import sys
import threading
import time
import zlib

WORK = sys.argv[1]
BROWSER = sys.argv[2]
MARK = (0xff, 0xe0, 0x66)
CURRENT = (0xff, 0x96, 0x32)

failures = 0
run_count = 0


def page(count, script=""):
    words = "".join("<p>the cat number %d</p>" % n for n in range(count))
    return ("<!doctype html><title>t</title>"
            "<style>body{margin:0;background:#203050;color:#ffffff}"
            "div{margin-top:150px}p{margin:8px}</style>"
            "<div>" + words + "</div>" + script).encode()


def start_server():
    reloads = [0]

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            if self.path == "/cats":
                body = page(12)
            elif self.path == "/reload":
                # The first time twelve places and a reload after a while; then thirteen.
                reloads[0] += 1
                if reloads[0] == 1:
                    body = page(12, "<script>setTimeout(function(){location.reload()},3000)</script>")
                else:
                    body = page(13)
            elif self.path == "/keeps":
                body = page(12, "<script>addEventListener('keydown',function(e){e.preventDefault()})</script>")
            else:
                body = b""
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
        allow_reuse_address = True
        daemon_threads = True

    srv = Server(("127.0.0.1", 0), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def run_browser(name, url, script):
    global run_count

    # The compositor's socket path must fit a unix socket address.
    run_count += 1
    rt_dir = os.path.join(WORK, "r%d" % run_count)
    home = os.path.join(WORK, "home-" + name)
    shots = os.path.join(WORK, "shots-" + name)
    for d in (rt_dir, os.path.join(home, "data"), shots, os.path.join(WORK, "tmp-" + name)):
        os.makedirs(d, exist_ok=True)
    os.chmod(rt_dir, 0o700)
    ap_path = os.path.join(WORK, "ap-" + name + ".txt")
    with open(ap_path, "w") as f:
        f.write(script)

    display = "w%d" % os.getpid()
    env = dict(os.environ)
    env.update({
        "XDG_RUNTIME_DIR": rt_dir,
        "WAYLAND_DISPLAY": display,
        "HOME": home,
        "XDG_DATA_HOME": os.path.join(home, "data"),
        "TMPDIR": os.path.join(WORK, "tmp-" + name),
        "BROWSER_AUTOPILOT": ap_path,
        "BROWSER_AUTOPILOT_SHOTS": shots,
    })
    wlog = open(os.path.join(WORK, "weston-" + name + ".log"), "w")
    blog_path = os.path.join(WORK, "browser-" + name + ".log")
    blog = open(blog_path, "w")
    weston = subprocess.Popen(
        ["/usr/bin/weston", "--no-config", "--backend=headless", "--renderer=pixman",
         "--shell=kiosk-shell.so", "--width=1024", "--height=768", "--socket=" + display,
         "--idle-time=0"],
        env=env, stdout=wlog, stderr=wlog)
    sock = os.path.join(rt_dir, display)
    for _ in range(80):
        if os.path.exists(sock):
            break
        time.sleep(0.05)
    browser = subprocess.Popen([BROWSER, "--no-gpu", url], env=env, stdout=blog, stderr=blog)
    rc = -1
    try:
        rc = browser.wait(timeout=60)
    except subprocess.TimeoutExpired:
        pass
    finally:
        for p in (browser, weston):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    p.kill()
        blog.close()
        wlog.close()
    with open(blog_path, "r", errors="replace") as f:
        log_text = f.read()
    return rc, log_text, shots


def read_png(path):
    """The pixels of a PNG the browser wrote (8 bits, RGB or RGBA, no row filter): width, height, rows."""
    with open(path, "rb") as f:
        data = f.read()
    at = 8
    idat = b""
    width = height = kind = 0
    while at < len(data):
        length, tag = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        if tag == b"IHDR":
            width, height, _, kind = struct.unpack(">IIBB", body[:10])
        elif tag == b"IDAT":
            idat += body
        at += 12 + length
    step = 4 if kind == 6 else 3
    raw = zlib.decompress(idat)
    rows = []
    for y in range(height):
        start = y * (width * step + 1)
        assert raw[start] == 0
        line = raw[start + 1:start + 1 + width * step]
        rows.append([tuple(line[x * step:x * step + 3]) for x in range(width)])
    return width, height, rows


def count_colour(picture, colour):
    return sum(row.count(colour) for row in picture[2])


def bar_drawn(picture):
    """Whether the bar stands at the top right: the panel's near white with darker marks on it."""
    width, height, rows = picture
    light = dark = 0
    for y in range(0, 100):
        for x in range(width - 420, width - 8):
            r, g, b = rows[y][x]
            if r > 230 and g > 230 and b > 230:
                light += 1
            elif light > 0 and r < 160 and g < 160 and b < 180 and not (r, g, b) == (0x20, 0x30, 0x50):
                dark += 1
    return light > 5000 and dark > 20


def check(cond, name, detail=""):
    global failures
    if cond:
        print("PASS %s %s" % (name, detail))
    else:
        print("FAIL %s %s" % (name, detail))
        failures += 1


def lines_with(log, start):
    return [line for line in log.splitlines() if line.startswith(start)]


def no_words(log, name):
    check(not [l for l in lines_with(log, "ZBROWSER FIND") if "cat" in l], name + ": the words are not in the log")


srv = start_server()
base = "http://127.0.0.1:%d" % srv.server_port

# Ctrl+F, the words from an input method, the bar and the marks, then Esc.
rc, log, shots = run_browser("cats", base + "/cats",
    "wait-load 30000\nsettle 1500\nkey f ctrl\nsettle 500\nime-commit cat\nsettle 1500\nshot found\n"
    "escape\nsettle 1500\nshot closed\nquit\n")
check(rc == 0, "cats: ends", "rc=%d" % rc)
check("ZBROWSER FIND shown keyboard=1" in log, "cats: Ctrl+F shows the bar")
check("ZBROWSER FIND told count=12 current=1 done=1 capped=0" in log, "cats: twelve places")
check("ZBROWSER FIND hidden" in log, "cats: Esc hides it")
if os.path.exists(os.path.join(shots, "found.png")) and os.path.exists(os.path.join(shots, "closed.png")):
    found = read_png(os.path.join(shots, "found.png"))
    closed = read_png(os.path.join(shots, "closed.png"))
    check(bar_drawn(found), "cats: the bar at the top right")
    check(count_colour(found, CURRENT) > 0, "cats: the current place is marked")
    check(count_colour(found, MARK) > 0, "cats: the other places are marked")
    check(not bar_drawn(closed), "cats: the bar is gone")
    check(count_colour(closed, MARK) == 0 and count_colour(closed, CURRENT) == 0, "cats: the marks are gone")
else:
    check(False, "cats: the pictures")
no_words(log, "cats")

# A page loaded anew is searched again, the bar staying out.
rc, log, shots = run_browser("reload", base + "/reload",
    "wait-load 30000\nsettle 500\nkey f ctrl\nsettle 200\nime-commit cat\nsettle 5000\nshot reloaded\nquit\n")
check(rc == 0, "reload: ends", "rc=%d" % rc)
told = lines_with(log, "ZBROWSER FIND told")
check(any("count=12" in l for l in told), "reload: the first page")
check(any("count=13" in l for l in told), "reload: the page loaded anew")
if os.path.exists(os.path.join(shots, "reloaded.png")):
    picture = read_png(os.path.join(shots, "reloaded.png"))
    check(bar_drawn(picture), "reload: the bar stays")
    check(count_colour(picture, CURRENT) > 0, "reload: the current place is marked")
else:
    check(False, "reload: the picture")
no_words(log, "reload")

# A page that takes Ctrl+F for itself gets no bar.
rc, log, shots = run_browser("keeps", base + "/keeps",
    "wait-load 30000\nsettle 1500\nkey f ctrl\nsettle 1500\nshot kept\nquit\n")
check(rc == 0, "keeps: ends", "rc=%d" % rc)
check("ZBROWSER AUTOPILOT >> key f ctrl" in log and "ZBROWSER FIND shown" not in log, "keeps: no bar")

srv.shutdown()
srv.server_close()

if failures:
    print("browser-find-window-host-test: FAIL (%d failures)" % failures)
    sys.exit(1)
print("browser-find-window-host-test: PASS")
PY
status=$?
[ "$status" = 124 ] && echo "browser-find-window-host-test: FAIL (timeout)"
exit "$status"
