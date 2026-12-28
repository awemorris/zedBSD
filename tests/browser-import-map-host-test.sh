#!/bin/sh
# Checks import maps (<script type="importmap">) on the Linux host: bare names,
# prefixes, relative addresses and scopes, the same answer for static imports,
# import(), inline and external modules and import.meta.resolve, the TypeError
# of a specifier a map cannot give, the errors of a text that is no map, the
# merge of two maps, a module before the map, external, inserted, framed and
# refused maps, integrity and HTMLScriptElement.supports('importmap').
# Last line: browser-import-map-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-import-map-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-import-map}
name=browser-import-map-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import base64, hashlib, http.server, subprocess, sys, threading

JS = 'text/javascript'

def who(tag):
    return (JS, ('export const who = "%s"; export const url = import.meta.url;' % tag).encode())

def integrity(body):
    return 'sha256-' + base64.b64encode(hashlib.sha256(body).digest()).decode()

FILES = {
    '/m/bare.js': who('bare'),
    '/m/pre/a.js': who('pre-a'),
    '/m/deep/a.js': who('deep-a'),
    '/m/exact.js': who('exact'),
    '/m/scoped.js': who('scoped'),
    '/m/inner.js': who('inner'),
    '/m/good.js': who('good'),
    '/m/bad.js': who('bad'),
    '/sc/user.js': (JS, b'import { who } from "bare"; export const got = who; export const at = import.meta.resolve("bare");'),
    '/sc/inner/user.js': (JS, b'import { who } from "bare"; export const got = who;'),
    '/other/user.js': (JS, b'import { who } from "bare"; export const got = who;'),
    '/sc/merge.js': (JS, b'import { who as x } from "x"; import { who as y } from "y"; res("scope-merge", [x, y].join());'),
    '/other/a.js': (JS, b'import { who } from "a"; res("scope-new", who);'),
}

# The helpers of the pages: a line of the result of each check.
HEAD = '''<!DOCTYPE html><meta charset="utf-8">
<script>
globalThis.L = [];
function res(name, value) { console.log('RES ' + name + '=' + value); }
function path(url) { return url.replace(location.origin, ''); }
function tried(name, specifier) {
  return import(specifier).then(function (ns) { res(name, ns.who); },
    function (e) { res(name, e.name + ' ' + e.message); });
}
window.addEventListener('error', function (e) {
  if (e.target === window) res('window', e.error && e.error.name);
});
</script>
'''

MAIN_MAP = '''<script type="importmap">
{ "imports": { "bare": "./m/bare.js", "pre/": "./m/pre/", "pre/deep/": "./m/deep/",
  "./m/remapped.js": "./m/bare.js", "esc/": "./m/pre/", "nostr": 5, "block": null,
  "exact": "/m/exact.js", "bad-prefix/": "./m/bare.js" },
  "scopes": { "./sc/": { "bare": "./m/scoped.js" }, "./sc/inner/": { "bare": "./m/inner.js" } },
  "unknown": 1 }
</script>
'''

PAGES = {}

# Every way of importing gives one answer.
PAGES['/main'] = HEAD + MAIN_MAP + '''<script type="module">
import { who as a } from "bare";
import { who as b } from "pre/a.js";
import { who as c } from "pre/deep/a.js";
import { who as d } from "./m/remapped.js";
import { who as e } from "exact";
import * as sc from "./sc/user.js";
import * as inner from "./sc/inner/user.js";
import * as other from "./other/user.js";
res('static', [a, b, c, d, e].join());
res('scoped', [sc.got, inner.got, other.got].join());
res('meta', [path(import.meta.resolve("bare")), path(import.meta.resolve("pre/deep/x.js")), path(sc.at)].join());
for (const [n, s] of [['dyn-bare', 'bare'], ['dyn-pre', 'pre/a.js'], ['dyn-deep', 'pre/deep/a.js'], ['dyn-url', '/m/remapped.js']])
  await tried(n, s);
await tried('nope', 'nope');
await tried('nostr', 'nostr');
await tried('block', 'block');
await tried('escape', 'esc/../../x.js');
await tried('badprefix', 'bad-prefix/x.js');
try { import.meta.resolve("nope"); res('meta-nope', 'resolved'); } catch (x) { res('meta-nope', x.name); }
</script>
<script type="module" src="/ext.js"></script>
<script>
tried('classic-bare', 'bare');
res('supports', [HTMLScriptElement.supports('importmap'), HTMLScriptElement.supports('module'), HTMLScriptElement.supports('speculationrules')].join());
</script>
'''

