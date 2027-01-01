#!/bin/sh
# Checks view transitions between two documents of a view of its own threads: which navigations give one (those of the page,
# by a link, a script or a form, and Back and Forward; not the program's own push or replace, not a reload, not one to or
# through another origin, not to a document that does not opt in), the events and promises around them, and that the picture
# held in the new document is the old one as it was.  Uses a local server on two ports.
# Last line: browser-view-transition-documents-host-test: PASS or FAIL.
#   sh tests/browser-view-transition-documents-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
name=browser-view-transition-documents-host-test
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
compiler=${CC:-cc}
build=build/browser-linux
browser=$build/bin/browser

# The browser, and the program's own navigations in a program linked with the engine's objects.
make -f apps/browser/linux/Makefile -j3 CC="$compiler" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (build, see $work/make.log)"; exit 1; }
objects=$(make -s -f apps/browser/linux/Makefile CC="$compiler" --eval='print-objects: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objects) ||
	{ echo "$name: FAIL (the engine's objects)"; exit 1; }
lib=$build/lib
# The engine's objects are split on purpose.
# shellcheck disable=SC2086
$compiler -std=gnu11 -D_GNU_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
	tests/$name.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
	-L"$lib" -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -lm -ldl -lpthread \
	-Wl,-rpath,"$root/$lib" -o "$work/program" >"$work/link.log" 2>&1 ||
	{ cat "$work/link.log"; echo "$name: FAIL (link)"; exit 1; }

# /a and /b are two documents that say what they hear; /through answers 302 to another origin that sends back to /b.  The
# options of /b are those of /a's fragment.
cat > "$work/server.py" <<'PY'
import http.server, sys, threading

RULE = '@view-transition { navigation: auto; }\n'
HOLD = ('html::view-transition-group(*) { animation-duration: 30000s; }\n'
	'html::view-transition-old(*) { animation: unset; opacity: 1; }\n'
	'html::view-transition-new(*) { animation: unset; opacity: 0; }\n')
MID = 'html::view-transition-group(box) { animation-duration: 30000s; animation-timing-function: linear; animation-delay: -15000s }\n'
FONT = '@font-face { font-family: Web; src: url(/web.ttf); } p { font-family: Web; }\n'

def page(name, options):
    style = 'html { background: white } body { margin: 0; font: 20px/30px sans-serif; height: 360px }\n'
    style += '#box { position: absolute; width: 40px; height: 40px; background: yellow; view-transition-name: box }\n'
    if name == 'a':
        style += 'body { background: blue } #box { left: 0; top: 100px }\n'
    else:
        style += 'body { background: green } #box { left: 200px; top: 200px }\n'
    if 'norule' not in options:
        style += RULE
    if 'hold' in options:
        style += HOLD
    if 'mid' in options:
        style += MID
    if 'font' in options:
        style += FONT
    return ('''<!DOCTYPE html><meta charset="utf-8"><title>%s</title><style>%s</style><p>page %s text</p><div id="box"></div>
<a id="link" href="/b">b</a><form id="form" action="/b"></form><script>
var here = location.pathname;
var options = location.search + location.hash;
function say(what) { console.log(here + ' ' + what); }
function vt(v) { return v ? 'vt' : 'null'; }
function watch(t) {
	t.updateCallbackDone.then(function () { say('updateCallbackDone'); }, function (e) { say('updateCallbackDone ' + e.name); });
	t.ready.then(function () { say('ready'); }, function (e) { say('ready ' + e.name); });
	t.finished.then(function () { say('finished'); }, function (e) { say('finished ' + e.name); });
}
addEventListener('pageswap', function (e) {
	say('pageswap ' + vt(e.viewTransition));
	if (options.indexOf('change') >= 0) document.body.style.background = 'red';
	if (e.viewTransition && options.indexOf('watchold') >= 0) watch(e.viewTransition);
	if (e.viewTransition && options.indexOf('skipswap') >= 0) e.viewTransition.skipTransition();
});
addEventListener('pagehide', function () { say('pagehide'); });
addEventListener('pageshow', function () { say('pageshow'); });
addEventListener('pagereveal', function (e) {
	say('pagereveal ' + vt(e.viewTransition));
	if (!e.viewTransition) return;
	watch(e.viewTransition);
	requestAnimationFrame(function () {
		say('frame');
		if (here === '/b' && options.indexOf('framegoes') >= 0) setTimeout(requestAnimationFrame, 200, function () {
			document.body.appendChild(document.createElement('p')).textContent = 'more';
			if (document.body.offsetHeight > 0) history.back();
		});
	});
	if (options.indexOf('skipreveal') >= 0) e.viewTransition.skipTransition();
});
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	var to = '/b' + location.hash.substring(1);
	if (e.key === 'n') location.href = to;
	if (e.key === 'p') location.replace(to);
	if (e.key === 'l') document.getElementById('link').click();
	if (e.key === 'f') document.getElementById('form').submit();
	if (e.key === 'o') location.href = 'OTHER';
	if (e.key === 't') location.href = '/through';
	if (e.key === 'r') location.reload();
	if (e.key === 'b') history.back();
});
</script>''' % (name, style, name))

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition('?')
        status, headers, body, kind = 200, [], b'', 'text/html'
        if path == '/through':
            status, headers = 302, [('Location', 'http://127.0.0.1:%d/bounce' % second.server_port)]
        elif path == '/bounce':
            status, headers = 302, [('Location', 'http://127.0.0.1:%d/b' % first.server_port)]
        elif path == '/web.ttf':
            with open(sys.argv[2], 'rb') as source:
                body, kind = source.read(), 'font/ttf'
        elif path in ('/a', '/b'):
            body = page(path[1:], query).replace('OTHER', 'http://127.0.0.1:%d/b' % second.server_port).encode()
            if 'nostore' in query:
                headers.append(('Cache-Control', 'no-store'))
        else:
            status = 404
        self.send_response(status)
        for header in headers:
            self.send_header(*header)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

first = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
second = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=second.serve_forever, daemon=True).start()
with open(sys.argv[1], 'w') as out:
    out.write('%d\n' % first.server_port)
