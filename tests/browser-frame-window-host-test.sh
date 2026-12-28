#!/bin/sh
# Checks the window a script kept of an iframe as the frame moves between
# documents, on the Linux host, with the frames on the page's thread and on
# their own (--threads), and with each mode of the JavaScript compiler.  The window of a blank, this origin's, a data: and a
# sandboxed document goes on being the frame's window when the frame moves to a
# page of another origin, and takes messages wherever the frame goes, and is
# the frame's window again at a page of this origin; once the frame is removed it
# is closed and keeps one Location; removed at a page of another origin it takes
# only a location, and at a page of this origin it still gives its href and takes
# a property.
# Chromium 156 answers differently in these lines: a removed window of another
# origin has no self (false); and a removed window last at this origin has a
# parent of null (here: the window of the parent's document).
# Last line: browser-frame-window-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-window-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-window}
[ -x "$browser" ] || { echo "browser-frame-window-host-test: FAIL (build)"; exit 1; }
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

# The server: the test's page and the child's on two ports (two origins); window.OTHER is the other port's origin.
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
// The answer of the page a window posts to, if any.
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
async function row(name, f, w) {
  var m = await ping(w);
  L(name, 'same', T(() => f.contentWindow === w), 'frames', T(() => window[0] === w), 'answer', m ? m.data.pong : 'none',
    'source-is-current', m ? m.source === f.contentWindow : '-', 'source-is-kept', m ? m.source === w : '-', 'closed', T(() => w.closed));
}
var DATA = 'data:text/html,<script>onmessage=e=>e.source.postMessage({pong:"data",n:e.data.ping},"*");parent.postMessage({up:"data"},"*")<\/script>';
// The first document of a new frame, and the window a script takes of it.
async function make(src, sandbox) {
  var f = document.createElement('iframe');
  if (sandbox) f.setAttribute('sandbox', sandbox);
  f.src = src;
  document.body.append(f);
  await up();
  return [f, f.contentWindow];
}
async function go(f, src) { f.src = src; await up(); }
// The blank document of a new frame without a source, and its window.
function blank() {
  var f = document.createElement('iframe');
  document.body.append(f);
  return [f, f.contentWindow];
}
function removed(name, w) {
  L(name, 'closed', T(() => w.closed), 'location-same', T(() => w.location === w.location), 'href', T(() => w.location.href),
    'self', T(() => w.self === w), 'length', T(() => w.length), 'parent', T(() => w.parent), 'post', T(() => { w.postMessage('x', '*'); return 'sent'; }),
    'set', T(() => { w.x = 1; return 'set'; }), 'go', T(() => { w.location = 'about:blank'; return 'set'; }));
}
(async () => {
  var [f, w] = await make(DATA);
  await row('data', f, w);
  await go(f, X + 'child.html?1'); await row('data>X', f, w);
  await go(f, X + 'child.html?2'); await row('data>X>X', f, w);
  await go(f, S + 'child.html?3'); await row('data>X>S', f, w);
  L('at S', 'document', T(() => w.document === f.contentDocument), 'tag', T(() => w.tag));
  await go(f, X + 'child.html?4'); await row('data>X>S>X', f, w);
  f.remove();
  removed('data removed', w);
  [f, w] = await make(S + 'child.html?5', 'allow-scripts');
  await row('sandbox', f, w);
  f.removeAttribute('sandbox');
  await go(f, X + 'child.html?6'); await row('sandbox>X', f, w);
  await go(f, S + 'child.html?7'); await row('sandbox>X>S', f, w);
  f.remove();
  removed('sandbox removed', w);
  [f, w] = blank();
  await go(f, X + 'child.html?8'); await row('blank>X', f, w);
  f.remove();
  [f, w] = await make(S + 'child.html?9');
  await go(f, X + 'child.html?10'); await row('S>X', f, w);
  await go(f, X + 'child.html?11'); await row('S>X>X', f, w);
  await go(f, S + 'child.html?12'); await row('S>X>S', f, w);
  await go(f, X + 'child.html?13'); await row('S>X>S>X', f, w);
  w.location = X + 'child.html?14'; await up(); await row('S>X location', f, w);
  f.remove();
  removed('S removed', w);
  [f, w] = await make(S + 'child.html?15');
  await go(f, DATA); await row('S>data', f, w);
  f.remove();
  // An object whose prototype is the window, and collections keyed by it, made before the move, in warmed loops.
  [f, w] = await make(S + 'child.html?16');
  var o = Object.create(w), map = new Map([[w, 'map']]), set = new Set([w]), weak = new WeakMap([[w, 'weak']]);
  var read = () => o.tag, seen = '', i;
  for (i = 0; i < 3000; i++) { o.own = i; seen = read() + ' ' + o.own; }
  L('keyed before', seen);
  await go(f, X + 'child.html?17');
  for (i = 0; i < 3000; i++) { o.own = i; seen = o.own + ' ' + (Object.getPrototypeOf(o) === f.contentWindow); }
  L('keyed after', map.get(f.contentWindow), set.has(f.contentWindow), weak.get(f.contentWindow), seen);
  L('end');
})();
</script>"""

CHILD = r"""<!DOCTYPE html><script>
var tag = 'c' + location.search.slice(1);
addEventListener('message', e => { if (e.data && e.data.ping) e.source.postMessage({ pong: tag, n: e.data.ping }, '*'); });
parent.postMessage({ up: tag }, '*');
</script>"""

PAGES = {"/top.html": TOP, "/child.html": CHILD}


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
[ -n "$port" ] || { echo "browser-frame-window-host-test: FAIL (server)"; exit 1; }

# The lines of the page, the same with the frames on the page's thread and on their own.
cat > "$work/expected" <<'EOF'
CHK data same true frames true answer data source-is-current true source-is-kept true closed false
CHK data>X same true frames true answer c1 source-is-current true source-is-kept true closed false
CHK data>X>X same true frames true answer c2 source-is-current true source-is-kept true closed false
CHK data>X>S same true frames true answer c3 source-is-current true source-is-kept true closed false
CHK at S document true tag c3
CHK data>X>S>X same true frames true answer c4 source-is-current true source-is-kept true closed false
CHK data removed closed true location-same true href throws SecurityError self true length 0 parent null post sent set throws SecurityError go set
CHK sandbox same true frames true answer c5 source-is-current true source-is-kept true closed false
CHK sandbox>X same true frames true answer c6 source-is-current true source-is-kept true closed false
CHK sandbox>X>S same true frames true answer c7 source-is-current true source-is-kept true closed false
CHK sandbox removed closed true location-same true href S/child.html?7 self true length 0 parent [object Window] post sent set set go set
CHK blank>X same true frames true answer c8 source-is-current true source-is-kept true closed false
CHK S>X same true frames true answer c10 source-is-current true source-is-kept true closed false
CHK S>X>X same true frames true answer c11 source-is-current true source-is-kept true closed false
CHK S>X>S same true frames true answer c12 source-is-current true source-is-kept true closed false
CHK S>X>S>X same true frames true answer c13 source-is-current true source-is-kept true closed false
CHK S>X location same true frames true answer c14 source-is-current true source-is-kept true closed false
CHK S removed closed true location-same true href throws SecurityError self true length 0 parent null post sent set throws SecurityError go set
CHK S>data same true frames true answer data source-is-current true source-is-kept true closed false
CHK keyed before c16 2999
CHK keyed after map true weak 2999 true
CHK end
EOF

# Runs the page once one way and compares its lines.
run() {
	name=$1
	shift
	timeout 90 "$browser" --run --async --settle-ms=20000 "$@" "http://127.0.0.1:$port/top.html" > "$work/$name.out" 2>&1
	# The address of this origin, whose port is new in each run, reads S/.
	grep '^CHK ' "$work/$name.out" | sed "s#http://127.0.0.1:$port/#S/#g" > "$work/$name.lines"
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
	echo "browser-frame-window-host-test: PASS"
	exit 0
fi
echo "browser-frame-window-host-test: FAIL"
exit 1
