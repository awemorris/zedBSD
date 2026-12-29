#!/bin/sh
# Checks the global of a dedicated worker whose script comes from a server: the
# names it has, what can be reached from them, its prototype chain, location and
# navigator, importScripts, relative URLs after a script replaced document and
# location, and that terminate and a page move do not wait for a script being
# imported or for a long PBKDF2.  A loopback server (python3) answers on two
# ports.
# Last line: browser-worker-scope-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-scope-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-worker-scope}
name=browser-worker-scope-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The names a dedicated worker's global has in other browsers; anything else must not be there.
cat > "$work/allowed.txt" <<'EOT'
AbortController AbortSignal AggregateError Array ArrayBuffer AsyncDisposableStack Atomics AudioData
AudioDecoder AudioEncoder BackgroundFetchManager BackgroundFetchRecord BackgroundFetchRegistration BigInt
BigInt64Array BigUint64Array Blob Boolean BroadcastChannel ByteLengthQueuingStrategy CSSKeywordValue
CSSMathClamp CSSMathInvert CSSMathMax CSSMathMin CSSMathNegate CSSMathProduct CSSMathSum CSSMathValue
CSSNumericArray CSSNumericValue CSSSkewX CSSSkewY CSSStyleValue CSSUnitValue CSSUnparsedValue Cache
CacheStorage CanvasGradient CanvasPattern CloseEvent CompressionStream CountQueuingStrategy CreateMonitor
CropTarget Crypto CryptoKey CustomEvent DOMException DOMMatrix DOMMatrixReadOnly DOMPoint DOMPointReadOnly
DOMQuad DOMRect DOMRectReadOnly DOMStringList DataView Date DecompressionStream DedicatedWorkerGlobalScope
DisposableStack EncodedAudioChunk EncodedVideoChunk Error ErrorEvent EvalError Event EventSource EventTarget
File FileList FileReader FileReaderSync FileSystemDirectoryHandle FileSystemFileHandle FileSystemHandle
FileSystemObserver FileSystemSyncAccessHandle FileSystemWritableFileStream FinalizationRegistry Float16Array
Float32Array Float64Array FontFace FontFaceSet FormData Function GPU GPUAdapter GPUAdapterInfo GPUBindGroup
GPUBindGroupLayout GPUBuffer GPUBufferUsage GPUCanvasContext GPUColorWrite GPUCommandBuffer GPUCommandEncoder
GPUCompilationInfo GPUCompilationMessage GPUComputePassEncoder GPUComputePipeline GPUDevice GPUDeviceLostInfo
GPUError GPUExternalTexture GPUInternalError GPUMapMode GPUOutOfMemoryError GPUPipelineError GPUPipelineLayout
GPUQuerySet GPUQueue GPURenderBundle GPURenderBundleEncoder GPURenderPassEncoder GPURenderPipeline GPUSampler
GPUShaderModule GPUShaderStage GPUSupportedFeatures GPUSupportedLimits GPUTexture GPUTextureUsage
GPUTextureView GPUUncapturedErrorEvent GPUValidationError HID HIDConnectionEvent HIDDevice HIDInputReportEvent
Headers IDBCursor IDBCursorWithValue IDBDatabase IDBFactory IDBIndex IDBKeyRange IDBObjectStore
IDBOpenDBRequest IDBRecord IDBRequest IDBTransaction IDBVersionChangeEvent IdleDetector ImageBitmap
ImageBitmapRenderingContext ImageData ImageDecoder ImageTrack ImageTrackList Infinity Int16Array Int32Array
Int8Array Intl Iterator JSON Lock LockManager Map Math MediaCapabilities MediaSource MediaSourceHandle
MessageChannel MessageEvent MessagePort NaN NavigationPreloadManager NavigatorUAData NetworkInformation
Notification Number Object Observable OffscreenCanvas OffscreenCanvasRenderingContext2D Origin Path2D
Performance PerformanceEntry PerformanceMark PerformanceMeasure PerformanceObserver
PerformanceObserverEntryList PerformanceResourceTiming PerformanceServerTiming PeriodicSyncManager
PermissionStatus Permissions PressureObserver PressureRecord ProgressEvent Promise PromiseRejectionEvent Proxy
PushManager PushSubscription PushSubscriptionOptions QuotaExceededError RTCDataChannel RTCEncodedAudioFrame
RTCEncodedVideoFrame RTCRtpScriptTransformer RTCTransformEvent RangeError ReadableByteStreamController
ReadableStream ReadableStreamBYOBReader ReadableStreamBYOBRequest ReadableStreamDefaultController
ReadableStreamDefaultReader ReferenceError Reflect RegExp ReportBody ReportingObserver Request Response
RestrictionTarget Scheduler SecurityPolicyViolationEvent Serial SerialPort ServiceWorkerRegistration Set
SourceBuffer SourceBufferList StorageBucket StorageBucketManager StorageManager String Subscriber SubtleCrypto
SuppressedError Symbol SyncManager SyntaxError TaskController TaskPriorityChangeEvent TaskSignal Temporal
TextDecoder TextDecoderStream TextEncoder TextEncoderStream TextMetrics TransformStream
TransformStreamDefaultController TrustedHTML TrustedScript TrustedScriptURL TrustedTypePolicy
TrustedTypePolicyFactory TypeError URIError URL URLPattern URLSearchParams USB USBAlternateInterface
USBConfiguration USBConnectionEvent USBDevice USBEndpoint USBInTransferResult USBInterface
USBIsochronousInTransferPacket USBIsochronousInTransferResult USBIsochronousOutTransferPacket
USBIsochronousOutTransferResult USBOutTransferResult Uint16Array Uint32Array Uint8Array Uint8ClampedArray
UserActivation VideoColorSpace VideoDecoder VideoEncoder VideoFrame WGSLLanguageFeatures WeakMap WeakRef
WeakSet WebAssembly WebGL2RenderingContext WebGLActiveInfo WebGLBuffer WebGLContextEvent WebGLFramebuffer
WebGLObject WebGLProgram WebGLQuery WebGLRenderbuffer WebGLRenderingContext WebGLSampler WebGLShader
WebGLShaderPrecisionFormat WebGLSync WebGLTexture WebGLTransformFeedback WebGLUniformLocation
WebGLVertexArrayObject WebSocket WebSocketError WebSocketStream WebTransport WebTransportBidirectionalStream
WebTransportDatagramDuplexStream WebTransportError Worker WorkerGlobalScope WorkerLocation WorkerNavigator
WritableStream WritableStreamDefaultController WritableStreamDefaultWriter XMLHttpRequest
XMLHttpRequestEventTarget XMLHttpRequestUpload atob btoa cancelAnimationFrame clearInterval clearTimeout close
console createImageBitmap crossOriginIsolated crypto decodeURI decodeURIComponent encodeURI encodeURIComponent
escape eval fetch fonts globalThis importScripts isFinite isNaN isSecureContext location name navigator onerror
onlanguagechange onmessage onmessageerror onrejectionhandled onrtctransform onunhandledrejection origin
parseFloat parseInt performance postMessage queueMicrotask reportError requestAnimationFrame scheduler self
setInterval setTimeout structuredClone trustedTypes undefined unescape webkitRequestFileSystem
webkitRequestFileSystemSync webkitResolveLocalFileSystemSyncURL webkitResolveLocalFileSystemURL
EOT