FILES['/ext.js'] = (JS, b'''import { who } from "pre/a.js";
res("ext-static", who);
res("ext-meta", path(import.meta.resolve("bare")));
import("pre/deep/a.js").then(function (ns) { res("ext-dyn", ns.who); });''')

# A text that is no map changes nothing and is reported; a module after it runs.
PAGES['/badjson'] = HEAD + '''<script type="importmap">{ "imports": </script>
<script type="module">res('after', 'ran'); await tried('bare', 'bare');</script>
'''
PAGES['/badarray'] = HEAD + '''<script type="importmap">[1]</script>
<script type="importmap">{ "imports": [] }</script>
<script type="importmap">{ "imports": { "bare": "/m/bare.js" }, "scopes": { "/": 1 } }</script>
<script type="module">res('after', 'ran'); await tried('bare', 'bare');</script>
'''

# Two maps add up, an older rule wins, and what was resolved stays.
PAGES['/two'] = HEAD + '''<script type="importmap">
{ "imports": { "a": "/m/bare.js" }, "scopes": { "/sc/": { "x": "/m/scoped.js" } } }
</script>
<script>tried('before', './m/exact.js');</script>
<script type="importmap">
{ "imports": { "a": "/m/exact.js", "b": "/m/deep/a.js", "./m/exact.js": "/m/good.js", "./m/": "/other/" },
  "scopes": { "/sc/": { "x": "/m/exact.js", "y": "/m/inner.js" }, "/other/": { "a": "/m/good.js" } } }
</script>
<script type="module">
await tried('a', 'a');
await tried('b', 'b');
await tried('same', './m/exact.js');
await tried('prefix-dropped', './m/bare.js');
</script>
<script>
import('/sc/merge.js');
import('/other/a.js');
</script>
'''

# A module before the map keeps what it resolved, and what it imports runs once; a later module has the map's.
PAGES['/before'] = HEAD + '''<script type="module" src="/x/one.js"></script>
<script type="module">import { who } from "/m/exact.js"; res('inline', who);</script>
<script type="importmap">
{ "imports": { "late": "/m/good.js", "/x/dep.js": "/m/bare.js", "/m/exact.js": "/m/bare.js" } }
</script>
<script type="module">
import { who } from "late";
import { who as dep } from "/x/dep.js";
import { who as exact } from "/m/exact.js";
res('later', [who, dep, exact, globalThis.runs].join());
</script>
'''
FILES['/x/one.js'] = (JS, b'import { who } from "./dep.js"; res("one", who);')
FILES['/x/dep.js'] = (JS, b'globalThis.runs = (globalThis.runs || 0) + 1; export const who = "dep";')

# An external map is not fetched; a map inserted by a script is in force; a frame's map is its own.
PAGES['/src'] = HEAD + '''<script type="importmap" src="/map.json" onerror="res('src', 'error')" onload="res('src', 'load')"></script>
<script type="module">await tried('from-file', 'fromfile');</script>
<script>
var s = document.createElement('script');
s.type = 'importmap';
s.textContent = '{ "imports": { "inserted": "/m/good.js" } }';
document.head.append(s);
tried('inserted', 'inserted');
</script>
'''
FILES['/map.json'] = ('application/importmap+json', b'{ "imports": { "fromfile": "/m/bare.js" } }')

