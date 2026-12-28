#!/bin/sh
# Checks CSS transitions, @keyframes animations and element.animate() in the
# documents of iframes (no source, src, srcdoc, document.write, and a frame
# that runs its own script) against the values and events Chromium 156 gives,
# rounded to the start, the middle and the end of each movement; then a
# frame's animations over a new style sheet, over elements, frames and a whole
# document that go while they run, in a frame of display: none, in a frame in a
# frame, and the ends of transitions begun together in a page and its frame;
# then the frames of rendering a frame and its page ask for.  Each page runs
# with the frames on the page's thread (--async) and on their own (--threads).
# Last line: browser-iframe-motion-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-motion-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-motion-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-iframe-motion.XXXXXX")}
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

# The server: the page of the movements in each kind of frame, and the page of what goes while they run.
: > "$work/port"
/usr/bin/python3 -I - "$work/port" 2> "$work/server.log" <<'PY' &
import http.server
import sys

PORT_FILE = sys.argv[1]

COMMON = r"""
var wait = ms => new Promise(r => setTimeout(r, ms));
function say(s) { console.log('CHK ' + s); }
function bucket(v, a, b) { v = parseFloat(v); return v <= a + 0.5 ? 'start' : v >= b - 0.5 ? 'end' : 'mid'; }
function frame() { var f = document.createElement('iframe'); f.style.cssText = 'width:500px;height:300px'; return f; }
"""

KINDS = r"""
async function t(D, W, l) {
  var st = D.createElement('style');
  st.textContent = '@keyframes k{from{width:10px}to{width:110px}} @keyframes o{from{opacity:0}to{opacity:1}} .n{transition:all 1s linear;height:5px;width:20px;color:rgb(0,0,0);opacity:0} .n.x{height:105px;color:rgb(0,200,0);opacity:1} .k{animation:k 1s linear,o 1s linear;width:5px;height:5px}';
  D.head.append(st);
  var ev = [];
  for (var n of ['transitionrun', 'transitionstart', 'transitionend', 'animationstart', 'animationend'])
    D.addEventListener(n, e => ev.push(e.type.replace('transition', 'T').replace('animation', 'A') + ':' + (e.propertyName || e.animationName)));
  var e = D.createElement('div'); e.className = 'n'; D.body.append(e);
  var c = () => { var s = W.getComputedStyle(e); return 'n=' + e.getAnimations().length + ' h=' + bucket(s.height, 5, 105) + ' rect=' + bucket(e.getBoundingClientRect().height, 5, 105) + ' o=' + bucket(s.opacity * 100, 0, 100) + ' col=' + bucket(s.color.split(',')[1], 0, 200); };
  W.getComputedStyle(e).height; e.className = 'n x'; W.getComputedStyle(e).height; say(l + ' tr 0 ' + c());
  await wait(500); say(l + ' tr 500 ' + c());
  await wait(900); say(l + ' tr end ' + c() + ' ' + ev.sort().join(' ')); ev.length = 0;
  var k = D.createElement('div'); k.className = 'k'; D.body.append(k);
  var q = () => { var s = W.getComputedStyle(k); return 'n=' + k.getAnimations().length + ' w=' + bucket(s.width, 10, 110) + ' rect=' + bucket(k.getBoundingClientRect().width, 10, 110) + ' o=' + bucket(s.opacity * 100, 0, 100); };
  W.getComputedStyle(k).width; say(l + ' kf 0 ' + k.getAnimations().length);
  await wait(500); say(l + ' kf 500 ' + q());
  await wait(900); say(l + ' kf end ' + ev.sort().join(' ') + ' w=' + W.getComputedStyle(k).width);
  var a = D.createElement('div'); a.style.cssText = 'width:10px;height:5px'; D.body.append(a);
  var an = a.animate([{ width: '10px' }, { width: '110px' }], 1000);
  await wait(500); say(l + ' waapi 500 n=' + a.getAnimations().length + ' w=' + bucket(W.getComputedStyle(a).width, 10, 110)); an.cancel();
}
"""

EMPTY = '<!DOCTYPE html><head></head><body>'

