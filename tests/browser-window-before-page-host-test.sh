#!/bin/sh
# End-to-end host test of the browser window while its first page has not
# arrived, with headless weston and the windowed browser drawing with the CPU
# (BROWSER_AUTOPILOT): the window is on the screen with an empty page while
# the server keeps the first page back, stays there when Esc stops the load,
# and loads the location again from there; a tab opened on a late page shows
# the empty page and not the tab before; a page that is there at once is the
# first picture of the window.
# Last line: browser-window-before-page-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-window-before-page-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)
NAME=browser-window-before-page-host-test
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
PYTHON=${PYTHON:-/usr/bin/python3}

if [ ! -x "$BROWSER" ]; then
	echo "$NAME: FAIL (missing $BROWSER)"
	exit 1
fi
if [ ! -x /usr/bin/weston ]; then
	echo "$NAME: FAIL (missing /usr/bin/weston)"
	exit 1
fi

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	WORK=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	WORK=$(mktemp -d "$ROOT/build/tmp/browser-window-before-page.XXXXXX") || exit 1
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
PAGE = (0x20, 0x30, 0x50)
OPENER = (0x40, 0x80, 0x40)
WHITE = (0xff, 0xff, 0xff)

failures = 0
run_count = 0
stop_asked = 0
ending = threading.Event()


def page(title, colour, body=""):
    return ("<!doctype html><title>%s</title><style>body{margin:0;background:#%02x%02x%02x}"
            "a{display:block;width:300px;height:200px}</style>%s" % ((title,) + colour + (body,))).encode()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        global stop_asked

        body = page("late", PAGE)
        if self.path == "/late":
            ending.wait(6)
        elif self.path == "/stop":
            # Kept back the first time it is asked for, and sent at once the next.
            stop_asked += 1
            if stop_asked == 1:
                ending.wait(60)
        elif self.path == "/opener":
            body = page("opener", OPENER, "<a href=/late target=_blank>open</a>")
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:
            pass


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    allow_reuse_address = True
    daemon_threads = True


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


def share(shots, name, colour):
    """The share of a colour among the pixels of a picture of the window (-1 without it)."""
    path = os.path.join(shots, name + ".png")
    if not os.path.exists(path):
        return -1.0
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
    found = 0
    for y in range(height):
        start = y * (width * step + 1)
        assert raw[start] == 0
        line = raw[start + 1:start + 1 + width * step]
        found += sum(1 for x in range(0, width * step, step) if tuple(line[x:x + 3]) == colour)
    return found / (width * height)


def check(cond, name, detail=""):
    global failures
    if cond:
        print("PASS %s %s" % (name, detail))
    else:
        print("FAIL %s %s" % (name, detail))
        failures += 1


def first(log, start):
    """The number of the first line of a log that starts so (-1: none)."""
    for number, line in enumerate(log.splitlines()):
        if line.startswith(start):
            return number
    return -1


srv = Server(("127.0.0.1", 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
base = "http://127.0.0.1:%d" % srv.server_port

# The server keeps the first page back for six seconds.
rc, log, shots = run_browser("late", base + "/late",
    "settle 2000\nshot empty\nwait-load 30000\nsettle 1000\nshot page\nquit\n")
check(rc == 0, "late: ends", "rc=%d" % rc)
frame = first(log, "ZBROWSER FRAME")
shown = first(log, "ZBROWSER NAVIGATE")
check(0 <= frame < shown, "late: a picture before the page", "frame=%d page=%d" % (frame, shown))
part = share(shots, "empty", WHITE)
check(part > 0.9, "late: the empty page", "white=%.2f" % part)
part = share(shots, "page", PAGE)
check(part > 0.9, "late: the page afterwards", "page=%.2f" % part)

# Esc stops it: the window stays, and the location is loaded again from it.
rc, log, shots = run_browser("stop", base + "/stop",
    "settle 2000\nescape\nsettle 1000\nshot stopped\nkey r ctrl\nsettle 3000\nshot again\nquit\n")
check(rc == 0, "stop: ends", "rc=%d" % rc)
check(first(log, "ZBROWSER STOPPED") >= 0, "stop: Esc stops the load")
part = share(shots, "stopped", WHITE)
check(part > 0.9, "stop: the empty page stays", "white=%.2f" % part)
part = share(shots, "again", PAGE)
check(part > 0.9, "stop: loaded again", "page=%.2f" % part)

# A tab opened in front on a late page: the page of the tab before goes.
rc, log, shots = run_browser("tab", base + "/opener",
    "wait-load 30000\nsettle 500\nshot opener\nclick 100,150\nsettle 2000\nshot empty\nsettle 7000\nshot page\nquit\n")
check(rc == 0, "tab: ends", "rc=%d" % rc)
part = share(shots, "opener", OPENER)
check(part > 0.9, "tab: the opener", "opener=%.2f" % part)
check("ZBROWSER TAB switch" in log, "tab: the new tab is in front")
part = share(shots, "empty", WHITE)
check(part > 0.8, "tab: the empty page", "white=%.2f" % part)
part = share(shots, "page", PAGE)
check(part > 0.8, "tab: the page afterwards", "page=%.2f" % part)

# A page that is there at once: no empty picture comes before it.
local = os.path.join(WORK, "local.html")
with open(local, "wb") as f:
    f.write(page("local", PAGE))
rc, log, shots = run_browser("local", local, "settle 1500\nshot page\nquit\n")
check(rc == 0, "local: ends", "rc=%d" % rc)
frame = first(log, "ZBROWSER FRAME")
shown = first(log, "ZBROWSER NAVIGATE")
check(0 <= shown < frame, "local: the page is the first picture", "frame=%d page=%d" % (frame, shown))
part = share(shots, "page", PAGE)
check(part > 0.9, "local: the page", "page=%.2f" % part)

ending.set()
srv.shutdown()
srv.server_close()

if failures:
    print("browser-window-before-page-host-test: FAIL (%d failures)" % failures)
    sys.exit(1)
print("browser-window-before-page-host-test: PASS")
PY
status=$?
[ "$status" = 124 ] && echo "$NAME: FAIL (timeout)"
exit "$status"
