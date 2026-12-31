#!/bin/sh
# Checks that the fragment directive (from the first ":~:" of a URL's fragment) is no part of the URL a document, a
# script or the server sees: of a page loaded by its URL (fetched at once, in the background and on threads of its own),
# through redirects, in location, history, the navigate event and the :target, after pushState(), a fragment navigation
# and a navigation to another document, and in an iframe; that a.hash and URL objects keep what they are given; and
# document.fragmentDirective.  Then that the text a directive names is scrolled to and marked: added at
# DOMContentLoaded, inside a closed details or a hidden=until-found element, the first of two directives, not when it
# is only under display: none or when the page came from a script's navigation; the marks after the text is removed,
# after a collection, after a fragment navigation and after pushState(); and that a page without a directive has
# none.  Then builds tests/browser-text-directive-host-test.c with the engine's objects for the
# checks of the engine's inside: the split of a URL, what a loaded page's window holds, and whether a directive may
# scroll.  Uses a local server.
# Last line: browser-text-directive-host-test: PASS or FAIL.
#   sh tests/browser-text-directive-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-text-directive-host-test
build=${BUILD:-build/browser-linux}
work=${1:-$root/build/tmp/browser-text-directive}
browser=$build/bin/browser
mkdir -p "$work" || exit 1
export TMPDIR="$work" HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CACHE_HOME="$work/home/cache" XDG_CONFIG_HOME="$work/home/config"
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$HOME" || exit 1
make -f apps/browser/linux/Makefile -j3 MIKUSCAPE_LINUX_BUILD="$build" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }

# /page serves the page, whose query names the case; /r and /r2 are redirects without and with a fragment in Location.
cat > "$work/server.py" <<'PY'
import http.server, sys, time

PAGE = b"""<!DOCTYPE html><meta charset="utf-8"><title>page</title><body>
<a id="link" href="#a:~:text=x">link</a><p style="height:3000px">top</p><p id="a">a</p><p style="height:3000px">mid</p>
<p id="b">b</p><p style="height:3000px">end</p><script>
function say(s) { if (parent !== self) parent.postMessage(s, '*'); else console.log(s); }
function at() { return location.href.replace(location.origin, ''); }
function target() { var e = document.querySelector(':target'); return e ? e.id : '-'; }
var which = new URLSearchParams(location.search).get('case');
var cases = {
	load: function () {
		say('load ' + at() + ' [' + location.hash + '] ' + target());
		say('entry ' + navigation.currentEntry.url.replace(location.origin, ''));
		var one = document.fragmentDirective;
		say('interface ' + typeof FragmentDirective + ' ' + Object.prototype.toString.call(one) + ' ' + (one === document.fragmentDirective)
			+ ' ' + (one instanceof FragmentDirective));
		try { new FragmentDirective(); say('constructed'); } catch (e) { say('construct ' + e.constructor.name); }
		var link = document.getElementById('link');
		say('anchor ' + link.hash + ' ' + /#a:~:text=x$/.test(link.href));
		say('url ' + new URL('http://h/p#c:~:text=y').hash);
	},
	empty: function () { say('empty ' + at() + ' [' + location.hash + ']'); },
	set: function () {
		var count = history.length, changes = 0;
		addEventListener('hashchange', function () { changes++; });
		// After the load event, when a navigation adds an entry.
		setTimeout(function () {
			location.hash = 'a:~:text=x';
			setTimeout(function () {
				say('first ' + at() + ' ' + target() + ' changes ' + changes + ' +' + (history.length - count));
				location.hash = 'a:~:text=y';
				setTimeout(function () { say('second ' + at() + ' changes ' + changes + ' +' + (history.length - count)); }, 50);
			}, 50);
		}, 50);
	},
	push: function () {
		history.pushState(0, '', '#b:~:text=x');
		say('push ' + at());
		history.replaceState(0, '', '#c:~:text=y');
		say('replace ' + at());
	},
	click: function () {
		navigation.addEventListener('navigate', function (e) {
			say('navigate ' + e.destination.url.replace(location.origin, '') + ' ' + e.hashChange);
		});
		document.getElementById('link').click();
		setTimeout(function () { say('clicked ' + at() + ' ' + target() + ' ' + (scrollY > 0 ? 'down' : 'top')); }, 50);
	},
	away: function () {
		navigation.addEventListener('navigate', function (e) { say('leaving ' + e.destination.url.replace(location.origin, '')); });
		location.href = '/page?case=arrive#a:~:text=z';
	},
	arrive: function () { say('arrive ' + at() + ' ' + target()); },
	frame: function () {
		var frame = document.createElement('iframe'), step = 0;
		onmessage = function (e) {
			console.log('frame ' + e.data);
			if (step++ === 0) frame.src = '/page?case=child#b:~:text=q';
		};
		frame.src = '/page?case=child#a:~:text=x';
		document.body.appendChild(frame);
	},
	child: function () {
		say(at() + ' ' + target());
		addEventListener('hashchange', function () { say(at() + ' ' + target()); });
	}
};
onload = function () { if (cases[which]) cases[which](); else say('plain ' + at() + ' [' + location.hash + '] ' + target()); };
</script>"""

