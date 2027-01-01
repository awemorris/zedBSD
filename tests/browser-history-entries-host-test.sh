#!/bin/sh
# Checks that Back and Forward go by the entries of the session history, not by documents: an entry a page pushed is
# gone back to with popstate alone (by the keys and by history.back() alike), a step past a document's first or last
# entry goes to the other document, and there is nothing before the first entry of the first one.  A step to an entry
# of a document no page was kept of loads that entry's own URL and gives its state.  The values expected are what HTML
# says and Chromium does.  Also that a script's reload of a page a form's POST brought posts it again, from where it was
# posted first.  Uses a local server on two ports.  tests/browser-history-entries-host-test.c checks the program's
# browser_view_go and browser_view_can_go, and what a history of the most steps it holds lets go of.
# Last line: browser-history-entries-host-test: PASS or FAIL.
#   BROWSER=path/to/browser LINUX_BUILD=dir sh tests/browser-history-entries-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
linux=${LINUX_BUILD:-$root/build/browser-linux}
browser=${BROWSER:-$linux/bin/browser}
work=${1:-$root/build/tmp/browser-history-entries}
name=browser-history-entries-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -f "$linux/lib/libbrowser.so" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The program's test, against the build's library.
lib=$(cd "$linux/lib" && pwd)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. tests/browser-history-entries-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/view-test" || { echo "$name: FAIL (build)"; exit 1; }

# Every page of the server says, as it is read, at each popstate and when it is shown again from the pages kept, which
# page it is, its state, what follows its path, and the number of entries of the history.  "a.html" and "b.html" are
# the program's test's, whose lines are shorter; "first", "second" and the others are the keys'.  A page sent with
# Cache-Control: no-store is not kept for Back and Forward, so that it is loaded again: "nsfirst" and "nsboth" (and the
# second page it goes to, "nssecond"), "tall", and "turn" and "away", whose second load is redirected (to "stay" of the
# same origin, and to a page of another).
cat > "$work/server.py" <<'PY'
import http.server, sys, threading, time

FULL = """<!DOCTYPE html><meta charset="utf-8"><title>%(name)s</title><style>%(style)s</style><script>
function say(what) {
	console.log('%(name)s ' + what + ' ' + (history.state === null ? 'null' : history.state.p) + ' ' + (location.search + location.hash || '-') + ' ' + history.length);
}
say('script');
if (%(tall)d) addEventListener('load', function () { setTimeout(function () { console.log('y ' + scrollY); }, 50); });
addEventListener('popstate', function () { say('popstate'); });
addEventListener('pageshow', function (e) { if (e.persisted) say('shown'); });
addEventListener('keydown', function (e) {
	if (e.ctrlKey || e.altKey) return;
	if (e.key === 'p') history.pushState({ p: 'one' }, '', '?one');
	if (e.key === 'q') history.pushState({ p: 'two' }, '', '?two');
	if (e.key === 'n') location.href = '%(next)s';
	if (e.key === 'b') history.back();
	if (e.key === 'f') history.forward();
	if (e.key === 'a') history.replaceState({ p: 'zero' }, '');
	if (e.key === 'g') history.go(-3);
	if (e.key === 'h') history.go(-2);
	if (e.key === 'j') history.go(2);
	if (e.key === 'x') location.hash = 'x';
	if (e.key === 'y') location.hash = 'y';
	if (e.key === 's') scrollTo(0, 700);
	if (e.key === 't') scrollTo(0, 300);
	if (e.key === 'k') console.log('at ' + scrollY);
	if (e.key === 'm') location.hash = 'mark';
	if (e.key === 'c') location.replace('/third');
	if (e.key === 'r') location.reload();
});
</script>"""

SHORT = """<!DOCTYPE html><meta charset="utf-8"><title>%(name)s</title><script>
function say(what) {
	console.log('%(name)s ' + what + ' ' + (history.state === null ? 'null' : history.state.p));
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('pageshow', function (e) { if (e.persisted) say('shown'); });
addEventListener('keydown', function (e) {
	if (e.key === 's') history.pushState({ p: 'same' }, '');
	if (e.key === 'n') location.href = 'b.html';
	if (e.key === 'w') {
		var end = Date.now() + 600;
		while (Date.now() < end);
		console.log('%(name)s done');
	}
});
</script>"""

