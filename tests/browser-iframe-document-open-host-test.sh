#!/bin/sh
# Checks a document a script writes into an iframe (document.open, write and
# close) against the loads the iframe has on the way or that start later, on
# the Linux host, with the frames on the page's thread and on their own
# (--threads).  The written document stays, the iframe and the written
# document hear their load once, after the images and frames the document
# waits for, and an open() in a load listener brings no further load.
# Chromium 156 answers differently in these, which the lines therefore do not
# count: a DOMContentLoaded of a document closed while a load of the element or
# of the document itself is under way, the loads of a stream opened again or
# followed by another source before the page's next task, the first of the two
# loads of a written frame without a source that the page's parser inserted,
# and the load of a page with a frame whose stream stays open.
# Last line: browser-iframe-document-open-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-document-open-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-document-open}
[ -x "$browser" ] || { echo "browser-iframe-document-open-host-test: FAIL (build)"; exit 1; }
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

# The server: the test's two pages, the frames' pages, and a delay a query asks for.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import sys
import time

PORT_FILE = sys.argv[1]

TOP = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var wait = ms => new Promise(r => setTimeout(r, ms));
var ev = [];
function E(s) { ev.push(s); }
// The page of a frame's src ran.
window.fr = () => E('src');
var n = s => ev.filter(x => x === s).length;
var first = (a, b) => ev.indexOf(a) >= 0 && ev.indexOf(a) < ev.indexOf(b) ? 'yes' : 'no';
var BODY = '<body onload="parent.E(\'bodyload\')"><p>written</p><script>window.fr=function(){parent.E("inner")};document.addEventListener("DOMContentLoaded",function(){parent.E("dcl")});<\/script>';
function mk(src, attrs, onload) {
  ev = [];
  var f = document.createElement('iframe');
  if (src !== null) f.src = src;
  for (var k in attrs || {}) f.setAttribute(k, attrs[k]);
  f.onload = () => { E('LOAD'); if (onload) onload(f); };
  document.body.append(f);
  return f;
}
function content(f) {
  try {
    var p = f.contentDocument.querySelector('p');
    return p ? p.textContent : 'none';
  } catch (e) {
    return 'throws ' + e.name;
  }
}
function W(f, close, extra) {
  var d = f.contentDocument;
  d.open();
  d.write(BODY + (extra || ''));
  if (close !== 0) d.close();
}
function row(name, f) {
  L(name, content(f), 'loads', n('LOAD'), 'dcl', n('dcl'), 'load', n('bodyload'), 'src', n('src'));
}
// Without the written document's DOMContentLoaded.
function row2(name, f) {
  L(name, content(f), 'loads', n('LOAD'), 'load', n('bodyload'), 'src', n('src'));
}
function drop(f) { f.onload = null; f.remove(); }
(async () => {
  var f;
  f = mk('frame.html?a'); W(f); await wait(700); row('open-close', f); drop(f);

  f = mk('frame.html?a'); W(f, 0); await wait(700); row('no-close', f);
  f.contentDocument.close(); await wait(700); row('no-close-closed', f); drop(f);

  f = mk('frame.html?a'); f.contentDocument.write(BODY); f.contentDocument.close(); await wait(700); row('write-only', f); drop(f);

  f = mk('frame.html?a'); await null; W(f); await wait(700); row('microtask', f); drop(f);

  f = mk('frame.html?slow600'); await wait(200); W(f); await wait(900); row('in-flight', f); drop(f);

  f = mk('frame.html?slow600'); await wait(200); W(f, 0); await wait(900); row('in-flight-no-close', f); drop(f);

  f = mk('frame.html?a'); await wait(700); f.src = 'frame.html?b'; W(f); await wait(700); row('loaded-then-src', f); drop(f);

  f = mk('frame.html?a'); await wait(700); f.src = 'frame.html?slow600'; await wait(200); W(f); await wait(900); row('loaded-then-slow-src', f); drop(f);

  f = mk('frame.html?a'); W(f); f.src = 'frame.html?b'; await wait(700); L('open-then-src', content(f), 'src', n('src')); drop(f);

  f = mk('frame.html?a'); W(f); await wait(700); f.contentWindow.location = 'frame.html?c'; await wait(700); row('open-then-location', f); drop(f);

  f = mk(null, { srcdoc: '<p>srcdoc</p>' }); W(f); await wait(700); row('srcdoc', f); drop(f);

  f = mk('frame.html?a'); await wait(700); f.contentWindow.location = 'frame.html?slow600'; await wait(200); W(f); await wait(900); row('slow-location', f); drop(f);

  f = mk('frame.html?a'); W(f); await wait(700); f.remove(); document.body.append(f); await wait(700); row('reinsert', f); drop(f);

  f = mk(null); W(f); await wait(700); row('no-src', f); drop(f);

  f = mk('frame.html?a', {}, x => W(x)); await wait(900); row2('in-load-listener', f); drop(f);

  f = mk(null, {}, x => W(x)); await wait(900); row2('in-blank-load-listener', f); drop(f);

  f = mk('sub.html?load'); await wait(900); row2('own-load', f); drop(f);

  f = mk('sub.html?defer'); await wait(900); row('own-defer', f); drop(f);

  f = mk('frame.html?a'); W(f); W(f); await wait(700); L('written-twice', content(f), 'src', n('src')); drop(f);

  f = mk(null); W(f, 1, '<img src="none.png?slow400" onerror="parent.E(\'img\')">'); await wait(1200);
  row('image', f); L('image before load', first('img', 'bodyload')); drop(f);

  f = mk(null); W(f, 1, '<iframe src="frame.html?slow300"></iframe>'); await wait(1200);
  row('inner-frame', f); L('inner-frame before load', first('inner', 'bodyload')); drop(f);

  L('end');
})();
</script>"""

# Frames written during the page's parse: src, slow src and none, closed and left open.
PARSE = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var ev = [];
var at = '';
function E(s) { ev.push(s); }
window.fr = () => E('src');
var n = s => ev.filter(x => x === s).length;
var ids = ['srcclosed', 'srcopen', 'slowclosed', 'slowopen', 'noneclosed', 'noneopen'];
function W(id, close) {
  var d = document.getElementById(id).contentDocument;
  d.open();
  d.write('<p>written</p>');
  if (close) d.close();
}
addEventListener('load', () => {
  E('PAGELOAD');
  at = n('srcclosed') + ' ' + n('slowclosed') + ' ' + (n('noneclosed') > 0 ? 'some' : 'none');
});
</script>
<iframe id=srcclosed src="frame.html?p" onload="E(this.id)"></iframe><script>W('srcclosed', 1)</script>
<iframe id=srcopen src="frame.html?p" onload="E(this.id)"></iframe><script>W('srcopen', 0)</script>
<iframe id=slowclosed src="frame.html?slow400" onload="E(this.id)"></iframe><script>W('slowclosed', 1)</script>
<iframe id=slowopen src="frame.html?slow400" onload="E(this.id)"></iframe><script>W('slowopen', 0)</script>
<iframe id=noneclosed onload="E(this.id)"></iframe><script>W('noneclosed', 1)</script>
<iframe id=noneopen onload="E(this.id)"></iframe><script>W('noneopen', 0)</script>
<script>
setTimeout(() => {
  ids.forEach(id => {
    var text = document.getElementById(id).contentDocument.querySelector('p').textContent;
    L(id, text, 'loads', id === 'noneclosed' ? (n(id) > 0 ? 'some' : 'none') : n(id));
  });
  L('page loads', n('PAGELOAD'), 'closed frames at page load', at, 'src', n('src'));
  L('end');
}, 1500);
</script>"""

