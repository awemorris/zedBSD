#!/bin/sh
# Checks on the Linux host byte streams (new ReadableStream({type: 'bytes'})):
# the BYOB reader and its request, the byte controller, tee, release, cancel and
# errors with their messages, the bodies of fetch, Response and Blob as byte
# streams, the same after the page replaced built-ins the streams use, and a
# 10 MiB body read in 64 KiB views.
# Last line: browser-streams-bytes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-streams-bytes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-streams-bytes}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-streams-bytes-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, subprocess, sys, threading

work, browser = sys.argv[1], sys.argv[2]

PAGE = r"""<!DOCTYPE html><meta charset="utf-8"><script>
function F(v) {
  if (v && typeof v == 'object') {
    if (ArrayBuffer.isView(v)) return v.constructor.name + '[' + [...new Uint8Array(v.buffer, v.byteOffset, v.byteLength)] + '] off' + v.byteOffset + ' buf' + v.buffer.byteLength;
    if ('done' in v) return '{' + F(v.value) + ',' + v.done + '}';
    return Object.prototype.toString.call(v);
  }
  return String(v);
}
function P(n, v) { console.log('GOT ' + n + ' = ' + F(v)); }
async function T(n, f) { try { P(n, await f()) } catch (e) { P(n, 'REJECT ' + e.name + ': ' + e.message) } }
(async () => {
P('names', [ReadableByteStreamController, ReadableStreamBYOBReader, ReadableStreamBYOBRequest].map(c => c.name + c.length + ':' + Object.getOwnPropertyNames(c.prototype).sort()).join(' '));
let c;
const S = (x, y) => new ReadableStream(Object.assign({type: 'bytes', start(k) { c = k }}, x), y);
await T('type bad', () => new ReadableStream({type: 'x'}));
await T('size bad', () => S({}, {size() { return 1 }}));
await T('auto0', () => S({autoAllocateChunkSize: 0}));
await T('byob on default', () => new ReadableStream().getReader({mode: 'byob'}));
await T('mode bad', () => S().getReader({mode: 'q'}));
await T('ctor reader', () => new ReadableStreamBYOBReader(new ReadableStream()));
await T('ctor c', () => new ReadableByteStreamController());
await T('ctor r', () => new ReadableStreamBYOBRequest());
let s = S();
P('hwm', c.desiredSize);
P('byobRequest', c.byobRequest);
let r = s.getReader({mode: 'byob'});
P('r', r);
await T('empty view', () => r.read(new Uint8Array(0)));
await T('no arg', () => r.read());
await T('min0', () => r.read(new Uint8Array(4), {min: 0}));
await T('min big', () => r.read(new Uint8Array(4), {min: 5}));
await T('not view', () => r.read({}));
let v = new Uint8Array(4), p = r.read(v);
P('detached', v.byteLength);
P('req view', c.byobRequest && c.byobRequest.view);
c.byobRequest.view[0] = 9;
c.byobRequest.respond(1);
await T('read', () => p);
P('req after', c.byobRequest);
c.enqueue(new Uint8Array([1, 2, 3, 4, 5]));
P('desired', c.desiredSize);
await T('part', () => r.read(new Uint8Array(2)));
await T('u16', () => r.read(new Uint16Array(4)));
p = r.read(new Uint16Array(2));
c.enqueue(new Uint8Array([7]));
P('u16 wait', c.byobRequest && c.byobRequest.view);
c.enqueue(new Uint8Array([8]));
await T('u16 got', () => p);
p = r.read(new Uint8Array(8), {min: 4});
c.enqueue(new Uint8Array([1, 2]));
c.enqueue(new Uint8Array([3, 4, 5]));
await T('min', () => p);
await T('dv', () => { let q = r.read(new DataView(new ArrayBuffer(3))); c.enqueue(new Uint8Array([1])); return q });
p = r.read(new Uint8Array(4));
let q = c.byobRequest;
await T('respond big', () => q.respond(5));
await T('respond0', () => q.respond(0));
q.respondWithNewView(new Uint8Array(q.view.buffer, 0, 2));
await T('newview', () => p);
await T('respond twice', () => q.respond(1));
await T('enq empty', () => c.enqueue(new Uint8Array(0)));
await T('enq str', () => c.enqueue('a'));
let ab = new Uint8Array([1]);
c.enqueue(ab);
P('enq detaches', ab.byteLength);
await r.read(new Uint8Array(1));
p = r.read(new Uint8Array(4));
c.close();
c.byobRequest.respond(0);
await T('close', () => p);
await T('after close', () => r.read(new Uint8Array(4)));
await T('enq closed', () => c.enqueue(new Uint8Array(1)));
P('desired closed', c.desiredSize);
s = S({pull(k) { let b = k.byobRequest; P('pull req', b ? b.view : 'none'); if (b) { b.view[0] = 5; b.respond(1) } else k.enqueue(new Uint8Array([6])) }, autoAllocateChunkSize: 3});
r = s.getReader();
await T('auto default read', () => r.read());
r.releaseLock();
s = S();
let [a, b] = s.tee();
c.enqueue(new Uint8Array([1, 2]));
let ra = a.getReader({mode: 'byob'}), rb = b.getReader();
await T('tee a', () => ra.read(new Uint8Array(4)));
await T('tee b', () => rb.read());
s = S();
r = s.getReader({mode: 'byob'});
p = r.read(new Uint8Array(4));
r.releaseLock();
await T('released', () => p);
r = s.getReader({mode: 'byob'});
p = r.read(new Uint8Array(4));
c.error(new RangeError('zz'));
await T('errored', () => p);
s = S();
r = s.getReader({mode: 'byob'});
p = r.read(new Uint8Array(4));
await T('cancel', () => r.cancel('x'));
await T('after cancel', () => p);
await T('blob', () => new Blob(['hello']).stream().getReader({mode: 'byob'}).read(new Uint8Array(3)));
await T('response', () => new Response('hello').body.getReader({mode: 'byob'}).read(new Uint8Array(3)));
await T('response bytes', () => new Response(new Uint8Array([1, 2])).body.getReader({mode: 'byob'}).read(new Uint8Array(3)));
await T('fetch', async () => (await fetch('index.html')).body.getReader({mode: 'byob'}).read(new Uint8Array(3)));
P('from', typeof ReadableStream.from);
await T('decomp', () => new CompressionStream('gzip').readable.getReader({mode: 'byob'}));
await T('empty blob', () => new Blob([]).stream().getReader({mode: 'byob'}).read(new Uint8Array(3)));
await T('clone', async () => {
  const one = new Response('abc'), two = one.clone();
  const x = await one.body.getReader({mode: 'byob'}).read(new Uint8Array(3));
  x.value[0] = 0;
  return await two.text();
});

// The page replaces built-ins the streams use: nothing changes.
const U8 = Uint8Array;
ArrayBuffer.prototype.transfer = function () { throw new Error('page transfer'); };
globalThis.Uint8Array = function () { throw new Error('page Uint8Array'); };
const then = Promise.prototype.then;
Promise.prototype.then = function () { throw new Error('page then'); };
let hostile = 'none';
try {
  s = S();
  r = s.getReader({mode: 'byob'});
  p = r.read(new U8(3));
  c.enqueue(new U8([4, 5, 6]));
  const got = await p;
  hostile = '' + [...got.value];
} catch (e) { hostile = 'REJECT ' + e.message; }
Promise.prototype.then = then;
globalThis.Uint8Array = U8;
P('hostile', hostile);

// A 10 MiB body in 64 KiB views.
const big = await fetch('big');
r = big.body.getReader({mode: 'byob'});
let buffer = new ArrayBuffer(65536), total = 0, wrong = 0;
for (;;) {
  const x = await r.read(new U8(buffer));
  if (x.done) break;
  for (let i = (997 - total % 997) % 997; i < x.value.length; i += 997) {
    const at = total + i;
    if (x.value[i] !== ((at * 31 + (at >> 8)) & 255)) wrong++;
  }
  total += x.value.length;
  buffer = x.value.buffer;
}
P('big', total + ' ' + wrong);
r = (await fetch('big')).body.getReader();
total = 0;
for (;;) {
  const x = await r.read();
  if (x.done) break;
  total += x.value.length;
}
P('big default', total);
P('DONE', 1);
})();
</script>"""

