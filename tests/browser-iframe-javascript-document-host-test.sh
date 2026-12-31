#!/bin/sh
# Checks javascript: URLs in iframe src, location.href, location.assign and
# targeted links on the Linux host, with the frames on the page's thread and
# on their own (--threads): string return values replace the frame's document
# (preserving URL, origin, CSP and sandbox, replacing the history entry without
# growing history.length, using HTML quirks rules, converting lone surrogates
# to U+FFFD), non-strings leave the document unchanged, pending loads survive
# javascript: tasks, multiple tasks queue in order up to the cap, reentrant
# removal/navigation/document.open stays safe.
# Last line: browser-iframe-javascript-document-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-javascript-document-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-javascript-document-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$root/build/tmp/browser-iframe-javascript-document}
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

PICTURE = bytes.fromhex("89504e470d0a1a0a0000000d4948445200000001000000010806000000"
                        "1f15c4890000000d49444154789c6360f8cfc000000301010018dd8db00000000049454e44ae426082")

INDEX = r"""<!doctype html><meta charset=utf-8><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var wait = ms => new Promise(r => setTimeout(r, ms));
var msgs = {};
function rec(id, msg) {
  if (!msgs[id]) msgs[id] = [];
  msgs[id].push(msg);
}
onmessage = function (e) {
  var s = String(e.data);
  var i = s.indexOf(':');
  if (i > 0) rec(s.slice(0, i), s.slice(i + 1));
};
function mkFrame(src, setup) {
  var f = document.createElement('iframe');
  f.loads = 0;
  f.loadLog = [];
  f.onload = function () {
    f.loads++;
    var h = '-';
    try { h = f.contentDocument.body.innerHTML.trim(); } catch (e) { h = e.name; }
    f.loadLog.push(h);
  };
  if (setup) setup(f);
  if (src !== null) f.src = src;
  document.body.append(f);
  return f;
}
async function waitLoads(f, want, maxMs) {
  var waited = 0;
  while (f.loads < want && waited < (maxMs || 2000)) {
    await wait(25);
    waited += 25;
  }
}

(async function () {
  var baseOrigin = location.origin;

  // 1. String result replaces document: URL, ct, quirks, origin, inline script, new Window global, history.length unchanged.
  var hist0 = history.length;
  var f = mkFrame('/a.html');
  await waitLoads(f, 1);
  var w0 = f.contentWindow;
  w0.keep = 1;
  f.src = 'javascript:"<p>S</p><script>parent.postMessage(\'str:\'+location.pathname+\' \'+origin,\'*\')<\/script>"';
  await waitLoads(f, 2);
  await wait(80);
  var d = f.contentDocument;
  L('str', f.loads, d.body.querySelector('p').textContent, new URL(d.URL).pathname,
    d.contentType, d.compatMode, d.defaultView === w0, String(f.contentWindow.keep),
    history.length - hist0, (msgs.str || []).join(','));
  f.remove();

  // 1b. String with DOCTYPE is CSS1Compat; empty string is BackCompat and empty body.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:"<!doctype html><p>STD</p>"';
  await waitLoads(f, 2);
  L('doctype', f.loads, f.contentDocument.compatMode, f.contentDocument.body.textContent.trim());
  f.src = 'javascript:""';
  await waitLoads(f, 3);
  L('empty', f.loads, f.contentDocument.compatMode, f.contentDocument.body.innerHTML.length, new URL(f.contentDocument.URL).pathname);
  f.remove();

  // 2. Non-string values (number, undefined, String object, thrown exception) keep A without load.
  for (var item of [['num', '5'], ['undef', 'void 0'], ['obj', 'new String("x")'], ['throw', 'throw 1']]) {
    f = mkFrame('/a.html');
    await waitLoads(f, 1);
    f.src = 'javascript:' + item[1];
    await wait(120);
    L(item[0], f.loads, f.contentDocument.body.textContent.trim());
    f.remove();
  }

  // 3. Initial src returning string gives about:blank URL and 1 load.
  f = mkFrame('javascript:"<p>I</p>"');
  await waitLoads(f, 1);
  await wait(80);
  L('init', f.loads, f.contentDocument.URL, f.contentDocument.compatMode, f.contentDocument.body.innerHTML);
  f.remove();

  // 4. Slow src followed immediately by javascript: (non-string): script runs AND slow b.html loads.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = '/b.html?slow=0.35';
  f.src = 'javascript:parent.postMessage("slowjs:ran","*")';
  await waitLoads(f, 2, 2000);
  await wait(80);
  L('slowjs', f.loads, (msgs.slowjs || []).join(','), f.contentDocument.body.textContent.trim());
  f.remove();

  // 5. Slow src followed immediately by javascript: (string): string load fires, then b.html load fires.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = '/b.html?slow=0.35';
  f.src = 'javascript:"<p>STR</p>"';
  await waitLoads(f, 3, 2500);
  await wait(80);
  L('slowjsstr', f.loads, f.loadLog.join('|'), f.contentDocument.body.textContent.trim());
  f.remove();

  // 6. Two non-string javascript: in the same task: both run in order.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:parent.postMessage("twice:t1","*")';
  f.src = 'javascript:parent.postMessage("twice:t2","*")';
  await wait(150);
  L('jstwice', f.loads, (msgs.twice || []).join(','));
  f.remove();

  // 7. Two string javascript: in the same task: only the first runs and replaces the document.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:parent.postMessage("twicestr:1","*");"<p>1</p>"';
  f.src = 'javascript:parent.postMessage("twicestr:2","*");"<p>2</p>"';
  await waitLoads(f, 2);
  await wait(150);
  L('jstwicestr', f.loads, (msgs.twicestr || []).join(','), f.contentDocument.body.innerHTML);
  f.remove();

  // 8. javascript: followed immediately by normal src=b.html: script does not run, b.html loads.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:parent.postMessage("thenurl:bad","*")';
  f.src = '/b.html';
  await waitLoads(f, 2);
  await wait(120);
  L('jsthenurl', f.loads, (msgs.thenurl || []).join(',') || 'none', f.contentDocument.body.textContent.trim());
  f.remove();

  // 9. Setting the exact same javascript: value again in the next task runs it a second time.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:parent.postMessage("same:s1","*")';
  await wait(120);
  f.src = f.src;
  await wait(120);
  L('same', f.loads, (msgs.same || []).join(','));
  f.remove();

  // 10. location.href, location.assign, and <a target> javascript: string replace frame document without growing history.
  hist0 = history.length;
  f = mkFrame('/a.html', function (el) { el.name = 'targetFrame'; });
  await waitLoads(f, 1);
  f.contentWindow.location.href = 'javascript:"<p>LOC</p>"';
  await waitLoads(f, 2);
  L('loc-href', f.loads, f.contentDocument.body.innerHTML, new URL(f.contentDocument.URL).pathname, history.length - hist0);
  f.contentWindow.location.assign('javascript:"<p>ASSIGN</p>"');
  await waitLoads(f, 3);
  L('loc-assign', f.loads, f.contentDocument.body.innerHTML, history.length - hist0);
  var a = document.createElement('a');
  a.target = 'targetFrame';
  a.href = 'javascript:"<p>LINK</p>"';
  document.body.append(a);
  a.click();
  await waitLoads(f, 4);
  L('loc-link', f.loads, f.contentDocument.body.innerHTML, history.length - hist0);
  a.remove();
  f.remove();

  // 11. Sandbox without allow-scripts does not execute javascript: URL.
  f = mkFrame('/a.html', function (el) { el.setAttribute('sandbox', 'allow-same-origin'); });
  await waitLoads(f, 1);
  f.src = 'javascript:"<p>NO</p>"';
  await wait(120);
  L('sand', f.loads, f.contentDocument.body.textContent.trim());
  f.remove();

  // 12. Setting javascript: then immediately removing and re-appending gives about:blank load and runs once.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:parent.postMessage("rm:ran","*")';
  f.remove();
  document.body.append(f);
  await waitLoads(f, 2);
  await wait(120);
  L('jsremove', f.loads, f.contentDocument.URL, (msgs.rm || []).join(','));
  f.remove();

  // 13. Lone surrogate becomes U+FFFD in the generated document.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:"<p>"+String.fromCharCode(0xD800)+"X</p>"';
  await waitLoads(f, 2);
  var txt = f.contentDocument.body.textContent;
  L('surrogate', txt.length, txt.charCodeAt(0).toString(16), txt.charAt(1));
  f.remove();

  // 14. CSP from the child document is inherited by the string document (not loosened).
  f = mkFrame('/csp.html');
  await waitLoads(f, 1);
  f.src = 'javascript:"<p>CSP</p><script>try{eval(\'1\');parent.postMessage(\'csp:ran\',\'*\')}catch(e){parent.postMessage(\'csp:blocked\',\'*\')}<\/script>"';
  await waitLoads(f, 2);
  await wait(120);
  L('csp-inherit', f.loads, f.contentDocument.body.querySelector('p').textContent, (msgs.csp || []).join(',') || 'none');
  f.remove();

  // 15. Cap of 64 queued javascript: tasks per iframe: first 64 run, overflow dropped.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  window.capCount = 0;
  for (var k = 0; k < 70; k++) {
    f.src = 'javascript:void(parent.capCount++)';
  }
  await wait(300);
  L('cap', window.capCount);
  f.remove();

  // 16. Reentrancy: script removes its own iframe while returning a string.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:frameElement.remove();"<p>GONE</p>"';
  await wait(120);
  L('reent-remove', f.loads, f.isConnected);

  // 17. Reentrancy: script changes frameElement.src to /b.html while returning a string.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:frameElement.src="/b.html";"<p>OLD</p>"';
  await waitLoads(f, 2);
  await wait(120);
  L('reent-src', f.loads, f.contentDocument.body.textContent.trim());
  f.remove();

  // 18. Reentrancy: script calls document.open()/write()/close() and returns string (or undefined).
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.src = 'javascript:document.open();document.write("<p>OPENED</p>");document.close();"<p>REPLACED</p>"';
  await waitLoads(f, 2);
  await wait(120);
  L('reent-open-str', f.loads, f.contentDocument.body.textContent.trim());
  f.src = 'javascript:document.open();document.write("<p>UNCLOSED</p>");"<p>OVER</p>"';
  await waitLoads(f, 3);
  await wait(120);
  L('reent-unclosed', f.loads, f.contentDocument.body.textContent.trim());
  f.remove();

  // 19. Reentrancy: location.href javascript: removes its own iframe while returning a string.
  f = mkFrame('/a.html');
  await waitLoads(f, 1);
  f.contentWindow.location.href = 'javascript:frameElement.remove();"<p>GONE2</p>"';
  await wait(120);
  L('reent-loc-remove', f.loads, f.isConnected);

  L('end');
})();
</script>
"""