FRAME = "<!DOCTYPE html><script>parent.fr && parent.fr()</script><p>frame %s</p>"

SUB = r"""<!DOCTYPE html><p>sub</p><script>
function wr() { document.open(); document.write(parent.BODY); document.close(); }
var w = location.search.slice(1);
if (w === 'load') addEventListener('load', wr);
if (w === 'defer') document.write('<script defer src="wr.js"><\/script>');
</script>"""


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition("?")
        if query.startswith("slow"):
            time.sleep(int(query[4:]) / 1000)
        kind = "text/html; charset=utf-8"
        if path == "/top.html":
            body = TOP
        elif path == "/parse.html":
            body = PARSE
        elif path == "/frame.html":
            body = FRAME % query
        elif path == "/sub.html":
            body = SUB
        elif path == "/wr.js":
            body = "wr()"
            kind = "text/javascript"
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", kind)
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
[ -n "$port" ] || { echo "browser-iframe-document-open-host-test: FAIL (server)"; exit 1; }

# The lines of the two pages, the same with the frames on the page's thread and on their own.
cat > "$work/expected-top" <<'EOF'
CHK open-close written loads 1 dcl 1 load 1 src 0
CHK no-close written loads 0 dcl 0 load 0 src 0
CHK no-close-closed written loads 1 dcl 1 load 1 src 0
CHK write-only written loads 1 dcl 1 load 1 src 0
CHK microtask written loads 1 dcl 1 load 1 src 0
CHK in-flight written loads 1 dcl 1 load 1 src 0
CHK in-flight-no-close written loads 0 dcl 0 load 0 src 0
CHK loaded-then-src written loads 2 dcl 1 load 1 src 1
CHK loaded-then-slow-src written loads 2 dcl 1 load 1 src 1
CHK open-then-src frame b src 1
CHK open-then-location frame c loads 2 dcl 1 load 1 src 1
CHK srcdoc written loads 1 dcl 1 load 1 src 0
CHK slow-location written loads 2 dcl 1 load 1 src 1
CHK reinsert frame a loads 2 dcl 1 load 1 src 1
CHK no-src written loads 2 dcl 1 load 1 src 0
CHK in-load-listener written loads 1 load 0 src 1
CHK in-blank-load-listener written loads 1 load 0 src 0
CHK own-load written loads 1 load 0 src 0
CHK own-defer written loads 1 dcl 1 load 1 src 0
CHK written-twice written src 0
CHK image written loads 2 dcl 1 load 1 src 0
CHK image before load yes
CHK inner-frame written loads 2 dcl 1 load 1 src 0
CHK inner-frame before load yes
CHK end
EOF
cat > "$work/expected-parse" <<'EOF'
CHK srcclosed written loads 1
CHK srcopen written loads 0
CHK slowclosed written loads 1
CHK slowopen written loads 0
CHK noneclosed written loads some
CHK noneopen written loads 1
CHK page loads 1 closed frames at page load 1 1 some src 0
CHK end
EOF

# Runs a page once one way and compares its lines.
run() {
	page=$1
	name=$2
	shift 2
	timeout 120 "$browser" --run --async --settle-ms=60000 "$@" "http://127.0.0.1:$port/$page.html" > "$work/$page-$name.out" 2>&1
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
	echo "browser-iframe-document-open-host-test: PASS"
	exit 0
fi
echo "browser-iframe-document-open-host-test: FAIL"
exit 1
