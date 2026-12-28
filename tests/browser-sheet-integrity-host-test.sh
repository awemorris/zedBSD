#!/bin/sh
# Checks the integrity attribute of <link rel="stylesheet"> on the Linux host:
# the metadata (the strongest algorithm alone counts, any of its digests is
# enough, none that is known and well formed lets the sheet be used), for links of the page, inserted ones and a frame's, from the
# page's origin, from another one with and without CORS, and after redirects;
# one URL linked with different metadata, a preload of the sheet, the rules the
# CSSOM reads, and data: and blob: sheets.  A sheet that does not match gives no rules and its link hears
# error.
# Last line: browser-sheet-integrity-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-sheet-integrity-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-sheet-integrity}
name=browser-sheet-integrity-host-test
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

# A sheet that gives the element of its name a width; one whose name has "big" in it is large enough to be parsed on another thread.
def text(name):
    body = '#%s { width: 77px }\n' % name
    if 'big' in name:
        body += '.a-class-of-a-large-sheet { color: red }\n' * 2000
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
            self.answer(200, 'text/css', text(path[3:-4]), extra)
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
function ok(n) { add(n, 'L'); }
function no(n) { add(n, 'E'); }
function look(d) {
  d.querySelectorAll('p').forEach(function (p) { if (d.defaultView.getComputedStyle(p).width === '77px') add(p.id, 'W'); });
}
onload = function () {
  setTimeout(function () {
    look(document);
    if (window[0]) look(window[0].document);
    console.log('RES ' + JSON.stringify(R));
  }, 600);
};
</script>
'''
FRAME = '<!DOCTYPE html><body><script>var ok = parent.ok, no = parent.no;</script>'

TAKEN, REFUSED = 'LW', 'E'

# One link as markup, with the element its sheet styles.
def tag(name, integrity, attributes='', url=None):
    mark = '' if integrity is None else ' integrity="%s"' % integrity
    return '<link rel="stylesheet" %s href="%s"%s onload="ok(\'%s\')" onerror="no(\'%s\')"><p id="%s"></p>\n' % (
        attributes, url or '/s/%s.css' % name, mark, name, name, name)

# The same made by the DOM.
def made(name, integrity, attributes='', url=None):
    return '''<p id="%s"></p><script>(function () { var s = document.createElement('link'); s.rel = 'stylesheet'; s.href = '%s'; s.integrity = '%s'; %s
s.onload = function () { ok('%s'); }; s.onerror = function () { no('%s'); }; document.body.appendChild(s); })();</script>
''' % (name, url or '/s/%s.css' % name, integrity, "s.crossOrigin = 'anonymous';" if attributes else '', name, name)

# Every place a sheet comes from, for one way of making it.
def places(want, kind, make, attributes=''):
    out = ''
    cors = (attributes + ' crossorigin').strip()
    for case, integrity, extra, url, result in [
            ('good', 1, attributes, None, TAKEN),
            ('bad', 0, attributes, None, REFUSED),
            ('big-good', 1, attributes, None, TAKEN),
            ('big-bad', 0, attributes, None, REFUSED),
            ('other-good', 1, attributes, OTHER + '/s/%s.css', REFUSED),
            ('other-unknown', 'md5-abcd', attributes, OTHER + '/s/%s.css', TAKEN),
            ('other-empty', '', attributes, OTHER + '/s/%s.css', TAKEN),
            ('cors-good', 1, cors, OTHER + '/s/%s.css?cors', TAKEN),
            ('cors-bad', 0, cors, OTHER + '/s/%s.css?cors', REFUSED),
            ('away-good', 1, attributes, '/away/%s.css', REFUSED),
            ('near-good', 1, attributes, '/near/%s.css', TAKEN)]:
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
        ('sha256', lambda b: digest('sha256', b), TAKEN),
        ('wrong', lambda b: BAD256, REFUSED),
        ('strong-wrong', lambda b: digest('sha256', b) + ' ' + BAD512, REFUSED),
        ('weak-wrong', lambda b: BAD256 + ' ' + digest('sha512', b), TAKEN),
        ('either', lambda b: BAD256 + ' ' + digest('sha256', b), TAKEN),
        ('unknown', lambda b: 'md5-abcd', TAKEN),
        ('empty', lambda b: '', TAKEN),
        # A token whose digest is not written as base64 is none at all, and does not set the strength either.
        ('digest-empty', lambda b: 'sha256-', TAKEN),
        ('digest-dots', lambda b: 'sha256-...', TAKEN),
        ('digest-none', lambda b: 'sha256', TAKEN),
        ('digest-marks', lambda b: 'sha256-!?x', TAKEN),
        ('upper-wrong', lambda b: 'SHA256-' + BAD256[7:], TAKEN),
        ('strong-unread-good', lambda b: 'sha512-! ' + digest('sha256', b), TAKEN),
        ('strong-unread-wrong', lambda b: 'sha512-! ' + BAD256, REFUSED),
        # An algorithm's name may have a dash, and a vertical tab separates tokens as other white space does.
        ('dash-good', lambda b: 'sha-256-' + digest('sha256', b)[7:], TAKEN),
        ('dash-wrong', lambda b: 'sha-256-' + BAD256[7:], REFUSED),
        ('dash-512-wrong', lambda b: 'sha-512-' + BAD512[7:], REFUSED),
        ('vertical-tab-wrong', lambda b: 'x\x0b' + BAD256, REFUSED)]:
    name = 'm-' + case
    want[name] = result
    page += tag(name, make(text(name)))
PAGES['/metadata'] = HEAD + page

# The CSSOM reads the sheet that the link took, fetched once.
want = WANT['/cssom'] = {'c-rules': 'L1W'}
PAGES['/cssom'] = HEAD + '<link rel="stylesheet" href="/s/c-rules.css" integrity="%s" onload="add(\'c-rules\', \'L\' + this.sheet.cssRules.length)" onerror="no(\'c-rules\')"><p id="c-rules"></p>\n' % digest('sha256', text('c-rules'))

# The ways a page's own link is made, and a frame's.
want = WANT['/linked'] = {}
PAGES['/linked'] = HEAD + places(want, 'linked', tag)
want = WANT['/inserted'] = {}
PAGES['/inserted'] = HEAD + places(want, 'inserted', made)
want = WANT['/frame'] = {}
PAGES['/inner'] = FRAME + places(want, 'flinked', tag) + places(want, 'finserted', made)
PAGES['/frame'] = HEAD + '<iframe src="/inner" width="400"></iframe>'

# One URL linked twice: each link has its own metadata.
def pair(name, first, second):
    second = tag(name, second)
    return tag(name, first) + second[:second.index('<p')]
good = lambda name: digest('sha256', text(name))
WANT['/twice'] = {'t-bad-good': 'EL' + 'W', 't-good-bad': 'LE' + 'W', 't-bad-none': 'EL' + 'W', 't-bad-bad': 'EE', 't-good-good': 'LL' + 'W',
                  't-preload-good': TAKEN, 't-preload-bad': REFUSED, 't-data-good': TAKEN, 't-data-bad': REFUSED, 't-blob-good': TAKEN, 't-blob-bad': REFUSED}
page = pair('t-bad-good', BAD256, good('t-bad-good')) + pair('t-good-bad', good('t-good-bad'), BAD256) + pair('t-bad-none', BAD256, None)
page += pair('t-bad-bad', BAD256, BAD256) + pair('t-good-good', good('t-good-good'), good('t-good-good'))
for name in ('t-preload-good', 't-preload-bad'):
    mark = good(name) if name.endswith('good') else BAD256
    page += '<link rel="preload" as="style" href="/s/%s.css" integrity="%s">' % (name, good(name)) + tag(name, mark)
for name in ('t-data-good', 't-data-bad'):
    mark = good(name) if name.endswith('good') else BAD256
    page += tag(name, mark, '', 'data:text/css;base64,' + base64.b64encode(text(name)).decode())
for name in ('t-blob-good', 't-blob-bad'):
    mark = good(name) if name.endswith('good') else BAD256
    page += made(name, mark, '', 'BLOB').replace("'BLOB'", "URL.createObjectURL(new Blob([%s], { type: 'text/css' }))" % json.dumps(text(name).decode()))
PAGES['/twice'] = HEAD + page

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
        wrong += ['%s fetched %d times' % (p, c) for p, c in hits.items() if c > 1 and p.startswith('/s/') and '/t-' not in p]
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
