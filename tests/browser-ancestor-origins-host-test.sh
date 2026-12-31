#!/bin/sh
# Checks location.ancestorOrigins on the Linux host, with frames in the page's
# own agent and, with --threads, in agents of their own: the list of each depth
# of nested iframes, what an iframe's referrerpolicy hides in it, when it is
# fixed, what it becomes once the frame is gone, the DOMStringList's shape, and
# that hiding changes nothing of what frame-ancestors judges.
# Last line: browser-ancestor-origins-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-ancestor-origins-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-ancestor-origins-host-test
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
import subprocess
import sys
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0

# The functions every page has: the origins by letter, and a list's text.
COMMON = """
var O = { A: 'http://127.0.0.1:%A%', B: 'http://localhost:%B%', C: 'http://127.0.0.1:%C%' };
function letter(s) { for (var k in O) if (s === O[k]) return k; return s; }
function names(list) { return '[' + Array.from(list).map(letter).join(',') + ']'; }
function named(f) { try { f(); return 'no'; } catch (e) { return e.name; } }
"""

# A frame's page: it reports its own list to the top (through its parents), and makes the next iframe of the chain its
# query gives.
NODE = """<!DOCTYPE html><body><script>""" + COMMON + """
var q = new URLSearchParams(location.search);
var hops = JSON.parse(q.get('p') || '[]');
var id = q.get('id'), depth = +q.get('d');
addEventListener('message', function (e) { if (e.data && e.data.id) parent.postMessage(e.data, '*'); });
function probe() {
  var l = location.ancestorOrigins, out = [];
  out.push(l.length, letter(l.item(0)), l.item(1), l.item(-1), named(function () { l.item(); }));
  out.push(l.contains(O.A), l.contains(O.B), named(function () { l.contains(); }));
  out.push(letter(l[0]), l[1], l instanceof DOMStringList);
  var each = []; for (var x of l) each.push(letter(x)); out.push(each.join(','));
  out.push(Object.getOwnPropertyNames(l).join(','), Object.getOwnPropertySymbols(l).length);
  var d = Object.getOwnPropertyDescriptor(l, '0');
  out.push(d.writable, d.enumerable, d.configurable);
  out.push(Object.getOwnPropertyNames(DOMStringList.prototype).sort().join(','));
  out.push(Object.getOwnPropertySymbols(DOMStringList.prototype).map(String).sort().join(','));
  var a = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(location), 'ancestorOrigins');
  out.push(typeof a.get, a.set, a.enumerable, a.configurable);
  return out.join(' ');
}
var first = location.ancestorOrigins;
var made = [];
for (var i = 0; i < 100000; i++) made.push({ i: i, s: 'x' + i });
made = null;
var report = { id: id, d: depth, list: names(location.ancestorOrigins) };
if (location.ancestorOrigins !== first) report.list += ' changed';
if (q.get('probe')) report.probe = probe();
parent.postMessage(report, '*');
if (hops.length) {
  var h = hops[0];
  var next = new URLSearchParams({ p: JSON.stringify(hops.slice(1)), id: id, d: depth + 1 });
  if (h.csp) next.set('csp', h.csp);
  if (h.rph) next.set('rph', '1');
  var target = O[h.o] + '/n.html?' + next;
  var e = document.createElement('iframe');
  if (h.rp !== undefined) e.setAttribute('referrerpolicy', h.rp);
  if (h.sb !== undefined) e.setAttribute('sandbox', h.sb);
  e.src = h.via ? O[h.via] + '/r?to=' + encodeURIComponent(target) : target;
  document.body.append(e);
}
</script>"""