PAGES['/frame'] = HEAD + '''<script type="importmap">{ "imports": { "parentonly": "/m/bare.js" } }</script>
<iframe src="/child"></iframe>
<script>
window.addEventListener('message', function (e) {
  res('child', e.data);
  tried('parent-framed', 'framed');
  tried('parent-own', 'parentonly');
});
</script>
'''
PAGES['/child'] = '''<!DOCTYPE html>
<script type="importmap">{ "imports": { "framed": "/m/bare.js" } }</script>
<script type="module">
var out = [];
await import("framed").then(function (ns) { out.push(ns.who); }, function (e) { out.push(e.name); });
await import("parentonly").then(function (ns) { out.push(ns.who); }, function (e) { out.push(e.name); });
parent.postMessage(out.join(), "*");
</script>
'''

# A policy that forbids inline scripts refuses an inline map too.
CSP_PAGE = '''<!DOCTYPE html><meta charset="utf-8">
<script type="importmap">{ "imports": { "x": "/m/bare.js" } }</script>
<script src="/csp.js"></script>
'''
PAGES['/csp-refused'] = CSP_PAGE
PAGES['/csp-allowed'] = CSP_PAGE
FILES['/csp.js'] = (JS, b'import("x").then(function (ns) { console.log("RES csp=" + ns.who); }, function (e) { console.log("RES csp=" + e.name); });')

# A map's integrity is checked for a module no element names, and for an element without an integrity attribute of its
# own (an empty one is one, and then the map is not asked).
def ran(tag):
    return (JS, ('res("ran", "%s");' % tag).encode())

FILES['/r/match.js'] = ran('match')
FILES['/r/differ.js'] = ran('differ')
FILES['/r/empty.js'] = ran('empty')

# A JSON module's integrity is the map's too, imported by import() or by a module's import declaration.
def data(tag):
    return ('application/json', ('{ "who": "%s" }' % tag).encode())

def uses(path):
    return (JS, ('import value from "%s" with { type: "json" };\nres("json-static", value.who);' % path).encode())

FILES['/j/good.json'] = data('json')
FILES['/j/bad.json'] = data('json')
FILES['/j/static-good.json'] = data('json')
FILES['/j/static-bad.json'] = data('json')
FILES['/r/uses-good.js'] = uses('/j/static-good.json')
FILES['/r/uses-bad.js'] = uses('/j/static-bad.json')

PAGES['/integrity'] = HEAD + '''<script type="importmap">
{ "integrity": { "/m/good.js": "%s", "/m/bad.js": "%s",
  "/r/match.js": "%s", "/r/differ.js": "%s", "/r/empty.js": "%s",
  "/j/good.json": "%s", "/j/bad.json": "%s", "/j/static-good.json": "%s", "/j/static-bad.json": "%s" } }
</script>
<script type="module">
await tried('good', '/m/good.js');
await import('/m/bad.js').then(function () { res('bad', 'loaded'); }, function (e) { res('bad', e.name); });
await import('/j/good.json', { with: { type: 'json' } }).then(function (ns) { res('json-good', ns.default.who); }, function (e) { res('json-good', e.name); });
await import('/j/bad.json', { with: { type: 'json' } }).then(function () { res('json-bad', 'loaded'); }, function (e) { res('json-bad', e.name); });
</script>
<script type="module" src="/r/uses-good.js" onload="res('uses-good', 'load')" onerror="res('uses-good', 'error')"></script>
<script type="module" src="/r/uses-bad.js" onload="res('uses-bad', 'load')" onerror="res('uses-bad', 'error')"></script>
<script type="module" src="/r/match.js" onload="res('match', 'load')" onerror="res('match', 'error')"></script>
<script type="module" src="/r/differ.js" onload="res('differ', 'load')" onerror="res('differ', 'error')"></script>
<script type="module" src="/r/empty.js" integrity="" onload="res('empty', 'load')" onerror="res('empty', 'error')"></script>
''' % (integrity(who('good')[1]), integrity(b'another text'),
       integrity(ran('match')[1]), integrity(b'another text'), integrity(b'another text'),
       integrity(data('json')[1]), integrity(b'another text'), integrity(data('json')[1]), integrity(b'another text'))

