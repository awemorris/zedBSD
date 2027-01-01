#!/bin/sh
# Checks on the Linux host that a source of an <iframe>, <object> or <embed>
# that differs from its document's address only in the fragment goes there in
# place, as a navigation of the document's own would: the events it hears, the
# history, and no request of the server; and that every other source loads.
# Last line: browser-iframe-fragment-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-fragment-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-iframe-fragment-host-test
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

# The document inside: places to go to at 900 and 1200, and it says to its parent what it hears.  One asked for with
# "img" holds its load back for a picture that comes late.
CHILD = """<!DOCTYPE html><body style="margin:0;height:3000px"><p id=q style="position:absolute;top:900px;margin:0">q</p>
<p id=r style="position:absolute;top:1200px;margin:0">r</p>%s<script>
function say(s) { parent.postMessage(location.search + ' ' + s, '*'); }
addEventListener('hashchange', function () { say('hashchange ' + location.hash + ' y' + Math.round(scrollY)); });
say('doc');
</script>"""

COMMON = """<!DOCTYPE html><body><script>
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function tail(u) { return String(u).replace(/.*\\//, ''); }
var log = [], said = [];
addEventListener('message', function (e) { said.push(e.data); });
function watch(f) {
  var w = f.contentWindow;
  w.navigation.addEventListener('navigate', function (e) { log.push('nav ' + e.navigationType + ' ' + e.hashChange + ' ' + e.userInitiated); });
  w.addEventListener('popstate', function (e) { log.push('pop ' + e.state); });
  w.addEventListener('hashchange', function (e) { log.push('hash ' + tail(e.oldURL) + ' ' + tail(e.newURL)); });
  w.addEventListener('beforeunload', function () { log.push('beforeunload'); });
}
async function make(query, setup) {
  var f = document.createElement('iframe');
  f.width = 200; f.height = 100;
  if (setup) setup(f); else f.src = 'k.html?' + query;
  document.body.append(f);
  await wait(600);
  watch(f);
  return f;
}
async function step(name, f, act, ms) {
  var h = history.length, d = f.contentDocument, loads = 0;
  log.length = 0;
  f.onload = function () { loads++; };
  act(f);
  var sync = tail(f.contentWindow.location.hash) + ' [' + log.join('; ') + ']';
  await wait(ms || 500);
  f.onload = null;
  console.log(name + ' | ' + sync + ' | [' + log.join('; ') + '] hl ' + (history.length - h) + ' same ' + (f.contentDocument === d) +
      ' load ' + loads + ' y ' + Math.round(f.contentWindow.scrollY) + ' url ' + tail(f.contentWindow.location.href));
}
"""

MOVES = COMMON + """(async function () {
  var f = await make('a');
  await step('first', f, function () { f.src = 'k.html?a#q'; });
  await step('again', f, function () { f.src = 'k.html?a#q'; });
  await step('other', f, function () { f.src = 'k.html?a#r'; });
  await step('without', f, function () { f.src = 'k.html?a'; });
  f = await make('b');
  f.contentWindow.history.pushState(null, '', '?b&2');
  await wait(200);
  await step('pushed', f, function () { f.src = 'k.html?b&2#q'; });
  await step('pushed-back', f, function () { f.src = 'k.html?b#q'; });
  f = await make('c');
  f.contentWindow.location.href = 'k.html?c&2';
  await wait(600);
  watch(f);
  await step('moved', f, function () { f.src = 'k.html?c&2#q'; });
  f = await make('d');
  await step('two', f, function () { f.src = 'k.html?d#q'; f.src = 'k.html?d#r'; });
  f = await make('e');
  await step('two-load', f, function () { f.src = 'k.html?e#q'; f.src = 'k.html?e'; });
  f = await make('g');
  f.src = 'k.html?g&slow';
  await wait(200);
  await step('slow', f, function () { f.src = 'k.html?g#q'; }, 1500);
  f = await make('j');
  await step('attribute', f, function () { f.setAttribute('src', 'k.html?j#q'); });
  await step('attribute-r', f, function () { f.setAttribute('src', 'k.html?j#r'); });
  f = await make('first-img');
  f.src = 'k.html?img';
  await wait(400);
  watch(f);
  await step('before-load', f, function () { f.src = 'k.html?img#q'; }, 1500);
  console.log('END');
})();
</script>"""

