#!/bin/sh
# Checks the scripts of a document that a script writes into an iframe
# (document.open, write and close) on the Linux host, with the frames on the
# page's thread and on their own (--threads).  A script with a src stops the
# written parser until it came and ran, without making the write wait; deferred
# scripts and modules run before the written document's DOMContentLoaded and
# async ones before its load; a reopened or removed document runs none of what
# was left; a stream written by a load listener ends at DOMContentLoaded.  The
# lines follow Chromium 156, leaving out where this browser answers
# differently already: the readyState at the events, pageshow and the load of a
# blank iframe the page's parser inserted.
# Last line: browser-iframe-written-script-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-written-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-written-script}
[ -x "$browser" ] || { echo "browser-iframe-written-script-host-test: FAIL (build)"; exit 1; }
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

# The server: the two pages, the scripts they name, and a delay a query asks for.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import re
import sys
import time

PORT_FILE = sys.argv[1]

# The frames a script writes into after the page is loaded, one at a time.
TOP = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var wait = ms => new Promise(r => setTimeout(r, ms));
var ev = [];
// What the written document tells: its DOMContentLoaded and load.
function hook(w) {
  w.document.addEventListener('DOMContentLoaded', () => ev.push('DCL'));
  w.addEventListener('load', () => ev.push('load'));
}
var H = '<script>parent.hook(window)<\/script>';
// An external script, with the listeners of its element (S) or without (P).
var P = (q, a) => '<script ' + (a || '') + ' src="e.js?' + q + '"><\/script>';
var S = (q, a) => '<script ' + (a || '') + ' src="e.js?' + q + '" onload="parent.ev.push(\'onload\')" onerror="parent.ev.push(\'onerror\')"><\/script>';
var I = c => '<script>' + c + '<\/script>';
var A = '<p id=after>a';
var W = (d, ...parts) => { d.open(); for (var part of parts) d.write(part); d.close(); };
var R = d => ev.push('/ret:' + d.readyState);
function text(doc) {
  if (!doc || !doc.body) return '-';
  var copy = doc.body.cloneNode(true);
  copy.querySelectorAll('script').forEach(s => s.remove());
  return copy.textContent;
}
async function t(name, fn, opt) {
  opt = opt || {};
  ev = [];
  var f = document.createElement('iframe');
  if (opt.sandbox) f.setAttribute('sandbox', opt.sandbox);
  if (opt.src) f.src = opt.src;
  f.onload = () => ev.push('LOAD');
  document.body.append(f);
  if (!opt.src) { await wait(100); ev = []; }
  var d = f.contentDocument;
  await fn(d, f);
  await wait(opt.ms || 1200);
  var doc = f.contentDocument;
  L(name, '|', doc ? doc.readyState : null, '|', ev.join(' '), '|', text(doc));
  f.onload = null;
  f.remove();
}
(async () => {
  await t('ext', d => { W(d, H + S('n=1&slow200') + A); R(d); });
  await t('ext write later', d => { d.open(); d.write(H + S('n=1&slow200')); d.write(A); ev.push('after?' + !!d.getElementById('after')); d.close(); R(d); });
  await t('two ext', d => { W(d, H + S('n=1&slow300') + S('n=2') + I('parent.ev.push("inl")') + A); R(d); });
  await t('ext writes', d => { W(d, H + S('n=1&slow100&w=%3Cb%3Ew%3C/b%3E%3Cscript%3Eparent.ev.push(%22wi%22)%3C/script%3E') + A); R(d); });
  await t('ext writes ext', d => { W(d, H + S('n=1&slow100&w=%3Cscript src=e.js?n=9%3E%3C/script%3E%3Ci%3Ez%3C/i%3E') + A); R(d); });
  await t('inline writes ext', d => { W(d, H + I('document.write(\'<script src="e.js?n=1&slow100"><\\/script><u>u</u>\');parent.ev.push("in1:"+!!document.querySelector("u"));document.write("<s>s</s>");parent.ev.push("in2")') + I('parent.ev.push("next")') + A); R(d); });
  await t('404', d => { W(d, H + S('n=1').replace('e.js', 'none.js') + I('parent.ev.push("next")') + A); R(d); });
  await t('async', d => W(d, H + S('n=1&slow200', 'async') + A));
  await t('defer 2', d => W(d, H + S('n=1&slow200', 'defer') + S('n=2', 'defer') + A));
  await t('module inline', d => W(d, H + '<script type=module>parent.ev.push("Mi[" + document.readyState + "]")<\/script>' + A));
  await t('module external', d => W(d, H + '<script type=module src="m.js?n=1&slow100"><\/script>' + S('n=2', 'defer') + A));
  await t('import map', d => W(d, H + '<script type=importmap>{"imports":{"named":"./m.js?n=map"}}<\/script><script type=module>import "named"<\/script>' + A));
  await t('sandbox', d => W(d, H + S('n=1') + A), { sandbox: 'allow-same-origin' });
  await t('reopen ext', async d => { W(d, H + S('n=old&slow600') + I('parent.ev.push("oldnext")') + A); await wait(50); W(d, H + I('parent.ev.push("new")') + '<p>new'); });
  await t('reopen ext ext', async d => { W(d, H + S('n=old&slow600') + A); await wait(50); W(d, H + S('n=new&slow100') + '<p>new'); R(d); });
  await t('reopen async', async d => { W(d, H + P('n=old&slow600', 'async') + A); await wait(50); W(d, H + I('parent.ev.push("new")') + '<p>new'); });
  await t('reopen defer', d => { W(d, H + S('n=old&slow100', 'defer') + S('n=old2', 'defer') + A); W(d, H + I('parent.ev.push("new")') + '<p>new'); });
  await t('reopen module', d => { W(d, H + '<script type=module src="m.js?n=old&slow100"><\/script>' + A); W(d, H + I('parent.ev.push("new")') + '<p>new'); });
  await t('reopen sync', d => { W(d, H + S('n=old&slow300') + A); W(d, H + S('n=new') + '<p>new'); R(d); });
  await t('ext opens', d => { W(d, H + S('n=1&slow100&o=%3Cp%3Eopened') + I('parent.ev.push("next")') + A); R(d); });
  await t('defer opens', d => W(d, H + S('n=1&slow100&o=%3Cp%3Eopened', 'defer') + S('n=2', 'defer') + A));
  await t('ext removes', d => { W(d, H + S('n=1&slow100&r=1') + I('parent.ev.push("next")') + A); R(d); });
  await t('removed', async (d, f) => { W(d, H + S('n=1&slow600') + A); await wait(50); f.remove(); });
  await t('noclose', d => { d.open(); d.write(H + S('n=1&slow100') + A); R(d); });
  await t('late write', async d => {
    d.open();
    d.write(H + S('n=1&slow600'));
    await wait(50);
    d.write('<p>one');
    ev.push('b?' + !!d.querySelector('p'));
    await wait(1100);
    ev.push('b?' + !!d.querySelector('p'));
    d.write('<p>two');
    d.close();
  });
  await t('late close', async d => { d.open(); d.write(H + S('n=1&slow100') + A); await wait(800); ev.push('closing'); d.close(); });
  await t('stop', async (d, f) => { W(d, H + S('n=1&slow600') + A); await wait(50); f.contentWindow.stop(); });
  await t('dynamic in written', d => W(d, H + I('var s=document.createElement("script");s.src="e.js?n=dyn&slow200";document.head.append(s)') + A));
  await t('csp refused', d => { W(d, H + '<meta http-equiv=Content-Security-Policy content="script-src \'unsafe-inline\'">' + S('n=1') + I('parent.ev.push("next")') + A); R(d); });
  await t('nonce', d => {
    var N = c => '<script nonce=abc>' + c + '<\/script>';
    W(d, '<meta http-equiv=Content-Security-Policy content="script-src \'nonce-abc\'">' + N('parent.hook(window)') + P('n=1&slow100', 'nonce=abc') + P('n=2') + N('parent.ev.push("next")') + A);
    R(d);
  });
  // A frame's own source defers: the second opens the document, and the rest of its own do not run.
  await t('source defer opens', () => {}, { src: 'srcd.html', ms: 2500 });
  L('end');
})();
</script>"""

# Frames the page's parser inserted and a script writes into, during the parse or in a load listener.
PARSE = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var logs = [];
function mk(n) { var ev = []; logs.push([n, ev]); return ev; }
function hook(w, ev) {
  w.document.addEventListener('DOMContentLoaded', () => ev.push('DCL'));
  w.addEventListener('load', () => ev.push('load'));
}
var S = (i, q, a) => '<script ' + (a || '') + ' src="s.js?i=' + i + '&' + q + '" onload="parent.logs[' + i + '][1].push(\'onload\')"><\/script>';
var H = i => '<script>parent.hook(window,parent.logs[' + i + '][1])<\/script>';
var M = i => '<script type=module>parent.logs[' + i + '][1].push("M")<\/script>';
// The element's load is counted only after the written document's load (the blank one's is a known difference).
var after = i => { var e = logs[i] && logs[i][1]; if (e && e.includes('load')) e.push('LOAD'); };
mk('PAGE');
function w(id, i, h) { var d = document.getElementById(id).contentDocument; d.open(); d.write(H(i) + h + '<p>x'); d.close(); }
</script>
<iframe id=f1 onload="after(1)"></iframe><script>mk('static ext'); w('f1', 1, S(1, 'n=1&slow300'))</script>
<iframe id=f2 onload="after(2)"></iframe><script>mk('static async'); w('f2', 2, S(2, 'n=2&slow1200&bare=1', 'async'))</script>
<iframe id=f3 onload="after(3)"></iframe><script>mk('static defer'); w('f3', 3, S(3, 'n=3&slow300&bare=1', 'defer') + M(3))</script>
<iframe id=f4 src="about:blank" onload="after(4)"></iframe><script>mk('static about ext'); w('f4', 4, S(4, 'n=4&slow300'))</script>
<iframe id=f5 onload="after(5)"></iframe><script>mk('static noclose'); (d => { d.open(); d.write(H(5) + '<p>x'); })(document.getElementById('f5').contentDocument)</script>
<script>mk('onload always'); var k6 = 0; function g6(f) { logs[6][1].push('LOAD'); if (k6++ < 6) { var d = f.contentDocument; d.open(); d.write(H(6) + S(6, 'n=6&slow30') + M(6) + '<p>x'); d.close(); } }</script><iframe id=f6 onload="g6(this)"></iframe>
<script>mk('onload always inline'); var k7 = 0; function g7(f) { logs[7][1].push('LOAD'); if (k7++ < 6) { var d = f.contentDocument; d.open(); d.write(H(7) + M(7) + '<p>x'); d.close(); } }</script><iframe id=f7 onload="g7(this)"></iframe>
<script>mk('srcdoc onload'); var k8 = 0; function g8(f) { logs[8][1].push('LOAD'); if (k8++ < 6) { var d = f.contentDocument; d.open(); d.write(H(8) + S(8, 'n=8&slow30') + M(8) + '<p>x'); d.close(); } }</script><iframe id=f8 srcdoc="<p>q" onload="g8(this)"></iframe>
<script>mk('own load');</script><iframe id=f9 srcdoc="<body onload=&quot;parent.logs[9][1].push('own');document.open();document.write(parent.H(9)+parent.S(9,'n=9&slow30')+parent.M(9)+'<p>x');document.close()&quot;>q" onload="logs[9][1].push('LOAD')"></iframe>
<script>mk('own load inline');</script><iframe id=f10 srcdoc="<body onload=&quot;parent.logs[10][1].push('own');document.open();document.write(parent.H(10)+parent.M(10)+'<p>x');document.close()&quot;>q" onload="logs[10][1].push('LOAD')"></iframe>
<iframe id=f12 onload="logs[11][1].push('LOAD')"></iframe><script>mk('static closed then open'); w('f12', 11, 'a'); (d => { d.open(); d.write(H(11) + 'b'); })(document.getElementById('f12').contentDocument)</script>
<iframe id=f13 onload="logs[12][1].push('LOAD')"></iframe><script>mk('static closed twice'); w('f13', 12, 'a'); w('f13', 12, 'b')</script>
<script>
// A module written during a srcdoc's parse, and one written by the element's load listener after it.
var order = [];
function T(s) { order.push(s); }
</script>
<iframe id=f11 srcdoc="<script type=module>parent.T('first module')</script><script>document.write('<script type=module>parent.T(\'written during parse\')<\/script>')</script>"></iframe>
<script>
var f11 = document.getElementById('f11');
var loads11 = 0;
f11.onload = () => {
  loads11++;
  var d = f11.contentDocument;
  d.open();
  d.write('<script type=module>parent.T("written after open")<\/script><script>parent.T("classic after open")<\/script>');
  d.close();
  T('closed');
};
setTimeout(() => {
  for (var [n, e] of logs) L(n, '|', e.join(' ') || '-');
  L('written module |', order.join(' '), '| loads', loads11);
  L('end');
}, 3000);
</script>"""

