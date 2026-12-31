#!/bin/sh
# Checks that import() gives its promise at once, fetches the module and what
# it imports side by side, and runs it later as a task of its own: the rest of
# the calling script, its microtasks, the next script, DOMContentLoaded and
# load go first.  Workers run it at the call; a call made while a module of the
# worker is being evaluated runs as a task of its own, so the caller's rest and
# its microtasks go first there too.
# One line per case; last line: browser-import-async-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-import-async-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-import-async-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-import-async.XXXXXX") || exit 1
	trap 'rm -rf "$work"' EXIT
fi

cat > "$work/run.py" <<'PY'
import http.server, os, subprocess, sys, threading, time

H = '<!DOCTYPE html><meta charset="utf-8"><script>function s(x){console.log("IM "+x+" "+document.readyState)}\n'
LOG = "addEventListener('load',()=>s('load'));"
ORDER = ("document.addEventListener('DOMContentLoaded',()=>s('dcl'));s('before');"
         "import('./slow.js').then(m=>s('then '+m.v));s('after');Promise.resolve().then(()=>s('micro'))</script>"
         "<script>s('second')</script>")
P = {
    '/order': H + LOG + ORDER,
    '/slow.js': "s('eval');export const v=42;",
    '/dep': H + LOG + "import('./d1.js').then(m=>s('then '+m.v))</script>",
    '/d1.js': "export {v} from './slow.js?d';",
    '/slow.js?d': "s('eval');export const v=7;",
    '/tick': H + LOG + "var n=0;addEventListener('load',()=>setInterval(()=>n++,20));import('./t1.js').then(m=>s('then '+m.v))</script>",
    '/t1.js': "export {v} from './slow.js?t';",
    '/slow.js?t': "s('eval '+(n>=5));export const v=7;",
    '/many': H + LOG + "Promise.all(Array.from({length:100},(_,i)=>import('./m'+i+'.js'))).then(()=>s('many'))</script>",
    '/same': H + "var a;import('./slow.js').then(m=>{a=m;s('one '+m.v)});import('./slow.js').then(m=>s('two '+m.v+' '+(a===m)))</script>",
    '/again': H + LOG + "import('./q.js').then(m=>{s('first');import('./q.js').then(n=>s('cached '+(m===n)));s('sync');Promise.resolve().then(()=>s('micro'))})</script>",
    '/q.js': 'export default 1',
    '/syntax': H + "import('./bad.js').catch(e=>s('one '+e.name));import('./bad.js').catch(e=>s('two '+e.name));import('x').catch(e=>s('bare '+e.name))</script>",
    '/bad.js': 'let 1=;',
    '/throw': H + "import('./throw.js').catch(e=>s('one '+e));import('./throw.js').catch(e=>s('two '+e))</script>",
    '/throw.js': "throw 'mine'",
    '/miss': H + "import('./no.js').catch(e=>{s('one '+e.name);return import('./no.js')}).catch(e=>s('again '+e.name));import('./no.js').catch(e=>s('two '+e.name))</script>",
    '/jsn': H + "import('./j.json',{with:{type:'json'}}).then(m=>s('json '+m.default.a))</script>",
    '/j.json': '{"a":5}',
    '/then': H + "import('./then.js').then(m=>s('thenable '+m))</script>",
    '/then.js': "export function then(f){f('mine')}",
    '/base': H + "import('./base.js').then(m=>s(m.v));var b=document.createElement('base');b.href='/other/';document.head.appendChild(b)</script>",
    '/base.js': "export const v='here'",
    '/other/base.js': "export const v='there'",
    '/frame': H + LOG + "</script><iframe id=f src=/inner></iframe>",
    '/inner': "<script>import('./slow.js?f').then(m=>parent.s('frame '+m.v))</script>",
    '/slow.js?f': "parent.s('eval');export const v=3;",
    '/gone': H + LOG + "</script><iframe id=f src=/inner2></iframe><script>f.onload=()=>{setTimeout(()=>{f.remove();s('removed');setTimeout(()=>s('end'),500)},50)}</script>",
    '/inner2': "<script>import('./slow.js?g').then(m=>parent.s('BAD'))</script>",
    '/slow.js?g': "parent.s('BADEVAL');export const v=3;",
    '/nav': H + "import('./slow.js').then(()=>s('BAD'));location.href='/next'</script>",
    '/next': H + LOG + "</script>",
    # A worker's own script comes from a blob: URL, so its import() names the module by the server's address.
    '/worker': H + "var src=\"postMessage('before');import('\"+location.origin+\"/slow2.js').then(m=>postMessage('then '+m.v));postMessage('after');Promise.resolve().then(()=>postMessage('micro'))\";var w=new Worker(URL.createObjectURL(new Blob([src],{type:'text/javascript'})),{type:location.hash.slice(1)||'classic'});w.onmessage=e=>s(e.data)</script>",
    '/slow2.js': "postMessage('eval');export const v=9;",
}