cat > "$work/server.py" <<'EOT'
import http.server, sys, threading, time

JS = 'text/javascript'
work = sys.argv[1]
allowed = open(work + '/allowed.txt').read().split()

NAMES = r"""
(function () {
var allowed = ALLOWED;
var own = Object.getOwnPropertyNames(self);
var extra = own.filter(function (n) { return allowed.indexOf(n) < 0; });
var missing = allowed.filter(function (n) { return !(n in self); });
var gone = [typeof window, typeof document, typeof alert, typeof localStorage, typeof parent, typeof top, 'document' in self, 'window' in self];
postMessage({ extra: extra.join(), gone: gone.join(), missing: missing.length, missingNames: missing.join(' ') });
})();
"""

WALK = r"""
(function () {
var seen = new Set(), bad = [], errors = 0;
function visit(x, depth, path) {
  if (x === null || (typeof x !== 'object' && typeof x !== 'function') || seen.has(x)) return;
  seen.add(x);
  var tag = Object.prototype.toString.call(x);
  if (tag === '[object Window]' || tag === '[object HTMLDocument]') bad.push(path + ' ' + tag);
  if (typeof x === 'function') { var a = x.length, b = x.name; }
  if (depth >= 3) return;
  visit(Object.getPrototypeOf(x), depth + 1, path + '.__proto__');
  Object.getOwnPropertyNames(x).forEach(function (n) {
    var d = Object.getOwnPropertyDescriptor(x, n), v;
    if (d === undefined) return;
    if (d.get) { try { v = d.get.call(x); } catch (e) { errors++; return; } } else v = d.value;
    visit(v, depth + 1, path + '.' + n);
  });
}
Object.getOwnPropertyNames(self).forEach(function (n) {
  var v;
  try { v = self[n]; } catch (e) { errors++; return; }
  visit(v, 1, n);
});
visit(self, 1, 'self');
postMessage({ bad: bad.join(), seen: seen.size > 300 });
})();
"""

