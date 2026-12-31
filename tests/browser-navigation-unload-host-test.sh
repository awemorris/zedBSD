#!/bin/sh
# Checks a frame's navigations and its removal against what HTML and other browsers do: navigation.navigate(), reload()
# and a location set ask the document to be left (beforeunload) at once and once, a src attribute and a link ask it when
# the load starts, a traversal asks before its navigate event, the navigation API and the location start nothing while
# the document is left, and removing the frame aborts the navigation under way with AbortError (also from inside
# beforeunload and navigateerror).  Uses a local server.
# Last line: browser-navigation-unload-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-navigation-unload-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-navigation-unload}
name=browser-navigation-unload-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The page that holds the frame; the query names the case it runs.
cat > "$work/page.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>unload</title>
<body>
<script>
function say(what) { console.log('T ' + what); }
function named(e) { return e && e.name ? e.name : String(e); }
var test = location.search.slice(1), frame, started = false, closing = false;
// What the frame's document does when the one the case goes to is loaded and when it is about to be left (set by a case).
var onLoaded = null, onBefore = null;
// The case starts once the frame's first document is loaded.
function loaded(search) {
	say('loaded ' + search);
	if (!started) {
		started = true;
		setTimeout(function () { cases[test](); }, 0);
		return;
	}
	var f = onLoaded;
	onLoaded = null;
	if (f) f();
}
// The browser leaves the whole page when the run ends, which is no part of a case.
addEventListener('beforeunload', function () { closing = true; });
function before(search) {
	if (closing) return;
	say('beforeunload ' + search);
	var f = onBefore;
	onBefore = null;
	if (f) f();
}
function result(what, r) {
	r.committed.then(function () { say(what + ' committed'); }, function (e) { say(what + ' committed ' + named(e)); });
	r.finished.then(function () { say(what + ' finished'); }, function (e) { say(what + ' finished ' + named(e)); });
}
function child() { return frame.contentWindow; }
var cases = {
	navigate: function () {
		child().navigation.navigate('child?b');
		say('returned');
	},
	location: function () { child().go('child?b'); },
	reload: function () {
		child().navigation.reload();
		say('returned');
	},
	src: function () {
		frame.src = 'child?b';
		say('returned');
	},
	link: function () { child().press(); },
	traverse: function () {
		onLoaded = function () { setTimeout(function () { child().back(); }, 20); };
		child().go('child?b');
	},
	removed: function () {
		child().hold = true;
		result('a', child().navigation.navigate('#x'));
		setTimeout(function () { frame.remove(); say('removed'); }, 20);
	},
	refused: function () {
		onBefore = function () { child().inside(); };
		child().go('child?b');
	},
	gone: function () {
		onBefore = function () { frame.remove(); };
		child().again = true;
		result('a', child().navigation.navigate('child?b'));
		say('returned');
	}
};
</script>
<iframe id="frame" src="child?a"></iframe>
<script>frame = document.getElementById('frame');</script>
EOF_PAGE

# The frame's document.
cat > "$work/child.html" <<'EOF_CHILD'
<!DOCTYPE html><meta charset="utf-8"><title>child</title>
<a id="link" href="child?b">b</a>
<script>
var say = parent.say, named = parent.named;
var hold = false, again = false;
navigation.addEventListener('navigate', function (e) {
	say('navigate ' + e.navigationType);
	e.signal.addEventListener('abort', function () { say('abort'); });
	if (hold) e.intercept({ handler: function () { return new Promise(function (r) { setTimeout(r, 100); }); } });
});
navigation.addEventListener('navigateerror', function (e) {
	say('navigateerror ' + named(e.error));
	// The frame removed once more while its removal is told of.
	if (again || hold) parent.document.getElementById('frame') && parent.document.getElementById('frame').remove();
});
navigation.addEventListener('navigatesuccess', function () { say('navigatesuccess'); });
addEventListener('beforeunload', function () { parent.before(location.search); });
addEventListener('load', function () { setTimeout(function () { parent.loaded(location.search); }, 0); });
function go(url) {
	location.href = url;
	say('returned');
}
function press() {
	document.getElementById('link').click();
	say('returned');
}
function back() {
	navigation.back();
	say('returned');
}
function refused(what, r) {
	r.committed.then(function () { say(what + ' committed'); }, function (e) { say(what + ' ' + named(e)); });
}
// Each is refused while the document is being left; the errors of the URL and of the state come first.
function inside() {
	refused('navigate', navigation.navigate('child?c'));
	refused('invalid', navigation.navigate('http://[', {}));
	refused('unserializable', navigation.navigate('child?c', { state: function () {} }));
	refused('reload', navigation.reload());
	refused('back', navigation.back());
	refused('forward', navigation.forward());
	refused('traverseTo', navigation.traverseTo(navigation.currentEntry.key));
	location.href = 'child?c';
	location.hash = 'z';
	say('hash [' + location.hash + ']');
}
</script>
EOF_CHILD

# The server: the page and the frame's document.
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
        self.send_header('Cache-Control', 'no-store')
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

# Runs a case and compares the lines the pages write with those expected, separated by commas.
failed=0
check() {
	for mode in --async --threads; do
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=1000 --width=480 --height=360 "http://127.0.0.1:$port/page?$1" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		grep '^T ' "$work/$1$mode.out" | cut -c3- > "$work/$1$mode.lines"
		printf '%s\n' "$2" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.lines"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
check navigate 'loaded ?a,navigate push,beforeunload ?a,returned,loaded ?b'
check location 'loaded ?a,navigate push,beforeunload ?a,returned,loaded ?b'
check reload 'loaded ?a,navigate reload,beforeunload ?a,returned,loaded ?a'
check src 'loaded ?a,navigate push,returned,beforeunload ?a,loaded ?b'
check link 'loaded ?a,navigate push,returned,beforeunload ?a,loaded ?b'
check traverse 'loaded ?a,navigate push,beforeunload ?a,returned,loaded ?b,returned,beforeunload ?b,navigate traverse,loaded ?a'
check removed 'loaded ?a,navigate push,a committed,abort,navigateerror AbortError,removed,a finished AbortError'
check refused 'loaded ?a,navigate push,beforeunload ?a,hash [],returned,navigate InvalidStateError,invalid SyntaxError,unserializable DataCloneError,reload InvalidStateError,back InvalidStateError,forward InvalidStateError,traverseTo InvalidStateError,loaded ?b'
check gone 'loaded ?a,navigate push,beforeunload ?a,abort,navigateerror AbortError,returned,a committed AbortError,a finished AbortError'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
