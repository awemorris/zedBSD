#!/bin/sh
# Checks that a window a script took of an iframe goes on being the frame's
# window as the frame moves between pages of this origin: from the first blank
# document, from page to page, after a reload and by way of another origin.
# Whatever was keyed by it or made of it follows, and the former page's
# functions see the new window.  On the Linux host, with the frames on the
# page's thread and on their own (--threads), and with each mode of the
# JavaScript compiler.  The answers are those of Chromium 156.
# Last line: browser-frame-window-kept-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-window-kept-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-window-kept}
[ -x "$browser" ] || { echo "browser-frame-window-kept-host-test: FAIL (build)"; exit 1; }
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

# The server: the test's page and the children on two ports (two origins); window.OTHER is the other port's origin.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import sys
import threading

PORT_FILE = sys.argv[1]
ports = []

TOP = r"""<!DOCTYPE html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var S = location.origin + '/', X = window.OTHER + '/';
var wait = ms => new Promise(r => setTimeout(r, ms));
var T = f => { try { return String(f()); } catch (e) { return 'throws ' + e.name; } };
var messages = [];
addEventListener('message', e => messages.push(e));
// The next message that says a child's page is up.
async function up() {
  for (var i = 0; i < 150; i++) {
    await wait(20);
    var k = messages.findIndex(m => m.data && m.data.up);
    if (k >= 0) return messages.splice(k, 1)[0];
  }
  L('no page came up');
  return null;
}
var sent = 0;
async function ping(w) {
  var id = ++sent;
  try { w.postMessage({ ping: id }, '*'); } catch (e) { return null; }
  for (var i = 0; i < 25; i++) {
    await wait(20);
    var m = messages.find(m => m.data && m.data.n === id);
    if (m) return m;
  }
  return null;
}
function make(src) {
  var f = document.createElement('iframe');
  if (src !== null) f.src = src;
  document.body.append(f);
  return f;
}
var page = f => T(() => f.contentWindow.location.search.slice(1));
// The window taken of a new frame's blank document, sent on by a write of it.
async function blank(name, id, go) {
  var f = make('frame.html?' + id), w = f.contentWindow;
  await up();
  L(name, 'before', page(f), 'same', T(() => w === f.contentWindow), 'tag', T(() => w.tag), 'closed', T(() => w.closed),
    'document', T(() => w.document === f.contentDocument), 'location', T(() => w.location.search.slice(1)));
  T(() => go(w));
  await up();
  L(name, 'after', page(f), 'same', T(() => w === f.contentWindow), 'tag', T(() => w.tag));
  f.remove();
}
(async () => {
  await blank('location', 1, w => { w.location = 'frame.html?x1'; });
  await blank('href', 2, w => { w.location.href = 'frame.html?x2'; });
  await blank('replace', 3, w => { w.location.replace('frame.html?x3'); });
  await blank('open', 4, w => { w.open('frame.html?x4', '_self'); });
  var f = make('frame.html?5');
  await up();
  var w = f.contentWindow;
  f.src = 'frame.html?5b';
  await up();
  L('src', 'same', T(() => w === f.contentWindow), 'tag', T(() => w.tag), 'document', T(() => w.document === f.contentDocument));
  w.location.href = 'frame.html?5c';
  await up();
  L('then href', 'same', T(() => w === f.contentWindow), 'tag', T(() => w.tag));
  w.location.reload();
  await up();
  L('then reload', 'same', T(() => w === f.contentWindow), 'tag', T(() => w.tag));
  w.zz = 3;
  L('property', T(() => f.contentWindow.zz));
  // The Location of a former document does not send the frame on.
  var former = w.location;
  f.src = 'frame.html?5d';
  await up();
  T(() => { former.href = 'frame.html?never'; });
  await wait(500);
  L('former location', page(f));
  f.remove();

  // Keys, prototype and functions of the former pages, from a window taken at the first page.
  f = make('frame.html?6');
  await up();
  w = f.contentWindow;
  var map = new Map([[w, 'M']]), set = new WeakSet([w]), child = Object.create(w), seen, i;
  var read = () => w.tag + ' ' + child.tag;
  for (i = 0; i < 3000; i++) read();
  var olds = [];
  var steps = [S + 'frame.html?7', S + 'frame.html?8', X + 'frame.html?9', S + 'frame.html?10', S + 'frame.html?11'];
  for (var u of steps) {
    var here = u.startsWith(S), name = u.slice(u.indexOf('?') + 1);
    f.src = u;
    await up();
    for (i = 0; i < 3000; i++) seen = T(read);
    var m = await ping(w);
    L('move', name, 'same', T(() => w === f.contentWindow), 'map', T(() => map.get(f.contentWindow)), 'set', T(() => set.has(f.contentWindow)),
      'read', seen, 'ping', m ? m.data.pong + ' ' + (m.source === w) : 'none');
    if (!here) continue;
    L('  of it', T(() => w instanceof w.Window), T(() => f.contentDocument.defaultView === w), T(() => w.frameElement === f),
      T(() => w.parent === window), T(() => w.self === w), T(() => [w].includes(f.contentWindow)));
    olds.push([f.contentWindow.me, f.contentWindow.bare, f.contentWindow.lib.fn]);
    L('  olds', olds.map(o => T(() => o[0]() === f.contentWindow) + ':' + T(o[1]) + ':' + T(o[2])).join(' '));
  }
  f.remove();

  // Every window a script took of a frame as it moved is one.
  f = make(null);
  var held = [f.contentWindow];
  for (i = 0; i < 12; i++) {
    f.src = 'frame.html?' + (20 + i);
    await up();
    held.push(f.contentWindow);
  }
  L('windows', new Set(held).size, 'last', T(() => held[0].tag));

  // A postMessage taken of a frame's window while the frame showed a document
  // of an opaque origin reaches the pages of this origin it shows later.
  var opaque = "data:text/html,<script>parent.postMessage({ up: 'data' }, '*')<\/script>";
  for (var [kind, src, sandbox] of [['data', opaque], ['sandbox', 'frame.html?32', 'allow-scripts']]) {
    f = document.createElement('iframe');
    if (sandbox) f.setAttribute('sandbox', sandbox);
    f.src = src;
    document.body.append(f);
    await up();
    w = f.contentWindow;
    var bound = w.postMessage.bind(w);
    f.removeAttribute('sandbox');
    f.src = 'frame.html?34';
    await up();
    var first = await ping({ postMessage: bound });
    f.src = 'frame.html?35';
    await up();
    var second = await ping({ postMessage: bound });
    L('kept post', kind, first ? first.data.pong : 'none', second ? second.data.pong : 'none');
    f.remove();
  }
  L('end');
})();
</script>"""