SHAPE = r"""
var chain = [], o = self;
while (o) { chain.push(Object.prototype.toString.call(o)); o = Object.getPrototypeOf(o); }
var made = [];
[WorkerGlobalScope, DedicatedWorkerGlobalScope, WorkerNavigator, WorkerLocation].forEach(function (c) {
  try { new c(); made.push('made'); } catch (e) { made.push(e.name + ': ' + e.message); }
});
var parts = ['href', 'origin', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'].map(function (p) { return location[p]; });
var navigators = ['appCodeName', 'appName', 'product', 'userAgent', 'language', 'platform', 'onLine'].filter(function (n) { return navigator[n] === undefined; });
postMessage({
  chain: chain.join(), proto: Object.getPrototypeOf(self) === DedicatedWorkerGlobalScope.prototype,
  wgs: self instanceof WorkerGlobalScope, target: self instanceof EventTarget, made: made.join('|'),
  name: self.name, parts: parts.join(' '), tostring: String(location), navigators: navigators.join(),
  tags: [Object.prototype.toString.call(location), Object.prototype.toString.call(navigator)].join(),
  cores: navigator.hardwareConcurrency > 0, self: self === globalThis
});
self.location = 'x'; var kept = location.pathname; self.name = 'q';
postMessage({ kept: kept, renamed: self.name });
var heard = 0;
self.addEventListener('ping', function () { heard++; });
self.dispatchEvent(new Event('ping'));
self.onerror = function (m) { postMessage({ onerror: m }); return true; };
postMessage({ heard: heard });
throw new Error('oe');
"""

CI = r"""
var r = []; importScripts('http://localhost:OTHER/cookie.js'); r.push('cross ' + self.CK); importScripts('/cookie.js'); r.push('same ' + self.CK);
try { var x = new XMLHttpRequest(); x.open('GET', '/cookie.js'); x.responseType = 'document'; r.push('rt ' + JSON.stringify(x.responseType)); } catch (e) { r.push(e.name); }
r.push(self instanceof WorkerGlobalScope, navigator instanceof WorkerNavigator, Object.prototype.toString.call(location), typeof self.document, 'document' in self);
try { new WorkerGlobalScope(); } catch (e) { r.push(e.message); }
try { self.location = 'x'; r.push('loc ' + location.pathname); } catch (e) { r.push(e.message); }
self.name = 'q'; r.push(self.name);
try { importScripts('data:text/javascript,throw 3'); } catch (e) { r.push('d ' + e); }
r.push(Object.keys(Object.getOwnPropertyDescriptor(self, 'name')).join()); self.fetch = 1; r.push(typeof fetch); postMessage(r);
"""

