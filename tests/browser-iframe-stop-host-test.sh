#!/bin/sh
# Checks window.stop() inside an <iframe> and from a parent document on the
# Linux host, with the frames on the page's thread and on their own (--threads):
# stopping from a deferred script (data: and slow HTTP), a module script (inline
# and slow HTTP), a DOMContentLoaded listener, a timer while parsing or waiting
# on deferred scripts, and an inline script after a queued deferred script; and
# stopping from a parent document (loaded or loading) cascading to fetching,
# parsing, deferred-waiting and already-loaded child frames (and grandchildren).
# Last line: browser-iframe-stop-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-stop-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-stop-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$root/build/tmp/browser-iframe-stop}
mkdir -p "$work" || exit 1
server=
failed=0

cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import sys
import time
import urllib.parse

PORT_FILE = sys.argv[1]

INDEX = r"""<!doctype html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var wait = ms => new Promise(r => setTimeout(r, ms));
var events = {};
function note(id, what) {
  if (!events[id]) events[id] = [];
  events[id].push(what);
}
onmessage = function (e) {
  var parts = String(e.data).split(':');
  note(parts[0], parts[1]);
};
async function runChild(id, src, ms) {
  events[id] = [];
  var f = document.createElement('iframe');
  f.onload = function () { note(id, 'LOAD'); };
  f.src = src;
  document.body.append(f);
  await wait(ms || 700);
  var d = f.contentDocument;
  L(id, d ? d.readyState : '-', events[id].join(','));
  f.onload = null;
  f.remove();
  await wait(20);
}
(async function () {
  await wait(50);

  // 1. Child stops inside a data: deferred script (runs during activation).
  await runChild('defer-data', '/child-defer-data.html', 400);

  // 2. Child stops inside a slow HTTP deferred script.
  await runChild('defer-http', '/child-defer-http.html', 900);

  // 3. Child stops inside an inline module script (runs during activation).
  await runChild('mod-inline', '/child-mod-inline.html', 400);

  // 4. Child stops inside a slow HTTP module script.
  await runChild('mod-http', '/child-mod-http.html', 900);

  // 5. Child stops inside a DOMContentLoaded listener (immediate and slow HTTP).
  await runChild('dcl-fast', '/child-dcl.html', 400);
  await runChild('dcl-slow', '/child-dcl-slow.html', 900);

  // 6. Child stops from a timer while blocked on a slow script or slow defer.
  await runChild('timer-parse', '/child-timer-parse.html', 900);
  await runChild('timer-defer', '/child-timer-defer.html', 900);

  // 7. Child calls window.stop() twice from inline script after a slow defer script.
  await runChild('inline-twice', '/child-inline-twice.html', 900);

  // 8. Loaded parent calls window.stop() with fetching, parsing, defer-waiting, and already-loaded children.
  events['p-done'] = [];
  events['p-fetch'] = [];
  events['p-parse'] = [];
  events['p-defer'] = [];
  events['p-grand'] = [];
  events['p-gchild'] = [];
  var fDone = document.createElement('iframe');
  fDone.onload = function () { note('p-done', 'LOAD'); };
  fDone.src = '/done.html';
  document.body.append(fDone);
  await wait(250);

  var fFetch = document.createElement('iframe');
  fFetch.onload = function () { note('p-fetch', 'LOAD'); };
  fFetch.src = '/slow-page.html?slow=0.5&id=p-fetch';
  document.body.append(fFetch);

  var fParse = document.createElement('iframe');
  fParse.onload = function () { note('p-parse', 'LOAD'); };
  fParse.src = '/parse-wait.html?id=p-parse';
  document.body.append(fParse);

  var fDefer = document.createElement('iframe');
  fDefer.onload = function () { note('p-defer', 'LOAD'); };
  fDefer.src = '/defer-wait.html?id=p-defer';
  document.body.append(fDefer);

  var fGrand = document.createElement('iframe');
  fGrand.onload = function () { note('p-grand', 'LOAD'); };
  fGrand.src = '/grand-parent.html';
  document.body.append(fGrand);

  await wait(150);
  window.stop();
  await wait(700);

  L('parent-done', fDone.contentDocument.readyState, fDone.contentDocument.body.textContent.trim(), events['p-done'].join(','));
  L('parent-fetch', events['p-fetch'].join(',') || 'none');
  L('parent-parse', fParse.contentDocument.readyState, events['p-parse'].join(','));
  L('parent-defer', fDefer.contentDocument.readyState, events['p-defer'].join(','));
  L('parent-gchild', events['p-gchild'].join(',') || 'none');

  fDone.remove();
  fFetch.remove();
  fParse.remove();
  fDefer.remove();
  fGrand.remove();

  // 9. Parent calling window.stop() while parsing stops an earlier child iframe.
  await runChild('top-inline-stop', '/parent-inline-stop.html', 800);

  L('end');
})();
</script>
"""

