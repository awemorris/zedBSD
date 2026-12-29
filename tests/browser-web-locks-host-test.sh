#!/bin/sh
# Checks on the Linux host Web Locks (navigator.locks) in a view of its own
# threads: the request's argument checks and error messages, a lock held,
# waited for, taken if available, stolen, given up through an AbortSignal,
# the shared and exclusive order, query(), and a lock shared with a frame of
# the same origin.
# Last line: browser-web-locks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-web-locks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-web-locks}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-web-locks-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, subprocess, sys, threading

work, browser = sys.argv[1], sys.argv[2]

PAGE = r"""<!DOCTYPE html><meta charset="utf-8"><iframe src="frame.html"></iframe><script>
function P(n, v) {
  if (v && typeof v == 'object') v = Object.prototype.toString.call(v) + JSON.stringify(v);
  console.log('GOT ' + n + ' = ' + v);
}
async function T(n, f) { try { P(n, await f()) } catch (e) { P(n, 'REJECT ' + e.name + ': ' + e.message) } }
async function main() {
  const k = navigator.locks;
  P('proto', Object.getOwnPropertyNames(LockManager.prototype) + '|' + Object.getOwnPropertyNames(Lock.prototype) + '|' + LockManager.prototype.request.length + LockManager.prototype.query.length);
  P('desc', JSON.stringify(Object.getOwnPropertyDescriptor(Navigator.prototype, 'locks')));
  P('same', navigator.locks === navigator.locks);
  await T('basic', () => k.request('a', l => l.name + l.mode + Object.prototype.toString.call(l)));
  await T('hyphen', () => k.request('-a', () => 1));
  await T('nocb', () => k.request('a'));
  await T('noargs', () => k.request());
  await T('badcb', () => k.request('a', {}, 3));
  await T('badmode', () => k.request('a', {mode: 'x'}, () => 1));
  await T('steal+if', () => k.request('a', {steal: true, ifAvailable: true}, () => 1));
  await T('steal shared', () => k.request('a', {steal: true, mode: 'shared'}, () => 1));
  await T('sig+steal', () => k.request('a', {steal: true, signal: new AbortController().signal}, () => 1));
  await T('sig+if', () => k.request('a', {ifAvailable: true, signal: new AbortController().signal}, () => 1));
  await T('aborted', () => k.request('a', {signal: AbortSignal.abort('why')}, () => 1));
  await T('throw', () => k.request('a', () => { throw new RangeError('q') }));
  await T('badsignal', () => k.request('a', {signal: 1}, () => 1));
  let rel;
  const held = k.request('h', l => new Promise(r => rel = r));
  held.catch(e => P('held rejected', e.name + ': ' + e.message));
  await new Promise(r => setTimeout(r, 20));
  await T('ifAvail', () => k.request('h', {ifAvailable: true}, l => String(l)));
  const ac = new AbortController();
  const w = k.request('h', {signal: ac.signal}, () => 1);
  const sh = k.request('h', {mode: 'shared'}, () => 'shared got');
  await new Promise(r => setTimeout(r, 20));
  const q = await k.query();
  q.held.concat(q.pending).forEach(x => x.clientId = typeof x.clientId + x.clientId.length);
  P('query', q);
  ac.abort();
  await T('abort wait', () => w);
  await T('steal', () => k.request('h', {steal: true}, l => 'stolen ' + l.mode));
  await T('sh', () => sh);
  const ord = [];
  await Promise.all([
    k.request('o', {mode: 'shared'}, async () => { ord.push('s1'); await 0; ord.push('s1e') }),
    k.request('o', {mode: 'shared'}, async () => { ord.push('s2'); await 0; ord.push('s2e') }),
    k.request('o', async () => { ord.push('x') }),
    k.request('o', {mode: 'shared'}, async () => { ord.push('s3') })]);
  P('order', ord.join());
  let sync = true;
  const pr = k.request('z', () => { P('cb sync?', sync) });
  sync = false;
  await pr;
  // A lock of the frame, of the same origin, holds this page's request up until the frame lets it go.
  const f = frames[0];
  let freed = false;
  await new Promise(done => f.navigator.locks.request('f', () => { done(); return new Promise(r => setTimeout(() => { freed = true; r() }, 200)) }));
  await T('frame', () => k.request('f', () => 'after ' + freed));
  P('DONE', 1);
}
onload = main;
</script>"""