PAGE = '<!DOCTYPE html><meta charset=utf-8><body><script>' + COMMON + KINDS + r"""
(async () => {
  await wait(50);
  await t(document, window, 'doc');
  var f = frame(); document.body.append(f); await wait(50); await t(f.contentDocument, f.contentWindow, 'blank'); f.remove();
  f = frame(); var p = new Promise(r => f.onload = r); f.src = 'empty.html'; document.body.append(f); await p; await t(f.contentDocument, f.contentWindow, 'src'); f.remove();
  f = frame(); p = new Promise(r => f.onload = r); f.srcdoc = EMPTY; document.body.append(f); await p; await t(f.contentDocument, f.contentWindow, 'srcdoc'); f.remove();
  f = frame(); document.body.append(f); await wait(50); f.contentDocument.open(); f.contentDocument.write(EMPTY); f.contentDocument.close(); await wait(50); await t(f.contentDocument, f.contentWindow, 'write'); f.remove();
  f = frame(); f.src = 'own.html'; document.body.append(f); window.own = () => { console.log('CHK END'); };
})();
</script>""".replace('EMPTY', repr(EMPTY).replace('</', '<\\/'))

OWN = EMPTY + '<script>' + COMMON + KINDS + r"""
onload = async () => { await t(document, window, 'own'); parent.own(); };
</script>"""

# What goes while it runs: each expectation is what the CSS and HTML standards
# (and Chromium, for a frame of display: none) give, worked out from the page.
GONE = '<!DOCTYPE html><meta charset=utf-8><style>.n{transition:height 1s linear;height:5px}.n.x{height:105px}</style><body><script>' + COMMON + r"""
var CSS = '.n{transition:height 1s linear;height:5px;width:5px}.n.x{height:105px}@keyframes k{from{width:10px}to{width:110px}}.k{animation:k 1s linear;height:5px;width:5px}';
function setup(D) { var st = D.createElement('style'); st.textContent = CSS; D.head.append(st); }
function listen(D, ev, prefix) {
  for (var n of ['transitionrun', 'transitionstart', 'transitionend', 'transitioncancel', 'animationstart', 'animationend', 'animationcancel'])
    D.addEventListener(n, e => ev.push((prefix || '') + e.type.replace('transition', 'T').replace('animation', 'A')));
}
function move(D, W) { var e = D.createElement('div'); e.className = 'n'; D.body.append(e); W.getComputedStyle(e).height; e.className = 'n x'; W.getComputedStyle(e).height; return e; }
function turn(D, W) { var k = D.createElement('div'); k.className = 'k'; D.body.append(k); W.getComputedStyle(k).width; return k; }
var h = (W, e) => bucket(W.getComputedStyle(e).height, 5, 105);
async function opened(style) {
  var f = frame(); if (style) f.style.cssText = style; document.body.append(f); await wait(50);
  var ev = []; setup(f.contentDocument); listen(f.contentDocument, ev);
  return { f: f, D: f.contentDocument, W: f.contentWindow, ev: ev };
}
(async () => {
  await wait(50);

  // A new style sheet while a transition runs does not stop or restart it.
  var x = await opened(), e = move(x.D, x.W);
  await wait(400);
  var s = x.D.createElement('style'); s.textContent = 'div{color:rgb(9,9,9)}'; x.D.head.append(s);
  await wait(100); say('sheet 500 ' + h(x.W, e) + ' n=' + e.getAnimations().length);
  await wait(900); say('sheet end ' + h(x.W, e) + ' ' + x.ev.sort().join(' '));
  x.f.remove();

  // Elements taken out have no transition or animation, and no end of one.
  x = await opened(); e = move(x.D, x.W); var k = turn(x.D, x.W);
  await wait(500); e.remove(); k.remove();
  say('element 500 n=' + e.getAnimations().length + ' ' + k.getAnimations().length);
  await wait(900); say('element end ' + x.ev.sort().join(' '));
  x.f.remove();

  // A frame taken out while they run.
  x = await opened(); e = move(x.D, x.W); k = turn(x.D, x.W);
  await wait(500); x.f.remove();
  await wait(900); say('frame end ' + x.ev.sort().join(' '));

  // A document written over while a transition runs; the new one has its own.
  x = await opened(); e = move(x.D, x.W);
  await wait(500);
  x.D.open(); x.D.write('<!DOCTYPE html><head></head><body>'); x.D.close();
  setup(x.D); var after = []; listen(x.D, after);
  e = move(x.D, x.W);
  await wait(500); say('write 500 ' + h(x.W, e));
  await wait(900); say('write end ' + h(x.W, e) + ' ' + after.sort().join(' '));
  x.f.remove();

  // A frame of display: none starts none.
  x = await opened('display:none'); e = move(x.D, x.W); k = turn(x.D, x.W);
  var none = e.getAnimations().length + ' ' + k.getAnimations().length;
  await wait(1500); say('none n=' + none + ' ' + x.ev.sort().join(' '));
  x.f.remove();

  // A frame in a frame.
  x = await opened();
  var f = x.D.createElement('iframe'); f.style.cssText = 'width:300px;height:200px'; x.D.body.append(f); await wait(50);
  var inner = []; setup(f.contentDocument); listen(f.contentDocument, inner);
  e = move(f.contentDocument, f.contentWindow);
  await wait(500); say('nested 500 ' + h(f.contentWindow, e) + ' n=' + e.getAnimations().length);
  await wait(900); say('nested end ' + h(f.contentWindow, e) + ' ' + inner.sort().join(' '));
  x.f.remove();

  // Transitions begun together in the page and its frame both end; the order across the two windows is not fixed.
  x = await opened(); var order = [];
  document.addEventListener('transitionend', () => order.push('page'));
  x.D.addEventListener('transitionend', () => order.push('frame'));
  var p = move(document, window); e = move(x.D, x.W);
  await wait(1400); say('both ' + order.sort().join(' '));
  console.log('CHK END');
})();
</script>"""

