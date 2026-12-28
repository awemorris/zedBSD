#!/bin/sh
# Checks the integrity attribute of scripts on the Linux host: the
# metadata (the strongest algorithm alone counts, any of its digests is
# enough, none that is known and well formed lets the script run; module
# scripts read it the same way), for classic scripts that block the
# parser, async, deferred, inserted, written, SVG and a frame's ones, small and
# large, from the page's origin, from another one with and without CORS, and
# after redirects, and that the attribute counts as it was when the script was
# prepared.  A script that does not match does not run and its element hears
# error.
# Last line: browser-script-integrity-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-script-integrity-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-script-integrity}
name=browser-script-integrity-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import base64, hashlib, http.server, json, subprocess, sys, threading, time

browser = sys.argv[1]
hits = {}
PAGES = {}
WANT = {}

def digest(name, body):
    return name + '-' + base64.b64encode(hashlib.new(name, body).digest()).decode()

BAD256 = 'sha256-' + base64.b64encode(bytes(32)).decode()
BAD512 = 'sha512-' + base64.b64encode(bytes(64)).decode()

# A script that says it ran; one whose name has "big" in it is large enough to be parsed on another thread.
def text(name):
    body = "ran('%s');\n" % name
    if 'big' in name:
        body += '// a line of a large script\n' * 2000
    return body.encode()

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def answer(self, status, kind, body, extra=()):
        self.send_response(status)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        for key, value in extra:
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)
    def do_GET(self):
        path, _, query = self.path.partition('?')
        hits[path] = hits.get(path, 0) + 1
        if query == 'slow':
            time.sleep(0.2)
        extra = [('Access-Control-Allow-Origin', '*')] if query == 'cors' else []
        if path.startswith('/away/'):
            self.answer(302, 'text/plain', b'', [('Location', OTHER + '/s/' + path[6:])])
        elif path.startswith('/near/'):
            self.answer(302, 'text/plain', b'', [('Location', '/s/' + path[6:])])
        elif path.startswith('/s/'):
            self.answer(200, 'text/javascript', text(path[3:-3]), extra)
        elif path in PAGES:
            self.answer(200, 'text/html; charset=utf-8', PAGES[path].encode())
        else:
            self.answer(404, 'text/plain', b'')

class Server(http.server.ThreadingHTTPServer):
    # A client that closes early is no error of the test.
    def handle_error(self, request, client_address):
        pass