SRCD = r"""<!DOCTYPE html><title>S</title><body><script>parent.hook(window)</script><script defer src="e.js?n=d1&slow100&bare=1"></script><script defer src="e.js?n=d2open&bare=1&o=%3Cp%20id%3Dnew%3Ere"></script><script defer src="e.js?n=d3&bare=1"></script><script type=module>parent.ev.push('Minl')</script><script async src="e.js?n=a1&slow900&bare=1"></script><p>x"""

# The classic script: its name and where it ran, and what its query asks it to do.
E = r"""(function(){var u=new URL(document.currentScript?document.currentScript.src:location.href);var n=u.searchParams.get('n');
parent.ev.push('E'+n+(u.searchParams.get('bare')?'':'['+document.readyState+(document.getElementById('after')?',after':'')+(document.currentScript?'':',nocur')+']'));
var w=u.searchParams.get('w');if(w)document.write(w);
var o=u.searchParams.get('o');if(o){document.open();document.write(o);document.close()}
var r=u.searchParams.get('r');if(r)frameElement.remove();
})();"""

M = r"""parent.ev.push('M'+new URL(import.meta.url).searchParams.get('n')+'['+document.readyState+']');"""

S = r"""(()=>{var u=new URL(document.currentScript.src).searchParams;
parent.logs[u.get('i')][1].push('E'+u.get('n')+(u.get('bare')?'':'['+document.readyState+']'))})()"""


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition("?")
        delay = re.search("slow([0-9]+)", query)
        if delay:
            time.sleep(int(delay.group(1)) / 1000)
        files = {"/top.html": TOP, "/parse.html": PARSE, "/srcd.html": SRCD, "/e.js": E, "/m.js": M, "/s.js": S}
        body = files.get(path)
        if body is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        kind = "text/javascript" if path.endswith(".js") else "text/html"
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
[ -n "$port" ] || { echo "browser-iframe-written-script-host-test: FAIL (server)"; exit 1; }

