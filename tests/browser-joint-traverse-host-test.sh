#!/bin/sh
# Checks that traversals of a page with frames move every window to where it was at the step gone to: history.go() and
# navigation.back(), forward() and traverseTo() of the page and of its frames reach the same places; an entry shown over
# several steps is gone to at the step nearest the current one; the page's navigate event goes first and its cancel keeps
# every window where it is; a frame whose sandbox keeps it from moving another window is refused (SecurityError); a
# push drops the forward entries of the other windows, which hear dispose; and a traversal of two frames at once keeps
# their entries.  The lines expected follow HTML's session history.  Uses a local server.
# Last line: browser-joint-traverse-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-joint-traverse-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-joint-traverse}
name=browser-joint-traverse-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The page; the query names the case, and the case names the frames it has.
cat > "$work/page.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>joint</title>
<body>
<script>
var test = location.search.slice(1), watch = false, closing = false, i1, i2;
// The browser leaves the whole page when the run ends, which is no part of a case.
addEventListener('beforeunload', function () { closing = true; });
function say(what) { console.log('T ' + what); }
function named(e) { return e && e.name ? e.name : String(e); }
function wait() { return new Promise(function (r) { setTimeout(r, 100); }); }
function loaded(frame) { return new Promise(function (r) { frame.addEventListener('load', function () { setTimeout(r, 0); }, { once: true }); }); }
function nav(w) { return w.navigation; }
function index(w) { return w.navigation.currentEntry.index; }
function where(what) {
	var line = what + ': top ' + index(window);
	if (i1) line += ' i1 ' + index(i1.contentWindow);
	if (i2) line += ' i2 ' + index(i2.contentWindow);
	say(line);
}
function note(what) { if (watch) say(what); }
navigation.addEventListener('navigate', function (e) { note('navigate top ' + e.cancelable); });
function refused(what, r) {
	return r.committed.then(function () { say(what + ' committed'); }, function (e) { say(what + ' ' + named(e)); });
}
var cases = {
	mixed: async function () {
		var key0, key1, stop;
		await nav(window).navigate('#t1').finished;
		await nav(i1.contentWindow).navigate('#a').finished;
		await nav(i2.contentWindow).navigate('#b').finished;
		await nav(window).navigate('#t2').finished;
		where('pushed');
		history.back();
		await wait(); where('back');
		history.go(-2);
		await wait(); where('go(-2)');
		history.go(3);
		await wait(); where('go(3)');
		key0 = nav(window).entries()[0].key;
		key1 = nav(window).entries()[1].key;
		watch = true;
		nav(window).traverseTo(key0);
		await wait(); watch = false; where('traverseTo 0');
		history.go(4);
		await wait(); where('go(4)');
		nav(window).traverseTo(key1);
		await wait(); where('traverseTo 1');
		history.go(1);
		await wait(); where('go(1)');
		// The frame's earlier entry is shown up to the step of its push: that step is the one gone to.
		nav(i1.contentWindow).back();
		await wait(); where('i1 back');
		nav(i1.contentWindow).forward();
		await wait(); where('i1 forward');
		history.go(2);
		await wait(); where('go(2)');
		// The page cancels: no window moves, and the frame's promise is rejected.
		stop = function (e) { e.preventDefault(); };
		navigation.addEventListener('navigate', stop);
		navigation.addEventListener('navigateerror', function (e) { say('navigateerror top ' + named(e.error)); });
		history.back();
		await wait(); where('canceled back');
		watch = true;
		await refused('i1 traverseTo', nav(i1.contentWindow).traverseTo(nav(i1.contentWindow).entries()[0].key));
		watch = false;
		await wait(); where('canceled i1 traverseTo');
		navigation.removeEventListener('navigate', stop);
		history.back();
		await wait(); where('back');
	},
	sandbox: async function () {
		var next = loaded(i1);
		i1.contentWindow.location.href = 'child?i1-next';
		await next;
		location.hash = '#end';
		await wait();
		navigation.addEventListener('navigate', function () { say('navigate top'); });
		addEventListener('popstate', function () { say('popstate top'); });
		await refused('i1 back', i1.contentWindow.back());
		await wait(); where('after');
	},
	sibling: async function () {
		var next = loaded(i2);
		i2.contentWindow.location.href = 'child?i2-next';
		await next;
		next = loaded(i1);
		i1.contentWindow.location.href = 'child?i1-next';
		await next;
		nav(i1.contentWindow).addEventListener('navigate', function () { say('navigate i1'); });
		i1.contentWindow.addEventListener('pagehide', function () { if (!closing) say('pagehide i1'); });
		await refused('i2 back', i2.contentWindow.back());
		await wait(); where('after');
	},
	dispose: async function () {
		var i, disposed = [], entries;
		await nav(i1.contentWindow).navigate('#a').finished;
		await nav(window).navigate('#1').finished;
		await nav(window).navigate('#2').finished;
		await nav(window).navigate('#3').finished;
		await nav(i1.contentWindow).back().finished;
		await wait(); where('i1 back');
		entries = nav(window).entries();
		for (i = 1; i < entries.length; i++)
			entries[i].ondispose = function () { disposed.push(1); };
		await nav(i1.contentWindow).navigate('#b').finished;
		await wait(); where('i1 push');
		say('top entries ' + nav(window).entries().length + ' i1 entries ' + nav(i1.contentWindow).entries().length + ' disposed ' + disposed.length);
	},
	frames: async function () {
		var next, before, after;
		function keys(w) { return nav(w).entries().map(function (e) { return e.key + e.id; }).join(); }
		next = loaded(i1);
		i1.src = 'child?i1-next';
		await next;
		next = loaded(i2);
		i2.src = 'child?i2-next';
		await next;
		before = keys(i1.contentWindow) + ' ' + keys(i2.contentWindow);
		where('pushed');
		next = Promise.all([loaded(i1), loaded(i2)]);
		nav(i1.contentWindow).traverseTo(nav(i1.contentWindow).entries()[0].key);
		await next;
		where('i1 traverseTo');
		after = keys(i1.contentWindow) + ' ' + keys(i2.contentWindow);
		say('entries kept ' + (before === after));
	}
};
var frames = { mixed: 2, sandbox: 1, sibling: 2, dispose: 1, frames: 2 }[test], sandboxed = test === 'sandbox' || test === 'sibling';
function add(n) {
	var frame = document.createElement('iframe');
	// The frame that asks is sandboxed; its sibling is not.
	if (sandboxed && (test === 'sandbox' || n === 2)) frame.sandbox = 'allow-scripts allow-same-origin';
	frame.src = 'child?i' + n;
	document.body.appendChild(frame);
	return frame;
}
i1 = add(1);
if (frames === 2) i2 = add(2);
addEventListener('load', function () {
	setTimeout(function () { cases[test]().catch(function (e) { say('error ' + named(e)); }); }, 0);
});
</script>
EOF_PAGE