first.serve_forever()
PY

# The server, stopped however the test ends.
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$root/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }
url=http://127.0.0.1:$port

# Opens a page, gives it keys, and compares what the pages say with the lines expected (commas apart); the picture at the
# end goes to $work/NAME.ppm.
failed=0
check() {
	timeout 120 "$browser" --run --threads --follow=9 --settle-ms=700 --width=480 --height=360 --key="$3" \
		--output="$work/$1.ppm" "$url$2" > "$work/$1.out" 2>&1 || { echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$4" | tr ',' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
start='/a pageshow,/a pagereveal null,/b pageshow'
both="$start,/a pageswap vt,/a pagehide,/b pagereveal vt,/b updateCallbackDone,/b ready,/b frame,/b finished"
held="$start,/a pageswap vt,/a pagehide,/b pagereveal vt,/b updateCallbackDone,/b ready,/b frame"
neither="$start,/a pageswap null,/a pagehide,/b pagereveal null"

# The navigations of the page.
check script /a n "$both"
check replace /a p "$both"
check link /a l "$both"
check form /a f "$both"

# None: another origin, on the way or at the end; a reload; a document that does not opt in; a transition skipped.
check other /a o "$neither"
check through /a t "$neither"
check reload /a r '/a pageshow,/a pagereveal null,/a pageshow,/a pageswap null,/a pagehide,/a pagereveal null'
check norule '/a#?norule' n "$start,/a pageswap vt,/a pagehide,/b pagereveal null"
check skip-swap '/a#?skipswap' n "$start,/a pageswap vt,/a pagehide,/b pagereveal null"
check skip-reveal '/a#?skipreveal' n "$start,/a pageswap vt,/a pagehide,/b pagereveal vt,/b updateCallbackDone,/b ready AbortError,/b finished,/b frame"

# The old document's transition settles as the page is left, and again in each direction of Back.
old='/a updateCallbackDone,/a ready AbortError,/a finished,/a pagehide,/b pagereveal vt,/b updateCallbackDone,/b ready,/b frame'
away="/b pageswap vt,/b finished,/b updateCallbackDone,/b ready AbortError,/b finished,/b pagehide"
back='/a pagereveal vt,/a updateCallbackDone,/a ready,/a frame,/a finished'
check back '/a#?watchold' n,b "$start,/a pageswap vt,$old,$away,/a pageshow,$back"
# A page left by a frame's callback that laid it out, before the painting of it, was seen all the same.
check back-laid-out '/a#?watchold&framegoes' n "$start,/a pageswap vt,$old,$away,/a pageshow,$back"
check back-nostore '/a?nostore#?watchold' n,b "$start,/a pageswap vt,$old,/a pageshow,$away,$back"

# The picture held in the new document is the old one: the whole page as it was, with its web font, or as its pageswap
# left it; and a named box half way between its places.
check held '/a?font#?hold' n "/a pagereveal null,/a pageshow,/b pageshow,/a pageswap vt,/a pagehide,/b pagereveal vt,/b updateCallbackDone,/b ready,/b frame"
check changed '/a#?hold&change' n "$held"
check middle '/a#?hold&mid' n "$held"
timeout 120 "$browser" --run --threads --settle-ms=700 --width=480 --height=360 --output="$work/a.ppm" "$url/a?font" \
	> "$work/a.out" 2>&1 || { echo "FAIL a (exit)"; failed=1; }
if cmp -s "$work/a.ppm" "$work/held.ppm"; then echo "PASS held picture"; else echo "FAIL held picture"; failed=1; fi
/usr/bin/python3 -I - "$work" <<'PY' || failed=1
import os, sys

def pixel(name, x, y):
    with open(os.path.join(sys.argv[1], name), 'rb') as source:
        magic, size, limit, data = source.read().split(b'\n', 3)
    width = int(size.split()[0])
    at = (y * width + x) * 3
    return tuple(data[at:at + 3])

failed = 0
for case, name, x, y, wanted in (
        ('the change in pageswap', 'changed.ppm', 10, 300, (255, 0, 0)),
        ('the box half way', 'middle.ppm', 120, 170, (255, 255, 0)),
        ('not at its old place', 'middle.ppm', 20, 120, (0, 0, 255)),
        ('not at its new place', 'middle.ppm', 220, 220, (0, 0, 255))):
    seen = pixel(name, x, y)
    if seen == wanted:
        print('PASS', case)
    else:
        print('FAIL', case, seen, 'wanted', wanted)
        failed = 1
sys.exit(failed)
PY

# The program's own navigations: none but Back and Forward.
cat > "$work/program.expected" <<'EOF2'
-- load a
/a pageshow
/a pagereveal null
-- load b
/b pageshow
/a pageswap null
/a pagehide
/b pagereveal null
-- back
/b pageswap vt
/b pagehide
/a pageshow
/a pagereveal vt
/a updateCallbackDone
/a ready
/a frame
/a finished
-- forward
/a pageswap vt
/a pagehide
/b pageshow
/b pagereveal vt
/b updateCallbackDone
/b ready
/b frame
/b finished
-- reload
/b pageshow
/b pageswap null
/b pagehide
/b pagereveal null
-- follow a
/a pageshow
/b pageswap null
/b pagehide
/a pagereveal null
-- load a again
/a pageshow
/a pageswap null
/a pagehide
/a pagereveal null
EOF2
timeout 120 "$work/program" "$url" > "$work/program.out" 2>&1 || { echo "FAIL program (exit)"; failed=1; }
if diff "$work/program.expected" "$work/program.out"; then echo "PASS program"; else echo "FAIL program"; failed=1; fi

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
