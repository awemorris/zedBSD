#!/bin/sh
# End-to-end host test of the browser window, with headless weston and the
# windowed browser drawing with the CPU (BROWSER_AUTOPILOT): a text an input
# method composes in a page's field stays in the field, once, when another
# tab comes to the front, and the page hears the composition end with it.
# Last line: browser-tab-compose-window-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-tab-compose-window-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)
NAME=browser-tab-compose-window-host-test
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
PYTHON=${PYTHON:-/usr/bin/python3}

for program in "$BROWSER" /usr/bin/weston; do
	if [ ! -x "$program" ]; then
		echo "$NAME: FAIL (missing $program)"
		exit 1
	fi
done

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	WORK=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	WORK=$(mktemp -d "$ROOT/build/tmp/tab-compose.XXXXXX") || exit 1
fi

export TMPDIR="$WORK"
timeout 300 "$PYTHON" -I - "$WORK" "$BROWSER" <<'PY'
import http.server
import os
import subprocess
import sys
import threading
import time
import urllib.parse

WORK = sys.argv[1]
BROWSER = sys.argv[2]
NAME = "browser-tab-compose-window-host-test"

# The field each case composes in, with the caret after its first two characters.
CASES = (
    ("input", "<input id=h value=abcd>", "h.setSelectionRange(2,2)"),
    ("textarea", "<textarea id=h>abcd</textarea>", "h.setSelectionRange(2,2)"),
    ("host", "<div id=h contenteditable>abcd</div>", "getSelection().collapse(h.firstChild,2)"),
)

# Each event of the field is told to the server with its data and the field's text.
TELL = ("<script>var h=document.getElementById('h'),n=0;"
        "function tell(s){fetch('/told?n='+(n++)+'&s='+encodeURIComponent(s+'('+(h.value===undefined?h.textContent:h.value)+')'))}"
        "h.focus();%s;"
        "['compositionupdate','compositionend','change','blur'].forEach(function(t){"
        "h.addEventListener(t,function(e){tell(t+(e.data===undefined?'':'['+e.data+']'))})})"
        "</script>")

told = []


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        body = b"<!DOCTYPE html><title>next</title>next"
        if url.path == "/told":
            query = urllib.parse.parse_qs(url.query)
            told.append((int(query["n"][0]), query["s"][0]))
            body = b""
        for name, field, caret in CASES:
            if url.path == "/" + name:
                body = ("<!DOCTYPE html><meta charset=utf-8><title>t</title>" + field + TELL % caret).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run_browser(name, url, script):
    """Runs the browser in a weston of its own with the script; returns its exit status and what it wrote."""
    # The compositor's socket path must fit a unix socket address.
    runtime = os.path.join(WORK, "r-" + name)
    home = os.path.join(WORK, "home-" + name)
    for made in (runtime, home):
        os.makedirs(made, exist_ok=True)
    os.chmod(runtime, 0o700)
    commands = os.path.join(WORK, "commands-" + name)
    with open(commands, "w", encoding="utf-8") as out:
        out.write(script)
    env = dict(os.environ)
    env.update({
        "XDG_RUNTIME_DIR": runtime,
        "WAYLAND_DISPLAY": "w",
        "HOME": home,
        "XDG_DATA_HOME": home,
        "BROWSER_AUTOPILOT": commands,
    })
    log = os.path.join(WORK, "browser-" + name + ".log")
    with open(log, "w") as blog, open(os.path.join(WORK, "weston-" + name + ".log"), "w") as wlog:
        weston = subprocess.Popen(
            ["/usr/bin/weston", "--no-config", "--backend=headless", "--renderer=pixman", "--shell=kiosk-shell.so",
             "--width=1024", "--height=768", "--socket=w", "--idle-time=0"], env=env, stdout=wlog, stderr=wlog)
        for _ in range(100):
            if os.path.exists(os.path.join(runtime, "w")):
                break
            time.sleep(0.05)
        browser = subprocess.Popen([BROWSER, "--no-gpu", url], env=env, stdout=blog, stderr=blog)
        status = -1
        try:
            status = browser.wait(timeout=60)
        except subprocess.TimeoutExpired:
            pass
        for program in (browser, weston):
            if program.poll() is None:
                program.terminate()
                try:
                    program.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    program.kill()
    with open(log, errors="replace") as text:
        return status, text.read()


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = "http://127.0.0.1:%d/" % server.server_port

failures = 0
for name, field, caret in CASES:
    # The text is composed, then another tab comes to the front.
    told.clear()
    status, log = run_browser(name, base + name,
                              "wait-load 30000\nsettle 1000\nime-preedit k\nsettle 300\nime-preedit kn\nsettle 300\n"
                              "open %snext\nsettle 2000\nquit\n" % base)
    expected = ["compositionupdate[k](abcd)", "compositionupdate[kn](abkcd)", "compositionend[kn](abkncd)"]
    if name != "host":
        expected.append("change(abkncd)")
    expected.append("blur(abkncd)")
    heard = [text for _, text in sorted(told)]
    switched = log.count("ZBROWSER TAB switch")
    if status == 0 and switched == 1 and heard == expected:
        print("PASS %s" % name)
        continue
    failures += 1
    print("FAIL %s status=%d switched=%d\n  got      %s\n  expected %s" % (name, status, switched, heard, expected))

server.shutdown()
server.server_close()
print("%s: %s" % (NAME, "FAIL (%d failures)" % failures if failures else "PASS"))
sys.exit(1 if failures else 0)
PY
status=$?
[ "$status" = 124 ] && echo "$NAME: FAIL (timeout)"
exit "$status"