EXPECTED = """names = ReadableByteStreamController0:byobRequest,close,constructor,desiredSize,enqueue,error ReadableStreamBYOBReader1:cancel,closed,constructor,read,releaseLock ReadableStreamBYOBRequest0:constructor,respond,respondWithNewView,view
type bad = REJECT RangeError: Failed to construct 'ReadableStream': Invalid type is specified
size bad = REJECT RangeError: Failed to construct 'ReadableStream': Cannot create byte stream with size() defined on the strategy
auto0 = REJECT TypeError: Failed to construct 'ReadableStream': autoAllocateChunkSize cannot be 0
byob on default = REJECT TypeError: Failed to execute 'getReader' on 'ReadableStream': Cannot use a BYOB reader with a non-byte stream
mode bad = REJECT TypeError: Failed to execute 'getReader' on 'ReadableStream': Failed to read the 'mode' property from 'ReadableStreamGetReaderOptions': The provided value 'q' is not a valid enum value of type ReadableStreamReaderMode.
ctor reader = REJECT TypeError: Failed to construct 'ReadableStreamBYOBReader': Cannot use a BYOB reader with a non-byte stream
ctor c = REJECT TypeError: Failed to construct 'ReadableByteStreamController': Illegal constructor
ctor r = REJECT TypeError: Failed to construct 'ReadableStreamBYOBRequest': Illegal constructor
hwm = 0
byobRequest = null
r = [object ReadableStreamBYOBReader]
empty view = REJECT TypeError: Failed to execute 'read' on 'ReadableStreamBYOBReader': This readable stream reader cannot be used to read as the view has byte length equal to 0
no arg = REJECT TypeError: Failed to execute 'read' on 'ReadableStreamBYOBReader': 1 argument required, but only 0 present.
min0 = REJECT TypeError: Failed to execute 'read' on 'ReadableStreamBYOBReader': min cannot be 0
min big = REJECT RangeError: Failed to execute 'read' on 'ReadableStreamBYOBReader': min cannot be larger than view's length
not view = REJECT TypeError: Failed to execute 'read' on 'ReadableStreamBYOBReader': parameter 1 is not of type 'ArrayBufferView'.
detached = 0
req view = Uint8Array[0,0,0,0] off0 buf4
read = {Uint8Array[9] off0 buf4,false}
req after = null
desired = -5
part = {Uint8Array[1,2] off0 buf2,false}
u16 = {Uint16Array[3,4] off0 buf8,false}
u16 wait = null
u16 got = {Uint16Array[5,7] off0 buf4,false}
min = {Uint8Array[8,1,2,3,4,5] off0 buf8,false}
dv = {DataView[1] off0 buf3,false}
respond big = REJECT RangeError: Failed to execute 'respond' on 'ReadableStreamBYOBRequest': available read buffer is too small for specified number of bytes
respond0 = REJECT TypeError: Failed to execute 'respond' on 'ReadableStreamBYOBRequest': bytes written is 0
newview = {Uint8Array[0,0] off0 buf4,false}
respond twice = REJECT TypeError: Failed to execute 'respond' on 'ReadableStreamBYOBRequest': Cannot respond to an invalidated ReadableStreamBYOBRequest
enq empty = REJECT TypeError: Failed to execute 'enqueue' on 'ReadableByteStreamController': chunk is empty
enq str = REJECT TypeError: Failed to execute 'enqueue' on 'ReadableByteStreamController': parameter 1 is not of type 'ArrayBufferView'.
enq detaches = 0
close = {Uint8Array[] off0 buf4,true}
after close = {Uint8Array[] off0 buf4,true}
enq closed = REJECT TypeError: Failed to execute 'enqueue' on 'ReadableByteStreamController': stream is not readable
desired closed = 0
pull req = Uint8Array[0,0,0] off0 buf3
auto default read = {Uint8Array[5] off0 buf3,false}
tee a = {Uint8Array[1,2] off0 buf4,false}
tee b = {Uint8Array[1,2] off0 buf2,false}
released = REJECT TypeError: Releasing BYOB reader
errored = REJECT RangeError: zz
cancel = undefined
after cancel = {undefined,true}
blob = {Uint8Array[104,101,108] off0 buf3,false}
response = {Uint8Array[104,101,108] off0 buf3,false}
response bytes = {Uint8Array[1,2] off0 buf3,false}
fetch = {Uint8Array[60,33,68] off0 buf3,false}
from = undefined
decomp = REJECT TypeError: Failed to execute 'getReader' on 'ReadableStream': Cannot use a BYOB reader with a non-byte stream
empty blob = {Uint8Array[] off0 buf3,true}
clone = abc
hostile = 4,5,6
big = 10485760 0
big default = 10485760
DONE = 1""".split('\n')

with open(os.path.join(work, 'index.html'), 'w') as out:
    out.write(PAGE)
with open(os.path.join(work, 'big'), 'wb') as out:
    out.write(bytes((at * 31 + (at >> 8)) & 255 for at in range(10 * 1024 * 1024)))


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, format, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Handler, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
try:
    result = subprocess.run([browser, '--run', '--settle-ms=2000', 'http://127.0.0.1:%d/index.html' % server.server_port],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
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
    print(output[-2000:])
print('browser-streams-bytes-host-test: %s' % ('PASS' if failures == 0 else 'FAIL'))
sys.exit(0 if failures == 0 else 1)
PY
