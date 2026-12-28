#!/bin/sh
# Checks on the Linux host that the scripts of an iframe's document wait for the
# style sheets before them, without stopping the page's thread, with the frames
# on the page's thread and on their own (--threads).  The frames are written
# into with document.write, and loaded from srcdoc and src.  A parser-inserted
# classic script runs once the sheets of the parser's link and style elements
# before it are in (not those of other media, alternate ones, ones a script
# linked, ones a link names anew or ones whose media hold only since); deferred
# scripts and parser modules run in order as each comes, then DOMContentLoaded
# and the load.  What the parent does meanwhile (write, open, close, stop,
# removing the sheet, the script or the frame, navigating it) acts
# as on the parser's own wait (a javascript: URL leaves the document loading; an
# async module waits for no sheet), and a stream it opens keeps the frame's load
# until it is closed, removed or navigated away.  The lines follow Chromium 156
# and the HTML standard, leaving out the times and the order of DOMContentLoaded
# against document.close() in a written document, and telling only loading (l)
# from parsed (p) for the readyState.  /blocked tells that close() returned with
# the document still loading; STALL (checked with --threads) that a 10 ms timer
# of the parent was held for 200 ms or more.
# Last line: browser-iframe-script-blocking-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-script-blocking-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-script-blocking}
[ -x "$browser" ] || { echo "browser-iframe-script-blocking-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
server=
failed=0

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The server: the pages, the scripts and sheets they name, and a delay a query asks for.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import re
import sys
import time
import urllib.parse

PORT_FILE = sys.argv[1]

# What the pages share: the log, the events a frame tells and the pieces of the documents written into it.
COMMON = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log(a.map(String).join(' '));
var wait = ms => new Promise(r => setTimeout(r, ms));
var ev = [];
// An event of a frame: the value of --v there, loading (l) or parsed (p), the paragraph after the script and no current script.
function E(w, n) {
  var d = w.document;
  ev.push(n + '(' + (w.getComputedStyle(d.documentElement).getPropertyValue('--v').trim() || '-') + ',' +
    (d.readyState[0] == 'l' ? 'l' : 'p') + (d.getElementById('after') ? ',after' : '') + (d.currentScript ? '' : ',nocur') + ')');
}
function hook(w) {
  w.document.addEventListener('DOMContentLoaded', () => E(w, 'DCL'));
  w.addEventListener('load', () => E(w, 'load'));
}
var H = '<script>parent.hook(window)<\/script>';
var K = (q, a) => '<link rel=stylesheet href="s.css?' + q + '" ' + (a || '') + '>';
var S = (q, a) => '<script ' + (a || '') + ' src="e.js?' + q + '"><\/script>';
var I = n => '<script>parent.E(window,"' + n + '")<\/script>';
var J = c => '<script>' + c + '<\/script>';
var A = '<p id=after>a';
var n = 0;
// A sheet of its own URL: the value it gives --v and how late it comes.
var u = (ms, v) => 'u=' + (++n) + '&v=' + (v || 1) + '&slow' + ms;
function text(doc) {
  if (!doc || !doc.body) return '-';
  var copy = doc.body.cloneNode(true);
  copy.querySelectorAll('script').forEach(s => s.remove());
  return copy.textContent || '-';
}
var part = +(location.search.slice(1) || 0), ti = 0;
// Whether the scenario is of this part of the page, ten a part.
function mine() { var my = ti++; return !part || (my >= (part - 1) * 10 && my < part * 10); }
var ALL = ['write', 'srcdoc', 'src'];
var TWO = ['write', 'srcdoc'];
var M = n => '<script type=module>parent.E(window,"' + n + '")<\/script>';
"""

# The sheets before the scripts, one scenario for each way the document comes.
SHEETS = COMMON + r"""
async function t(name, mk, o) {
  o = o || {};
  if (!mine()) return;
  for (var how of (o.how || ALL)) {
    var html = mk();
    ev = [];
    var f = document.createElement('iframe');
    var mx = 0, last, iv;
    var tick = () => { last = performance.now(); iv = setInterval(() => { var now = performance.now(); mx = Math.max(mx, now - last); last = now; }, 10); };
    if (how == 'write') {
      document.body.append(f);
      await wait(60);
      ev = [];
      tick();
      f.onload = () => ev.push('LOAD');
      var d = f.contentDocument;
      d.open();
      d.write(html);
      d.close();
      if (d.readyState == 'loading') ev.push('/blocked');
    } else {
      tick();
      f.onload = () => ev.push('LOAD');
      if (how == 'srcdoc') f.srcdoc = html;
      else f.src = 'echo.html?h=' + encodeURIComponent(html);
      document.body.append(f);
    }
    await wait(o.ms || 800);
    clearInterval(iv);
    var late = f.contentWindow.getComputedStyle(f.contentDocument.documentElement).getPropertyValue('--v').trim() || '-';
    L('CHK', name, '[' + how + ']', '|', ev.join(' '), '| late', late);
    L('STALL', name, '[' + how + ']', mx >= 200 ? 'yes' : 'no');
    f.onload = null;
    f.remove();
    await wait(30);
  }
}
(async () => {
  await wait(100);
  await t('link inline', () => H + K(u(300)) + I('a') + A + I('b'));
  await t('link ext', () => H + K(u(300)) + S('n=1') + A + I('b'));
  await t('link ext slow', () => H + K(u(200)) + S('n=1&slow400') + A + I('b'), { ms: 1100 });
  await t('two links', () => H + K(u(200, 1)) + I('a') + K(u(200, 2)) + I('b') + A);
  await t('import', () => H + '<link rel=stylesheet href="imp.css?u=' + (++n) + '_v=5_slow300">' + I('a') + A);
  await t('style import', () => H + '<style>@import "s.css?' + u(300, 6) + '";</style>' + I('a') + A);
  await t('media print', () => H + K(u(300), 'media=print') + I('a') + A);
  await t('alternate', () => H + K(u(300)).replace('rel=stylesheet', 'rel="alternate stylesheet" title=x') + I('a') + A);
  await t('404', () => H + K(u(300)).replace('s.css', 'none.css') + I('a') + A);
  await t('dom link', () => H + J('var l=document.createElement("link");l.rel="stylesheet";l.href="s.css?' + u(300) + '";document.head.append(l)') + I('a') + A);
  await t('written link', () => H + J('document.write(\'<link rel=stylesheet href="s.css?' + u(300) + '">\')') + I('a') + A);
  await t('no script', () => H + K(u(300)) + A);
  await t('async', () => H + K(u(300)) + S('n=1', 'async') + A);
  await t('ext slow', () => H + S('n=1&slow300') + I('b') + A);
  await t('body link', () => H + '<p>x' + K(u(300)) + '<p>y' + I('a') + A);
  await t('empty script', () => H + K(u(300)) + '<script></' + 'script>' + A + J('parent.ev.push("after")'));
  await t('defer', () => H + K(u(300)) + S('n=1', 'defer') + A);
  await t('module', () => H + K(u(300)) + M('m') + A);
  await t('module after link later', () => H + M('m') + K(u(300)) + A);
  await t('defer slow', () => H + S('n=1&slow400', 'defer') + S('n=2', 'defer') + I('b') + A);
  await t('defer+module slow', () => H + S('n=1&slow300', 'defer') + '<script type=module src="m.js?n=1&slow300"><\/script>' + S('n=2&slow300', 'defer') + A, { ms: 1400 });
  await t('mod slow import', () => H + '<script type=module>import "./m.js?n=3&slow400";parent.E(window,"m")<\/script>' + A);
  L('CHK end');
})();
</script>"""

# What the parent does while a frame's script waits for a sheet.
ACTIONS = COMMON + r"""
async function t(name, mk, o) {
  o = o || {};
  if (!mine()) return;
  for (var how of (o.how || TWO)) {
    var html = mk();
    ev = [];
    var f = document.createElement('iframe');
    f.onload = () => ev.push('LOAD');
    if (how == 'write') {
      document.body.append(f);
      await wait(60);
      ev = [];
      var d = f.contentDocument;
      d.open();
      d.write(html);
      d.close();
    } else {
      if (how == 'src') f.src = 'echo.html?h=' + encodeURIComponent(html);
      else f.srcdoc = html;
      document.body.append(f);
    }
    if (o.fn) {
      await wait(100);
      ev.push('/do');
      try { await o.fn(f.contentDocument, f.contentWindow, f); } catch (e) { ev.push('throws ' + e.name); }
    }
    await wait(o.ms || 700);
    var doc = f.contentDocument;
    L('CHK', name, '[' + how + ']', '|', doc ? doc.readyState : '-', '|', ev.join(' '), '|', text(doc));
    f.onload = null;
    f.remove();
    await wait(30);
  }
}
var N = c => '<script nonce=abc>' + c + '<\/script>';
var CSP = '<meta http-equiv=Content-Security-Policy content="script-src \'nonce-abc\'">';
(async () => {
  await wait(100);
  var waiting = () => H + K(u(300)) + I('a') + A;
  await t('p writes', waiting, { fn: d => { d.write('<p>new' + I('w')); } });
  await t('p opens', waiting, { fn: d => { d.open(); d.write(H + '<p>new' + I('w')); d.close(); } });
  await t('p closes', waiting, { fn: d => { d.close(); } });
  await t('p stops', waiting, { fn: (d, w) => { w.stop(); } });
  await t('p removes link', waiting, { fn: d => { d.querySelector('link').remove(); } });
  await t('p disables link', waiting, { fn: d => { d.querySelector('link').disabled = true; } });
  await t('p removes script', waiting, { fn: d => { d.querySelectorAll('script')[1].remove(); } });
  await t('p edits script', waiting, { fn: d => { d.querySelectorAll('script')[1].textContent = 'parent.ev.push("edited")'; } });
  await t('p moves script', waiting, { fn: d => { d.implementation.createHTMLDocument().body.append(d.querySelectorAll('script')[1]); } });
  await t('p navigates', waiting, { fn: (d, w, f) => { f.srcdoc = '<p>nav'; } });
  await t('p removes frame', waiting, { fn: (d, w, f) => { f.remove(); } });
  await t('p adds link', () => H + K(u(200)) + I('a') + A, { fn: d => { var l = d.createElement('link'); l.rel = 'stylesheet'; l.href = 's.css?' + u(400, 9); d.head.append(l); } });
  await t('async meanwhile', () => H + S('n=1&w=zzz', 'async') + K(u(300)) + I('a') + A);
  await t('timer meanwhile', () => H + J('setTimeout(()=>{parent.E(window,"tm");document.write("<p>tw")},100)') + K(u(300)) + I('a') + A);
  await t('timer alone', () => H + J('setTimeout(()=>{parent.E(window,"tm")},100)') + K(u(300)) + I('a') + A);
  await t('ext opens slow', () => H + S('n=1&slow100&o=%3Cp%3Eopened') + I('b') + A);
  await t('inline writes', () => H + K(u(300)) + J('document.write("<i>wr</i>");parent.ev.push("i:"+!!document.querySelector("i"))') + A);
  await t('csp refused', () => CSP + N('parent.hook(window)') + K(u(300)) + '<script nonce=zz>parent.E(window,"refused")<\/script>' + N('parent.E(window,"b")') + A);
  await t('csp nonce changed', () => CSP + N('parent.hook(window)') + K(u(300)) + N('parent.E(window,"a")') + A, { fn: d => { var s = d.querySelectorAll('script')[1]; s.setAttribute('nonce', 'zz'); s.nonce = 'zz'; } });

  var mid = ms => () => wait(ms).then(() => ev.push('mid'));
  var deferred = () => H + S('n=1&slow400', 'defer') + A;
  var mods = () => H + '<script type=module src="m.js?n=1&slow200"><\/script><script type=module src="m.js?n=2&slow500"><\/script>' + A;
  await t('defer fast slow', () => H + S('n=1&slow200', 'defer') + S('n=2&slow500', 'defer') + A, { fn: mid(200) });
  await t('module fast slow', mods, { fn: mid(200) });
  await t('defer slow fast', () => H + S('n=1&slow500', 'defer') + S('n=2&slow100', 'defer') + A, { fn: mid(200) });
  await t('defer reopen', () => H + S('n=1&slow400', 'defer') + M('m') + A, { fn: d => { d.open(); d.write(H + '<p>new' + I('w')); d.close(); } });
  await t('defer p writes', deferred, { fn: d => { d.write('<p>new' + I('w')); } });
  await t('defer navigates', deferred, { fn: (d, w, f) => { f.srcdoc = '<p>nav'; } });
  await t('defer removes frame', deferred, { fn: (d, w, f) => { f.remove(); } });
  await t('defer stops', deferred, { fn: (d, w) => { w.stop(); } });
  await t('defer js url', () => H + S('n=1&slow400', 'defer') + M('m') + A, { how: ['write', 'src'], fn: (d, w, f) => { f.src = 'javascript:void parent.ev.push("js")'; } });
  await t('js url from inside', () => H + J('frameElement.src=\'javascript:void parent.ev.push("js")\'') + S('n=1&slow100', 'defer') + A, { how: ['write', 'src'] });
  await t('async module', () => H + K(u(300)) + '<script type=module async>parent.E(window,"am")<\/script>' + S('n=1&slow600', 'defer') + A, { how: ['src'] });
  await t('defer removed', deferred, { fn: d => { d.querySelectorAll('script')[1].remove(); } });
  await t('defer moved away', deferred, { fn: d => { d.implementation.createHTMLDocument().body.append(d.querySelectorAll('script')[1]); } });
  await t('defer opens', () => H + S('n=1&slow100&o=%3Cp%3Eopened', 'defer onload="parent.ev.push(&quot;ol&quot;)"') + S('n=2', 'defer') + A);
  await t('404 defer', () => H + S('n=1', 'defer onerror="parent.ev.push(&quot;err&quot;)"').replace('e.js', 'none.js') + S('n=2', 'defer') + A);
  await t('rewritten while loading', () => H + K(u(600), 'media=print') + A, { fn: d => { d.open(); d.write(H + S('n=9', 'defer') + '<p>new' + I('w')); d.close(); }, ms: 900 });

  // The sheet a link names anew is not waited for, nor one whose media did not hold as the script came; one whose media held is, whatever they do later.
  await t('p changes href', waiting, { fn: d => { d.querySelector('link').href = 's.css?' + u(400, 2); } });
  await t('p changes media', () => H + K(u(200, 2)) + K(u(500), 'media=print') + I('a') + A, { fn: d => { d.querySelectorAll('link')[1].media = 'all'; } });
  await t('p widens', () => H + K(u(300), 'media="(max-width:400px)"') + K(u(500, 2), 'media="(min-width:500px)"') + I('a') + A, { fn: (d, w, f) => { f.style.width = '600px'; return mid(100)(); } });

  // A script that waited reports its element and its error's place as one that ran at once does.
  if (part != 4) { L('CHK end'); return; }
  var told = [];
  var W = '<script id=cs>window.onerror=function(m,s,l,c){parent.ev.push("error at "+s+":"+l+":"+c)};parent.ev.push("current "+(document.currentScript&&document.currentScript.id));parent.ev.push("own "+(this===window&&window!==parent));\n\nthrow new Error("x")<\/script>';
  for (var media of ['print', 'all']) {
    ev = [];
    var f = document.createElement('iframe');
    document.body.append(f);
    await wait(60);
    var d = f.contentDocument;
    d.open();
    d.write(K(u(200), 'media=' + media) + W + A);
    d.close();
    await wait(600);
    told.push(ev.join(' '));
    f.remove();
    await wait(30);
  }
  L('CHK where | at once:', told[0].replace(/error at .*/, 'error told'), '| waited the same:', told[0] === told[1]);
  L('CHK end');
})();
</script>"""

# A frame held before the parent's own load: the parent writes into it while
# its load goes on (the parser stopped at a script, or a deferred script on its
# way), then closes it, removes it or navigates it.
HOLD = COMMON + r"""
var [phase, act, how] = location.search.slice(1).split('-');
var f = document.createElement('iframe');
addEventListener('load', () => ev.push('PARENT'));
f.onload = () => ev.push('LOAD');
var html = phase == 'parse' ? H + K(u(600)) + I('a') + A : H + S('n=1&slow600', 'defer') + A;
if (how == 'srcdoc') f.srcdoc = html;
else f.src = 'echo.html?h=' + encodeURIComponent(html);
document.body.append(f);
setTimeout(() => { f.contentDocument.write(H + '<p>new' + I('w')); }, 150);
setTimeout(() => {
  ev.push('/' + act);
  if (act == 'close') f.contentDocument.close();
  if (act == 'remove') f.remove();
  if (act == 'navigate') { f.removeAttribute('srcdoc'); f.src = 'echo.html?h=' + encodeURIComponent(H + '<p>nav'); }
}, 350);
setTimeout(() => {
  var doc = f.isConnected ? f.contentDocument : null;
  L('CHK', phase, act, '[' + how + ']', '|', doc ? doc.readyState : '-', '|', ev.join(' '), '|', text(doc));
  L('CHK end');
}, 1500);
</script>"""

# The classic script: its name, its sheet's value and where it ran, and what its query asks it to do.
E = r"""(function(){var u=new URL(document.currentScript?document.currentScript.src:location.href);var n=u.searchParams.get('n');
parent.E(window,'E'+n);
var w=u.searchParams.get('w');if(w)document.write(w);
var o=u.searchParams.get('o');if(o){document.open();document.write(o);document.close()}
})();"""


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition("?")
        delay = re.search("slow([0-9]+)", query)
        if delay and path not in ("/echo.html", "/imp.css"):
            time.sleep(int(delay.group(1)) / 1000)
        kind = "text/html"
        if path == "/sheets.html":
            body = SHEETS
        elif path == "/actions.html":
            body = ACTIONS
        elif path == "/hold.html":
            body = HOLD
        elif path == "/echo.html":
            body = urllib.parse.parse_qs(query)["h"][0]
        elif path == "/s.css":
            value = re.search("v=([0-9a-z]+)", query)
            body = "html{--v:%s} p{width:77px}" % (value.group(1) if value else "1")
            kind = "text/css"
        elif path == "/imp.css":
            body = '@import "s.css?%s";' % query.replace("_", "&")
            kind = "text/css"
        elif path == "/e.js":
            body = E
            kind = "text/javascript"
        elif path == "/m.js":
            body = 'parent.E(window,"M"+new URL(import.meta.url).searchParams.get("n"));'
            kind = "text/javascript"
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(PORT_FILE, "w") as stream:
    stream.write("%d\n" % server.server_port)
server.serve_forever()
PY
server=$!
port=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	port=$(cat "$work/port")
	[ -n "$port" ] && break
	sleep 0.2
done
[ -n "$port" ] || { echo "browser-iframe-script-blocking-host-test: FAIL (server)"; exit 1; }

# The lines of the pages (the STALL lines are compared with --threads only, where the frames have their own threads).
cat > "$work/expected-sheets" <<'EOF'
CHK link inline [write] | /blocked a(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link inline [write] no
CHK link inline [srcdoc] | a(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link inline [srcdoc] no
CHK link inline [src] | a(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link inline [src] no
CHK link ext [write] | /blocked E1(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link ext [write] no
CHK link ext [srcdoc] | E1(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link ext [srcdoc] no
CHK link ext [src] | E1(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link ext [src] no
CHK link ext slow [write] | /blocked E1(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link ext slow [write] no
CHK link ext slow [srcdoc] | E1(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link ext slow [srcdoc] no
CHK link ext slow [src] | E1(1,l) b(1,l,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL link ext slow [src] no
CHK two links [write] | /blocked a(1,l) b(2,l) DCL(2,p,after,nocur) load(2,p,after,nocur) LOAD | late 2
STALL two links [write] no
CHK two links [srcdoc] | a(1,l) b(2,l) DCL(2,p,after,nocur) load(2,p,after,nocur) LOAD | late 2
STALL two links [srcdoc] no
CHK two links [src] | a(1,l) b(2,l) DCL(2,p,after,nocur) load(2,p,after,nocur) LOAD | late 2
STALL two links [src] no
CHK import [write] | /blocked a(5,l) DCL(5,p,after,nocur) load(5,p,after,nocur) LOAD | late 5
STALL import [write] no
CHK import [srcdoc] | a(5,l) DCL(5,p,after,nocur) load(5,p,after,nocur) LOAD | late 5
STALL import [srcdoc] no
CHK import [src] | a(5,l) DCL(5,p,after,nocur) load(5,p,after,nocur) LOAD | late 5
STALL import [src] no
CHK style import [write] | /blocked a(6,l) DCL(6,p,after,nocur) load(6,p,after,nocur) LOAD | late 6
STALL style import [write] no
CHK style import [srcdoc] | a(6,l) DCL(6,p,after,nocur) load(6,p,after,nocur) LOAD | late 6
STALL style import [srcdoc] no
CHK style import [src] | a(6,l) DCL(6,p,after,nocur) load(6,p,after,nocur) LOAD | late 6
STALL style import [src] no
CHK media print [write] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL media print [write] no
CHK media print [srcdoc] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL media print [srcdoc] no
CHK media print [src] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL media print [src] no
CHK alternate [write] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL alternate [write] no
CHK alternate [srcdoc] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL alternate [srcdoc] no
CHK alternate [src] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL alternate [src] no
CHK 404 [write] | /blocked a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL 404 [write] no
CHK 404 [srcdoc] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL 404 [srcdoc] no
CHK 404 [src] | a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL 404 [src] no
CHK dom link [write] | a(-,l) DCL(-,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL dom link [write] no
CHK dom link [srcdoc] | a(-,l) DCL(-,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL dom link [srcdoc] no
CHK dom link [src] | a(-,l) DCL(-,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL dom link [src] no
CHK written link [write] | /blocked a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL written link [write] no
CHK written link [srcdoc] | a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL written link [srcdoc] no
CHK written link [src] | a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL written link [src] no
CHK no script [write] | DCL(-,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL no script [write] no
CHK no script [srcdoc] | DCL(-,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL no script [srcdoc] no
CHK no script [src] | DCL(-,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL no script [src] no
CHK async [write] | DCL(-,p,after,nocur) E1(-,p,after) load(1,p,after,nocur) LOAD | late 1
STALL async [write] no
CHK async [srcdoc] | DCL(-,p,after,nocur) E1(-,p,after) load(1,p,after,nocur) LOAD | late 1
STALL async [srcdoc] no
CHK async [src] | DCL(-,p,after,nocur) E1(-,p,after) load(1,p,after,nocur) LOAD | late 1
STALL async [src] no
CHK ext slow [write] | /blocked E1(-,l) b(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL ext slow [write] no
CHK ext slow [srcdoc] | E1(-,l) b(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL ext slow [srcdoc] no
CHK ext slow [src] | E1(-,l) b(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL ext slow [src] no
CHK body link [write] | /blocked a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL body link [write] no
CHK body link [srcdoc] | a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL body link [srcdoc] no
CHK body link [src] | a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL body link [src] no
CHK empty script [write] | /blocked after DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL empty script [write] no
CHK empty script [srcdoc] | after DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL empty script [srcdoc] no
CHK empty script [src] | after DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL empty script [src] no
CHK defer [write] | E1(1,p,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL defer [write] no
CHK defer [srcdoc] | E1(1,p,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL defer [srcdoc] no
CHK defer [src] | E1(1,p,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL defer [src] no
CHK module [write] | m(1,p,after,nocur) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL module [write] no
CHK module [srcdoc] | m(1,p,after,nocur) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL module [srcdoc] no
CHK module [src] | m(1,p,after,nocur) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL module [src] no
CHK module after link later [write] | m(1,p,after,nocur) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL module after link later [write] no
CHK module after link later [srcdoc] | m(1,p,after,nocur) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL module after link later [srcdoc] no
CHK module after link later [src] | m(1,p,after,nocur) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | late 1
STALL module after link later [src] no
CHK defer slow [write] | b(-,l) E1(-,p,after) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL defer slow [write] no
CHK defer slow [srcdoc] | b(-,l) E1(-,p,after) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL defer slow [srcdoc] no
CHK defer slow [src] | b(-,l) E1(-,p,after) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL defer slow [src] no
CHK defer+module slow [write] | E1(-,p,after) M1(-,p,after,nocur) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL defer+module slow [write] no
CHK defer+module slow [srcdoc] | E1(-,p,after) M1(-,p,after,nocur) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL defer+module slow [srcdoc] no
CHK defer+module slow [src] | E1(-,p,after) M1(-,p,after,nocur) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL defer+module slow [src] no
CHK mod slow import [write] | M3(-,p,after,nocur) m(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL mod slow import [write] no
CHK mod slow import [srcdoc] | M3(-,p,after,nocur) m(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL mod slow import [srcdoc] no
CHK mod slow import [src] | M3(-,p,after,nocur) m(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | late -
STALL mod slow import [src] no
CHK end
EOF
cat > "$work/expected-actions" <<'EOF'
CHK p writes [write] | loading | /do w(-,l) | new
CHK p writes [srcdoc] | loading | /do w(-,l) | new
CHK p opens [write] | complete | /do w(-,l) DCL(-,p,nocur) load(-,p,nocur) LOAD | new
CHK p opens [srcdoc] | complete | /do w(-,l) DCL(-,p,nocur) load(-,p,nocur) LOAD | new
CHK p closes [write] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p closes [srcdoc] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p stops [write] | complete | /do | -
CHK p stops [srcdoc] | complete | /do | -
CHK p removes link [write] | complete | /do a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK p removes link [srcdoc] | complete | /do a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK p disables link [write] | complete | /do a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK p disables link [srcdoc] | complete | /do a(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK p removes script [write] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p removes script [srcdoc] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p edits script [write] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p edits script [srcdoc] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p moves script [write] | complete | /do DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p moves script [srcdoc] | complete | /do DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p navigates [write] | complete | /do LOAD | nav
CHK p navigates [srcdoc] | complete | /do LOAD | nav
CHK p removes frame [write] | - | /do | -
CHK p removes frame [srcdoc] | - | /do | -
CHK p adds link [write] | complete | /do a(1,l) DCL(1,p,after,nocur) load(9,p,after,nocur) LOAD | a
CHK p adds link [srcdoc] | complete | /do a(1,l) DCL(1,p,after,nocur) load(9,p,after,nocur) LOAD | a
CHK async meanwhile [write] | complete | E1(-,l) a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK async meanwhile [srcdoc] | complete | E1(-,l) a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK timer meanwhile [write] | loading | tm(-,l,nocur) | tw
CHK timer meanwhile [srcdoc] | loading | tm(-,l,nocur) | tw
CHK timer alone [write] | complete | tm(-,l,nocur) a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK timer alone [srcdoc] | complete | tm(-,l,nocur) a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK ext opens slow [write] | complete | E1(-,l) b(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | openeda
CHK ext opens slow [srcdoc] | complete | E1(-,l) b(-,l) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | openeda
CHK inline writes [write] | complete | i:true DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | wra
CHK inline writes [srcdoc] | complete | i:true DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | wra
CHK csp refused [write] | complete | b(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK csp refused [srcdoc] | complete | b(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK csp nonce changed [write] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK csp nonce changed [srcdoc] | complete | /do a(1,l) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK defer fast slow [write] | complete | /do E1(-,p,after) mid E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer fast slow [srcdoc] | complete | /do E1(-,p,after) mid E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK module fast slow [write] | complete | /do M1(-,p,after,nocur) mid M2(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK module fast slow [srcdoc] | complete | /do M1(-,p,after,nocur) mid M2(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer slow fast [write] | complete | /do mid E1(-,p,after) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer slow fast [srcdoc] | complete | /do mid E1(-,p,after) E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer reopen [write] | complete | /do w(-,l) DCL(-,p,nocur) load(-,p,nocur) LOAD | new
CHK defer reopen [srcdoc] | complete | /do w(-,l) DCL(-,p,nocur) load(-,p,nocur) LOAD | new
CHK defer p writes [write] | loading | /do w(-,l) | new
CHK defer p writes [srcdoc] | loading | /do w(-,l) | new
CHK defer navigates [write] | complete | /do LOAD | nav
CHK defer navigates [srcdoc] | complete | /do LOAD | nav
CHK defer removes frame [write] | - | /do | -
CHK defer removes frame [srcdoc] | - | /do | -
CHK defer stops [write] | complete | /do | a
CHK defer stops [srcdoc] | complete | /do | a
CHK defer js url [write] | complete | /do js E1(-,p,after) m(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer js url [src] | complete | /do js E1(-,p,after) m(-,p,after,nocur) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK js url from inside [write] | complete | js E1(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK js url from inside [src] | complete | js E1(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK async module [src] | complete | am(-,p,after,nocur) E1(1,p,after) DCL(1,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK defer removed [write] | complete | /do E1(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer removed [srcdoc] | complete | /do E1(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer moved away [write] | complete | /do DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer moved away [srcdoc] | complete | /do DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK defer opens [write] | complete | E1(-,p,after) LOAD | opened
CHK defer opens [srcdoc] | complete | E1(-,p,after) LOAD | opened
CHK 404 defer [write] | complete | err E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK 404 defer [srcdoc] | complete | err E2(-,p,after) DCL(-,p,after,nocur) load(-,p,after,nocur) LOAD | a
CHK rewritten while loading [write] | complete | DCL(-,p,after,nocur) /do w(-,l) E9(-,p) DCL(-,p,nocur) load(-,p,nocur) LOAD | new
CHK rewritten while loading [srcdoc] | complete | DCL(-,p,after,nocur) /do w(-,l) E9(-,p) DCL(-,p,nocur) load(-,p,nocur) LOAD | new
CHK p changes href [write] | complete | /do a(-,l) DCL(-,p,after,nocur) load(2,p,after,nocur) LOAD | a
CHK p changes href [srcdoc] | complete | /do a(-,l) DCL(-,p,after,nocur) load(2,p,after,nocur) LOAD | a
CHK p changes media [write] | complete | /do a(2,l) DCL(2,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p changes media [srcdoc] | complete | /do a(2,l) DCL(2,p,after,nocur) load(1,p,after,nocur) LOAD | a
CHK p widens [write] | complete | /do mid a(-,l) DCL(-,p,after,nocur) load(2,p,after,nocur) LOAD | a
CHK p widens [srcdoc] | complete | /do mid a(-,l) DCL(-,p,after,nocur) load(2,p,after,nocur) LOAD | a
CHK where | at once: current cs own true error told | waited the same: true
CHK end
EOF

cat > "$work/expected-hold" <<'EOF'
CHK parse close [srcdoc] | complete | w(-,l) /close DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | new
CHK parse close [src] | complete | w(-,l) /close DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | new
CHK parse remove [srcdoc] | - | w(-,l) /remove PARENT | -
CHK parse remove [src] | - | w(-,l) /remove PARENT | -
CHK parse navigate [srcdoc] | complete | w(-,l) /navigate DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | nav
CHK parse navigate [src] | complete | w(-,l) /navigate DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | nav
CHK defer close [srcdoc] | complete | w(-,l) /close DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | new
CHK defer close [src] | complete | w(-,l) /close DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | new
CHK defer remove [srcdoc] | - | w(-,l) /remove PARENT | -
CHK defer remove [src] | - | w(-,l) /remove PARENT | -
CHK defer navigate [srcdoc] | complete | w(-,l) /navigate DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | nav
CHK defer navigate [src] | complete | w(-,l) /navigate DCL(-,p,nocur) load(-,p,nocur) LOAD PARENT | nav
CHK end
EOF

# Runs a page once one way, once for each of its queries, and compares its lines.
run() {
	page=$1
	queries=$2
	name=$3
	shift 3
	: > "$work/$page-$name.lines"
	parts=0
	for part in $queries; do
		parts=$((parts + 1))
		timeout 120 "$browser" --run --async --settle-ms=60000 "$@" "http://127.0.0.1:$port/$page.html?$part" > "$work/$page-$name-$part.out" 2>&1
		grep -E '^(CHK|STALL) ' "$work/$page-$name-$part.out" >> "$work/$page-$name.lines"
	done
	# Every part ends with its own end line; one is kept.
	ends=$(grep -c '^CHK end$' "$work/$page-$name.lines")
	grep -v '^CHK end$' "$work/$page-$name.lines" > "$work/$page-$name.cmp"
	[ "$ends" -eq "$parts" ] && echo 'CHK end' >> "$work/$page-$name.cmp"
	if [ "$name" = threads ]; then
		cp "$work/expected-$page" "$work/$page-$name.expected"
	else
		grep -v '^STALL ' "$work/expected-$page" > "$work/$page-$name.expected"
		grep -v '^STALL ' "$work/$page-$name.cmp" > "$work/$page-$name.tmp"
		cp "$work/$page-$name.tmp" "$work/$page-$name.cmp"
	fi
	if cmp -s "$work/$page-$name.expected" "$work/$page-$name.cmp"; then
		echo "$page $name: PASS"
	else
		echo "$page $name: FAIL"
		diff "$work/$page-$name.expected" "$work/$page-$name.cmp"
		failed=1
	fi
}
held=
for phase in parse defer; do
	for act in close remove navigate; do
		held="$held $phase-$act-srcdoc $phase-$act-src"
	done
done
run sheets '1 2 3' one-thread
run sheets '1 2 3' threads --threads
run actions '1 2 3 4' one-thread
run actions '1 2 3 4' threads --threads
run hold "$held" one-thread
run hold "$held" threads --threads

if [ "$failed" -eq 0 ]; then
	echo "browser-iframe-script-blocking-host-test: PASS"
	exit 0
fi
echo "browser-iframe-script-blocking-host-test: FAIL"
exit 1