servers = [Server(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
HOME, OTHER = ['http://127.0.0.1:%d' % s.server_address[1] for s in servers]

HEAD = '''<!DOCTYPE html><meta charset="utf-8"><body><script>
var R = {};
function add(n, t) { R[n] = (R[n] || '') + t; }
function ran(n) { add(n, 'R'); }
function ok(n) { add(n, 'L'); }
function no(n) { add(n, 'E'); }
onload = function () { setTimeout(function () { console.log('RES ' + JSON.stringify(R)); }, 600); };
</script>
'''
FRAME = '<!DOCTYPE html><body><script>var ran = parent.ran, ok = parent.ok, no = parent.no;</script>'

RUNS, REFUSED = 'RL', 'E'

# One script as markup.
def tag(name, integrity, attributes='', url=None, attribute='src'):
    mark = '' if integrity is None else ' integrity="%s"' % integrity
    return '<script %s %s="%s"%s onload="ok(\'%s\')" onerror="no(\'%s\')"></script>\n' % (
        attributes, attribute, url or '/s/%s.js' % name, mark, name, name)

# The same made by the DOM, by document.write, and as an SVG script.
def made(name, integrity, attributes='', url=None):
    return '''<script>(function () { var s = document.createElement('script'); s.src = '%s'; s.integrity = '%s'; %s
s.onload = function () { ok('%s'); }; s.onerror = function () { no('%s'); }; document.body.appendChild(s); })();</script>
''' % (url or '/s/%s.js' % name, integrity, "s.crossOrigin = 'anonymous';" if attributes else '', name, name)

def written(name, integrity, attributes='', url=None):
    return '<script>document.write(%s);</script>\n' % json.dumps(tag(name, integrity, attributes, url)).replace('</', '<\\/')

def svg(name, integrity, attributes='', url=None):
    return '<svg>%s</svg>' % tag(name, integrity, attributes, url, 'href')

# Every place a script comes from, for one way of making it.
def places(want, kind, make, attributes=''):
    out = ''
    cors = (attributes + ' crossorigin').strip()
    for case, integrity, extra, url, result in [
            ('good', 1, attributes, None, RUNS),
            ('bad', 0, attributes, None, REFUSED),
            ('big-good', 1, attributes, None, RUNS),
            ('big-bad', 0, attributes, None, REFUSED),
            ('other-good', 1, attributes, OTHER + '/s/%s.js', REFUSED),
            ('other-unknown', 'md5-abcd', attributes, OTHER + '/s/%s.js', RUNS),
            ('other-empty', '', attributes, OTHER + '/s/%s.js', RUNS),
            ('cors-good', 1, cors, OTHER + '/s/%s.js?cors', RUNS),
            ('cors-bad', 0, cors, OTHER + '/s/%s.js?cors', REFUSED),
            ('away-good', 1, attributes, '/away/%s.js', REFUSED),
            ('near-good', 1, attributes, '/near/%s.js', RUNS)]:
        name = kind + '-' + case
        if integrity == 1:
            integrity = digest('sha384', text(name))
        elif integrity == 0:
            integrity = BAD256
        want[name] = result
        out += make(name, integrity, extra, url and url % name)
    return out

# The metadata.
want = WANT['/metadata'] = {}
page = ''
for case, make, result in [
        ('sha256', lambda b: digest('sha256', b), RUNS),
        ('sha384', lambda b: digest('sha384', b), RUNS),
        ('sha512', lambda b: digest('sha512', b), RUNS),
        ('wrong', lambda b: BAD256, REFUSED),
        ('strong-wrong', lambda b: digest('sha256', b) + ' ' + BAD512, REFUSED),
        ('weak-wrong', lambda b: BAD256 + ' ' + digest('sha512', b), RUNS),
        ('either', lambda b: BAD256 + ' ' + digest('sha256', b), RUNS),
        ('option', lambda b: digest('sha384', b) + '?x', RUNS),
        ('urlsafe', lambda b: digest('sha512', b).replace('+', '-').replace('/', '_'), RUNS),
        ('unpadded', lambda b: digest('sha256', b).rstrip('='), RUNS),
        ('spaces', lambda b: ' \n ' + digest('sha256', b) + ' \t', RUNS),
        ('unknown', lambda b: 'md5-abcd', RUNS),
        ('word', lambda b: 'hello', RUNS),
        ('empty', lambda b: '', RUNS),
        # A token whose digest is not written as base64 is none at all, and does not set the strength either.
        ('digest-empty', lambda b: 'sha256-', RUNS),
        ('digest-dots', lambda b: 'sha256-...', RUNS),
        ('digest-none', lambda b: 'sha256', RUNS),
        ('digest-marks', lambda b: 'sha256-!?x', RUNS),
        ('upper-wrong', lambda b: 'SHA256-' + BAD256[7:], RUNS),
        ('strong-unread-good', lambda b: 'sha512-! ' + digest('sha256', b), RUNS),
        ('strong-unread-wrong', lambda b: 'sha512-! ' + BAD256, REFUSED),
        # An algorithm's name may have a dash, and a vertical tab separates tokens as other white space does.
        ('dash-good', lambda b: 'sha-256-' + digest('sha256', b)[7:], RUNS),
        ('dash-wrong', lambda b: 'sha-256-' + BAD256[7:], REFUSED),
        ('dash-512-wrong', lambda b: 'sha-512-' + BAD512[7:], REFUSED),
        ('vertical-tab-wrong', lambda b: 'x\x0b' + BAD256, REFUSED)]:
    name = 'm-' + case
    want[name] = result
    page += tag(name, make(text(name)))

# A module script reads the metadata the same way.
for case, integrity, result in [
        ('digest-dots', 'sha256-...', RUNS),
        ('strong-unread-wrong', 'sha512-! ' + BAD256, REFUSED)]:
    name = 'module-' + case
    want[name] = result
    page += tag(name, integrity, 'type="module"')
PAGES['/metadata'] = HEAD + page

# The ways a page's own script is made.
for path, kind, make, attributes in [
        ('/blocking', 'blocking', tag, ''),
        ('/async', 'async', tag, 'async'),
        ('/defer', 'defer', tag, 'defer'),
        ('/inserted', 'inserted', made, ''),
        ('/written', 'written', written, '')]:
    want = WANT[path] = {}
    PAGES[path] = HEAD + places(want, kind, make, attributes)
want = WANT['/svg'] = {'svg-good': RUNS, 'svg-bad': REFUSED}
PAGES['/svg'] = HEAD + svg('svg-good', digest('sha256', text('svg-good'))) + svg('svg-bad', BAD256)

# A frame's own document, and one a script writes.
want = WANT['/frame'] = {}
PAGES['/inner'] = FRAME + places(want, 'fblocking', tag) + places(want, 'fasync', tag, 'async') + places(want, 'fdefer', tag, 'defer') + places(want, 'finserted', made)
PAGES['/frame'] = HEAD + '<iframe src="/inner"></iframe>'
want = WANT['/framewritten'] = {}
inner = FRAME + places(want, 'wblocking', tag) + places(want, 'wdefer', tag, 'defer')
PAGES['/framewritten'] = HEAD + '''<iframe id="f"></iframe><script>
var d = f.contentDocument; d.open(); d.write(%s); d.close();</script>''' % json.dumps(inner).replace('</', '<\\/')

# The attribute as it was when the script was prepared; one URL named with and without it; a preload of the script.
WANT['/changed'] = {'c-kept': RUNS, 'c-removed': REFUSED, 'c-defer-removed': REFUSED, 'c-defer-added': RUNS,
                    'c-twice': REFUSED + RUNS, 'c-preload-bad': REFUSED, 'c-preload-good': RUNS}
PAGES['/changed'] = HEAD + '''<link rel="preload" as="script" href="/s/c-preload-bad.js"><link rel="preload" as="script" href="/s/c-preload-good.js"><script>
function put(name, first, then) {
  var s = document.createElement('script');
  s.src = '/s/' + name + '.js?slow'; s.integrity = first;
  s.onload = function () { ok(name); }; s.onerror = function () { no(name); };
  document.body.appendChild(s);
  if (then === null) s.removeAttribute('integrity'); else s.integrity = then;
}
put('c-kept', '%s', '%s'); put('c-removed', '%s', null);
</script>''' % (digest('sha256', text('c-kept')), BAD256, BAD256) + (
    tag('c-defer-removed', BAD256, 'defer id="r"') + '<script>document.getElementById("r").removeAttribute("integrity");</script>' +
    tag('c-defer-added', None, 'defer id="a"') + '<script>document.getElementById("a").integrity = "%s";</script>' % BAD256 +
    tag('c-twice', BAD256) + tag('c-twice', None) +
    tag('c-preload-bad', BAD256, 'defer') + tag('c-preload-good', digest('sha256', text('c-preload-good')), 'defer'))

failed = 0
for mode, extra in [('sync', []), ('async', ['--async']), ('threads', ['--threads'])]:
    for path in WANT:
        # A view that reads every page at once loads no frame from the web.
        if path == '/frame' and mode == 'sync':
            continue
        hits.clear()
        run = subprocess.run([browser, '--run', '--settle-ms=8000'] + extra + [HOME + path], capture_output=True, text=True, errors='replace', timeout=60)
        got = None
        for line in (run.stdout + '\n' + run.stderr).splitlines():
            at = line.find('RES {')
            if at >= 0:
                got = json.JSONDecoder().raw_decode(line[at + 4:])[0]
        if got is None:
            print('FAIL %s %s: no result (exit %d)' % (mode, path, run.returncode))
            failed += 1
            continue
        wrong = ['%s=%s want %s' % (n, got.get(n), WANT[path][n]) for n in WANT[path] if got.get(n) != WANT[path][n]]
        # Nothing is fetched again for its integrity.
        wrong += ['%s fetched %d times' % (p, c) for p, c in hits.items() if c > 1 and p.startswith('/s/') and 'twice' not in p]
        failed += len(wrong)
        print('%s %s %s: %d of %d%s' % ('FAIL' if wrong else 'PASS', mode, path, len(WANT[path]) - len(wrong), len(WANT[path]), ''.join('\n    ' + w for w in wrong)))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
