#!/bin/sh
# Checks on the Linux host that an <iframe>, <object> or <embed> given the
# value its source attribute has loads it again: what the documents hear,
# the history, the element's load and the requests of the server.
# Last line: browser-iframe-same-source-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-same-source-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-iframe-same-source-host-test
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

# The document inside: it says to its parent what it hears, and does what the parent asks by message.
CHILD = """<!DOCTYPE html><body style="margin:0;height:3000px"><p id=q style="position:absolute;top:900px;margin:0">q</p>
<script>
function say(s) { parent.postMessage(s, '*'); }
function tail(u) { return String(u).replace(/.*\\//, ''); }
if (window.navigation)
  navigation.addEventListener('navigate', function (e) { say('nav ' + e.navigationType + ' ' + e.hashChange); });
addEventListener('popstate', function () { say('pop'); });
addEventListener('hashchange', function () { say('hash'); });
addEventListener('pagehide', function () { say('hide'); });
addEventListener('message', function (e) {
  var d = String(e.data);
  if (d === 'prevent') navigation.addEventListener('navigate', function (n) { n.preventDefault(); }, { once: true });
  if (d === 'beforeunload') addEventListener('beforeunload', function () { say('bu'); });
  if (d.indexOf('go ') === 0) location.href = d.slice(3);
  if (d.indexOf('push ') === 0) history.pushState(1, '', d.slice(5));
  if (d.indexOf('hash ') === 0) location.hash = d.slice(5);
});
say('doc ' + tail(location.href));
</script>"""

