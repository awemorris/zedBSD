#!/bin/sh
# Checks a navigate event's precommitHandler and what goes with it: the URL and the entries do not change until every
# one is done, one that fails commits nothing, a navigation started meanwhile cancels the one held back, redirect() and
# addHandler() change what is committed and run, an intercepted traversal runs its handlers before popstate, and a
# navigation left for a document that does not come is canceled by the next one or by window.stop().  The lines
# expected are what HTML says.  Uses a local server.
# Last line: browser-navigation-precommit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-navigation-precommit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-navigation-precommit}
name=browser-navigation-precommit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The query names the case the page runs.
cat > "$work/page.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>precommit</title>
<script>
function say(what) { console.log('T ' + what); }
function hash() { return location.hash || '-'; }
function named(e) { return e && e.name ? e.name : String(e); }
// The options the next navigate event is intercepted with.
var plan = null;
navigation.addEventListener('navigate', function (e) {
	var options = plan;
	say('navigate ' + e.navigationType + ' ' + (new URL(e.destination.url).hash || '-'));
	e.signal.addEventListener('abort', function () { say('abort'); });
	plan = null;
	if (options) e.intercept(options);
});
navigation.addEventListener('navigateerror', function (e) { say('navigateerror ' + named(e.error)); });
navigation.addEventListener('navigatesuccess', function () { say('navigatesuccess'); });
navigation.addEventListener('currententrychange', function () { say('change ' + hash()); });
addEventListener('popstate', function () { say('popstate ' + hash()); });
function result(what, r) {
	r.committed.then(function () { say(what + ' committed ' + hash()); }, function (e) { say(what + ' committed ' + named(e)); });
	r.finished.then(function () { say(what + ' finished'); }, function (e) { say(what + ' finished ' + named(e)); });
}
function later(f) { setTimeout(f, 200); }
var cases = {
	success: function () {
		plan = {
			precommitHandler: function () { say('precommit ' + hash()); return new Promise(function (r) { setTimeout(r, 20); }); },
			handler: function () { say('handler ' + hash()); }
		};
		result('a', navigation.navigate('#a'));
		say('returned ' + hash());
	},
	reject: function () {
		plan = { precommitHandler: function () { return Promise.reject(new TypeError('no')); }, handler: function () { say('handler'); } };
		result('a', navigation.navigate('#a'));
		say('returned ' + hash());
		later(function () { say('at ' + hash() + ' ' + navigation.entries().length); });
	},
	throws: function () {
		plan = { precommitHandler: function () { throw new RangeError('no'); } };
		result('a', navigation.navigate('#a'));
		say('returned ' + hash());
	},
	midway: function () {
		var release;
		plan = { precommitHandler: function () { return new Promise(function (r) { release = r; }); }, handler: function () { say('handler'); } };
		result('a', navigation.navigate('#a'));
		result('b', navigation.navigate('#b'));
		later(function () {
			release();
			later(function () { say('at ' + hash()); });
		});
	},
	redirect: function () {
		plan = {
			precommitHandler: function (controller) {
				controller.redirect('#r', { state: 'S', history: 'replace' });
				controller.addHandler(function () { say('added'); });
			},
			handler: function () { say('handler ' + hash()); }
		};
		result('a', navigation.navigate('#a'));
		later(function () { say('state ' + navigation.currentEntry.getState() + ' ' + navigation.entries().length); });
	},
	traverse: function () {
		history.pushState(null, '', '#one');
		later(function () {
			plan = {
				precommitHandler: function () { say('precommit ' + hash()); },
				handler: function () { say('handler ' + hash()); }
			};
			history.back();
		});
	},
	nothing: function () {
		result('a', navigation.navigate('/nothing'));
		later(function () {
			say('later');
			result('b', navigation.navigate('#b'));
		});
	},
	stop: function () {
		result('a', navigation.navigate('/nothing'));
		later(function () {
			say('later');
			window.stop();
			say('stopped');
		});
	}
};
addEventListener('load', function () { setTimeout(function () { cases[location.search.slice(1)](); }, 0); });
</script>
EOF_PAGE

# The server: the page, and an address that answers with no document (204).
cat > "$work/server.py" <<'PY'
import http.server, sys

PAGE = open(sys.argv[2], 'rb').read()

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith('/nothing'):
            self.send_response(204)
            self.end_headers()
            return
        found = self.path.startswith('/page')
        body = PAGE if found else b''
        self.send_response(200 if found else 404)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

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
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/page.html" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
read -r port < "$work/port" || { echo "$name: FAIL (server)"; exit 1; }

# Runs a case and compares the lines the page writes with those expected, separated by commas.  A promise's reaction
# runs after the script that rejects it, and after those queued before its then() was called.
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
check success 'navigate push #a,precommit -,returned -,change #a,handler #a,a committed #a,navigatesuccess,a finished'
check reject 'navigate push #a,returned -,abort,navigateerror TypeError,a committed TypeError,a finished TypeError,at - 1'
check throws 'navigate push #a,returned -,abort,navigateerror RangeError,a committed RangeError,a finished RangeError'
check midway 'navigate push #a,abort,navigateerror AbortError,navigate push #b,change #b,popstate #b,a committed AbortError,a finished AbortError,navigatesuccess,b committed #b,b finished,at #b'
check redirect 'navigate push #a,change #r,handler #r,added,a committed #r,navigatesuccess,a finished,state S 1'
check traverse 'navigate push #one,change #one,navigatesuccess,navigate traverse -,precommit #one,change -,handler -,popstate -,navigatesuccess'
check nothing 'navigate push -,later,abort,navigateerror AbortError,navigate push #b,change #b,popstate #b,a committed AbortError,a finished AbortError,navigatesuccess,b committed #b,b finished'
check stop 'navigate push -,later,abort,navigateerror AbortError,stopped,a committed AbortError,a finished AbortError'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