# The frames of a frame: its rendering is updated with its page's, in one step of the event loop for every document.
FRAMES = '<!DOCTYPE html><meta charset=utf-8><body><script>' + COMMON + r"""
var at = (w, t) => w.performance.timeOrigin + t;
function both(W) {
  return new Promise(done => {
    var a = null, b = null, end = () => { if (a !== null && b !== null) done(Math.abs(a - b) < 8 ? 'same' : 'apart'); };
    requestAnimationFrame(t => { a = at(window, t); end(); });
    W.requestAnimationFrame(t => { b = at(W, t); end(); });
  });
}
(async () => {
  await wait(50);
  var f = frame(); document.body.append(f); await wait(100);
  var W = f.contentWindow;
  say('asked together ' + await both(W));
  say('asked in a frame ' + await new Promise(done => requestAnimationFrame(() => done(both(W)))));

  // A frame that alone asks for frames has them at the pace of frames, the first without a wait.
  await wait(200);
  var asked = performance.now();
  var first = await new Promise(done => W.requestAnimationFrame(() => done(performance.now() - asked)));
  say('alone first ' + (first <= 17 ? 'soon' : 'late'));
  var count = 0, run = true;
  var step = () => { count++; if (run) W.requestAnimationFrame(step); };
  W.requestAnimationFrame(step);
  await wait(500); run = false;
  say('alone paced ' + (count >= 20 && count <= 40 ? 'yes' : 'no ' + count));
  console.log('CHK END');
})();
</script>"""

PAGES = {'/': PAGE, '/gone': GONE, '/frames': FRAMES, '/empty.html': EMPTY, '/own.html': OWN}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass

    def do_GET(self):
        body = PAGES.get(self.path, '').encode()
        self.send_response(200 if self.path in PAGES else 404)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


httpd = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(PORT_FILE, 'w') as out:
    out.write(str(httpd.server_address[1]))
httpd.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