OTHER = """<!DOCTYPE html><meta charset="utf-8"><title>other</title><script>
function say(what) {
	console.log('other ' + what + ' ' + (history.state === null ? 'null' : history.state.p));
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('pageshow', function (e) { if (e.persisted) say('shown'); });
addEventListener('keydown', function (e) {
	if (e.key === 'b') history.back();
	if (e.key === 'f') history.forward();
});
</script>"""

# A form's page at the first server posts to the second one by the name "localhost", which is another site: the SameSite=Strict
# cookie "/set" gave there goes with what the site's own page posts, and not with what the other site's page posts, nor with
# that posted again.
FORM = """<!DOCTYPE html><meta charset="utf-8"><title>form</title><form method="post" action="%(to)s"><input name="v" value="1"></form><script>
addEventListener('keydown', function (e) {
	if (e.key === 'o') document.forms[0].submit();
	if (e.key === 'q') { document.forms[0].action += 'refreshed'; document.forms[0].submit(); }
	if (e.key === 'l') { document.forms[0].elements.v.value = 'x'.repeat(17 * 1024 * 1024); document.forms[0].submit(); }
});
</script>"""

# The page a form's POST is answered with, and the same address asked for with GET: what the request sent.
POSTED = """<!DOCTYPE html><meta charset="utf-8"><title>posted</title><form method="post" action="/posted"><input name="v" value="2"></form><script>
console.log('posted %(sent)s');
addEventListener('keydown', function (e) {
	if (e.ctrlKey || e.altKey) return;
	if (e.key === 'r') location.reload();
	if (e.key === 'g') history.go(0);
	if (e.key === 'n') navigation.reload();
	if (e.key === 'h') location.hash = 'x';
	if (e.key === 'b') history.back();
	if (e.key === 'p') history.pushState(null, '', '?other');
	if (e.key === 's') document.forms[0].submit();
	if (e.key === 'i' || e.key === 'j') {
		var frame = document.createElement('iframe');
		frame.src = e.key === 'i' ? 'http://127.0.0.1:%(first)d/reloader' : '/reloader';
		document.body.appendChild(frame);
	}
});
</script><body></body>"""

# A frame that asks the top page to load itself again: another site's may not, the page's own may.
RELOADER = """<!DOCTYPE html><script>
try { top.location.reload(); } catch (e) { console.log('frame ' + e.name); }
</script>"""

# The program's test's page of a full history: its query names it, and it can push two entries of its own ("s") and
# replace itself ("r").
NUMBERED = """<!DOCTYPE html><meta charset="utf-8"><title>k</title><script>
var k = location.search.slice(1).split('&')[0];
function say(what) {
	console.log('k ' + location.search + ' ' + what + ' ' + (history.state === null ? 'null' : history.state.p) + ' ' + history.length);
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('pageshow', function (e) { if (e.persisted) say('shown'); });
addEventListener('keydown', function (e) {
	if (e.key === 's') {
		var p = location.search.indexOf('&p=1') < 0 ? 1 : 2;
		history.pushState({ p: p === 1 ? 'one' : 'two' }, '', '?' + k + '&p=' + p);
	}
	if (e.key === 'r') location.replace('k.html?' + k + 'r');
});
</script>"""

def full(name, next='/second', tall=False):
    return FULL % {'name': name, 'next': next, 'tall': tall, 'style': 'body { margin: 0; height: 6000px }' if tall else ''} + ('<div id="mark" style="position: absolute; top: 400px"></div>' if tall else '')

# What a page that reloads itself while it waits for a style sheet, before it is shown, runs after its own script.
EARLY = """<script>%s
document.write('<link rel="stylesheet" href="/slow.css">');
setTimeout(function () { location.reload(); }, 50);
</script>"""

# Each path's page, and whether it is sent with no-store.
PAGES = {'/first': (full('first'), False), '/second': (full('second'), False), '/third': (full('third'), False), '/first-early': (full('first', '/early'), False),
         '/nsfirst': (full('first'), True), '/nsboth': (full('first', '/nssecond'), True), '/nssecond': (full('second'), True),
         '/turn': (full('first'), True), '/stay': (full('stay'), False), '/away': (full('first'), True),
         '/tall': (full('tall', tall=True), True), '/other': (OTHER, False),
         '/a.html': (SHORT % {'name': 'a'}, False), '/b.html': (SHORT % {'name': 'b'}, False), '/k.html': (NUMBERED, False)}