PAGES = {
    "/index.html": ("text/html", INDEX),
    "/child-defer-data.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("defer-data:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        '</script>'
        '<script defer src="data:text/javascript,parent.postMessage(\'defer-data:d1\',\'*\');window.stop()"></script>'
        '<script defer src="data:text/javascript,parent.postMessage(\'defer-data:d2\',\'*\')"></script>'),
    "/child-defer-http.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("defer-http:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        '</script>'
        '<script defer src="/stop.js?slow=0.15&id=defer-http&tag=d1"></script>'
        '<script defer src="/mark.js?slow=0.35&id=defer-http&tag=d2"></script>'),
    "/child-mod-inline.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("mod-inline:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        '</script>'
        '<script type=module>parent.postMessage("mod-inline:m1","*");window.stop();</script>'
        '<script type=module>parent.postMessage("mod-inline:m2","*");</script>'),
    "/child-mod-http.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("mod-http:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        '</script>'
        '<script type=module src="/stop.js?slow=0.15&id=mod-http&tag=m1"></script>'
        '<script type=module src="/mark.js?slow=0.35&id=mod-http&tag=m2"></script>'),
    "/child-dcl.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("dcl-fast:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>{P("dcl");window.stop();});'
        'addEventListener("load",()=>P("load"));'
        '</script><p>fast</p>'),
    "/child-dcl-slow.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("dcl-slow:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>{P("dcl");window.stop();});'
        'addEventListener("load",()=>P("load"));'
        '</script><script defer src="/mark.js?slow=0.15&id=dcl-slow&tag=d1"></script><p>slow</p>'),
    "/child-timer-parse.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("timer-parse:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        'setTimeout(()=>{P("tm");window.stop();},100);'
        '</script>'
        '<script src="/mark.js?slow=0.45&id=timer-parse&tag=ext"></script>'
        '<script>parent.postMessage("timer-parse:after","*");</script>'),
    "/child-timer-defer.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("timer-defer:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        'setTimeout(()=>{P("tm");window.stop();},100);'
        '</script>'
        '<script defer src="/mark.js?slow=0.45&id=timer-defer&tag=d1"></script>'),
    "/child-inline-twice.html": ("text/html",
        '<!doctype html><script>'
        'var P=x=>parent.postMessage("inline-twice:"+x,"*");'
        'addEventListener("DOMContentLoaded",()=>P("dcl"));'
        'addEventListener("load",()=>P("load"));'
        '</script>'
        '<script defer src="/mark.js?slow=0.35&id=inline-twice&tag=d1"></script>'
        '<script>parent.postMessage("inline-twice:i1","*");window.stop();window.stop();</script>'
        '<script>parent.postMessage("inline-twice:i2","*");</script>'),
    "/done.html": ("text/html",
        '<!doctype html><script>'
        'addEventListener("DOMContentLoaded",()=>parent.note("p-done","dcl"));'
        'addEventListener("load",()=>parent.note("p-done","load"));'
        '</script><p>DONE</p>'),
    "/grand-parent.html": ("text/html",
        '<!doctype html><iframe src="/slow-page.html?slow=0.5&id=p-gchild" '
        'onload="top.postMessage(\'p-gchild:LOAD\',\'*\')"></iframe>'),
    "/parent-inline-stop.html": ("text/html",
        '<!doctype html>'
        '<iframe src="/slow-page.html?slow=0.3&id=top-inline-stop" '
        'onload="parent.parent.postMessage(\'top-inline-stop:childLOAD\',\'*\')"></iframe>'
        '<script>parent.postMessage("top-inline-stop:p1","*");window.stop();</script>'
        '<script>parent.postMessage("top-inline-stop:p2","*");</script>'),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(parsed.query)
        if "slow" in q:
            time.sleep(float(q["slow"][0]))
        path = parsed.path
        if path in PAGES:
            ct, body = PAGES[path]
        elif path == "/stop.js":
            cid = q["id"][0]
            tag = q["tag"][0]
            ct = "text/javascript"
            body = 'parent.postMessage("%s:%s","*");window.stop();' % (cid, tag)
        elif path == "/mark.js":
            cid = q["id"][0]
            tag = q["tag"][0]
            ct = "text/javascript"
            body = 'parent.postMessage("%s:%s","*");' % (cid, tag)
        elif path == "/slow-page.html":
            cid = q["id"][0]
            ct = "text/html"
            body = ('<!doctype html><script>'
                    'top.postMessage("%s:inline","*");'
                    'addEventListener("DOMContentLoaded",()=>top.postMessage("%s:dcl","*"));'
                    'addEventListener("load",()=>top.postMessage("%s:load","*"));'
                    '</script><p>SLOW</p>') % (cid, cid, cid)
        elif path == "/parse-wait.html":
            cid = q["id"][0]
            ct = "text/html"
            body = ('<!doctype html><script>'
                    'parent.postMessage("%s:s1","*");'
                    'addEventListener("DOMContentLoaded",()=>parent.postMessage("%s:dcl","*"));'
                    'addEventListener("load",()=>parent.postMessage("%s:load","*"));'
                    '</script><script src="/mark.js?slow=0.5&id=%s&tag=ext"></script><p>AFTER</p>') % (cid, cid, cid, cid)
        elif path == "/defer-wait.html":
            cid = q["id"][0]
            ct = "text/html"
            body = ('<!doctype html><script>'
                    'parent.postMessage("%s:s1","*");'
                    'addEventListener("DOMContentLoaded",()=>parent.postMessage("%s:dcl","*"));'
                    'addEventListener("load",()=>parent.postMessage("%s:load","*"));'
                    '</script><script defer src="/mark.js?slow=0.5&id=%s&tag=d1"></script><p>DEF</p>') % (cid, cid, cid, cid)
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        data = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", ct + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(data)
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
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

cat > "$work/expected" <<'EOF'
CHK defer-data complete d1
CHK defer-http complete d1
CHK mod-inline complete m1
CHK mod-http complete m1
CHK dcl-fast complete dcl
CHK dcl-slow complete d1,dcl
CHK timer-parse complete tm
CHK timer-defer complete tm
CHK inline-twice complete i1
CHK parent-done complete DONE dcl,load,LOAD
CHK parent-fetch none
CHK parent-parse complete s1
CHK parent-defer complete s1
CHK parent-gchild none
CHK top-inline-stop complete p1
CHK end
EOF

run() {
	mode=$1
	shift
	timeout 60 "$browser" --run --async --settle-ms=20000 "$@" "http://127.0.0.1:$port/index.html" > "$work/$mode.out" 2>&1
	grep '^CHK ' "$work/$mode.out" > "$work/$mode.lines"
	if cmp -s "$work/expected" "$work/$mode.lines"; then
		echo "$mode: PASS"
	else
		echo "$mode: FAIL"
		diff "$work/expected" "$work/$mode.lines"
		failed=1
	fi
}
run one-thread
run threads --threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