# The document a javascript: string makes reports what it was made with: its URL and base, its origin, its referrer
# (compared with the replaced document's), what it can reach, and whether a picture by a relative URL loads.
INHERIT = r"""<!doctype html><head><base id=b href="/one/"><meta charset=utf-8></head><body><script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var wait = ms => new Promise(r => setTimeout(r, ms));
var seen = {}, frames_ = {};
onmessage = function (e) {
  var s = String(e.data), i = s.indexOf('|'), name = s.slice(0, i), text = s.slice(i + 1);
  var f = frames_[name];
  if (text.indexOf('ref=') === 0) text = 'ref=' + (f && f.prevRef !== null ? (text.slice(4) === f.prevRef) : '-');
  (seen[name] = seen[name] || []).push(text);
};
var REPORT = '<!doctype html><script>var say = function (x) { parent.postMessage(NAME + "|" + x, "*") };' +
  'document.addEventListener("securitypolicyviolation", function (e) { say("viol " + e.effectiveDirective) });' +
  'say("url=" + document.URL.replace(/^https?:\\/\\/[^\\/]+/, "").split(/[?#]/)[0]);' +
  'say("base=" + document.baseURI.replace(/^https?:\\/\\/[^\\/]+/, "").split(/[?#]/)[0]);' +
  'say("origin=" + (self.origin === "null" ? "null" : "tuple"));' +
  'say("ref=" + document.referrer);' +
  'say("reach=" + (function () { try { return parent.document ? "yes" : "no" } catch (e) { return e.name } })());' +
  'var sent = false, form = document.documentElement.appendChild(document.createElement("form"));' +
  'form.addEventListener("submit", function (e) { e.preventDefault(); sent = true });' +
  'form.requestSubmit(); say("forms=" + (sent ? "yes" : "no"));<\/script>' +
  '<img src="p.png" onload="say(\'img ok\')" onerror="say(\'img error\')">';
var report = name => 'javascript:' + encodeURIComponent(JSON.stringify(REPORT.replace('NAME', JSON.stringify(name))));
function mk(name, src, setup) {
  var f = document.createElement('iframe');
  f.loads = 0;
  f.prevRef = null;
  f.onload = function () { f.loads++; };
  if (setup) setup(f);
  if (src !== null) f.src = src;
  frames_[name] = f;
  document.body.append(f);
  return f;
}
async function until(test) {
  for (var waited = 0; waited < 3000 && !test(); waited += 25) await wait(25);
}
async function loaded(f, n) { await until(() => f.loads >= n); }
function note(f) { try { f.prevRef = f.contentDocument.referrer; } catch (e) { f.prevRef = null; } }
async function replace(name, f) {
  note(f);
  var before = f.loads;
  f.src = report(name);
  await loaded(f, before + 1);
  await wait(200);
}
function print(name) {
  L(name, (seen[name] || []).sort().join(' '));
}
(async function () {
  var f;
  // The initial about:blank one keeps the base it had when it was made, not the parent's later one.
  f = mk('blank', null); await loaded(f, 0); await wait(50);
  b.href = '/two/';
  await replace('blank', f); print('blank'); f.remove();
  b.href = '/one/';
  // srcdoc: the base at its making, through location.href.
  f = mk('srcdoc', null, el => el.setAttribute('srcdoc', '<p>D'));
  await loaded(f, 1); b.href = '/two/';
  note(f); f.contentWindow.location.href = report('srcdoc'); await loaded(f, 2); await wait(200); print('srcdoc'); f.remove();
  b.href = '/one/';
  // A fetched document's URL is its base; its own base element is not carried.
  f = mk('page', '/a.html'); await loaded(f, 1); await replace('page', f); print('page'); f.remove();
  f = mk('pagebase', '/base.html'); await loaded(f, 1); await replace('pagebase', f); print('pagebase'); f.remove();
  // A policy of the header and one of a meta element go on.
  f = mk('header-img', "/a.html?csp=" + encodeURIComponent("img-src 'none'")); await loaded(f, 1); await replace('header-img', f); print('header-img'); f.remove();
  f = mk('meta-img', '/meta.html'); await loaded(f, 1); await replace('meta-img', f); print('meta-img'); f.remove();
  // The sandbox of the header and of the attribute go on; an attribute taken away leaves it.
  f = mk('header-sandbox', "/a.html?csp=" + encodeURIComponent("sandbox allow-scripts allow-same-origin")); await loaded(f, 1);
  await replace('header-sandbox', f); print('header-sandbox'); f.remove();
  f = mk('attr-sandbox', '/a.html', el => el.setAttribute('sandbox', 'allow-scripts allow-same-origin')); await loaded(f, 1);
  f.removeAttribute('sandbox'); await replace('attr-sandbox', f); print('attr-sandbox'); f.remove();
  // An opaque document stays opaque when it replaces itself with a string.
  f = mk('opaque', "/self.html?csp=" + encodeURIComponent("sandbox allow-scripts") + "#" + encodeURIComponent(REPORT.replace('NAME', JSON.stringify('opaque'))));
  await loaded(f, 2); await wait(300); print('opaque'); f.remove();
  // A second string from the made document keeps what the first kept.
  f = mk('twice', "/a.html?csp=" + encodeURIComponent("img-src 'none'")); await loaded(f, 1);
  f.src = 'javascript:"<p>first</p>"'; await loaded(f, 2); await wait(100);
  await replace('twice', f); print('twice'); f.remove();
  // A frame inside the made document is under the same policy.
  f = mk('inner', "/a.html?csp=" + encodeURIComponent("img-src 'none'")); await loaded(f, 1);
  f.src = 'javascript:' + encodeURIComponent(JSON.stringify('<iframe srcdoc="<img src=p.png onload=top.postMessage(\'inner|ok\',\'*\') onerror=top.postMessage(\'inner|err\',\'*\')>"></iframe>'));
  await loaded(f, 2); await wait(300); print('inner'); f.remove();
  // A policy that only lets a nonce in does not let a javascript: URL in.
  f = mk('nonce', "/a.html?csp=" + encodeURIComponent("script-src 'nonce-a'")); await loaded(f, 1);
  f.src = 'javascript:"<p>NO</p>"'; await wait(300); L('nonce', f.loads, f.contentDocument.body.textContent.trim()); f.remove();
  // A location a script sets after src in the same task wins; src set after it wins back.
  for (var [name, go] of [['src-then-location', g => { g.src = '/a.html'; g.contentWindow.location = '/b.html'; }],
                         ['location-then-src', g => { g.contentWindow.location = '/b.html'; g.src = '/a.html'; }],
                         ['srcdoc-then-location', g => { g.setAttribute('srcdoc', 'D'); g.contentWindow.location = '/b.html'; }],
                         ['slow-src-then-location', g => { g.src = '/a.html?slow=0.3'; setTimeout(() => { g.contentWindow.location = '/b.html'; }, 50); }]]) {
    f = mk(name, '/c.html'); await loaded(f, 1);
    go(f); await wait(900);
    L(name, f.contentDocument.body.textContent.trim()); f.remove();
  }
  L('end');
})();
</script>
"""