IMP = r"""
var r = [];
function t(n, f) { try { r.push(n + ': ' + f()); } catch (e) { r.push(n + ' ! ' + e.name + ': ' + e.message + ' ' + (e instanceof DOMException)); } }
t('none', function () { return importScripts(); });
t('two', function () { importScripts('a.js', 'b.js'); return self.A + ',' + self.B; });
t('bad', function () { importScripts('a2.js', 'http://['); });
t('a2', function () { return self.A2; });
t('404', function () { importScripts('404.js'); });
t('mime', function () { importScripts('plain.js'); });
t('nomime', function () { importScripts('none2.js'); });
t('throw', function () { importScripts('ithrow.js'); });
try { importScripts('syn.js'); r.push('syn ran'); } catch (e) { r.push('syn ' + e.name); }
t('cross', function () { importScripts('http://localhost:OTHER/xthrow.js'); });
t('crossok', function () { importScripts('http://localhost:OTHER/a.js'); return 'fine'; });
t('crosssyn', function () { importScripts('http://localhost:OTHER/syn.js'); });
t('data', function () { importScripts('data:text/javascript,self.D=4'); return self.D; });
t('datamime', function () { return importScripts('data:,self.D=4'); });
t('blob', function () { importScripts(URL.createObjectURL(new Blob(['self.BL=6']))); return self.BL; });
t('cookie', function () { importScripts('http://localhost:OTHER/cookie.js'); return self.CK; });
t('cookie2', function () { importScripts('cookie.js'); return self.CK; });
t('arity', function () { return importScripts.length + ' ' + typeof importScripts; });
postMessage(r);
"""

OVER = r"""
self.document = { createElement: function () {} };
self.location = 'http://x/';
fetch('f.js').then(function (res) { return res.text(); }).then(function (t) { postMessage({ fetch: t }); });
importScripts('g.js'); postMessage({ imported: self.G });
var w = new Worker('ok.js'); w.onmessage = function (e) { postMessage({ nested: e.data }); };
new FontFace('f', 'url(font.bin)').load().catch(function () { postMessage({ font: 'asked' }); });
"""

FILES = {
    '/names.js': NAMES, '/walk.js': WALK, '/shape.js': SHAPE, '/ci.js': CI, '/imp.js': IMP, '/sub/over.js': OVER,
    '/a.js': 'self.A = 1', '/a2.js': 'self.A2 = 1', '/b.js': 'self.B = 2', '/sub/g.js': 'self.G = 7', '/sub/f.js': 'f-body',
    '/sub/ok.js': 'postMessage(location.pathname)', '/sub/font.bin': 'not a font',
    '/ithrow.js': 'throw new RangeError("ri")', '/xthrow.js': 'throw new RangeError("rx")', '/syn.js': 'var a = 1;\n  var = 3;',
    '/wait.js': 'postMessage("go"); importScripts("slow10.js"); postMessage("done")',
    '/derive.js': """(function () {
var bytes = new TextEncoder().encode('p');
crypto.subtle.importKey('raw', bytes, 'PBKDF2', false, ['deriveBits']).then(function (key) {
  postMessage('go');
  setTimeout(function () {
    crypto.subtle.deriveBits({ name: 'PBKDF2', hash: 'SHA-256', salt: bytes, iterations: 1000000000 }, key, 256)
      .then(function () { postMessage('done'); }, function () { postMessage('failed'); });
  }, 0);
});
})();""",
}

class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        p = s.path.split('?')[0]
        sys.stderr.write('GET ' + p + '\n')
        sys.stderr.flush()
        if p == '/slow10.js':
            time.sleep(10)
        if p == '/cookie.js':
            c = 200, JS, 'self.CK=' + repr(s.headers.get('Cookie') or 'no') + '+" "+' + repr(
                str(s.headers.get('Sec-Fetch-Dest')) + ' ' + str(s.headers.get('Sec-Fetch-Mode')))
        elif p == '/plain.js':
            c = 200, 'text/plain', 'postMessage(1)'
        elif p == '/none2.js':
            c = 200, None, 'self.N=1'
        elif p == '/404.js':
            c = 404, JS, 'postMessage(1)'
        elif p == '/slow10.js':
            c = 200, JS, 'self.S=1'
        elif p.endswith('.html'):
            c = 200, 'text/html', open(work + p).read()
        elif p in FILES:
            c = 200, 'text/plain' if p == '/sub/f.js' else JS, FILES[p].replace('ALLOWED', repr(allowed)).replace('OTHER', str(other))
        else:
            c = 404, 'text/plain', 'x'
        s.send_response(c[0])
        if c[1]:
            s.send_header('Content-Type', c[1])
        if p.endswith('.html'):
            s.send_header('Set-Cookie', 'ck=1')
        body = c[2].encode()
        s.send_header('Content-Length', str(len(body)))
        try:
            s.end_headers()
            s.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def log_message(s, *a):
        pass

a = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
b = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
other = b.server_address[1]
open(work + '/ports.tmp', 'w').write('%d %d\n' % (a.server_address[1], other))
import os
os.rename(work + '/ports.tmp', work + '/ports')
threading.Thread(target=a.serve_forever, daemon=True).start()
b.serve_forever()
EOT

: > "$work/ports"
"$python" -I "$work/server.py" "$work" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/ports" ] && [ "$tries" -lt 50 ]; do
	sleep 0.2
	tries=$((tries + 1))
done
[ -s "$work/ports" ] || { echo "$name: FAIL (server)"; exit 1; }
read -r port other < "$work/ports"

# A page that starts a worker and prints what it posts.
page() {
	cat > "$work/$1.html" <<EOT
<!DOCTYPE html>
<script>
var w = new Worker('$2', { name: 'nm' });
w.onmessage = function (e) { console.log('RES ' + JSON.stringify(e.data)); };
w.onerror = function (e) { console.log('RES error ' + e.message); };
</script>
EOT
}
page names names.js
page walk walk.js
page shape shape.js
page ci ci.js
page imp imp.js
page over sub/over.js

cat > "$work/term.html" <<'EOT'
<!DOCTYPE html>
<script>
var w = new Worker('wait.js');
w.onerror = function () { console.log('RES term error'); };
w.onmessage = function (e) {
	console.log('RES term ' + e.data);
	setTimeout(function () { w.terminate(); console.log('RES term asked'); }, 100);
};
</script>
EOT
sed 's/wait.js/derive.js/' "$work/term.html" > "$work/derive.html"
cat > "$work/away.html" <<'EOT'
<!DOCTYPE html>
<script>
var w = new Worker('wait.js');
w.onmessage = function (e) { console.log('RES away ' + e.data); setTimeout(function () { location.href = 'next.html'; }, 100); };
</script>
EOT
cat > "$work/next.html" <<'EOT'
<!DOCTYPE html>
<script>console.log('RES next shown');</script>
EOT
cat > "$work/off.html" <<'EOT'
<!DOCTYPE html>
<script>console.log('RES worker ' + typeof Worker);</script>
EOT

failed=0
# Runs one page, its output in $work/NAME.out.
run() {
	BROWSER_WORKER=$2 timeout 60 "$browser" --run --async --threads --follow=1 ${3:-} "http://127.0.0.1:$port/$1.html" > "$work/$1.out" 2>&1
	status=$?
	[ "$status" -eq 0 ] || { echo "$1: exit $status"; failed=1; }
}
results() {
	grep '^RES ' "$work/$1.out" | cut -c 5-
}
expect() {
	got=$(results "$1")
	if [ "$got" != "$2" ]; then
		printf '%s: expected\n%s\ngot\n%s\n' "$1" "$2" "$got"
		failed=1
	fi
}
# Runs a page and checks that it took less than a number of milliseconds.
timed() {
	started=$(date +%s%N)
	run "$1" 1 "${3:-}"
	ended=$(date +%s%N)
	took=$(( (ended - started) / 1000000 ))
	echo "$1: $took ms"
	[ "$took" -lt "$2" ] || { echo "$1: took $took ms, $2 expected"; failed=1; }
}

run names 1
results names > "$work/names.json"
"$python" -I - "$work/names.json" <<'EOT' || failed=1
import json, sys
got = json.loads(open(sys.argv[1]).read())
bad = 0
for key, want in (('extra', ''), ('gone', 'undefined,undefined,undefined,undefined,undefined,undefined,false,false')):
    if got[key] != want:
        print('names %s: expected %r got %r' % (key, want, got[key]))
        bad = 1
print('names: %d names of other browsers are not in the engine' % got['missing'])
sys.exit(bad)
EOT

run walk 1
expect walk '{"bad":"","seen":true}'
# Reading the names leaves nothing of the engine's own on the console.
other_lines=$(grep -v '^RES ' "$work/walk.out")
[ -z "$other_lines" ] || { printf 'walk: unexpected output\n%s\n' "$other_lines"; failed=1; }