LISTENERS = COMMON + """function once(f, what) { f.contentWindow.navigation.addEventListener('navigate', what, { once: true }); }
async function state(name, f, ms) {
  await wait(ms || 600);
  console.log(name + ' | ' + f.getAttribute('src') + ' url ' + (f.contentWindow ? tail(f.contentWindow.location.href) : 'none') +
      ' connected ' + f.isConnected);
}
(async function () {
  var f = await make('h');
  once(f, function (e) { e.preventDefault(); });
  await step('prevent', f, function () { f.src = 'k.html?h#q'; });
  console.log('prevent-src ' + f.getAttribute('src'));
  once(f, function (e) { e.preventDefault(); });
  await step('prevent-load', f, function () { f.src = 'k.html?h2'; });
  console.log('prevent-load-src ' + f.getAttribute('src'));
  once(f, function (e) { e.preventDefault(); });
  await step('prevent-srcdoc', f, function () { f.srcdoc = 'zz'; });
  console.log('prevent-srcdoc-src ' + f.getAttribute('srcdoc'));
  f = await make('i');
  var loads = 0;
  f.onload = function () { loads++; };
  once(f, function () { f.src = 'k.html?other'; });
  f.src = 'k.html?i#q';
  await state('change', f);
  console.log('change-loads ' + loads);
  f = await make('i2');
  loads = 0;
  f.onload = function () { loads++; };
  once(f, function (e) { e.preventDefault(); f.src = 'k.html?other2'; });
  f.src = 'k.html?i2#q';
  await state('change-prevent', f);
  console.log('change-prevent-loads ' + loads);
  f = await make('rm');
  once(f, function () { f.remove(); });
  f.src = 'k.html?rmx';
  await state('remove', f);
  f = await make('rm2');
  once(f, function () { f.remove(); });
  f.setAttribute('src', 'k.html?rm2#q');
  await state('remove-attribute', f);
  f = await make('sd', function (e) { e.srcdoc = '<p id=q>s'; e.src = 'k.html?sd'; });
  await step('srcdoc', f, function () { f.src = 'k.html?sd#q'; });
  f = await make('blank', function (e) { e.src = 'about:blank'; });
  var h = history.length, d = f.contentDocument, n = 0;
  f.onload = function () { n++; };
  f.src = 'about:blank#q';
  await wait(500);
  console.log('blank | hl ' + (history.length - h) + ' same ' + (f.contentDocument === d) + ' load ' + n);
  var base = document.createElement('base');
  base.href = 'k.html?bb';
  document.head.append(base);
  f = await make('bb', function (e) { e.src = 'about:blank'; });
  loads = 0;
  f.onload = function () { loads++; };
  f.src = '#q';
  await state('blank-base', f);
  console.log('blank-base-loads ' + loads);
  console.log('END');
})();
</script>"""

HUNDRED = COMMON + """(async function () {
  var f = await make('hun');
  var h = history.length, d = f.contentDocument, loads = 0;
  f.onload = function () { loads++; };
  for (var i = 0; i < 40; i++) f.src = 'k.html?hun#' + i;
  await wait(800);
  console.log('forty | hl ' + (history.length - h) + ' same ' + (f.contentDocument === d) + ' load ' + loads + ' hash ' + f.contentWindow.location.hash);
  console.log('END');
})();
</script>"""