# The pages whose text a directive names: /find, whose query names the case.
FIND = """<!DOCTYPE html><meta charset="utf-8"><title>find</title><body style="margin:0;font:16px/20px monospace">
<div style="height:3000px">top</div><div id="box"></div><div style="height:3000px">end</div><script>
var which = new URLSearchParams(location.search).get('case'), box = document.getElementById('box');
// "stay" moves its reader, leaves for "away" at the key n, and is come back to with the key b; "stayed" does too, and is
// loaded again (its response says no-store, so it is not kept).  Each says where it came back to, then shows the text's place.
if (which === 'stay' || which === 'stayed') {
	addEventListener('keydown', function (e) { if (e.key === 'n') location.href = '/find?case=away'; });
	addEventListener('pageshow', function () {
		var again = sessionStorage.getItem(which) !== null;
		sessionStorage.setItem(which, '1');
		setTimeout(function () {
			say(again ? which + ' again ' + Math.round(scrollY) + ' ' + target() : which + ' ' + state('n'));
			scrollTo(0, again ? 3000 : 100);
		}, 100);
	});
}
if (which === 'away') addEventListener('keydown', function (e) { if (e.key === 'b') history.back(); });
function say(s) { console.log(s); }
function target() { var e = document.querySelector(':target'); return e ? e.id : '-'; }
function middle(id) { var r = document.getElementById(id).getBoundingClientRect(); return Math.abs((r.top + r.bottom) / 2 - innerHeight / 2) < 30; }
function state(id) { return target() + ' ' + (scrollY > 0 ? 'scrolled' : 'top') + (id ? ' ' + middle(id) : ''); }
var made = {
	dcl: '', details: '<details id="d"><summary>more</summary><p id="n">needle here</p></details>',
	until: '<div hidden="until-found" id="u"><p id="n">needle here</p></div>',
	none: '<div style="display:none">needle here</div><p id="b">b</p>',
	two: '<p id="a">alpha words</p><div style="height:1500px"></div><p id="c">charlie words</p>',
	script: '<p id="n">needle here</p>', landed: '<p id="n">needle here</p>', removed: '<p id="n">needle here</p>',
	collect: '<p id="n">needle here</p>', same: '<p id="n">needle here</p>', pushed: '<p id="n">needle here</p>',
	again: '<p id="n">needle here</p>', hashed: '<p id="n">needle here</p>', caught: '<p id="n">needle here</p>',
	plain: '<p id="n">needle here</p>', link: '<p><a id="n" href="#x">needle</a> here</p>',
	mid: '<p id="n">needle here</p>', refresh: '', stay: '<p id="n">needle here</p>', stayed: '<p id="n">needle here</p>',
	away: '', again3: '<p id="n">needle here</p>', top: '<p id="n">needle here</p>', topid: '<p id="n">needle here</p>',
	toptext: '<p id="n">needle here</p>', twice: '', relay: '', refused: '<p id="n">needle here</p>', cleaned: '<p id="n">needle here</p>', late: '', kept: '<p id="n">needle here</p>'
};
box.innerHTML = made[which];
// A directive that names nothing leaves the page where its own script put it.
if (which === 'kept') scrollTo(0, 500);
// Text that comes after DOMContentLoaded and before the load is found at the load.
if (which === 'late') addEventListener('DOMContentLoaded', function () {
	var script = document.createElement('script');
	script.src = '/late.js';
	document.head.appendChild(script);
});
// A page that tidies its URL while it loads still has its directive put to it.
if (which === 'cleaned') {
	history.replaceState(null, '', '/find?case=other&tidy=1');
	addEventListener('DOMContentLoaded', function () { history.pushState(null, '', '/find?case=other&tidy=2'); });
}
if (which === 'dcl') addEventListener('DOMContentLoaded', function () { box.innerHTML = '<p id="n">needle here</p>'; });
document.addEventListener('beforematch', function (e) { say('beforematch ' + e.target.id); });
onload = function () {
	if (which === 'dcl') say('dcl ' + state('n'));
	if (which === 'kept') say('kept ' + Math.round(scrollY));
	if (which === 'late') say('late ' + state('n'));
	if (which === 'cleaned') say('cleaned ' + state('n') + ' ' + location.search);
	if (which === 'landed' || which === 'plain') say(which + ' ' + state());
	if (which === 'details') say('details ' + document.getElementById('d').open + ' ' + state('n'));
	if (which === 'link') say('link ' + (document.activeElement === document.body) + ' ' + state('n'));
	if (which === 'until') say('until ' + document.getElementById('u').hasAttribute('hidden') + ' ' + state('n'));
	if (which === 'none') say('none ' + state());
	if (which === 'two') say('two ' + state('c'));
	// A page with no directive hands its load's activation on, once; a page that used one does not.
	if (which === 'script') { say('script ' + state()); location.href = '/find?case=landed#:~:text=needle'; }
	if (which === 'mid') { say('mid ' + state('n')); location.href = '/find?case=landed#:~:text=needle'; }
	if (which === 'refresh') {
		var meta = document.createElement('meta');
		meta.httpEquiv = 'refresh';
		meta.content = '0; url=/find?case=landed#:~:text=needle';
		document.head.appendChild(meta);
	}
	// A directive that was refused (the chain's third page), and the page reloaded: neither marks it.
	if (which === 'twice') location.href = '/find?case=relay#:~:text=needle';
	if (which === 'relay') location.href = '/find?case=refused#:~:text=needle';
	if (which === 'refused') {
		say('refused ' + state());
		if (!sessionStorage.getItem('refused')) {
			sessionStorage.setItem('refused', '1');
			setTimeout(function () { location.reload(); }, 50);
		} else {
			setTimeout(function () { scrollTo(0, 3000); }, 50);
		}
	}
	// A directive that was allowed, and the page reloaded: marked, at the place the reload keeps.
	if (which === 'again3') {
		if (!sessionStorage.getItem('reloaded')) {
			say('first ' + state());
			sessionStorage.setItem('reloaded', '1');
			setTimeout(function () { location.reload(); }, 50);
		} else {
			say('reloaded ' + state());
			setTimeout(function () { scrollTo(0, 3000); }, 50);
		}
	}
	// A document that loads at its top: a fragment's element is the target, a later navigation still scrolls.
	if (which === 'top') {
		say('top ' + state());
		setTimeout(function () { location.hash = 'n'; setTimeout(function () { say('moved ' + state()); }, 50); }, 50);
	}
	if (which === 'topid' || which === 'toptext') {
		say(which + ' ' + state());
		setTimeout(function () { scrollTo(0, 3000); }, 50);
	}
	if (which === 'removed') setTimeout(function () { document.getElementById('n').remove(); say('removed ' + target()); }, 50);
	if (which === 'collect') setTimeout(function () {
		var keep = [], i;
		for (i = 0; i < 300000; i++) keep[i % 1000] = { n: i, s: 'x' + i };
		say('collected ' + state('n'));
	}, 50);
	if (which === 'same') setTimeout(function () {
		say('before ' + state());
		location.hash = ':~:text=needle';
		setTimeout(function () {
			say('same ' + state('n'));
			location.hash = 'n';
			setTimeout(function () { say('after ' + state()); }, 50);
		}, 50);
	}, 50);
	// A navigation to the fragment the document is at already, one a script intercepts, and pushState() of a fragment alone.
	if (which === 'again') setTimeout(function () {
		var link = document.createElement('a');
		link.href = location.href;
		document.body.appendChild(link);
		link.click();
		setTimeout(function () { say('again ' + state()); }, 50);
	}, 50);
	if (which === 'hashed') setTimeout(function () { history.pushState(0, '', '#n'); say('hashed'); }, 50);
	if (which === 'caught') setTimeout(function () {
		navigation.addEventListener('navigate', function (e) { e.intercept(); });
		location.hash = 'n';
		setTimeout(function () { say('caught ' + state()); }, 50);
	}, 50);
	if (which === 'pushed') setTimeout(function () { history.pushState(0, '', '/find?case=other'); say('pushed'); }, 50);
};
</script>"""