# The lines of the two pages, the same with the frames on the page's thread and on their own.
cat > "$work/expected-top" <<'EOF'
CHK ext | complete | /ret:loading E1[loading] onload DCL load LOAD | a
CHK ext write later | complete | after?false /ret:loading E1[loading] onload DCL load LOAD | a
CHK two ext | complete | /ret:loading E1[loading] onload E2[loading] onload inl DCL load LOAD | a
CHK ext writes | complete | /ret:loading E1[loading] wi onload DCL load LOAD | wa
CHK ext writes ext | complete | /ret:loading E1[loading] onload E9[loading] DCL load LOAD | za
CHK inline writes ext | complete | in1:false in2 /ret:loading E1[loading] next DCL load LOAD | usa
CHK 404 | complete | /ret:loading onerror next DCL load LOAD | a
CHK async | complete | DCL E1[complete,after] onload load LOAD | a
CHK defer 2 | complete | E1[complete,after] onload E2[complete,after] onload DCL load LOAD | a
CHK module inline | complete | Mi[complete] DCL load LOAD | a
CHK module external | complete | M1[complete] E2[complete,after] onload DCL load LOAD | a
CHK import map | complete | Mmap[complete] DCL load LOAD | a
CHK sandbox | complete | LOAD | a
CHK reopen ext | complete | new DCL load LOAD | new
CHK reopen ext ext | complete | /ret:loading Enew[loading] onload DCL load LOAD | new
CHK reopen async | complete | DCL new DCL Eold[complete] load LOAD | new
CHK reopen defer | complete | new DCL load LOAD | new
CHK reopen module | complete | new DCL load LOAD | new
CHK reopen sync | complete | /ret:loading Enew[loading] onload DCL load LOAD | new
CHK ext opens | complete | /ret:loading E1[loading] onload next DCL load LOAD | openeda
CHK defer opens | complete | E1[complete,after] LOAD | opened
CHK ext removes | null | /ret:loading E1[loading] | -
CHK removed | null |  | -
CHK noclose | loading | /ret:loading E1[loading] onload | a
CHK late write | complete | b?false E1[loading] onload b?true DCL load LOAD | onetwo
CHK late close | complete | E1[loading] onload closing DCL load LOAD | a
CHK stop | complete |  | -
CHK dynamic in written | complete | DCL Edyn[complete,after] load LOAD | a
CHK csp refused | complete | /ret:loading onerror next DCL load LOAD | a
CHK nonce | complete | /ret:loading E1[loading] next DCL load LOAD | a
CHK source defer opens | complete | Ed1 Ed2open Ea1 LOAD | re
CHK end
EOF
# "static closed then open": Chromium 156 also runs the first written document's DOMContentLoaded and load, and the
# element's, inside close().  Here they run later, and the second open() comes first, so none is seen (the blank
# document told its load before the script, where nothing is noted yet).
cat > "$work/expected-parse" <<'EOF'
CHK PAGE | -
CHK static ext | E1[loading] onload DCL load LOAD
CHK static async | DCL E2 onload load LOAD
CHK static defer | E3 onload M DCL load LOAD
CHK static about ext | E4[loading] onload DCL load LOAD
CHK static noclose | -
CHK onload always | LOAD E6[loading] onload M DCL
CHK onload always inline | LOAD M DCL
CHK srcdoc onload | LOAD E8[loading] onload M DCL
CHK own load | own LOAD E9[loading] onload M DCL
CHK own load inline | own LOAD M DCL
CHK static closed then open | -
CHK static closed twice | DCL load LOAD
CHK written module | first module written during parse classic after open closed written after open | loads 1
CHK end
EOF

# Runs a page once one way and compares its lines.
run() {
	page=$1
	name=$2
	shift 2
	timeout 180 "$browser" --run --async --settle-ms=60000 "$@" "http://127.0.0.1:$port/$page.html" > "$work/$page-$name.out" 2>&1
	grep '^CHK ' "$work/$page-$name.out" > "$work/$page-$name.lines"
	if cmp -s "$work/expected-$page" "$work/$page-$name.lines"; then
		echo "$page $name: PASS"
	else
		echo "$page $name: FAIL"
		diff "$work/expected-$page" "$work/$page-$name.lines"
		failed=1
	fi
}
run top one-thread
run top threads --threads
run parse one-thread
run parse threads --threads

if [ "$failed" -eq 0 ]; then
	echo "browser-iframe-written-script-host-test: PASS"
	exit 0
fi
echo "browser-iframe-written-script-host-test: FAIL"
exit 1