OBJECTS = COMMON + """(async function () {
  var cross = 'http://127.0.0.1:%PORT%/';
  var rows = [['object', 'data', '', 'os', false], ['object', 'data', cross, 'oc', true],
      ['embed', 'src', '', 'es', true], ['embed', 'src', cross, 'ec', false]];
  for (var row of rows) {
    var e = document.createElement(row[0]), loads = 0, url = row[2] + 'k.html?' + row[3];
    e.type = 'text/html';
    e.width = 80; e.height = 80;
    e.setAttribute(row[1], url);
    e.onload = function () { loads++; };
    document.body.append(e);
    await wait(700);
    loads = 0;
    said.length = 0;
    var h = history.length;
    if (row[4]) e[row[1]] = url + '#q'; else e.setAttribute(row[1], url + '#q');
    await wait(700);
    console.log(row[0] + ' ' + (row[2] ? 'cross' : 'same') + ' | [' + said.join('; ') + '] load ' + loads + ' hl ' + (history.length - h));
  }
  console.log('END');
})();
</script>"""

# A document inside that says what it hears of a move of its own, for a parent that may be of another origin; asked to
# 'prevent', it cancels the next one.
HEARS = """<!DOCTYPE html><body style="margin:0;height:3000px"><p id=q style="position:absolute;top:900px;margin:0">q</p>
<p id=r style="position:absolute;top:1200px;margin:0">r</p>%s<script>
function say(s) { parent.postMessage(s, '*'); }
navigation.addEventListener('navigate', function (e) { say('nav ' + e.navigationType + ' ' + e.hashChange); });
addEventListener('popstate', function () { say('pop'); });
addEventListener('hashchange', function () { say('hash ' + location.hash); });
addEventListener('message', function (e) {
  if (e.data === 'prevent') navigation.addEventListener('navigate', function (n) { n.preventDefault(); }, { once: true });
});
</script>"""

# The moves a parent of another origin asks for, and those of an object's and an embed's source.
CROSS = COMMON + """(async function () {
  var cross = 'http://127.0.0.1:%PORT%/';
  async function row(name, act) {
    var h = history.length, loads = 0;
    said.length = 0;
    f.onload = function () { loads++; };
    act();
    await wait(600);
    f.onload = null;
    console.log(name + ' | [' + said.join('; ') + '] load ' + loads + ' hl ' + (history.length - h));
  }
  var f = document.createElement('iframe'), e, h, loads = 0;
  f.width = 200; f.height = 100;
  f.src = cross + 'x.html?loc';
  document.body.append(f);
  await wait(700);
  await row('src', function () { f.src = cross + 'x.html?loc#q'; });
  await row('same-url', function () { f.contentWindow.location.href = cross + 'x.html?loc#q'; });
  await row('replace', function () { f.contentWindow.location.replace(cross + 'x.html?loc#r'); });
  f.contentWindow.postMessage('prevent', '*');
  await wait(300);
  await row('prevented', function () { f.src = cross + 'x.html?loc#p'; });
  e = document.createElement('iframe');
  e.onload = function () { loads++; };
  e.src = cross + 'x.html?img';
  document.body.append(e);
  await wait(500);
  said.length = 0;
  h = history.length;
  e.src = cross + 'x.html?img#q';
  await wait(2000);
  console.log('early | [' + said.join('; ') + '] load ' + loads + ' hl ' + (history.length - h));
  var rows = [['object', 'data', '', 'on'], ['object', 'data', cross, 'ox'], ['embed', 'src', '', 'en'], ['embed', 'src', cross, 'ex']];
  for (var one of rows) {
    var url = one[2] + 'x.html?' + one[3];
    f = document.createElement(one[0]);
    f.type = 'text/html';
    f.width = 80; f.height = 80;
    f.setAttribute(one[1], url);
    document.body.append(f);
    await wait(700);
    await row(one[0] + (one[2] ? ' cross' : ' same') + ' heard', function () { f.setAttribute(one[1], url + '#q'); });
  }
  console.log('END');
})();
</script>"""

# The first frame's move changes the second frame's URL before the second moves: the second loads instead.
TWO = COMMON + """(async function () {
  var a = document.createElement('iframe'), b = document.createElement('iframe'), la = 0, lb = 0;
  a.src = 'k.html?A';
  b.src = 'k.html?B';
  document.body.append(a, b);
  await wait(700);
  a.onload = function () { la++; };
  b.onload = function () { lb++; };
  a.contentWindow.addEventListener('popstate', function () { b.contentWindow.history.pushState(1, '', '?B2'); });
  var h = history.length;
  a.setAttribute('src', 'k.html?A#q');
  b.setAttribute('src', 'k.html?B#q');
  await wait(900);
  console.log('two-frames | load a ' + la + ' b ' + lb + ' url ' + tail(b.contentWindow.location.href) + ' hl ' + (history.length - h));
  console.log('END');
})();
</script>"""