LATE = b"document.getElementById('box').innerHTML = '<p id=\"n\">needle here</p>';"

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if '#' in self.path or ':~:' in self.path:
            print('sent', self.path, flush=True)
        path, status, body = self.path.split('?')[0], 200, PAGE
        if path == '/find':
            body = FIND.encode()
        if path == '/late.js':
            time.sleep(0.3)
            body = LATE
        policy = 'case=top' in self.path
        if path == '/r' or path == '/r2':
            status, body = 302, b''
        self.send_response(status)
        if status != 200:
            self.send_header('Location', '/page' if path == '/r' else '/page#b')
        self.send_header('Content-Type', 'text/html')
        if 'case=stayed' in self.path:
            self.send_header('Cache-Control', 'no-store')
        if policy:
            self.send_header('Document-Policy', 'force-load-at-top')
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
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# Loads a URL in one way of fetching, and compares what the page says with the lines expected (parted by |).
failed=0
check() {
	timeout 60 "$browser" --run $2 --settle-ms=2000 --width=480 --height=360 "http://127.0.0.1:$port/$3" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$4" | tr '|' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
loaded='load /page?case=load#a [#a] a|entry /page?case=load#a|interface function [object FragmentDirective] true true|construct TypeError|anchor #a:~:text=x true|url #c:~:text=y'
for mode in "" --async --threads; do
	check "load$mode" "$mode" 'page?case=load#a:~:text=x' "$loaded"
	check "empty$mode" "$mode" 'page?case=empty#:~:text=x' 'empty /page?case=empty# []'
	check "redirect$mode" "$mode" 'r#a:~:text=x' 'plain /page#a [#a] a'
	check "redirect-own$mode" "$mode" 'r2#a:~:text=x' 'plain /page#b [#b] b'
done
# A frame's load is not waited for by a page fetched at once.
for mode in --async --threads; do
	check "frame$mode" "$mode" 'page?case=frame' 'frame /page?case=child#a a|frame /page?case=child#b b'
done
check set "" 'page?case=set' 'first /page?case=set#a a changes 1 +1|second /page?case=set#a changes 1 +2'
check push "" 'page?case=push' 'push /page?case=push#b|replace /page?case=push#c'
check click "" 'page?case=click' 'navigate /page?case=click#a true|clicked /page?case=click#a a down'
check away --follow=1 'page?case=away' 'leaving /page?case=arrive#a|arrive /page?case=arrive#a a'

# The text a directive names: what the page says, and whether the picture after it has the mark's ground (#e4d5ff).
mark() {
	/usr/bin/python3 -I - "$work/$1.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
count = sum(1 for at in range(0, len(data) - 2, 3) if data[at] == 0xe4 and data[at + 1] == 0xd5 and data[at + 2] == 0xff)
print('marked' if count > 0 else 'unmarked')
PY
}
find_check() {
	timeout 60 "$browser" --run --settle-ms=2000 --width=480 --height=360 $3 --output="$work/$1.ppm" "http://127.0.0.1:$port/find?case=$2" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	mark "$1" >> "$work/$1.out"
	printf '%s\n' "$4" | tr '|' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
find_check find-dcl 'dcl#:~:text=needle' "" 'dcl n scrolled true|marked'
find_check find-details 'details#:~:text=needle' "" 'details true n scrolled true|marked'
find_check find-until 'until#:~:text=needle' "" 'beforematch u|until false n scrolled true|marked'
find_check find-cleaned 'cleaned#:~:text=needle' "" 'cleaned n scrolled true ?case=other&tidy=2|marked'
find_check find-late 'late#:~:text=needle' "--async" 'late n scrolled true|marked'
find_check find-kept 'kept#:~:text=zzz' "" 'kept 500|unmarked'
find_check find-none 'none#b:~:text=needle' "" 'none b scrolled|unmarked'
find_check find-two 'two#:~:text=charlie&text=alpha' "" 'two c scrolled true|marked'
find_check find-script 'script' --follow=1 'script - top|landed n scrolled|marked'
find_check find-chain 'mid#:~:text=needle' --follow=1 'mid n scrolled true|landed - top|unmarked'
# The activation goes on once: the program's page, then one script's page with a directive, then another, which may not.
find_check find-twice 'twice' "--async --follow=3" 'refused - top|refused - top|unmarked'
find_check find-refresh 'refresh' --follow=1 'landed n scrolled|marked'
find_check find-back 'stay#:~:text=needle' "--async --follow=9 --key=z,n,z,b,z,z" 'stay n scrolled true|stay again 100 n|marked'
find_check find-back-loaded 'stayed#:~:text=needle' "--async --follow=9 --key=z,n,z,b,z,z" 'stayed n scrolled true|stayed again 100 -|marked'
find_check find-reload 'again3#:~:text=needle' "--async --follow=1" 'first n scrolled|reloaded - scrolled|marked'
find_check find-top-id 'topid#n' "" 'topid n top|unmarked'
find_check find-top-text 'toptext#:~:text=needle' "" 'toptext n top|marked'
find_check find-top-later 'top' "" 'top - top|moved n scrolled|unmarked'
find_check find-removed 'removed#:~:text=needle' "" 'removed -|unmarked'
find_check find-collect 'collect#:~:text=needle' "" 'collected n scrolled true|marked'
find_check find-same 'same' "" 'before - top|same n scrolled true|after n scrolled|unmarked'
find_check find-pushed 'pushed#:~:text=needle' "" 'pushed|unmarked'
find_check find-again 'again#:~:text=needle' "" 'again - top|unmarked'
find_check find-hashed 'hashed#:~:text=needle' "" 'hashed|marked'
find_check find-caught 'caught#:~:text=needle' "" 'caught n scrolled|unmarked'
find_check find-plain 'plain#n' "" 'plain n scrolled|unmarked'
# Text inside a link: the link is not focused.
find_check find-link 'link#:~:text=needle' "" 'link true n scrolled true|marked'

# No request had a fragment or a directive in it.  (The log may also hold the server's own report of a connection the
# browser closed before it took all of a page, which says nothing of the request.)
if grep '^sent ' "$work/server.log"; then echo "FAIL requests"; failed=1; else echo "PASS requests"; fi

# The engine's objects and the C checks.  WebGL's and WebGPU's objects are left out: they need EGL or a GPU, and bind/webgl-none.c and webgpu-none.c answer
# what the others ask of them.
objects=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" browser |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (the engine's objects were not found)"; exit 1; }
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
# The object list is split into words on purpose.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-text-directive-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 -Wl,-rpath,"$root/$build/lib" \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$work/test" 2>"$work/link.log" ||
	{ echo "$name: FAIL (build, see $work/link.log)"; exit 1; }
timeout 300 "$work/test" > "$work/c.out" 2>&1
status=$?
cat "$work/c.out"
if [ "$status" -eq 0 ]; then echo "PASS C checks"; else echo "FAIL C checks ($status)"; failed=1; fi

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