run shape 1
results shape > "$work/shape.json"
"$python" -I - "$work/shape.json" "$port" <<'EOT' || failed=1
import json, sys
lines = [json.loads(x) for x in open(sys.argv[1]).read().splitlines() if x.startswith('{')]
origin = 'http://127.0.0.1:' + sys.argv[2]
first = {
    'chain': '[object DedicatedWorkerGlobalScope],[object DedicatedWorkerGlobalScope],[object WorkerGlobalScope],[object EventTarget],[object Object]',
    'proto': True, 'wgs': True, 'target': True,
    'made': '|'.join("TypeError: Failed to construct '%s': Illegal constructor" % n for n in
                     ('WorkerGlobalScope', 'DedicatedWorkerGlobalScope', 'WorkerNavigator', 'WorkerLocation')),
    'name': 'nm',
    'parts': ' '.join([origin + '/shape.js', origin, 'http:', '127.0.0.1:' + sys.argv[2], '127.0.0.1', sys.argv[2], '/shape.js', '', '']),
    'tostring': origin + '/shape.js', 'navigators': '',
    'tags': '[object WorkerLocation],[object WorkerNavigator]', 'cores': True, 'self': True,
}
want = [first, {'kept': '/shape.js', 'renamed': 'q'}, {'heard': 1}, {'onerror': 'Uncaught Error: oe'}]
if lines != want:
    print('shape: expected\n%r\ngot\n%r' % (want, lines))
    sys.exit(1)
EOT

run ci 1
expect ci '["cross no script no-cors","same ck=1 script no-cors","rt \"\"",true,true,"[object WorkerLocation]","undefined",false,"Failed to construct '"'"'WorkerGlobalScope'"'"': Illegal constructor","loc /ci.js","q","d 3","value,writable,enumerable,configurable","number"]'

run imp 1
results imp > "$work/imp.json"
"$python" -I - "$work/imp.json" "$port" "$other" <<'EOT' || failed=1
import json, sys
got = json.loads(open(sys.argv[1]).read())
origin = 'http://127.0.0.1:' + sys.argv[2]
other = 'http://localhost:' + sys.argv[3]
def failed(n, url):
    return "%s ! NetworkError: Failed to execute 'importScripts' on 'WorkerGlobalScope': The script at '%s' failed to load. true" % (n, url)
want = [
    'none: undefined', 'two: 1,2',
    "bad ! SyntaxError: Failed to execute 'importScripts' on 'WorkerGlobalScope': The URL 'http://[' is invalid. true",
    'a2: undefined', failed('404', origin + '/404.js'), failed('mime', origin + '/plain.js'), failed('nomime', origin + '/none2.js'),
    'throw ! RangeError: ri false', 'syn SyntaxError', failed('cross', other + '/xthrow.js'), 'crossok: fine',
    failed('crosssyn', other + '/syn.js'), 'data: 4', 'datamime: undefined', 'blob: 6', 'cookie: no script no-cors',
    'cookie2: ck=1 script no-cors', 'arity: 0 function',
]
bad = 0
for i in range(max(len(got), len(want))):
    g = got[i] if i < len(got) else None
    w = want[i] if i < len(want) else None
    if g != w:
        print('imp %d: expected %r got %r' % (i, w, g))
        bad = 1
sys.exit(bad)
EOT

: > "$work/server.log"
run over 1
results over | sort > "$work/over.sorted"
want=$(sort <<'EOW'
{"fetch":"f-body"}
{"imported":7}
{"nested":"/sub/ok.js"}
{"font":"asked"}
EOW
)
[ "$(cat "$work/over.sorted")" = "$want" ] || { printf 'over: expected\n%s\ngot\n%s\n' "$want" "$(cat "$work/over.sorted")"; failed=1; }
for path in /sub/f.js /sub/g.js /sub/ok.js /sub/font.bin; do
	grep -q -x "GET $path" "$work/server.log" || { echo "over: $path not asked"; failed=1; }
done

# A terminate and a page left while a script is being imported do not wait for it: the answer comes after 10 seconds.
# The program settles for a second, then ends, which ends the kept page's worker too.
timed term 4000
expect term 'term go
term asked'
# Neither does a terminate during a derivation of 10^9 rounds.
timed derive 4000
expect derive 'term go
term asked'
timed away 4000 --settle-ms=1000
case $(results away) in
*"away go"*"next shown"*) ;;
*) printf 'away: got\n%s\n' "$(results away)"; failed=1 ;;
esac

run off 0
expect off 'worker undefined'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
