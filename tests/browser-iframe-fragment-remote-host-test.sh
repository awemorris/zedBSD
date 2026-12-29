#!/bin/sh
# Checks on the Linux host that a move to a fragment of an <iframe> of another
# origin, which runs in an agent of its own (--threads), goes there inside its
# document: what the document hears, the history, the element's load, and no
# request of the server; and that a move the frame can no longer make loads.
# Last line: browser-iframe-fragment-remote-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-fragment-remote-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-iframe-fragment-remote-host-test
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
import struct
import subprocess
import sys
import threading
import time
import urllib.parse
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
requests = []


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 2, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress((b"\x00" + b"\xff\x00\x00" * 2) * 2)) + chunk(b"IEND", b""))

# The document inside, of another origin: places to go to at 900 and 1200.  It says to its parent what it hears, and
# does what the parent asks by message.  One asked for with "img" holds its load back for a picture that comes late.
CHILD = """<!DOCTYPE html><body style="margin:0;height:3000px"><p id=q style="position:absolute;top:900px;margin:0">q</p>
<p id=r style="position:absolute;top:1200px;margin:0">r</p>%s<script>
function say(s) { parent.postMessage(s, '*'); }
function tail(u) { return String(u).replace(/.*\\//, ''); }
if (window.navigation)
  navigation.addEventListener('navigate', function (e) { say('nav ' + e.navigationType + ' ' + e.hashChange); });
addEventListener('popstate', function () { say('pop'); });
addEventListener('hashchange', function () { say('hash ' + location.hash + ' y' + Math.round(scrollY)); });
addEventListener('message', function (e) {
  if (e.data === 'prevent') navigation.addEventListener('navigate', function (n) { n.preventDefault(); }, { once: true });
  if (e.data === 'where') say('at ' + tail(location.href));
  if (String(e.data).indexOf('push ') === 0) history.pushState(null, '', e.data.slice(5));
});
say('doc ' + tail(location.href));
</script>"""