# The page: each row makes a chain, waits for its reports and says them, the outermost first.
TOP = """<!DOCTYPE html><body><script>""" + COMMON + """
var got = {};
addEventListener('message', function (e) {
  if (e.data && e.data.id) (got[e.data.id] = got[e.data.id] || []).push(e.data);
});
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function url(where, hops, id, extra) {
  var p = new URLSearchParams(Object.assign({ p: JSON.stringify(hops), id: id, d: 1 }, extra));
  return O[where] + '/n.html?' + p;
}
function said(id) {
  return (got[id] || []).sort(function (a, b) { return a.d - b.d; }).map(function (r) { return r.d + r.list; }).join(' ');
}
async function until(id, count) {
  for (var i = 0; i < 100 && (got[id] || []).length < count; i++) await wait(100);
}
async function chain(id, hops, count, fixed) {
  var h = hops[0];
  var f = document.createElement('iframe');
  if (h.rp !== undefined) f.setAttribute('referrerpolicy', h.rp);
  if (h.sb !== undefined) f.setAttribute('sandbox', h.sb);
  var next = {};
  if (h.rph) next.rph = 1;
  if (h.csp) next.csp = h.csp;
  var target = url(h.o, hops.slice(1), id, next);
  f.src = h.via ? O[h.via] + '/r?to=' + encodeURIComponent(target) : target;
  document.body.append(f);
  if (fixed) await wait(fixed); else await until(id, count);
  await wait(200);
  console.log(id + ' | ' + said(id));
  f.remove();
}
(async function () {
  var l = location.ancestorOrigins;
  console.log('T1 | ' + [l.length, l.item(0), l.contains('x'), [...l].length, l === location.ancestorOrigins,
      Object.prototype.toString.call(l), named(function () { DOMStringList.prototype.item.call({}, 0); }),
      l instanceof DOMStringList, Object.getOwnPropertyNames(l).length].join(' '));

  var f = document.createElement('iframe');
  f.src = url('B', [], 'T1b', { probe: 1 });
  document.body.append(f);
  await until('T1b', 1);
  console.log('T1b | ' + ((got.T1b || [{}])[0].probe));
  f.remove();

  await chain('T2', [{ o: 'B' }, { o: 'C' }, { o: 'B' }], 3);
  await chain('T3', [{ o: 'B' }, { o: 'A', rp: 'no-referrer' }], 2);
  await chain('T4', [{ o: 'B' }, { o: 'B' }, { o: 'A', rp: 'no-referrer' }], 3);
  await chain('T5', [{ o: 'B' }, { o: 'A' }, { o: 'B', rp: 'same-origin' }], 3);
  await chain('T5same', [{ o: 'A', rp: 'same-origin' }], 1);
  await chain('T5away', [{ o: 'B', via: 'A', rp: 'same-origin' }], 1);
  await chain('T5back', [{ o: 'A', via: 'B', rp: 'same-origin' }], 1);
  await chain('T5unsafe', [{ o: 'B', rp: 'unsafe-url' }], 1);
  await chain('T5bogus', [{ o: 'B', rp: 'bogus' }], 1);
  await chain('T5case', [{ o: 'B', rp: 'No-Referrer' }], 1);
  await chain('T6', [{ o: 'C', sb: 'allow-scripts' }, { o: 'B' }], 2);
  await chain('T11', [{ o: 'B', rph: 1 }, { o: 'A' }], 2);
  await chain('T12', [{ o: 'B' }, { o: 'A', rp: 'no-referrer', csp: 'A' }], 1, 3000);
  await chain('T12ok', [{ o: 'B' }, { o: 'A', rp: 'no-referrer', csp: 'A B' }], 2);

  // Parser-inserted iframes, and an <object>, which has no referrerpolicy to hide with.
  f = document.createElement('iframe');
  f.src = O.B + '/static.html';
  document.body.append(f);
  await until('static', 2);
  await wait(500);
  console.log('static | ' + (got.static || []).map(function (r) { return r.list; }).sort().join(' '));
  f.remove();

  // The attribute as it was when the iframe was put in the document.
  f = document.createElement('iframe');
  f.setAttribute('referrerpolicy', 'no-referrer');
  f.src = url('B', [], 'T7', {});
  document.body.append(f);
  var early = names(f.contentWindow.location.ancestorOrigins);
  f.removeAttribute('referrerpolicy');
  await until('T7', 1);
  var held = said('T7');
  f.src = url('B', [], 'T7next', {});
  await until('T7next', 1);
  console.log('T7 | ' + early + ' ' + held + ' ' + said('T7next'));
  f.remove();

  // The Location of a removed iframe's document.
  f = document.createElement('iframe');
  document.body.append(f);
  var loc = f.contentWindow.location;
  var before = loc.ancestorOrigins;
  var names0 = names(before);
  f.remove();
  var after = loc.ancestorOrigins;
  console.log('T8 | ' + [names0, after.length, after !== before, after === loc.ancestorOrigins,
      Object.getOwnPropertyNames(after).length, names(before)].join(' '));

  // And of one that moved to another origin.
  f = document.createElement('iframe');
  document.body.append(f);
  loc = f.contentWindow.location;
  before = loc.ancestorOrigins;
  names0 = names(before);
  f.src = url('B', [], 'T9', {});
  await until('T9', 1);
  after = loc.ancestorOrigins;
  console.log('T9 | ' + [names0, after.length, after !== before, after === loc.ancestorOrigins, said('T9')].join(' '));

  // Another origin's Location tells none of it.
  console.log('T10 | ' + named(function () { return f.contentWindow.location.ancestorOrigins; }) + ' ' +
      named(function () { return f.contentWindow.location.pathname; }));
  f.remove();
  console.log('END');
})();
</script>"""