CHILD = r"""<!DOCTYPE html><script>
var tag = 'c' + location.search.slice(1);
var lib = { fn() { return tag; } };
function me() { return window; }
function bare() { return tag; }
addEventListener('message', e => { if (e.data && e.data.ping) e.source.postMessage({ pong: tag, n: e.data.ping }, '*'); });
parent.postMessage({ up: tag }, '*');
</script>"""

PAGES = {"/top.html": TOP, "/frame.html": CHILD}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        page = PAGES.get(self.path.split("?")[0])
        if page is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        other = [port for port in ports if port != self.server.server_port][0]
        body = page.replace("window.OTHER", "'http://127.0.0.1:%d'" % other).encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


servers = []
for _ in range(2):
    servers.append(http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler))
    ports.append(servers[-1].server_port)
threading.Thread(target=servers[1].serve_forever, daemon=True).start()
with open(PORT_FILE, "w") as stream:
    stream.write("%d\n" % ports[0])
servers[0].serve_forever()
PY
server=$!
port=
for unused in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
	port=$(cat "$work/port")
	[ -n "$port" ] && break
	sleep 0.2
done
[ -n "$port" ] || { echo "browser-frame-window-kept-host-test: FAIL (server)"; exit 1; }

# The lines of the page, the same with the frames on the page's thread and on their own.
cat > "$work/expected" <<'EOF2'
CHK location before 1 same true tag c1 closed false document true location 1
CHK location after x1 same true tag cx1
CHK href before 2 same true tag c2 closed false document true location 2
CHK href after x2 same true tag cx2
CHK replace before 3 same true tag c3 closed false document true location 3
CHK replace after x3 same true tag cx3
CHK open before 4 same true tag c4 closed false document true location 4
CHK open after x4 same true tag cx4
CHK src same true tag c5b document true
CHK then href same true tag c5c
CHK then reload same true tag c5c
CHK property 3
CHK former location 5d
CHK move 7 same true map M set true read c7 c7 ping c7 true
CHK   of it true true true true true true
CHK   olds true:c7:c7
CHK move 8 same true map M set true read c8 c8 ping c8 true
CHK   of it true true true true true true
CHK   olds true:c7:c7 true:c8:c8
CHK move 9 same true map M set true read throws SecurityError ping c9 true
CHK move 10 same true map M set true read c10 c10 ping c10 true
CHK   of it true true true true true true
CHK   olds true:c7:c7 true:c8:c8 true:c10:c10
CHK move 11 same true map M set true read c11 c11 ping c11 true
CHK   of it true true true true true true
CHK   olds true:c7:c7 true:c8:c8 true:c10:c10 true:c11:c11
CHK windows 1 last c31
CHK kept post data c34 c35
CHK kept post sandbox c34 c35
CHK end
EOF2

# Runs the page once one way and compares its lines.
run() {
	name=$1
	shift
	timeout 90 "$browser" --run --async --settle-ms=30000 "$@" "http://127.0.0.1:$port/top.html" > "$work/$name.out" 2>&1
	grep '^CHK ' "$work/$name.out" > "$work/$name.lines"
	if cmp -s "$work/expected" "$work/$name.lines"; then
		echo "$name: PASS"
	else
		echo "$name: FAIL"
		diff "$work/expected" "$work/$name.lines"
		failed=1
	fi
}
run one-thread
run threads --threads

# The same with the compiler off and up to its two tiers.
for jit in 0 1 2; do
	BROWSER_JIT=$jit
	export BROWSER_JIT
	run "jit$jit"
done

if [ "$failed" -eq 0 ]; then
	echo "browser-frame-window-kept-host-test: PASS"
	exit 0
fi
echo "browser-frame-window-kept-host-test: FAIL"
exit 1