# The page: each step clears what was heard, acts, and says what came of it.
PARENT = """<!DOCTYPE html><body><script>
var H = location.origin + '/', X = 'http://localhost:%PORT%/';
var heard = [], f, loads = 0;
addEventListener('message', function (e) { heard.push(String(e.data)); });
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
async function make(tag, at, value, setup) {
  f = document.createElement(tag);
  f.width = 200; f.height = 100;
  f.addEventListener('load', function () { loads++; });
  if (tag !== 'iframe') f.type = 'text/html';
  if (at) f.setAttribute(at, value);
  if (setup) setup(f);
  document.body.append(f);
  await wait(700);
}
function count(word) { return heard.filter(function (s) { return s === word || s.indexOf(word + ' ') === 0; }).length; }
async function step(name, act, ms) {
  var h = history.length;
  heard.length = 0;
  loads = 0;
  act();
  await wait(ms || 700);
  console.log('R ' + name + ' | nav=' + heard.filter(function (s) { return /^nav /.test(s); }).map(function (s) {
    return s.slice(4).replace(' ', '/'); }).join(',') + ' pop=' + count('pop') + ' hash=' + count('hash') +
      ' hide=' + count('hide') + ' doc=' + count('doc') + ' bu=' + count('bu') + ' run=' + count('run') +
      ' load=' + loads + ' hl=' + (history.length - h));
}
function ask(what) { f.contentWindow.postMessage(what, '*'); }
function again() { f.src = f.src; }
function againData() { f.data = f.data; }
function attribute(at) { return function () { f.setAttribute(at, f.getAttribute(at)); }; }
var rows = {
  isame: async function () {
    await make('iframe', 'src', H + 'k.html?isame');
    await step('isame1', again);
    await step('isame2', attribute('src'));
    await step('isame3', function () { again(); again(); });
    await step('isame4', function () { f.src = 'k.html?isame#q'; });
    await step('isame5', again);
    await step('isame6', attribute('src'));
    await step('isame7', function () { ask('hash z'); });
    await step('isame8', again);
    await step('isame9', function () { again(); f.src = 'k.html?isame&2'; });
  },
  imoved: async function () {
    await make('iframe', 'src', H + 'k.html?imoved');
    await step('imoved1', function () { ask('go k.html?imoved&2'); });
    await step('imoved2', again);
    await step('imoved3', function () { ask('push ?imoved&3'); });
    await step('imoved4', again);
  },
  isrcdoc: async function () {
    await make('iframe', 'srcdoc', '<script>parent.postMessage("doc", "*"); onpagehide = function () { parent.postMessage("hide", "*"); };<\\/script>');
    await step('isrcdoc1', function () { f.srcdoc = f.srcdoc; });
    await step('isrcdoc2', attribute('srcdoc'));
    await step('isrcdoc3', function () { f.src = 'k.html?isrcdoc'; });
    await step('isrcdoc4', function () { f.removeAttribute('srcdoc'); });
  },
  iblank: async function () {
    await make('iframe', 'src', 'about:blank');
    await step('iblank1', again);
    await step('iblank2', function () { f.src = 'about:blank'; });
  },
  inone: async function () {
    await make('iframe');
    await step('inone1', function () { f.src = ''; });
    await step('inone2', function () { f.src = ''; });
  },
  ijs: async function () {
    await make('iframe', 'src', 'javascript:parent.postMessage("run", "*"); void 0');
    await step('ijs1', again);
    await step('ijs2', attribute('src'));
  },
  ocross: async function () {
    await make('object', 'data', X + 'k.html?ocross');
    await step('ocross1', againData);
    await step('ocross2', attribute('data'));
  },
  osame: async function () {
    await make('object', 'data', H + 'k.html?osame');
    await step('osame1', againData);
    await step('osame2', function () { f.data = 'k.html?osame#q'; });
    await step('osame3', againData);
    await step('osame4', function () { f.type = f.type; });
    await step('osame5', function () { f.setAttribute('type', 'text/html'); });
  },
  esame: async function () {
    await make('embed', 'src', H + 'k.html?esame');
    await step('esame1', again);
    await step('esame2', function () { f.src = 'k.html?esame#q'; });
    await step('esame3', again);
  },
  images: async function () {
    await make('object', 'data', H + 'red.png?oimg', function (e) { e.type = 'image/png'; });
    await step('oimg', againData);
    await make('embed', 'src', H + 'red.png?eimg', function (e) { e.type = 'image/png'; });
    await step('eimg', again);
  },
  islow: async function () {
    await make('iframe', 'src', H + 'k.html?islow');
    await step('islow', function () { f.src = 'k.html?islow&slow'; setTimeout(again, 100); }, 2000);
  },
  iprev: async function () {
    await make('iframe', 'src', H + 'k.html?iprev');
    ask('prevent');
    await wait(300);
    await step('iprev1', again);
    await step('iprev2', again);
  },
  ibu: async function () {
    await make('iframe', 'src', H + 'k.html?ibu');
    ask('beforeunload');
    await wait(300);
    await step('ibu', again);
  },
  iloop: async function () {
    await make('iframe', 'src', H + 'k.html?iloop');
    var n = 0;
    f.addEventListener('load', function () { if (n++ < 3) again(); });
    await step('iloop', again, 2500);
  },
  iback: async function () {
    await make('iframe', 'src', H + 'k.html?iback');
    await step('iback1', function () { f.src = 'k.html?iback&2'; });
    await step('iback2', function () { history.back(); });
    await step('iback3', again);
  },
  imove: async function () {
    await make('iframe', 'src', H + 'k.html?imove');
    await step('imove1', function () { again(); f.remove(); });
    await step('imove2', function () { document.body.append(f); });
  },
  ins: async function () {
    await make('iframe', 'src', H + 'k.html?ins');
    await step('ins1', function () { f.setAttributeNS('urn:x', 'src', 'zz'); });
    await step('ins2', function () { f.attributes.src.value = f.attributes.src.value; });
    await step('ins3', function () { f.toggleAttribute('src', true); });
  },
  icross: async function () {
    await make('iframe', 'src', X + 'k.html?icross');
    await step('icross1', again);
    await step('icross2', function () { f.src = X + 'k.html?icross#q'; });
    await step('icross3', again);
  },
  // A reload asked once happens once: nothing goes on reading itself.
  quiet: async function () {
    await make('iframe', 'src', H + 'k.html?quiet');
    await step('quiet1', again, 5000);
    f.remove();
    await make('object', 'data', H + 'k.html?quiet-object');
    await step('quiet2', againData, 5000);
    f.remove();
    await make('iframe', 'src', X + 'k.html?quiet-cross');
    await step('quiet3', again, 5000);
  },
  opened: async function () {
    await make('iframe', 'src', H + 'k.html?opened');
    await step('opened', function () {
      again();
      var d = f.contentDocument;
      d.open();
      d.write('<p>written');
      d.close();
    });
  }
};
onload = async function () {
  var list = location.hash.slice(1).split(',');
  for (var i = 0; i < list.length; i++) {
    await rows[list[i]]();
    f.remove();
    await wait(100);
  }
  console.log('END');
};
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
        if address.path == "/k.html":
            requests.append(address.query)
            if "slow" in address.query:
                time.sleep(0.6)
            self.reply(200, html, CHILD.encode())
        elif address.path == "/page.html":
            self.reply(200, html, PARENT.replace("%PORT%", str(second.server_port)).encode())
        elif address.path == "/red.png":
            self.reply(200, "image/png", PNG)
        else:
            self.reply(404, html, b"<!DOCTYPE html>missing")


def check(ok, what):
    global failures
    if not ok:
        print("FAIL: " + what)
        failures += 1


# Two origins: the page's, and another.
first = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
second = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (first, second):
    server.daemon_threads = True
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()

# What each step is to give; a field not listed is not held to a value.
NOTHING = dict(nav="", pop=0, hash=0, hide=0, doc=0, load=0, hl=0)
RELOAD = dict(pop=0, hash=0, hide=1, doc=1, load=1, hl=0)
FRAGMENT = dict(pop=1, hide=0, doc=0)
want = {
    "isame1": dict(RELOAD, nav="replace/false"),
    "isame2": RELOAD,
    "isame3": dict(RELOAD, nav="replace/false,replace/false"),
    "isame4": dict(FRAGMENT, nav="push/true", hash=1, load=0, hl=1),
    "isame5": dict(FRAGMENT, nav="replace/false", hash=0, load=0, hl=0),
    "isame6": dict(FRAGMENT, nav="replace/false", hash=0, load=0, hl=0),
    "isame7": dict(FRAGMENT, nav="push/true", hash=1, load=0, hl=1),
    "isame8": dict(FRAGMENT, nav="push/true", hash=1, load=0, hl=1),
    "isame9": dict(nav="replace/false,push/false", pop=1, hide=1, doc=1, load=1, hl=1),
    "imoved1": dict(nav="push/false", hide=1, doc=1, load=1, hl=1),
    "imoved2": dict(nav="push/false", hide=1, doc=1, load=1, hl=1),
    "imoved3": dict(nav="push/false", hide=0, doc=0, load=0, hl=1),
    "imoved4": dict(nav="push/false", hide=1, doc=1, load=1, hl=1),
    "isrcdoc1": dict(hide=1, doc=1, load=1, hl=0),
    "isrcdoc2": dict(hide=1, doc=1, load=1, hl=0),
    "isrcdoc3": NOTHING,
    "isrcdoc4": dict(hide=1, doc=1, load=1, hl=1),
    "iblank1": dict(load=1, hl=0),
    "iblank2": dict(load=1, hl=0),
    "inone1": dict(load=1, hl=0),
    "inone2": dict(load=1, hl=0),
    "ijs1": dict(run=1, hl=0),
    "ijs2": dict(run=1, hl=0),
    "ocross1": RELOAD,
    "ocross2": RELOAD,
    "osame1": RELOAD,
    "osame2": dict(FRAGMENT, nav="replace/true", hash=1, load=0, hl=0),
    "osame3": dict(FRAGMENT, nav="replace/false", hash=0, load=0, hl=0),
    "osame4": NOTHING,
    "osame5": NOTHING,
    "esame1": RELOAD,
    "esame2": dict(FRAGMENT, nav="replace/true", hash=1, load=0, hl=0),
    "esame3": dict(FRAGMENT, nav="replace/false", hash=0, load=0, hl=0),
    "oimg": dict(load=1, hl=0),
    "eimg": dict(load=1, hl=0),
    "islow": dict(hide=1, doc=1, load=1, hl=1),
    "iprev1": dict(nav="replace/false", hide=0, doc=0, load=0, hl=0),
    "iprev2": dict(RELOAD, nav="replace/false"),
    "ibu": dict(RELOAD, nav="replace/false", bu=1),
    "iloop": dict(hide=4, doc=4, load=4, hl=0),
    "iback1": dict(nav="push/false", hide=1, doc=1, load=1, hl=1),
    "iback2": dict(load=1, hl=0),
    "iback3": dict(nav="push/false", hide=1, doc=1, load=1, hl=0),
    "imove1": dict(load=0, hl=0, doc=0),
    "imove2": dict(load=1, hl=0, doc=1),
    "ins1": NOTHING,
    "ins2": dict(RELOAD),
    "ins3": NOTHING,
    "quiet1": dict(RELOAD),
    "quiet2": RELOAD,
    "quiet3": dict(RELOAD, hl=1),
    "icross1": dict(RELOAD, hl=1),
    "icross2": dict(nav="push/true", pop=1, hash=1, hide=0, doc=0, load=1, hl=1),
    "icross3": dict(nav="push/false", pop=1, hash=0, hide=0, doc=0, load=1, hl=1),
    # The written document stays: the reload asked before it is given up.
    "opened": dict(doc=0, hl=0),
}
# Requests of the server each document asked for (the ones not listed are not held to a number).
counts = {"isame": 4, "isame&2": 1, "imoved": 3, "imoved&2": 1, "imoved&3": 0, "isrcdoc": 1, "ocross": 3, "osame": 2,
          "esame": 2, "iprev": 2, "ibu": 2, "iloop": 5, "imove": 2, "ins": 2, "icross": 2, "opened": 1,
          "quiet": 2, "quiet-object": 2, "quiet-cross": 2}
groups = ["isame,imoved,isrcdoc,iblank,inone,ijs", "ocross,osame,esame,images,islow,iprev,ibu",
          "iloop,iback,imove,ins,icross,opened", "quiet"]


def run(mode, rows):
    command = [browser, "--run", mode, "--settle-ms=40000", "--width=800", "--height=600",
               "http://127.0.0.1:%d/page.html#%s" % (first.server_port, rows)]
    done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=120)
    lines = done.stdout.splitlines()
    check(done.returncode == 0 and "END" in lines, "%s %s: exit %d %s" % (mode, rows, done.returncode, done.stderr[-600:]))
    got = {}
    for line in lines:
        if not line.startswith("R "):
            continue
        key, fields = line[2:].split(" | ", 1)
        got[key] = dict(field.split("=", 1) for field in fields.split(" "))
    return got


for mode in ("--threads", "--async"):
    requests.clear()
    got = {}
    for rows in groups:
        got.update(run(mode, rows))
    for key, expected in want.items():
        row = got.get(key)
        if row is None:
            check(False, "%s %s: not reached" % (mode, key))
            continue
        wrong = ["%s=%s (want %s)" % (field, row.get(field), value) for field, value in expected.items()
                 if row.get(field) != str(value)]
        check(not wrong, "%s %s: %s" % (mode, key, ", ".join(wrong)))
    for query, times in counts.items():
        check(requests.count(query) == times, "%s %s asked for %d times, want %d" % (mode, query, requests.count(query), times))

first.shutdown()
second.shutdown()
print("browser-iframe-same-source-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