PAGES = {"/moves.html": MOVES, "/listeners.html": LISTENERS, "/hundred.html": HUNDRED, "/objects.html": OBJECTS,
         "/cross.html": CROSS, "/two.html": TWO}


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
        if address.path == "/k.html":
            requests.append(address.query)
            if "slow" in address.query:
                time.sleep(0.8)
            late = '<img src="/late.png">' if address.query == "img" else ""
            self.reply(200, html, (CHILD % late).encode())
        elif address.path == "/x.html":
            requests.append(address.query)
            late = '<img src="/late.png">' if address.query == "img" else ""
            self.reply(200, html, (HEARS % late).encode())
        elif address.path in PAGES:
            body = PAGES[address.path].replace("%PORT%", str(second.server_port))
            self.reply(200, html, body.encode())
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


first = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
second = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (first, second):
    server.daemon_threads = True
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()


def run(mode, page, lines, counts):
    del requests[:]
    command = [browser, "--run", mode, "--settle-ms=20000", "--width=800", "--height=600",
               "http://127.0.0.1:%d%s" % (first.server_port, page)]
    done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=120)
    check(done.returncode == 0, "%s %s: exit %d %s" % (mode, page, done.returncode, done.stderr[-600:]))
    got = [line for line in done.stdout.splitlines() if not line.startswith("ZRUN ")]
    wrong = False
    for line in lines + ["END"]:
        # A tuple holds the lines of which any one will do.
        any_of = line if isinstance(line, tuple) else (line,)
        there = any(one in got for one in any_of)
        check(there, "%s %s: no line \"%s\"" % (mode, page, any_of[0]))
        wrong = wrong or not there
    if wrong:
        print("\n".join("    " + line for line in got))
    for query, want in counts.items():
        check(requests.count(query) == want, "%s %s: %s asked for %d times, want %d" % (mode, page, query, requests.count(query), want))


NAV = "nav push true false; pop null"
AGAIN = "nav replace false false; pop null"

moves = [
    "first | #q [%s] | [%s; hash k.html?a k.html?a#q] hl 1 same true load 0 y 900 url k.html?a#q" % (NAV, NAV),
    "again | #q [%s] | [%s] hl 0 same true load 0 y 900 url k.html?a#q" % (AGAIN, AGAIN),
    "other | #r [%s] | [%s; hash k.html?a#q k.html?a#r] hl 1 same true load 0 y 1200 url k.html?a#r" % (NAV, NAV),
    "without | #r [nav push false false] | [nav push false false; beforeunload] hl 1 same false load 1 y 0 url k.html?a",
    "pushed | #q [%s] | [%s; hash k.html?b&2 k.html?b&2#q] hl 1 same true load 0 y 900 url k.html?b&2#q" % (NAV, NAV),
    "pushed-back | #q [nav push false false] | [nav push false false; beforeunload] hl 1 same false load 1 y 900 url k.html?b#q",
    "moved | #q [%s] | [%s; hash k.html?c&2 k.html?c&2#q] hl 1 same true load 0 y 900 url k.html?c&2#q" % (NAV, NAV),
    "two | #r [%s; %s] | [%s; %s; hash k.html?d k.html?d#q; hash k.html?d#q k.html?d#r] hl 2 same true load 0 y 1200 url k.html?d#r"
    % (NAV, NAV, NAV, NAV),
    # The hashchange queued for the document left may or may not come before the load that replaces it.
    tuple("two-load | #q [%s; nav push false false] | [%s; nav push false false%s] hl 2 same false load 1 y 0 url k.html?e" % (NAV, NAV, heard)
          for heard in ("; hash k.html?e k.html?e#q; beforeunload", "; beforeunload; hash k.html?e k.html?e#q", "; beforeunload")),
    "slow | #q [%s] | [%s; hash k.html?g k.html?g#q] hl 2 same false load 1 y 0 url k.html?g&slow" % (NAV, NAV),
    "attribute | #q [%s] | [%s; hash k.html?j k.html?j#q] hl 1 same true load 0 y 900 url k.html?j#q" % (NAV, NAV),
    "attribute-r | #r [%s] | [%s; hash k.html?j#q k.html?j#r] hl 1 same true load 0 y 1200 url k.html?j#r" % (NAV, NAV),
    "before-load | #q [nav replace true false; pop null] | [nav replace true false; pop null; hash k.html?img k.html?img#q] hl 0 same true load 1 y 900 url k.html?img#q",
]
moves_counts = {"a": 2, "b": 2, "b&2": 0, "c": 1, "c&2": 1, "d": 1, "e": 2, "g": 1, "g&slow": 1, "j": 1, "img": 1}