# A page of B, in a frame of the top one, with an iframe and an object of C written in its markup.
STATIC = """<!DOCTYPE html><body><script>addEventListener('message', function (e) { parent.postMessage(e.data, '*'); });</script>
<iframe referrerpolicy="no-referrer" src="%URL1%"></iframe>
<object referrerpolicy="no-referrer" data="%URL2%" width="10" height="10"></object>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def reply(self, status, kind, body, extra=()):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for key, value in extra:
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(address.query)
        html = "text/html; charset=utf-8"
        if address.path == "/n.html":
            extra = []
            if "csp" in query:
                allowed = " ".join(origins[one] for one in query["csp"][0].split())
                extra.append(("Content-Security-Policy", "frame-ancestors " + allowed))
            if "rph" in query:
                extra.append(("Referrer-Policy", "no-referrer"))
            self.reply(200, html, fill(NODE).encode(), extra)
        elif address.path == "/top.html":
            self.reply(200, html, fill(TOP).encode())
        elif address.path == "/static.html":
            one = origins["C"] + "/n.html?id=static&d=1&p=%5B%5D"
            two = origins["C"] + "/n.html?id=static&d=2&p=%5B%5D"
            self.reply(200, html, STATIC.replace("%URL1%", one).replace("%URL2%", two).encode())
        elif address.path == "/r":
            self.reply(302, html, b"", [("Location", query["to"][0])])
        else:
            self.reply(404, html, b"<!DOCTYPE html>missing")


def fill(text):
    return text.replace("%A%", str(servers[0].server_port)).replace("%B%", str(servers[1].server_port)).replace(
        "%C%", str(servers[2].server_port))


def check(ok, what):
    global failures
    if not ok:
        print("FAIL: " + what)
        failures += 1


# Three origins: A and C are of one site, B of another.
servers = [ThreadingHTTPServer(("127.0.0.1", 0), Handler) for index in range(3)]
for server in servers:
    server.daemon_threads = True
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()
origins = {
    "A": "http://127.0.0.1:%d" % servers[0].server_port,
    "B": "http://localhost:%d" % servers[1].server_port,
    "C": "http://127.0.0.1:%d" % servers[2].server_port,
}

want = [
    "T1 | 0  false 0 true [object DOMStringList] TypeError true 0",
    # The probe's list is [A]: length, item(0), item(1), item(-1), item() and the rest; missing values join as empty.
    "T1b | 1 A   TypeError true false TypeError A  true A 0 0 false true true constructor,contains,item,length "
    "Symbol(Symbol.iterator),Symbol(Symbol.toStringTag) function  true true",
    "T2 | 1[A] 2[B,A] 3[C,B,A]",
    "T3 | 1[A] 2[null,A]",
    "T4 | 1[A] 2[B,A] 3[null,null,A]",
    "T5 | 1[A] 2[B,A] 3[null,B,A]",
    "T5same | 1[A]",
    "T5away | 1[null]",
    "T5back | 1[A]",
    "T5unsafe | 1[A]",
    "T5bogus | 1[A]",
    "T5case | 1[null]",
    "T6 | 1[A] 2[null,A]",
    "T11 | 1[A] 2[B,A]",
    "T12 | 1[A]",
    "T12ok | 1[A] 2[null,A]",
    "static | [B,A] [null,A]",
    "T7 | [null] 1[null] 1[A]",
    "T8 | [A] 0 true true 0 [A]",
    "T9 | [A] 0 true true 1[A]",
    "T10 | SecurityError SecurityError",
]

# --async keeps every frame in the page's agent (a view that reads at once loads no iframe); --threads gives each
# frame of another origin an agent of its own.
for fetch in ("--async", "--threads"):
    mode = "one agent" if fetch == "--async" else "threads"
    command = [browser, "--run", fetch, "--settle-ms=60000", "--width=800", "--height=600", origins["A"] + "/top.html"]
    done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=200)
    check(done.returncode == 0, "%s: exit %d %s" % (mode, done.returncode, done.stderr[-600:]))
    got = [line for line in done.stdout.splitlines() if not line.startswith("ZRUN ")]
    wrong = False
    for line in want + ["END"]:
        there = line in got
        check(there, "%s: no line \"%s\"" % (mode, line))
        wrong = wrong or not there
    if wrong:
        print("\n".join("    " + line for line in got))

for server in servers:
    server.shutdown()
print("browser-ancestor-origins-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