# The page: each row clears what was said, acts, and says what came of it.
PARENT = """<!DOCTYPE html><body><script>
var X = 'http://localhost:%PORT%/x.html?';
var said = [], f;
addEventListener('message', function (e) { said.push(e.data); });
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
async function make(query, setup) {
  var e = document.createElement('iframe');
  e.width = 200; e.height = 100;
  if (setup) setup(e);
  e.src = X + query;
  document.body.append(e);
  await wait(900);
  return e;
}
async function run(act, ms) {
  var h = history.length, loads = 0;
  said.length = 0;
  f.onload = function () { loads++; };
  act();
  await wait(ms || 700);
  f.onload = null;
  return 'load ' + loads + ' hl ' + (history.length - h);
}
async function row(name, act, ms) {
  var counted = await run(act, ms);
  console.log(name + ' | [' + said.join('; ') + '] ' + counted);
}
async function ask(what) {
  f.contentWindow.postMessage(what, '*');
  await wait(300);
}
(async function () {
  f = await make('loc');
  await row('src', function () { f.src = X + 'loc#q'; });
  await row('same-url', function () { f.contentWindow.location.href = X + 'loc#q'; });
  await row('replace', function () { f.contentWindow.location.replace(X + 'loc#r'); });
  await ask('prevent');
  await row('prevented', function () { f.src = X + 'loc#p'; });

  // A move before the document's load: the element hears the load of the document only.
  var loads = 0;
  f = document.createElement('iframe');
  f.onload = function () { loads++; };
  f.src = X + 'img';
  document.body.append(f);
  await wait(500);
  said.length = 0;
  var h = history.length;
  f.src = X + 'img#q';
  await wait(2000);
  console.log('before-load | [' + said.join('; ') + '] load ' + loads + ' hl ' + (history.length - h));

  // The document changed its own address: the move is compared with the address it has now.
  f = await make('p');
  await ask('push ?p&2');
  await row('pushed', function () { f.src = X + 'p&2#q'; });
  await row('pushed-back', function () { f.src = X + 'p#q'; }, 1500);

  // A link whose target is the frame, clicked twice.
  f = await make('link', function (e) { e.name = 'N'; });
  await row('link', function () {
    var a = document.createElement('a');
    a.target = 'N';
    a.href = X + 'link#q';
    document.body.append(a);
    a.click();
    a.click();
  });

  // A move in the middle of a slow load of another document ends the load.
  f = await make('s1');
  f.src = X + 's2&slow';
  await wait(200);
  await row('slow', function () { f.src = X + 's1#q'; }, 2000);

  // A move of a frame removed at once.
  f = await make('rm');
  await run(function () { f.src = X + 'rm#q'; f.remove(); });
  console.log('removed | alive');

  // Twenty moves.
  f = await make('many');
  var before = history.length;
  said.length = 0;
  for (var i = 0; i < 20; i++) {
    f.src = X + 'many#' + i;
    await wait(10);
  }
  await wait(900);
  await ask('where');
  console.log('many | hl ' + (history.length - before) + ' docs ' + said.filter(function (s) { return /^doc /.test(s); }).length +
      ' last ' + said[said.length - 1]);

  // A sandboxed frame of an opaque origin hears no navigate.
  f = await make('sb', function (e) { e.setAttribute('sandbox', 'allow-scripts'); });
  await row('sandbox', function () { f.src = X + 'sb#q'; });

  // The document moves its own address while the parent asks for a fragment of the one it had.
  f = await make('race');
  var raced = await run(function () {
    f.contentWindow.postMessage('push ?race&2', '*');
    f.src = X + 'race#q';
  }, 1500);
  console.log('race | ' + raced + ' moved ' + said.some(function (s) { return /^hash #q/.test(s); }) +
      ' loaded ' + said.some(function (s) { return s === 'doc x.html?race#q'; }));
  console.log('END');
})();
</script>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def reply(self, status, kind, body):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        html = "text/html; charset=utf-8"
        if address.path == "/x.html":
            requests.append(address.query)
            if "slow" in address.query:
                time.sleep(0.8)
            late = '<img src="/late.png">' if address.query == "img" else ""
            self.reply(200, html, (CHILD % late).encode())
        elif address.path == "/page.html":
            self.reply(200, html, PARENT.replace("%PORT%", str(second.server_port)).encode())
        elif address.path == "/late.png":
            time.sleep(1.5)
            self.reply(200, "image/png", PNG)
        else:
            self.reply(404, html, b"<!DOCTYPE html>missing")


def check(ok, what):
    global failures
    if not ok:
        print("FAIL: " + what)
        failures += 1


# Two origins: the page's, and the frame's.
first = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
second = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (first, second):
    server.daemon_threads = True
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()

NAV = "nav push true; pop; hash #q y900"
want = [
    "src | [%s] load 1 hl 1" % NAV,
    "same-url | [nav push false; pop] load 1 hl 1",
    "replace | [nav replace true; pop; hash #r y1200] load 1 hl 0",
    "prevented | [nav push true] load 0 hl 0",
    "before-load | [%s] load 1 hl 1" % NAV,
    "pushed | [%s] load 1 hl 1" % NAV,
    "pushed-back | [doc x.html?p#q] load 1 hl 1",
    # A tuple holds the lines of which any one will do: the element hears one load or two.
    tuple("link | [%s; nav push false; pop] load %d hl 2" % (NAV, loads) for loads in (1, 2)),
    "slow | [%s] load 1 hl 1" % NAV,
    "removed | alive",
    "many | hl 20 docs 0 last at x.html?many#19",
    "sandbox | [pop; hash #q y900] load 1 hl 1",
    # The document's push and the fragment may come in either order; either way the move asked for is made.
    ("race | load 1 hl 2 moved true loaded false", "race | load 1 hl 2 moved false loaded true"),
]
counts = {"loc": 1, "img": 1, "p": 2, "p&2": 0, "link": 1, "s1": 1, "s2&slow": 1, "rm": 1, "many": 1, "sb": 1}

command = [browser, "--run", "--threads", "--settle-ms=30000", "--width=800", "--height=600",
           "http://127.0.0.1:%d/page.html" % first.server_port]
done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=150)
check(done.returncode == 0, "exit %d %s" % (done.returncode, done.stderr[-600:]))
got = [line for line in done.stdout.splitlines() if not line.startswith("ZRUN ")]
wrong = False
for line in want + ["END"]:
    any_of = line if isinstance(line, tuple) else (line,)
    there = any(one in got for one in any_of)
    check(there, "no line \"%s\"" % any_of[0])
    wrong = wrong or not there
if wrong:
    print("\n".join("    " + line for line in got))
for query, times in counts.items():
    check(requests.count(query) == times, "%s asked for %d times, want %d" % (query, requests.count(query), times))

first.shutdown()
second.shutdown()
print("browser-iframe-fragment-remote-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