visits = {}
posts = 0

# The pages of the program's reload of a form's POST: the other site's cookie, the first site's form, and the answer, which
# says what was sent and how many POSTs have arrived since the cookie was given.
RSET = """<!DOCTYPE html><script>console.log('rset');</script>"""
RFORM = """<!DOCTYPE html><meta charset="utf-8"><title>rform</title><form method="post" action="%(to)s"><input name="v" value="1"></form><script>
console.log('rform');
addEventListener('keydown', function (e) { if (e.key === 'o') document.forms[0].submit(); });
</script>"""
RPOSTED = """<!DOCTYPE html><meta charset="utf-8"><title>rposted</title><script>
var kept = null;
console.log('rposted %(sent)s n=%(count)d len=' + history.length + ' nav=' + performance.getEntriesByType('navigation')[0].type);
addEventListener('keydown', function (e) {
	if (e.key === 'm') kept = 'set';
	if (e.key === 'c') console.log('kept ' + kept);
	if (e.key === 'n') location.href = 'http://127.0.0.1:%(first)d/a.html';
});
</script>"""

class Handler(http.server.BaseHTTPRequestHandler):
    def answer(self, page, *headers):
        body = page.encode()
        self.send_response(200)
        for header in headers:
            self.send_header(*header)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    # What was sent: the method, the body, the cookie, and for a POST where the request says it comes from.
    def posted(self, body, *headers):
        sent = '%s %s cookie=%s' % (self.command, 'long' if len(body) > 100 else body or '-', self.headers.get('Cookie', '-'))
        if self.command == 'POST':
            sent += ' origin=%s referer=%s' % (self.headers.get('Origin', '-'), self.headers.get('Referer', '-'))
        sent = sent.replace(str(server.server_port), 'A').replace(str(second.server_port), 'B')
        self.answer(POSTED % {'sent': sent, 'first': server.server_port}, ('Cache-Control', 'no-store'), *headers)

    def do_POST(self):
        global posts
        body = self.rfile.read(int(self.headers.get('Content-Length', '0'))).decode()
        if self.path == '/rposted':
            posts += 1
            sent = '%s cookie=%s origin=%s referer=%s' % (body, self.headers.get('Cookie', '-'), self.headers.get('Origin', '-'), self.headers.get('Referer', '-'))
            sent = sent.replace(str(server.server_port), 'A').replace(str(second.server_port), 'B')
            self.answer(RPOSTED % {'sent': sent, 'count': posts, 'first': server.server_port}, ('Cache-Control', 'no-store'))
        elif self.path.startswith('/posted'):
            self.posted(body, *([('Refresh', '0')] if self.path.endswith('refreshed') else []))
        else:
            self.send_error(404)

    def do_GET(self):
        global posts
        path = self.path.split('?')[0]
        visits[path] = visits.get(path, 0) + 1
        if path == '/set':
            self.answer('<!DOCTYPE html><script>location.href = "http://127.0.0.1:%d/form";</script>' % server.server_port,
                ('Set-Cookie', 'k=strict; SameSite=Strict; Path=/'))
            return
        if path == '/rset':
            posts = 0
            self.answer(RSET, ('Set-Cookie', 'k=strict; SameSite=Strict; Path=/'))
            return
        if path == '/rform':
            self.answer(RFORM % {'to': 'http://localhost:%d/rposted' % second.server_port}, ('Cache-Control', 'no-store'))
            return
        if path == '/form':
            self.answer(FORM % {'to': 'http://localhost:%d/posted' % second.server_port}, ('Cache-Control', 'no-store'))
            return
        if path.startswith('/posted'):
            self.posted('')
            return
        if path == '/slow.css':
            time.sleep(0.6)
            self.answer('')
            return
        # "/early" does so on its first load, keeping a state first; "/twice" on its second.
        if path == '/early' or path == '/twice':
            page = full(path[1:])
            if path == '/early' and visits[path] == 1:
                page += EARLY % "history.replaceState({ p: 'early' }, '');"
            if path == '/twice' and visits[path] == 2:
                page += EARLY % ''
            self.answer(page)
            return
        # A page with a frame of another site, which has an agent of its own in a view of its own threads.
        if path == '/framed':
            self.answer(full('first') + '<iframe src="http://localhost:%d/inner"></iframe>' % second.server_port)
            return
        if path == '/inner':
            self.answer('<!DOCTYPE html><p>inner')
            return
        if path == '/reloader':
            self.answer(RELOADER)
            return
        location = None
        if path == '/turn' and visits[path] > 1:
            location = '/stay'
        if path == '/away' and visits[path] > 1:
            location = 'http://127.0.0.1:%d/other' % second.server_port
        page, store = PAGES.get(path, ('', False))
        body = page.encode()
        if location is not None:
            body = b''
            self.send_response(302)
            self.send_header('Location', location)
        else:
            self.send_response(200 if body else 404)
        if store:
            self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
second = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=second.serve_forever, daemon=True).start()
with open(sys.argv[1], 'w') as out:
    out.write('%d %d\n' % (server.server_port, second.server_port))
server.serve_forever()
PY

# The server, stopped however the test ends; a new one forgets the visits.
server=
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
start_server() {
	: > "$work/port"
	/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
	server=$!
	tries=0
	while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
	read -r port second < "$work/port" || { echo "$name: FAIL (server)"; exit 1; }
}
restart_server() {
	kill "$server" 2>/dev/null
	wait "$server" 2>/dev/null
	start_server
}
start_server

failed=0
timeout 400 "$work/view-test" "http://127.0.0.1:$port" "http://localhost:$second" > "$work/view.out" 2>&1 || failed=1
cat "$work/view.out"

# Gives a page keys, one after the other, and compares what the pages say with the lines expected, with a server that has
# seen no visit (the second load of a redirected page is one).  The path asked for first is at the first server, or at the
# second one by the name "localhost" when "there" comes before it.
check() {
	for mode in --async --threads; do
		restart_server
		case ${4:-/first} in
		there/*) start=http://localhost:$second/${4#there/} ;;
		*) start=http://127.0.0.1:$port${4:-/first} ;;
		esac
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=500 --width=480 --height=360 --key="$2" "$start" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		printf '%s\n' "$3" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.out"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
read1='first script null - 1'
steps='first popstate one ?one 3,first popstate null - 3,first popstate one ?one 3'
check keys p,q,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowRight,z "$read1,$steps"
check script p,q,b,z,b,z,f,z "$read1,$steps"
# Past the first entry of the second page is the first page, and past its last is the second again.
check across n,p,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowRight,z,alt+ArrowRight,z "$read1,second script null - 2,second popstate null - 3,first shown null - 3,second shown null - 3,second popstate one ?one 3"
# The page before is left at its last entry; there is nothing before its first.
check before p,n,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowRight,z,alt+ArrowRight,z "$read1,second script null - 3,first shown one ?one 3,first popstate null - 3,first popstate one ?one 3,second shown null - 3"

# The frame of another site of a kept page loads again as the page is shown, which is no new step: Forward still goes on.
check framed n,z,alt+ArrowLeft,z,alt+ArrowRight,z,alt+ArrowLeft,z "$read1,second script null - 2,first shown null - 2,second shown null - 2,first shown null - 2" /framed

# A kept page left at its third entry is shown, then goes to the first.
check go3_kept a,p,q,n,g,z,f,z "$read1,second script null - 4,first shown two ?two 4,first popstate zero - 4,first popstate one ?one 4"
# A page not kept is loaded at the entry gone to, with that entry's URL and state.
check go3 a,p,q,n,g,z,f,z "$read1,second script null - 4,first script zero - 4,first popstate one ?one 4" /nsfirst
check go2 a,p,q,n,h,z,b,z,j,z "$read1,second script null - 4,first script one ?one 4,first popstate zero - 4,first popstate two ?two 4" /nsfirst
check forward n,a,p,h,z,f,z,f,z "$read1,second script null - 2,first script null - 3,second script zero - 3,second popstate one ?one 3" /nsboth
check hash x,y,n,g,z,f,z "$read1,first popstate null #x 2,first popstate null #y 3,second script null - 4,first script null - 4,first popstate null #x 4" /nsfirst
# A load redirected to another origin is given nothing of the step's entries, and no state of the first origin's shows
# there on the way forward and back again either.
check away a,p,q,n,g,z,f,z,b,z "$read1,second script null - 4,other script null,second shown null - 2,other shown null" /away
# A load redirected within the origin is where its step is, and the page kept for it comes back.
check turn n,b,z,f,z,b,z "$read1,second script null - 2,stay script null - 2,second shown null - 2,stay shown null - 2" /turn
# Each entry has the scroll it was left at, whether or not it is the one the document was left at, and keeps it in the
# document loaded for the step; one left where its fragment had put it goes to the fragment.
check scroll_left s,p,t,n,b,z "tall script null - 1,y 0,second script null - 3,tall script one ?one 3,y 300" /tall
check scroll_other s,p,t,n,h,z "tall script null - 1,y 0,second script null - 3,tall script null - 3,y 700" /tall
check scroll_on s,p,t,n,h,z,f,z,k "tall script null - 1,y 0,second script null - 3,tall script null - 3,y 700,tall popstate one ?one 3,at 300" /tall
check scroll_target m,p,t,n,h,z,k "tall script null - 1,y 0,tall popstate null #mark 2,second script null - 4,tall script null #mark 4,y 400,at 400" /tall
# A document replaced at one of its entries gives up that entry alone: the others stay, and are loaded again, even from a
# page that would be kept.  One replaced that has no other is replaced whole, and a reload splits nothing off.
check replace n,a,p,c,z,b,z,b,z "$read1,second script null - 2,third script null - 3,second script zero - 3,first shown null - 3"
check replace_ns n,a,p,c,z,b,z,b,z "$read1,second script null - 2,third script null - 3,second script zero - 3,first script null - 3" /nsboth
check replace_mid n,p,q,b,z,c,z,f,z,h,z "$read1,second script null - 2,second popstate one ?one 4,third script null - 4,second script two ?two 4,second script null - 4"
check replace_first p,b,z,c,z,f,z "$read1,first popstate null - 2,third script null - 2,first script one ?one 2"
check replace_one n,c,z,b,z "$read1,second script null - 2,third script null - 2,first shown null - 2"
check reload_entries p,r,z,b,z "$read1,first script one ?one 2,first popstate null - 2"
# A document that reloads itself before it is shown hands its entries on, and one that took those of the page shown
# (a reload of it) still splits none of them off.
check early n,z "$read1,early script null - 2,early script early - 2" /first-early
check early_first z "early script null - 1,early script early - 1" /early
check early_reload p,ctrl+r,z,b,z "twice script null - 1,twice script one ?one 2,twice script one ?one 2,twice popstate null - 2" /twice
# A reload a page's script asks for posts again what brought the page, from where it was posted first: the other site's
# page's POST does not send the Strict cookie the second time either, and the site's own page's does.
other='posted POST v=1 cookie=- origin=http://127.0.0.1:A referer=http://127.0.0.1:A/'
own='posted POST v=2 cookie=k=strict origin=http://localhost:B referer=http://localhost:B/posted'
get='posted GET - cookie=k=strict'
check post_reload o,z,r,z,g,z,n,z "$other,$other,$other,$other" there/set
check post_own o,z,s,z,r,z "$other,$own,$own" there/set
check post_hash o,z,h,z,r,z "$other,$other" there/set
check post_hback o,z,h,z,b,z,r,z "$other,$other" there/set
# Back from the page to the form and posting again drops the step that held the first POST.
check post_again o,z,b,z,o,z,r,z "$other,$other,$other" there/set
# A URL the page gave itself is asked for with GET, and so is a page that refreshes itself, then and when reloaded.
check post_push o,z,p,z,r,z "$other,$get" there/set
check post_refresh q,z,z,r,z "$other,$get,$get" there/set
# A frame's asking posts again from where it was posted first too, and another site's frame may not ask.
check post_frame o,z,i,z,z,j,z,z "$other,frame SecurityError,$other" there/set
# The program's reload sends nothing again, and neither does a script's of a page a body too large to keep brought.
resend='The page is the answer to a form that was sent; it is not sent again.'
check post_ui o,z,ctrl+r,z "$other,$resend" there/set
check post_large l,z,z,r,z "posted POST long cookie=- origin=http://127.0.0.1:A referer=http://127.0.0.1:A/,$resend" there/set

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