# A policy that names where scripts come from, and no nonce: the modules it allows are fetched side by side all the same.
P['/policy'] = P['/many']
P['/refused'] = H + LOG + ("addEventListener('securitypolicyviolation',e=>s('told '+e.blockedURI.replace(location.origin,'')));"
                          "import('./ok/a.js').catch(e=>s('no '+e.name))</script>")
P['/ok/a.js'] = "import '../other.js'"
P['/other.js'] = "s('BAD')"
CSP = {'/policy': "script-src 'self' 'unsafe-inline'", '/refused': "script-src 'unsafe-inline' http://127.0.0.1:%d/ok/"}

lock = threading.Lock()
st = {}

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *a):
        pass

    def do_GET(self):
        p = self.path
        many = p.startswith('/m') and p[2:3].isdigit()
        with lock:
            st['n'][p] = st['n'].get(p, 0) + 1
            if many:
                st['in'] += 1
                st['max'] = max(st['max'], st['in'])
                st['start'].append(time.monotonic())
        if p.startswith('/slow') or p in ('/no.js', '/bad.js'):
            time.sleep(.3)
        body = P.get(p)
        if body is None and many:
            time.sleep(.02)
            body = 'export default 1'
        if many:
            with lock:
                st['in'] -= 1
                st['end'].append(time.monotonic())
        kind = 'application/json' if p.endswith('json') else 'text/javascript' if '.js' in p else 'text/html'
        code = 200 if body is not None else 404
        data = (body or '').encode()
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Cache-Control', 'no-store')
        if p in CSP:
            self.send_header('Content-Security-Policy', CSP[p].replace('%d', str(server.server_port)))
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
# A page that leaves or ends drops requests still being answered, which is not a failure.
server.handle_error = lambda request, address: None
threading.Thread(target=server.serve_forever, daemon=True).start()
browser = sys.argv[1]
MODES = (('mt', ['--threads']), ('as', ['--threads', '--async']))
STATES = {'loading': 'L', 'interactive': 'I', 'complete': 'C'}

def run(path, extra, env=None):
    st.clear()
    st.update(n={}, max=0, start=[], end=[])
    st['in'] = 0
    cmd = [browser, '--run', '--settle-ms=1500'] + extra + ['http://127.0.0.1:%d%s' % (server.server_port, path)]
    try:
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, env=env)
    except subprocess.TimeoutExpired:
        return -1, [], 'timeout'
    out = r.stdout.decode('utf-8', 'replace')
    lines = []
    for line in out.splitlines():
        if line.startswith('IM '):
            text, _, state = line[3:].rpartition(' ')
            lines.append((text, STATES.get(state, state)))
    return r.returncode, lines, out

def full(lines):
    return ['%s %s' % (text, state) for text, state in lines]

def names(lines):
    return [text for text, state in lines]

bad = 0

def report(label, failures):
    global bad
    if failures:
        bad += 1
        print('FAIL ' + label)
        for failure in failures:
            print('  ' + failure)
    else:
        print('PASS ' + label)

def check(label, path, want, view=full, requests=(), modes=MODES):
    failures = []
    for mode, extra in modes:
        rc, lines, out = run(path, extra)
        got = view(lines)
        if rc != 0 or got != want:
            failures.append('%s %s: rc %d got %s want %s' % (mode, path, rc, got, want))
        for url, count in requests:
            if st['n'].get(url, 0) != count:
                failures.append('%s %s: %s asked %d times, want %d' % (mode, path, url, st['n'].get(url, 0), count))
    return failures