listeners = [
    "prevent |  [nav push true false] | [nav push true false] hl 0 same true load 0 y 0 url k.html?h",
    "prevent-src k.html?h#q",
    "prevent-load |  [nav push false false] | [nav push false false] hl 0 same true load 0 y 0 url k.html?h",
    "prevent-load-src k.html?h2",
    "prevent-srcdoc |  [nav push false false] | [nav push false false] hl 0 same true load 0 y 0 url k.html?h",
    "prevent-srcdoc-src zz",
    "change | k.html?other url k.html?other connected true",
    "change-loads 1",
    "change-prevent | k.html?other2 url k.html?other2 connected true",
    "change-prevent-loads 1",
    "remove | k.html?rmx url none connected false",
    "remove-attribute | k.html?rm2#q url none connected false",
    "srcdoc |  [] | [] hl 0 same true load 0 y 0 url about:srcdoc",
    "blank | hl 0 same true load 0",
    "blank-base | #q url k.html?bb#q connected true",
    "blank-base-loads 1",
]
listeners_counts = {"h": 1, "h2": 0, "i": 1, "other": 1, "i2": 1, "other2": 1, "rm": 1, "rmx": 0, "rm2": 1, "sd": 0, "bb": 1}

hundred = ["forty | hl 40 same true load 0 hash #39"]

objects = [
    "object same | [?os hashchange #q y900] load 0 hl 0",
    "object cross | [?oc hashchange #q y900] load 1 hl 0",
    "embed same | [?es hashchange #q y900] load 0 hl 0",
    "embed cross | [?ec hashchange #q y900] load 1 hl 0",
]

cross = [
    "src | [nav push true; pop; hash #q] load 1 hl 1",
    "same-url | [nav push false; pop] load 1 hl 1",
    "replace | [nav replace true; pop; hash #r] load 1 hl 0",
    "prevented | [nav push true] load 0 hl 0",
    "early | [nav push true; pop; hash #q] load 1 hl 1",
    "object same heard | [nav replace true; pop; hash #q] load 0 hl 0",
    "object cross heard | [nav replace true; pop; hash #q] load 1 hl 0",
    "embed same heard | [nav replace true; pop; hash #q] load 0 hl 0",
    "embed cross heard | [nav replace true; pop; hash #q] load 1 hl 0",
]
cross_counts = {"loc": 1, "img": 1, "on": 1, "ox": 1, "en": 1, "ex": 1}

two = ["two-frames | load a 0 b 1 url k.html?B#q hl 3"]

for mode in ("--async", "--threads"):
    run(mode, "/moves.html", moves, moves_counts)
    run(mode, "/listeners.html", listeners, listeners_counts)
    run(mode, "/hundred.html", hundred, {"hun": 1})
    run(mode, "/objects.html", objects, {"os": 1, "oc": 1, "es": 1, "ec": 1})

# Under --threads a frame may have a thread of its own: a parent of another origin reaches it by messages, and which of
# two frames moves first is not fixed.  These rows are of one thread.
run("--async", "/cross.html", cross, cross_counts)
run("--async", "/two.html", two, {"A": 1, "B": 2, "B2": 0})

first.shutdown()
second.shutdown()
print("browser-iframe-fragment-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