with open(os.path.join(work, 'index.html'), 'w') as out:
    out.write(PAGE)
with open(os.path.join(work, 'frame.html'), 'w') as out:
    out.write('<!DOCTYPE html>')

EXPECTED = [
    "proto = query,request,constructor|name,mode,constructor|20",
    'desc = {"enumerable":true,"configurable":true}',
    "same = true",
    "basic = aexclusive[object Lock]",
    "hyphen = REJECT NotSupportedError: Failed to execute 'request' on 'LockManager': Names cannot start with '-'.",
    "nocb = REJECT TypeError: Failed to execute 'request' on 'LockManager': 2 arguments required, but only 1 present.",
    "noargs = REJECT TypeError: Failed to execute 'request' on 'LockManager': 2 arguments required, but only 0 present.",
    "badcb = REJECT TypeError: Failed to execute 'request' on 'LockManager': parameter 3 is not of type 'Function'.",
    "badmode = REJECT TypeError: Failed to execute 'request' on 'LockManager': Failed to read the 'mode' property from 'LockOptions': The provided value 'x' is not a valid enum value of type LockMode.",
    "steal+if = REJECT NotSupportedError: Failed to execute 'request' on 'LockManager': The 'steal' and 'ifAvailable' options cannot be used together.",
    "steal shared = REJECT NotSupportedError: Failed to execute 'request' on 'LockManager': The 'steal' option may only be used with 'exclusive' locks.",
    "sig+steal = REJECT NotSupportedError: Failed to execute 'request' on 'LockManager': The 'signal' and 'steal' options cannot be used together.",
    "sig+if = REJECT NotSupportedError: Failed to execute 'request' on 'LockManager': The 'signal' and 'ifAvailable' options cannot be used together.",
    "aborted = REJECT undefined: undefined",
    "throw = REJECT RangeError: q",
    "badsignal = REJECT TypeError: Failed to execute 'request' on 'LockManager': Failed to read the 'signal' property from 'LockOptions': Failed to convert value to 'AbortSignal'.",
    "ifAvail = null",
    'query = [object Object]{"held":[{"clientId":"string32","mode":"exclusive","name":"h"}],"pending":[{"clientId":"string32","mode":"exclusive","name":"h"},{"clientId":"string32","mode":"shared","name":"h"}]}',
    "abort wait = REJECT AbortError: signal is aborted without reason",
    "held rejected = AbortError: Lock broken by another request with the 'steal' option.",
    "steal = stolen exclusive",
    "sh = shared got",
    "order = s1,s1e,s2,s2e,x,s3",
    "cb sync? = false",
    "frame = after true",
    "DONE = 1",
]


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    result = subprocess.run([browser, '--run', '--threads', '--settle-ms=3000', 'http://127.0.0.1:%d/index.html' % server.server_port],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    output = result.stdout.decode('utf-8', 'replace')
    status = result.returncode
except subprocess.TimeoutExpired as error:
    output = (error.stdout or b'').decode('utf-8', 'replace')
    status = 'timeout'
finally:
    server.shutdown()
    server.server_close()

got = [line.split('GOT ', 1)[1] for line in output.splitlines() if 'GOT ' in line]
failures = 0
if status != 0:
    print('FAIL: the browser ends with %s' % status)
    failures += 1
for index in range(max(len(EXPECTED), len(got))):
    want = EXPECTED[index] if index < len(EXPECTED) else '(nothing)'
    have = got[index] if index < len(got) else '(nothing)'
    if want != have:
        print('FAIL: line %d: expected %s\n      got      %s' % (index + 1, want, have))
        failures += 1
if failures:
    print(output[-3000:])
print('%d of %d lines' % (len(EXPECTED) - min(failures, len(EXPECTED)), len(EXPECTED)))
print('browser-web-locks-host-test: %s' % ('PASS' if failures == 0 else 'FAIL'))
sys.exit(0 if failures == 0 else 1)
PY