report('T1', check('T1', '/order', ['before L', 'after L', 'micro L', 'second L', 'dcl I', 'load C', 'eval C', 'then 42 C']))
report('T2', check('T2', '/dep', ['load C', 'eval C', 'then 7 C']))
report('T3', check('T3', '/tick', ['load C', 'eval true C', 'then 7 C']))

for label, path in (('T4', '/many'), ('T14', '/policy')):
    failures = []
    for mode, extra in MODES:
        rc, lines, out = run(path, extra)
        span = max(st['end']) - min(st['start']) if st['end'] else -1.0
        if rc != 0 or names(lines) != ['load', 'many']:
            failures.append('%s: rc %d got %s' % (mode, rc, names(lines)))
        if st['max'] < 4 or span < 0 or span >= 1.5:
            failures.append('%s: %d at once over %.2f s' % (mode, st['max'], span))
    report(label, failures)

# A module the policy refuses is never asked for, and is told of once.
report('T15', check('T15', '/refused', ['load', 'no TypeError', 'told /other.js'], names, [('/ok/a.js', 1), ('/other.js', 0)]))

report('T5', check('T5', '/same', ['eval', 'one 42', 'two 42 true'], names, [('/slow.js', 1)]))
report('T6', check('T6', '/again', ['first', 'sync', 'micro', 'cached true'],
                   lambda lines: [t for t in names(lines) if t != 'load']))

failures = check('T7', '/syntax', ['bare TypeError', 'one SyntaxError', 'two SyntaxError'], names, [('/bad.js', 1)])
for mode, extra in MODES:
    rc, lines, out = run('/syntax', extra)
    if full(lines)[:1] != ['bare TypeError L']:
        failures.append('%s: bare was not first and loading: %s' % (mode, full(lines)))
failures += check('T7', '/throw', ['one mine', 'two mine'], names, [('/throw.js', 1)])
failures += check('T7', '/miss', ['one TypeError', 'two TypeError', 'again TypeError'], names, [('/no.js', 2)])
report('T7', failures)

report('T8', check('T8', '/jsn', ['json 5'], names) + check('T8', '/then', ['thenable mine'], names))
report('T9', check('T9', '/base', ['here'], names, [('/other/base.js', 0)]))

failures = check('T10', '/frame', ['load C', 'eval C', 'frame 3 C'])
for mode, extra in MODES:
    rc, lines, out = run('/gone', extra)
    if rc != 0 or 'removed' not in names(lines) or 'end' not in names(lines) or 'BAD' in out:
        failures.append('%s /gone: rc %d got %s' % (mode, rc, full(lines)))
report('T10', failures)

failures = []
for mode, extra in MODES:
    rc, lines, out = run('/nav', extra + ['--follow=2'])
    if rc != 0 or 'load C' not in full(lines) or 'BAD' in out:
        failures.append('%s: rc %d got %s' % (mode, rc, full(lines)))
report('T11', failures)

failures = []
worker_env = dict(os.environ, BROWSER_WORKER='1')
for path, want in (('/worker', ['before', 'eval', 'after', 'then 9', 'micro']),
                   ('/worker#module', ['before', 'after', 'micro', 'eval', 'then 9'])):
    rc, lines, out = run(path, ['--async', '--threads'], worker_env)
    if rc != 0 or names(lines) != want:
        failures.append('%s: rc %d got %s want %s' % (path, rc, names(lines), want))
report('T12', failures)

# Without a loader the module is fetched in its task, so where DOMContentLoaded and load fall among them is not asked.
rc, lines, out = run('/order', [])
got = [t for t in names(lines) if t not in ('dcl', 'load')]
want = ['before', 'after', 'micro', 'second', 'eval', 'then 42']
failures = []
if rc != 0 or got != want or 'dcl' not in names(lines) or 'load' not in names(lines):
    failures.append('rc %d got %s' % (rc, names(lines)))
report('T13', failures)

server.shutdown()
sys.exit(1 if bad else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
