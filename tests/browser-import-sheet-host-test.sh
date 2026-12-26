#!/bin/sh
# Checks the sheets of @import rules in the CSSOM (rule.styleSheet): which the
# document may read, the object each rule gives, parentStyleSheet, ownerRule and
# media, edits reaching the page's styles (nested, shadow tree and frame sheets),
# which @import rules count after other rules (the same before and after an edit),
# and the serialization and media writes of @import rules.  It serves its sheets from two ports
# of 127.0.0.1, which are two origins.
# Last line: browser-import-sheet-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-import-sheet-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-import-sheet}
name=browser-import-sheet-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/driver.py" <<'PY'
import collections
import os
import subprocess
import sys
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

browser, work = sys.argv[1], sys.argv[2]
counts = collections.Counter()
ports = {}

SHEETS = {
    '/p.css': '.p{color:rgb(1,2,3)} .q{color:rgb(4,5,6)}',
    '/n1.css': '@import "n2.css"; .n1{color:red}',
    '/n2.css': '.n2{color:red}',
    '/m1.css': '@import "m2.css"; .m1{color:red}',
    '/m2.css': '@import "m3.css"; .m2{color:red}',
    '/m3.css': '.m3{color:red}',
    '/cyc.css': '@import "cyc.css"; .c{color:red}',
    '/cycA.css': '@import "cycB.css"; .c{color:red}',
    '/cycB.css': '@import "cycA.css"; .c{color:red}',
    '/xn.css': '@import "@A@/p.css"; .xn{color:red}',
    '/xp.css': '@import "p.css?xp"; .xp{color:red}',
    '/st1.css': '.a{color:rgb(10,0,0)}',
    '/st2.css': '@import "st3.css"; .c{color:rgb(30,0,0)}',
    '/st3.css': '.d{color:rgb(40,0,0)}',
    '/st4.css': '.e{color:rgb(50,0,0)}',
    '/st5.css': '.f{color:rgb(60,0,0)}',
    '/lay.css': '.g{color:rgb(70,0,0)}',
    '/st7.css': '.j{color:rgb(90,0,0)}',
    '/o1.css': '.h{color:rgb(81,0,0)}',
    '/o2.css': '.h{color:rgb(82,0,0)}',
    '/own.css': '.i{color:rgb(91,0,0)}',
    '/gone.css': '.k{color:rgb(100,0,0)}',
    '/removed.css': '.r{color:red}',
    '/shadow.css': '.s{color:rgb(110,0,0)}',
    '/frame.css': '@import "frame-child.css"; .y{color:red}',
    '/frame-child.css': '.x{color:rgb(120,0,0)}',
    '/sand.css': '.sa{color:red}',
    '/d1/r.css': '@import "in.css"; .ra{background-image:url("pic.png?q")} .rb{background-image:url("")}',
    '/d2/r.css': '@import "in.css"; .ra{background-image:url("pic.png?q")} .rb{background-image:url("")}',
    '/d1/in.css': '.in{color:rgb(121,0,0)}',
    '/d2/in.css': '.in{color:rgb(122,0,0)}',
    '/d3/r.css': '@import "in.css"; .rc{background-image:url("pic.png")}',
    '/d3/in.css': '.ic{color:rgb(123,0,0)}',
}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, code, kind, body, headers=()):
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        for key, value in headers:
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        split = urllib.parse.urlsplit(self.path)
        query = dict(urllib.parse.parse_qsl(split.query, keep_blank_values=True))
        port = self.server.server_address[1]
        counts[(port, self.path)] += 1
        headers = [('Cache-Control', 'no-store')]
        if 'cors' in query:
            headers.append(('Access-Control-Allow-Origin', '*'))
        if split.path == '/redir':
            headers.append(('Location', query['to']))
            self.reply(302, 'text/plain', b'', headers)
            return
        if split.path.endswith('.html'):
            with open(os.path.join(work, split.path[1:]), encoding='utf-8') as page:
                text = page.read()
            text = text.replace('@A@', ports['A']).replace('@B@', ports['B'])
            self.reply(200, 'text/html', text.encode(), headers)
        elif split.path == '/ord.css':
            # A sheet that colours the class its query names, to tell which @import rules count.
            self.reply(200, 'text/css', ('.%s{color:rgb(0,128,0)}' % query['c']).encode(), headers)
        elif split.path in SHEETS:
            body = SHEETS[split.path].replace('@A@', ports['A']).replace('@B@', ports['B']).encode()
            self.reply(200, query.get('type', 'text/css'), body, headers)
        else:
            self.reply(404, 'text/css', b'.z{color:red}', headers)