PAGES = {
    "/index.html": ("text/html", INDEX, {}),
    "/inherit.html": ("text/html", INHERIT, {}),
    "/base.html": ("text/html", "<!doctype html><head><base href=\"/sub/\"></head><p>A</p>", {}),
    "/meta.html": ("text/html", "<!doctype html><head><meta http-equiv=Content-Security-Policy content=\"img-src 'none'\"></head><p>A</p>", {}),
    "/self.html": ("text/html", "<!doctype html><p>A</p><script>onload = function () { setTimeout(function () { location.href = 'javascript:' + encodeURIComponent(JSON.stringify(decodeURIComponent(location.hash.slice(1)))); }, 100); };</script>", {}),
    "/c.html": ("text/html", "<!doctype html><p>C</p>", {}),
    "/a.html": ("text/html", "<!doctype html><p>A</p>", {}),
    "/b.html": ("text/html", "<!doctype html><p>B</p>", {}),
    "/csp.html": ("text/html", "<!doctype html><p>C</p>",
                  {"Content-Security-Policy": "script-src 'unsafe-inline'"}),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(parsed.query)
        if "slow" in q:
            time.sleep(float(q["slow"][0]))
        path = parsed.path
        if path.endswith("/p.png"):
            data = PICTURE
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)
            return
        if path not in PAGES:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        ct, body, extra = PAGES[path]
        data = body.encode()
        self.send_response(200)
        self.send_header("Content-Type", ct + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        for k, v in extra.items():
            self.send_header(k, v)
        for v in q.get("csp", []):
            self.send_header("Content-Security-Policy", v)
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

cat > "$work/expected" <<EOF
CHK str 2 S /a.html text/html BackCompat true undefined 0 /a.html http://127.0.0.1:$port
CHK doctype 2 CSS1Compat STD
CHK empty 3 BackCompat 0 /a.html
CHK num 1 A
CHK undef 1 A
CHK obj 1 A
CHK throw 1 A
CHK init 1 about:blank BackCompat <p>I</p>
CHK slowjs 2 ran B
CHK slowjsstr 3 <p>A</p>|<p>STR</p>|<p>B</p> B
CHK jstwice 1 t1,t2
CHK jstwicestr 2 1 <p>1</p>
CHK jsthenurl 2 none B
CHK same 1 s1,s1
CHK loc-href 2 <p>LOC</p> /a.html 0
CHK loc-assign 3 <p>ASSIGN</p> 0
CHK loc-link 4 <p>LINK</p> 0
CHK sand 1 A
CHK jsremove 2 about:blank ran
CHK surrogate 2 fffd X
CHK csp-inherit 2 CSP blocked
CHK cap 64
CHK reent-remove 1 false
CHK reent-src 2 B
CHK reent-open-str 2 REPLACED
CHK reent-unclosed 3 OVER
CHK reent-loc-remove 1 false
CHK end
EOF

cat > "$work/inherit.expected" <<EOF
CHK blank base=/one/ forms=yes img ok origin=tuple reach=yes ref=true url=about:blank
CHK srcdoc base=/one/ forms=yes img ok origin=tuple reach=yes ref=true url=about:srcdoc
CHK page base=/a.html forms=yes img ok origin=tuple reach=yes ref=true url=/a.html
CHK pagebase base=/base.html forms=yes img ok origin=tuple reach=yes ref=true url=/base.html
CHK header-img base=/a.html forms=yes img error origin=tuple reach=yes ref=true url=/a.html viol img-src
CHK meta-img base=/meta.html forms=yes img error origin=tuple reach=yes ref=true url=/meta.html viol img-src
CHK header-sandbox base=/a.html forms=no img ok origin=tuple reach=yes ref=true url=/a.html
CHK attr-sandbox base=/a.html forms=no img ok origin=tuple reach=yes ref=true url=/a.html
CHK opaque base=/self.html forms=no img ok origin=null reach=SecurityError ref=- url=/self.html
CHK twice base=/a.html forms=yes img error origin=tuple reach=yes ref=true url=/a.html viol img-src
CHK inner err
CHK nonce 1 A
CHK src-then-location B
CHK location-then-src A
CHK srcdoc-then-location B
CHK slow-src-then-location B
CHK end
EOF

run() {
	mode=$1
	page=$2
	expected=$3
	shift 3
	timeout 60 "$browser" --run --async --settle-ms=20000 "$@" "http://127.0.0.1:$port/$page" > "$work/$mode.out" 2>&1
	grep '^CHK ' "$work/$mode.out" > "$work/$mode.lines"
	if cmp -s "$work/$expected" "$work/$mode.lines"; then
		echo "$mode: PASS"
	else
		echo "$mode: FAIL"
		diff "$work/$expected" "$work/$mode.lines"
		failed=1
	fi
}
run one-thread index.html expected
run threads index.html expected --threads
run inherit-one-thread inherit.html inherit.expected
run inherit-threads inherit.html inherit.expected --threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