# The frames' document.
cat > "$work/child.html" <<'EOF_CHILD'
<!DOCTYPE html><meta charset="utf-8"><title>child</title>
<script>
// Which frame moves first is not told apart.
navigation.addEventListener('navigate', function (e) { parent.note('navigate frame ' + e.cancelable); });
function back() { return navigation.back(); }
</script>
EOF_CHILD

# The server: the page and the frames' document.
cat > "$work/server.py" <<'PY'
import http.server, sys

PAGE = open(sys.argv[2], 'rb').read()
CHILD = open(sys.argv[3], 'rb').read()

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = None
        if self.path.startswith('/page'):
            body = PAGE
        elif self.path.startswith('/child'):
            body = CHILD
        self.send_response(200 if body is not None else 404)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body or b'')))
        self.end_headers()
        self.wfile.write(body or b'')

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(sys.argv[1], 'w') as out:
    out.write('%d\n' % server.server_port)
server.serve_forever()
PY

# The server, stopped however the test ends.
server=
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/page.html" "$work/child.html" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
read -r port < "$work/port" || { echo "$name: FAIL (server)"; exit 1; }

# Runs a case and compares the lines the pages write with those expected, separated by semicolons.
failed=0
check() {
	for mode in --async --threads; do
		timeout 90 "$browser" --run $mode --follow=9 --settle-ms=2000 --width=480 --height=360 "http://127.0.0.1:$port/page?$1" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		grep '^T ' "$work/$1$mode.out" | cut -c3- > "$work/$1$mode.lines"
		printf '%s\n' "$2" | tr ';' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.lines"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
check mixed 'pushed: top 2 i1 1 i2 1;back: top 1 i1 1 i2 1;go(-2): top 1 i1 0 i2 0;go(3): top 2 i1 1 i2 1;navigate top true;navigate frame false;navigate frame false;traverseTo 0: top 0 i1 0 i2 0;go(4): top 2 i1 1 i2 1;traverseTo 1: top 1 i1 1 i2 1;go(1): top 2 i1 1 i2 1;i1 back: top 1 i1 0 i2 0;i1 forward: top 1 i1 1 i2 0;go(2): top 2 i1 1 i2 1;navigateerror top AbortError;canceled back: top 2 i1 1 i2 1;navigate top true;navigateerror top AbortError;i1 traverseTo AbortError;canceled i1 traverseTo: top 2 i1 1 i2 1;back: top 1 i1 1 i2 1'
check sandbox 'i1 back SecurityError;after: top 1 i1 1'
check sibling 'i2 back SecurityError;after: top 0 i1 1 i2 1'
check dispose 'i1 back: top 0 i1 0;i1 push: top 0 i1 1;top entries 1 i1 entries 2 disposed 3'
check frames 'pushed: top 0 i1 1 i2 1;i1 traverseTo: top 0 i1 0 i2 0;entries kept true'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