def failed(spec, why):
    return 'TypeError Failed to resolve module specifier "%s"%s' % (spec, why)

BLOCKED = ': the import map blocks it'

EXPECTED = {
    '/main': [
        'static=bare,pre-a,deep-a,bare,exact',
        'scoped=scoped,inner,bare',
        'meta=/m/bare.js,/m/deep/x.js,/m/scoped.js',
        'dyn-bare=bare', 'dyn-pre=pre-a', 'dyn-deep=deep-a', 'dyn-url=bare',
        'nope=' + failed('nope', ''),
        'nostr=' + failed('nostr', BLOCKED),
        'block=' + failed('block', BLOCKED),
        'escape=' + failed('esc/../../x.js', ": it would leave the import map's address"),
        'badprefix=' + failed('bad-prefix/x.js', BLOCKED),
        'meta-nope=TypeError',
        'ext-static=pre-a', 'ext-meta=/m/bare.js', 'ext-dyn=deep-a',
        'classic-bare=bare',
        'supports=true,true,false',
    ],
    '/badjson': ['window=SyntaxError', 'after=ran', 'bare=' + failed('bare', '')],
    '/badarray': ['window=TypeError', 'window=TypeError', 'window=TypeError', 'after=ran', 'bare=' + failed('bare', '')],
    '/two': ['before=exact', 'a=bare', 'b=deep-a', 'same=exact', 'prefix-dropped=bare', 'scope-merge=scoped,inner', 'scope-new=good'],
    '/before': ['one=dep', 'inline=exact', 'later=good,dep,exact,1'],
    '/src': ['src=error', 'from-file=' + failed('fromfile', ''), 'inserted=good'],
    '/frame': ['child=bare,TypeError', 'parent-framed=' + failed('framed', ''), 'parent-own=bare'],
    '/csp-refused': ['csp=TypeError'],
    '/csp-allowed': ['csp=bare'],
    '/integrity': ['good=good', 'bad=TypeError', 'ran=match', 'match=load', 'differ=error', 'ran=empty', 'empty=load',
        'json-good=json', 'json-bad=TypeError', 'json-static=json', 'uses-good=load', 'uses-bad=error'],
}

CSP = {'/csp-refused': "script-src 'self'", '/csp-allowed': "script-src 'self' 'unsafe-inline'"}

REQUESTS = []

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        REQUESTS.append(p)
        if p in PAGES:
            code, ct, body = 200, 'text/html', PAGES[p].encode()
        elif p in FILES:
            code, (ct, body) = 200, FILES[p]
        else:
            code, ct, body = 404, 'text/plain', b''
        self.send_response(code)
        self.send_header('Content-Type', ct)
        self.send_header('Cache-Control', 'no-store')
        if p in CSP:
            self.send_header('Content-Security-Policy', CSP[p])
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

class Server(http.server.ThreadingHTTPServer):
    # The browser closes a connection when its run ends.
    def handle_error(self, request, address):
        if not isinstance(sys.exc_info()[1], ConnectionError):
            super().handle_error(request, address)

srv = Server(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
bad = 0
for page, wanted in EXPECTED.items():
    r = subprocess.run(
        [sys.argv[1], '--run', '--async', '--settle-ms=6000', 'http://127.0.0.1:%d%s' % (srv.server_port, page)],
        capture_output=True, text=True, errors='replace', timeout=60
    )
    out = r.stdout + r.stderr
    got = []
    for line in out.splitlines():
        at = line.find('RES ')
        if at >= 0:
            got.append(line[at + 4:])
    if r.returncode != 0 or sorted(got) != sorted(wanted):
        bad += 1
        print('PAGE %s status %d' % (page, r.returncode))
        print('missing: %r' % sorted(set(wanted) - set(got)))
        print('extra: %r' % sorted(set(got) - set(wanted)))
        print(out)
    else:
        print('PASS %s' % page)
if '/map.json' in REQUESTS:
    bad += 1
    print('the external map was fetched')
sys.exit(1 if bad else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