cat > "$work/kinds.expected" <<'EXPECTED'
CHK doc tr 0 n=3 h=start rect=start o=start col=start
CHK doc tr 500 n=3 h=mid rect=mid o=mid col=mid
CHK doc tr end n=0 h=end rect=end o=end col=end Tend:color Tend:height Tend:opacity Trun:color Trun:height Trun:opacity Tstart:color Tstart:height Tstart:opacity
CHK doc kf 0 2
CHK doc kf 500 n=2 w=mid rect=mid o=mid
CHK doc kf end Aend:k Aend:o Astart:k Astart:o w=5px
CHK doc waapi 500 n=1 w=mid
CHK blank tr 0 n=3 h=start rect=start o=start col=start
CHK blank tr 500 n=3 h=mid rect=mid o=mid col=mid
CHK blank tr end n=0 h=end rect=end o=end col=end Tend:color Tend:height Tend:opacity Trun:color Trun:height Trun:opacity Tstart:color Tstart:height Tstart:opacity
CHK blank kf 0 2
CHK blank kf 500 n=2 w=mid rect=mid o=mid
CHK blank kf end Aend:k Aend:o Astart:k Astart:o w=5px
CHK blank waapi 500 n=1 w=mid
CHK src tr 0 n=3 h=start rect=start o=start col=start
CHK src tr 500 n=3 h=mid rect=mid o=mid col=mid
CHK src tr end n=0 h=end rect=end o=end col=end Tend:color Tend:height Tend:opacity Trun:color Trun:height Trun:opacity Tstart:color Tstart:height Tstart:opacity
CHK src kf 0 2
CHK src kf 500 n=2 w=mid rect=mid o=mid
CHK src kf end Aend:k Aend:o Astart:k Astart:o w=5px
CHK src waapi 500 n=1 w=mid
CHK srcdoc tr 0 n=3 h=start rect=start o=start col=start
CHK srcdoc tr 500 n=3 h=mid rect=mid o=mid col=mid
CHK srcdoc tr end n=0 h=end rect=end o=end col=end Tend:color Tend:height Tend:opacity Trun:color Trun:height Trun:opacity Tstart:color Tstart:height Tstart:opacity
CHK srcdoc kf 0 2
CHK srcdoc kf 500 n=2 w=mid rect=mid o=mid
CHK srcdoc kf end Aend:k Aend:o Astart:k Astart:o w=5px
CHK srcdoc waapi 500 n=1 w=mid
CHK write tr 0 n=3 h=start rect=start o=start col=start
CHK write tr 500 n=3 h=mid rect=mid o=mid col=mid
CHK write tr end n=0 h=end rect=end o=end col=end Tend:color Tend:height Tend:opacity Trun:color Trun:height Trun:opacity Tstart:color Tstart:height Tstart:opacity
CHK write kf 0 2
CHK write kf 500 n=2 w=mid rect=mid o=mid
CHK write kf end Aend:k Aend:o Astart:k Astart:o w=5px
CHK write waapi 500 n=1 w=mid
CHK own tr 0 n=3 h=start rect=start o=start col=start
CHK own tr 500 n=3 h=mid rect=mid o=mid col=mid
CHK own tr end n=0 h=end rect=end o=end col=end Tend:color Tend:height Tend:opacity Trun:color Trun:height Trun:opacity Tstart:color Tstart:height Tstart:opacity
CHK own kf 0 2
CHK own kf 500 n=2 w=mid rect=mid o=mid
CHK own kf end Aend:k Aend:o Astart:k Astart:o w=5px
CHK own waapi 500 n=1 w=mid
CHK END
EXPECTED

cat > "$work/gone.expected" <<'EXPECTED'
CHK sheet 500 mid n=1
CHK sheet end end Tend Trun Tstart
CHK element 500 n=0 0
CHK element end Astart Trun Tstart
CHK frame end Astart Trun Tstart
CHK write 500 mid
CHK write end end Tend Trun Tstart
CHK none n=0 0 
CHK nested 500 mid n=1
CHK nested end end Tend Trun Tstart
CHK both frame page
CHK END
EXPECTED

cat > "$work/frames.expected" <<'EXPECTED'
CHK asked together same
CHK asked in a frame same
CHK alone first soon
CHK alone paced yes
CHK END
EXPECTED

# Runs one page one way and compares its lines.
run() {
	page=$1
	expected=$2
	shift 2
	out="$work/$expected-$1.out"
	timeout 120 "$browser" --run "$@" --settle-ms=60000 "http://127.0.0.1:$port/$page" > "$out" 2>&1
	grep '^CHK ' "$out" > "$work/$expected-$1.lines"
	if cmp -s "$work/$expected.expected" "$work/$expected-$1.lines"; then
		echo "PASS $expected $1"
	else
		echo "FAIL $expected $1"
		diff "$work/$expected.expected" "$work/$expected-$1.lines"
		failed=1
	fi
}

for way in --async --threads; do
	run "" kinds "$way"
	run gone gone "$way"
	run frames frames "$way"
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