servers = []
for key in ('A', 'B'):
    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    server.daemon_threads = True
    servers.append(server)
    ports[key] = 'http://127.0.0.1:%d' % server.server_address[1]
    threading.Thread(target=server.serve_forever, daemon=True).start()
port_a = servers[0].server_address[1]
port_b = servers[1].server_address[1]

# Shared by every page: chk(name, got, want), t(f) (the value or the exception's name), and done().
COMMON = r'''
var out = [];
function chk(name, got, want) { console.log('CHK ' + name + (got === want ? ' OK' : ' FAIL got=' + JSON.stringify(got) + ' want=' + JSON.stringify(want))); }
function t(f) { try { var v = f(); return v === null ? 'null' : typeof v === 'undefined' ? 'undefined' : String(v); } catch (e) { return '!' + e.name; } }
function done() { console.log('DONE'); }
var A = '@A@', B = '@B@';
function color(cls, root) {
  var host = (root || document), e = host.querySelector('.' + cls);
  if (!e) { e = host.createElement ? host.createElement('div') : document.createElement('div'); e.className = cls; (host.body || host).appendChild(e); }
  return (e.ownerDocument.defaultView || window).getComputedStyle(e).color;
}
'''


def run(page, body, settle='1500'):
    with open(os.path.join(work, page), 'w', encoding='utf-8') as handle:
        handle.write('<!doctype html><meta charset=utf-8><script>' + COMMON + '</script>\n' + body)
    result = subprocess.run([browser, '--run', '--settle-ms=' + settle, ports['A'] + '/' + page],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    text = result.stdout.decode('utf-8', 'replace')
    with open(os.path.join(work, page + '.out'), 'w', encoding='utf-8') as handle:
        handle.write(text)
    lines = [line for line in text.splitlines() if line.startswith('CHK ')]
    bad = [line for line in lines if not line.endswith(' OK')]
    finished = any(line == 'DONE' for line in text.splitlines())
    return lines, bad, finished, result.returncode


failed = 0


def verdict(page, result, minimum):
    global failed
    lines, bad, finished, code = result
    if code == 0 and finished and not bad and len(lines) >= minimum:
        print('PASS %s (%d checks)' % (page, len(lines)))
        return
    failed = 1
    print('FAIL %s (run=%d done=%s checks=%d of %d)' % (page, code, finished, len(lines), minimum))
    for line in bad[:30]:
        print('  ' + line)


def fetched(page, port, path, want):
    global failed
    got = counts[(port, path)]
    if got != want:
        failed = 1
        print('FAIL %s: GET %s count %d, want %d' % (page, path, got, want))


# 1. The values of each kind of @import of a <style> element.
run_1 = run('t1.html', r'''
<style id=s>
@import "p.css";
@import "@B@/p.css?plain";
@import "@B@/p.css?cors";
@import "/redir?to=@B@/p.css?r1";
@import "@B@/redir?to=@A@/p.css?r2";
@import "/redir?to=/p.css%3Fr3";
@import "data:text/css,.d{color:red}";
@import "nope.css";
@import "@B@/nope.css";
@import "p.css?type=text/plain";
@import "p.css?A" supports(display:nosuch);
@import "p.css" print;
@import url("p.css?frag#frag") layer(a.b) supports(display:grid) screen and (min-width:1px);
@import "p.css?last";
@import "n1.css";
@import "cyc.css";
@import "cycA.css";
@import "";
@import "http://[bad/";
@import "p.css" layer;
.own{color:red}
@import "p.css?late";
</style>
<script>
var S = document.getElementById('s').sheet;
chk('parse count', String(S.cssRules.length), '21');
onload = function () {
  var R = S.cssRules, i, r, c;
  chk('count', String(R.length), '21');
  chk('late dropped', String(R[20].cssText.indexOf('.own') === 0), 'true');
  // [index, href, rules or the exception]
  var table = [
    [0, A + '/p.css', '2'],
    [1, B + '/p.css?plain', '!SecurityError'],
    [2, B + '/p.css?cors', '!SecurityError'],
    [3, A + '/redir?to=' + B + '/p.css?r1', '!SecurityError'],
    [4, B + '/redir?to=' + A + '/p.css?r2', '!SecurityError'],
    [5, A + '/redir?to=/p.css%3Fr3', '2'],
    [6, 'data:text/css,.d{color:red}', '1'],
    [7, A + '/nope.css', '0'],
    [8, B + '/nope.css', '!SecurityError'],
    [9, A + '/p.css?type=text/plain', null],
    [11, A + '/p.css', '2'],
    [12, A + '/p.css?frag', '2'],
    [13, A + '/p.css?last', '2']
  ];
  table.forEach(function (row) {
    var r = R[row[0]], c = r.styleSheet, n = 'row' + row[0];
    chk(n + ' sheet', String(c instanceof CSSStyleSheet), 'true');
    chk(n + ' href', c.href, row[1]);
    if (row[2] !== null) chk(n + ' rules', t(function () { return c.cssRules.length; }), row[2]);
    chk(n + ' title', t(function () { return c.title; }), 'null');
    chk(n + ' type', c.type, 'text/css');
    chk(n + ' disabled', String(c.disabled), 'false');
    chk(n + ' owner', t(function () { return c.ownerNode; }), 'null');
    chk(n + ' parent', String(c.parentStyleSheet === S), 'true');
    chk(n + ' ownerRule', String(c.ownerRule === r), 'true');
    chk(n + ' same', String(c === r.styleSheet), 'true');
    chk(n + ' media same', String(c.media === r.media), 'true');
  });
  chk('supports false', t(function () { return R[10].styleSheet; }), 'null');
  chk('supports text', R[10].supportsText, 'display:nosuch');
  chk('empty url', t(function () { return R[17].styleSheet; }), 'null');
  chk('bad url', t(function () { return R[18].styleSheet; }), 'null');
  chk('layer anon', String(R[19].layerName), '');
  chk('media print', R[11].media.mediaText, 'print');
  chk('media full', R[12].media.mediaText, 'screen and (min-width: 1px)');
  chk('layer', R[12].layerName, 'a.b');
  chk('supports', R[12].supportsText, 'display:grid');
  chk('href raw', R[12].href, 'p.css?frag#frag');
  chk('no layer', String(R[0].layerName), 'null');
  chk('no supports', String(R[0].supportsText), 'null');
  chk('two rules', String(R[0].styleSheet !== R[11].styleSheet), 'true');
  var n1 = R[14].styleSheet, nn = n1.cssRules[0].styleSheet;
  chk('nested', String(nn.cssRules.length), '1');
  chk('nested parent', String(nn.parentStyleSheet === n1), 'true');
  chk('nested ownerRule', String(nn.ownerRule === n1.cssRules[0]), 'true');
  chk('self cycle', t(function () { return R[15].styleSheet.cssRules[0].styleSheet; }), 'null');
  var cb = R[16].styleSheet.cssRules[0].styleSheet;
  chk('cycle B', String(cb instanceof CSSStyleSheet), 'true');
  chk('cycle back', t(function () { return cb.cssRules[0].styleSheet; }), 'null');
  chk('list', String(document.styleSheets.length), '1');
  done();
};
</script>
''', '2000')
verdict('t1.html', run_1, 165)
for path, want in (('/p.css', 1), ('/p.css?frag', 1), ('/p.css?last', 1), ('/nope.css', 1), ('/p.css?A', 0), ('/p.css?late', 0), ('/p.css?r3', 1),
                   ('/p.css?type=text/plain', 1), ('/n1.css', 1), ('/n2.css', 1), ('/cyc.css', 1), ('/cycA.css', 1), ('/cycB.css', 1)):
    fetched('t1.html', port_a, path, want)

# 2 and 3. A sheet the document may not read refuses every way in, also with the page's own built-ins replaced and fake rules.
DIRTY = r'''
<style id=s>
@import "@B@/p.css?d1";
@import "@B@/p.css?cors&d2";
@import "/redir?to=@B@/p.css?d3";
@import "@B@/redir?to=@A@/p.css?d4";
@import "@B@/nope.css?d5";
@import "p.css?ok";
</style>
<script>
var S = document.getElementById('s').sheet;
onload = function () {
  var callIt = Function.prototype.call;
  var getter = function (name) { return Object.getOwnPropertyDescriptor(CSSStyleSheet.prototype, name).get; };
  var saved = { rules: callIt.bind(getter('cssRules')), old: callIt.bind(getter('rules')),
    insert: callIt.bind(CSSStyleSheet.prototype.insertRule), remove: callIt.bind(CSSStyleSheet.prototype.deleteRule) };
  TAMPER
  var R = S.cssRules, i, c, ok;
  function refused(name, c) {
    chk(name + ' cssRules', t(function () { return saved.rules(c).length; }), '!SecurityError');
    chk(name + ' rules', t(function () { return saved.old(c).length; }), '!SecurityError');
    chk(name + ' insert', t(function () { return saved.insert(c, 'a{}'); }), '!SecurityError');
    chk(name + ' delete', t(function () { return saved.remove(c, 0); }), '!SecurityError');
    chk(name + ' own cssRules', t(function () { return c.cssRules; }), '!SecurityError');
  }
  for (i = 0; i < 5; i++) {
    c = R[i].styleSheet;
    chk('got' + i, String(c instanceof CSSStyleSheet), 'true');
    refused('row' + i, c);
  }
  var clean = R[5].styleSheet;
  chk('clean', String(clean.cssRules.length), '2');
  var dirty = R[0].styleSheet;
  var fake = Object.create(CSSImportRule.prototype);
  fake._sheet = dirty;
  fake._id = 1;
  fake._prelude = '"p.css"';
  chk('fake dirty styleSheet', t(function () { return fake.styleSheet; }), '!SecurityError');
  chk('fake dirty media', String(t(function () { fake.media.mediaText = 'print'; return 'written'; }) MEDIA), 'true');
  chk('moved rule', t(function () { var r = R[5]; r._sheet = dirty; return r.styleSheet; }), '!SecurityError');
  fake._sheet = {};
  chk('fake object', t(function () { return fake.styleSheet; }), '!TypeError');
  var f2 = Object.create(CSSImportRule.prototype);
  f2._sheet = S;
  f2._id = 999;
  f2._prelude = '"p.css"';
  chk('fake id', t(function () { return f2.styleSheet; }), 'null');
  done();
};
</script>
'''
TAMPERED = r'''
  var realReflect = Reflect, define = Object.defineProperty;
  WeakMap.prototype.get = function () { return undefined; };
  WeakMap.prototype.set = function () { return this; };
  WeakMap.prototype.has = function () { return true; };
  Map.prototype.get = function () { return undefined; };
  Map.prototype.set = function () { return this; };
  define(CSSStyleSheet.prototype, 'ownerRule', { get: function () { return null; }, configurable: true });
  define(CSSStyleSheet.prototype, 'media', { get: function () { return null; }, configurable: true });
  define(CSSRule.prototype, 'parentStyleSheet', { get: function () { return S; }, configurable: true });
  define(CSSImportRule.prototype, 'href', { get: function () { return 'p.css?ok'; }, configurable: true });
  realReflect.apply = function () { return []; };
  realReflect.get = function () { return undefined; };
  Function.prototype.apply = function () { return []; };
  Function.prototype.call = function () { return []; };
  Object.getOwnPropertyDescriptor = function () { return undefined; };
'''
# Untouched built-ins make the write the engine refuses; replaced ones may stop the list before it, but nothing is written.
run_2 = run('t2.html', DIRTY.replace('TAMPER', '').replace('MEDIA', "=== '!SecurityError'"), '2000')
verdict('t2.html', run_2, 33)
run_3 = run('t3.html', DIRTY.replace('TAMPER', TAMPERED).replace('MEDIA', "!== 'written'"), '2000')
verdict('t3.html', run_3, 33)

# 4 and 5. Separate objects for separate rules, links with and without crossorigin, nesting and cycles.
run_4 = run('t4.html', r'''
<style id=s>@import "p.css?s1"; @import "p.css?s1";</style>
<link id=l1 rel=stylesheet href="n1.css">
<link id=l2 rel=stylesheet href="n1.css">
<link id=lp rel=stylesheet href="p.css?s1">
<link id=lx rel=stylesheet href="@B@/xn.css">
<link id=lxc rel=stylesheet crossorigin href="@B@/xn.css?cors">
<link id=lxp rel=stylesheet crossorigin href="@B@/xp.css?cors">
<link id=lm rel=stylesheet href="m1.css">
<link id=lc rel=stylesheet href="cycA.css">
<style id=gc>@import "p.css?gc";</style>
<link id=lb rel=stylesheet href="m1.css?b">
<script>
function sheet(id) { return document.getElementById(id).sheet; }
onload = function () {
  var S = document.getElementById('s').sheet, a = S.cssRules[0].styleSheet, b = S.cssRules[1].styleSheet;
  chk('two rules', String(a !== b), 'true');
  a.insertRule('.added{}', 0);
  chk('a edited', String(a.cssRules.length), '3');
  chk('b kept', String(b.cssRules.length), '2');
  chk('a same', String(a === S.cssRules[0].styleSheet), 'true');
  chk('link p kept', String(sheet('lp').cssRules.length), '2');
  var c1 = sheet('l1').cssRules[0].styleSheet, c2 = sheet('l2').cssRules[0].styleSheet;
  chk('two links', String(c1 !== c2), 'true');
  c1.deleteRule(0);
  chk('one edited', String(c1.cssRules.length), '0');
  chk('other kept', String(c2.cssRules.length), '1');
  chk('dirty link', t(function () { return sheet('lx').cssRules; }), '!SecurityError');
  var cx = sheet('lxc').cssRules[0].styleSheet;
  chk('cors link child', String(cx.cssRules.length), '2');
  chk('cors link child href', cx.href, A + '/p.css');
  var cp = sheet('lxp').cssRules[0].styleSheet;
  chk('cors link other child', t(function () { return cp.cssRules; }), '!SecurityError');
  chk('cors link other href', cp.href, B + '/p.css?xp');
  var m2 = sheet('lm').cssRules[0].styleSheet, m3 = m2.cssRules[0].styleSheet;
  chk('third level', String(m3.cssRules.length), '1');
  chk('third parent', String(m3.parentStyleSheet === m2 && m2.parentStyleSheet === sheet('lm')), 'true');
  var cb = sheet('lc').cssRules[0].styleSheet;
  chk('link cycle', t(function () { return cb.cssRules[0].styleSheet; }), 'null');
  // A child only its parent holds lives through collections with its edits.
  var P = document.getElementById('gc').sheet, keep = [], i;
  for (i = 0; i < 2000; i++) keep.push({ n: i });
  (function () { P.cssRules[0].styleSheet.insertRule('.kept{}', 0); })();
  for (i = 0; i < 20000; i++) keep.push([i, 'x' + i]);
  chk('kept through collections', String(P.cssRules[0].styleSheet.cssRules.length), '3');
  // The same for a link's child made after its parent grew old.
  var L = sheet('lb');
  function churn() { var j, a; for (j = 0; j < 100000; j++) a = [j, { n: j }]; return a; }
  chk('old parent rules', String(L.cssRules.length), '2');
  churn();
  (function () { L.cssRules[0].styleSheet.insertRule('.barrier{}', L.cssRules[0].styleSheet.cssRules.length); })();
  churn();
  chk('child of an old parent', String(L.cssRules[0].styleSheet.cssRules.length), '3');
  done();
};
</script>
''', '2000')
verdict('t4.html', run_4, 19)

# 6 and 7. Edits of imported sheets change the page's styles; a deleted rule's sheet no longer does.
run_6 = run('t6.html', r'''
<style id=s>
@import "st1.css";
@import "st2.css";
@import "st4.css";
@import "st5.css";
@import "lay.css" layer(x);
@import "st6.css" supports(display:nosuch);
@import "st7.css";
@import "o1.css";
@import "o2.css";
@import "own.css";
@import "gone.css";
.g{color:rgb(71,0,0)}
.i{color:rgb(92,0,0)}
</style>
<div class=a></div><div class=b></div><div class=c></div><div class=d></div><div class=e></div><div class=f></div>
<div class=g></div><div class=h></div><div class=i></div><div class=j></div><div class=k></div>
<style id=rm>@import "removed.css";</style>
<script>
onload = function () {
  var S = document.getElementById('s').sheet, R = S.cssRules;
  var c1 = R[0].styleSheet, c2 = R[1].styleSheet, c4 = R[2].styleSheet, c5 = R[3].styleSheet, lay = R[4].styleSheet, c7 = R[6].styleSheet;
  var o1 = R[7].styleSheet, o2 = R[8].styleSheet, own = R[9].styleSheet, gone = R[10].styleSheet, goneRule = R[10];
  chk('before a', color('a'), 'rgb(10, 0, 0)');
  c1.insertRule('.a{color:rgb(11,0,0)}', 1);
  chk('insert', color('a'), 'rgb(11, 0, 0)');
  c1.deleteRule(1);
  chk('delete', color('a'), 'rgb(10, 0, 0)');
  c1.cssRules[0].style.color = 'rgb(12,0,0)';
  chk('style write', color('a'), 'rgb(12, 0, 0)');
  var grand = c2.cssRules[0].styleSheet;
  chk('before d', color('d'), 'rgb(40, 0, 0)');
  grand.insertRule('.d{color:rgb(41,0,0)}', 1);
  chk('grandchild', color('d'), 'rgb(41, 0, 0)');
  c4.disabled = true;
  chk('disabled', color('e'), 'rgb(0, 0, 0)');
  chk('disabled get', String(c4.disabled), 'true');
  c4.disabled = false;
  chk('enabled', color('e'), 'rgb(50, 0, 0)');
  var r5 = R[3];
  r5.media = 'print';
  chk('media write', color('f'), 'rgb(0, 0, 0)');
  chk('media text', r5.media.mediaText, 'print');
  chk('media css', r5.cssText, '@import url("st5.css") print;');
  chk('media same sheet', String(r5.styleSheet === c5 && c5.media === r5.media), 'true');
  r5.media.mediaText = 'screen';
  chk('media back', color('f'), 'rgb(60, 0, 0)');
  c5.media.appendMedium('print');
  chk('media through sheet', r5.media.mediaText, 'screen, print');
  lay.insertRule('.g{color:rgb(72,0,0)}', 1);
  chk('layered loses', color('g'), 'rgb(71, 0, 0)');
  lay.insertRule('.b{color:rgb(73,0,0)}', 2);
  chk('layered new', color('b'), 'rgb(73, 0, 0)');
  c7.insertRule('.j{color:rgb(93,0,0)}', 1);
  chk('after false supports', color('j'), 'rgb(93, 0, 0)');
  o1.insertRule('.h{color:rgb(83,0,0)}', 1);
  chk('later import wins', color('h'), 'rgb(82, 0, 0)');
  o2.deleteRule(0);
  chk('earlier shows', color('h'), 'rgb(83, 0, 0)');
  own.insertRule('.i{color:rgb(94,0,0)}', 1);
  chk('own wins', color('i'), 'rgb(92, 0, 0)');
  S.insertRule('.a{color:rgb(13,0,0)}', S.cssRules.length);
  chk('parent edit', color('a'), 'rgb(13, 0, 0)');
  c7.insertRule('.j{color:rgb(95,0,0)}', 2);
  chk('child after parent edit', color('j'), 'rgb(95, 0, 0)');
  chk('gone before', color('k'), 'rgb(100, 0, 0)');
  S.deleteRule(10);
  chk('deleted unlinks', String(gone.parentStyleSheet), 'null');
  chk('deleted ownerRule', String(gone.ownerRule === goneRule), 'true');
  chk('deleted same sheet', String(goneRule.styleSheet === gone), 'true');
  chk('deleted readable', String(gone.cssRules.length), '1');
  chk('deleted style', color('k'), 'rgb(0, 0, 0)');
  gone.insertRule('.k{color:rgb(101,0,0)}', 1);
  chk('deleted edit', color('k'), 'rgb(0, 0, 0)');
  var rm = document.getElementById('rm'), P = rm.sheet, rc = P.cssRules[0].styleSheet;
  rm.remove();
  chk('removed parent', String(rc.parentStyleSheet === P), 'true');
  done();
};
</script>
''', '2000')
verdict('t6.html', run_6, 31)

# 8 and 9. A shadow tree's sheet, a same-origin frame's link, and a sandboxed frame's own origin.
run_8 = run('t8.html', r'''
<div id=host></div>
<iframe id=f srcdoc='<link rel=stylesheet href="frame.css"><div class=x></div>'></iframe>
<iframe id=sb sandbox="allow-scripts" srcdoc='<link rel=stylesheet href="sand.css"><style>@import "sand.css?i";</style>
<script>
function t(f) { try { var v = f(); return v === null ? "null" : String(v); } catch (e) { return "!" + e.name; } }
onload = function () {
  var c = document.querySelector("style").sheet.cssRules[0].styleSheet;
  parent.postMessage({ child: t(function () { return c.cssRules.length; }), link: t(function () { return document.querySelector("link").sheet.cssRules.length; }) }, "*");
};
</script>'></iframe>
<script>
var root = document.getElementById('host').attachShadow({ mode: 'open' });
root.innerHTML = '<style>@import "shadow.css";</style><div class=s></div>';
var sandbox = null;
addEventListener('message', function (e) { sandbox = e.data; });
onload = function () {
  setTimeout(function () {
    var S = root.querySelector('style').sheet, c = S.cssRules[0].styleSheet;
    var box = root.querySelector('.s');
    chk('shadow before', getComputedStyle(box).color, 'rgb(110, 0, 0)');
    c.insertRule('.s{color:rgb(111,0,0)}', 1);
    chk('shadow edit', getComputedStyle(box).color, 'rgb(111, 0, 0)');
    var doc = document.getElementById('f').contentDocument, L = doc.querySelector('link').sheet, child = L.cssRules[0].styleSheet;
    chk('frame child', String(child.cssRules.length), '1');
    chk('frame child parent', String(child.parentStyleSheet === L), 'true');
    var x = doc.querySelector('.x'), view = doc.defaultView;
    chk('frame before', view.getComputedStyle(x).color, 'rgb(120, 0, 0)');
    child.insertRule('.x{color:rgb(121,0,0)}', 1);
    chk('frame edit', view.getComputedStyle(x).color, 'rgb(121, 0, 0)');
    chk('sandbox child', String(sandbox && sandbox.child), '!SecurityError');
    chk('sandbox link', String(sandbox && sandbox.link), '!SecurityError');
    done();
  }, 500);
};
</script>
''', '3000')
verdict('t8.html', run_8, 8)

# An @import after another rule counts only after the rules that do not end its place, before and after an edit.
ORDER = [
    ('page', '@page{margin:1cm}', False),
    ('counter', '@counter-style c1{system:cyclic;symbols:"a"}', False),
    ('features', '@font-feature-values F{}', False),
    ('palette', '@font-palette-values --f{}', False),
    ('transition', '@view-transition{navigation:auto}', False),
    ('unknown', '@foo{}', True),
    ('namespace', '@namespace svg url(x);', True),
    ('badstatement', '@import "ord.css?c=first0"; @layer 1bad;', True),
    ('badblock', '@layer 1bad{.k{}}', True),
    ('statement', '@import "ord.css?c=first1"; @layer a, b;', False),
    ('earlystatement', '@layer a.b;', True),
    ('block', '@layer a{}', False),
    ('anonymous', '@layer {}', False),
    ('badscope', '@scope (::before){.k{}}', True),
    ('scope', '@scope (.k){.k{}}', False),
    ('badlimit', '@scope (.k) to (::after){.k{}}', True),
    ('badcontainer', '@container 1bad{.k{}}', True),
    ('container', '@container (min-width: 1px){.k{}}', False),
]
sheets = ''.join('<style id=%s>%s @import "ord.css?c=%s";</style>\n' % (name, before, name) for name, before, _ in ORDER)
names = ', '.join("['%s', '%s']" % (name, 'rgb(0, 128, 0)' if counts_ else 'rgb(0, 0, 0)') for name, _, counts_ in ORDER)
run_5 = run('t5.html', sheets + r'''<script>
onload = function () {
  var rows = [NAMES];
  rows.forEach(function (row) { chk(row[0] + ' before', color(row[0]), row[1]); });
  rows.forEach(function (row) { var S = document.getElementById(row[0]).sheet; S.insertRule('.zz{color:red}', S.cssRules.length); });
  rows.forEach(function (row) { chk(row[0] + ' after edit', color(row[0]), row[1]); });
  done();
};
</script>
'''.replace('NAMES', names), '2000')
verdict('t5.html', run_5, 2 * len(ORDER))

# A media write that would read as a layer or supports() of the rule matches nothing.
run_7 = run('t7.html', r'''
<style id=s>@import "ord.css?c=mw";</style>
<script>
onload = function () {
  var R = document.getElementById('s').sheet.cssRules, r = R[0];
  function written(name, value, media, col) {
    r.media.mediaText = value;
    chk(name + ' css', r.cssText, '@import url("ord.css?c=mw")' + (media ? ' ' + media : '') + ';');
    chk(name + ' layer', String(r.layerName), 'null');
    chk(name + ' supports', String(r.supportsText), 'null');
    chk(name + ' color', color('mw'), col);
  }
  chk('before', color('mw'), 'rgb(0, 128, 0)');
  written('layer', 'layer', 'not all', 'rgb(0, 0, 0)');
  written('layer block', 'LAYER(q) screen', 'not all', 'rgb(0, 0, 0)');
  written('supports', 'supports(display:grid)', 'not all', 'rgb(0, 0, 0)');
  written('screen', 'screen', 'screen', 'rgb(0, 128, 0)');
  r.media.mediaText = 'layered';
  chk('layered', r.media.mediaText, 'layered');
  chk('layered layer', String(r.layerName), 'null');
  done();
};
</script>
''', '2000')
verdict('t7.html', run_7, 19)

# 10. The serialization of @import rules.
run_10 = run('t10.html', r'''
<style id=s>
@import url("p.css?w");
@import url("p.css?w") screen;
@import url("p.css?w") all;
@import url("data:text/css,") supports((display: flex) or (display: block));
@import url('quote"quote');
@import "data:text/css," layer(foo);
@import "data:text/css," layer screen;
@import "data:text/css," layer() screen, print;
@import "data:text/css," layer(foo bar) supports((display: grid)) screen;
@import "data:text/css," supports((font-family: layer));
@import url(  p.css?u  ) screen ;
@import "p\2e css?e";
</style>
<script>
onload = function () {
  var R = document.getElementById('s').sheet.cssRules;
  chk('0', R[0].cssText, '@import url("p.css?w");');
  chk('1', R[1].cssText, '@import url("p.css?w") screen;');
  chk('2', R[2].cssText, '@import url("p.css?w") all;');
  chk('3', R[3].cssText, '@import url("data:text/css,") supports((display: flex) or (display: block));');
  chk('3 text', R[3].supportsText, '(display: flex) or (display: block)');
  chk('4', R[4].cssText, '@import url("quote\\"quote");');
  chk('4 href', R[4].href, 'quote"quote');
  chk('5', R[5].cssText, '@import url("data:text/css,") layer(foo);');
  chk('5 name', R[5].layerName, 'foo');
  chk('6 name', R[6].layerName, '');
  chk('6 media', R[6].media.mediaText, 'screen');
  chk('7 name', String(R[7].layerName), 'null');
  chk('7', R[7].cssText, '@import url("data:text/css,") not all, print;');
  chk('8', R[8].cssText, '@import url("data:text/css,") not all;');
  chk('9 name', String(R[9].layerName), 'null');
  chk('9', R[9].cssText, '@import url("data:text/css,") supports((font-family: layer));');
  chk('10', R[10].cssText, '@import url("p.css?u") screen;');
  chk('11 href', R[11].href, 'p.css?e');
  chk('media list', String(R[1].media instanceof MediaList && R[1].media.length === 1), 'true');
  chk('instanceof', String(R[0] instanceof CSSImportRule && R[0] instanceof CSSRule), 'true');
  chk('type', String(R[0].type), '3');
  R[1].media = 'print';
  chk('forwarded', R[1].media.mediaText, 'print');
  done();
};
</script>
''', '2000')
verdict('t10.html', run_10, 22)

# 11. A redirected sheet's URLs and imports are against where the redirect ended, in the styles and the CSSOM, edited or not.
run_11 = run('t11.html', r'''
<link id=l rel=stylesheet href="/redir?to=/d1/r.css">
<style id=s>@import "@B@/redir?to=@B@/d3/r.css"; @import "/redir?to=/d3/r.css";</style>
<body><script>
function image(cls) { var e = document.createElement('div'); e.className = cls; document.body.appendChild(e); return getComputedStyle(e).backgroundImage; }
onload = function () {
  var L = document.getElementById('l').sheet, I = document.getElementById('s').sheet.cssRules[1].styleSheet, late;
  chk('link import', color('in'), 'rgb(121, 0, 0)');
  chk('link url', image('ra'), 'url("' + A + '/d1/pic.png?q")');
  chk('import import', color('ic'), 'rgb(123, 0, 0)');
  chk('import url', image('rc'), 'url("' + A + '/d3/pic.png")');
  chk('href', L.href, A + '/redir?to=/d1/r.css');
  chk('nested href', t(function () { return L.cssRules[0].styleSheet.href; }), A + '/d1/in.css');
  chk('nested rules', t(function () { return L.cssRules[0].styleSheet.cssRules[0].cssText; }), '.in { color: rgb(121, 0, 0); }');
  chk('nested of import', t(function () { return I.cssRules[0].styleSheet.cssRules.length; }), '1');
  L.insertRule('.new{background-image:url("new.png")}', L.cssRules.length);
  chk('inserted url', image('new'), 'url("' + A + '/d1/new.png")');
  chk('after an edit', color('in'), 'rgb(121, 0, 0)');
  I.insertRule('.newer{background-image:url("newer.png")}', I.cssRules.length);
  chk('inserted into an import', image('newer'), 'url("' + A + '/d3/newer.png")');
  chk('after its edit', color('ic'), 'rgb(123, 0, 0)');

  // The same text from another place is not taken for it.
  late = document.createElement('link');
  late.rel = 'stylesheet';
  late.href = '/redir?to=/d2/r.css';
  late.onload = function () {
    setTimeout(function () {
      chk('same text import', color('in'), 'rgb(122, 0, 0)');
      chk('same text url', image('ra'), 'url("' + A + '/d2/pic.png?q")');
      done();
    }, 200);
  };
  document.head.appendChild(late);
};
</script>
''', '2500')
verdict('t11.html', run_11, 14)
fetched('t11.html', port_a, '/in.css', 0)
fetched('t11.html', port_b, '/d3/in.css', 1)

sys.exit(failed)
PY

/usr/bin/python3 -I "$work/driver.py" "$browser" "$work"
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
