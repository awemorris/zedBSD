#!/bin/sh
# Checks new.target prototype handling, cross-realm fallback prototypes,
# absence of an inner anonymous binding, metadata preservation, and GC safety
# for Function, GeneratorFunction, AsyncFunction, and AsyncGeneratorFunction.
# Last line: browser-js-function-subclass-anonymous-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-function-subclass-anonymous-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-js-function-subclass-anonymous-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-js-fn-sub.XXXXXX") || exit 1
	trap 'rm -rf "$work"' EXIT
fi
status=0

cat > "$work/sub.js" <<'JS'
function same(what, got, want) {
	if (got !== want)
		print('FAIL ' + what + ': got ' + String(got) + ', want ' + String(want));
}
function flags(object, key) {
	var d = Object.getOwnPropertyDescriptor(object, key);
	return d ? [d.writable, d.enumerable, d.configurable].join() : 'none';
}

var GF = (function* () {}).constructor;
var AF = (async function () {}).constructor;
var AGF = (async function* () {}).constructor;
var kinds = [
	['Function', Function, 'function'],
	['GeneratorFunction', GF, 'function*'],
	['AsyncFunction', AF, 'async function'],
	['AsyncGeneratorFunction', AGF, 'async function*']
];

var asyncChecks = [];
kinds.forEach(function (entry) {
	var kname = entry[0], C = entry[1], prefix = entry[2];
	class Sub extends C {}
	var inst = new Sub('a', 'b = 2', 'return typeof anonymous;');
	same(kname + ' sub proto', Object.getPrototypeOf(inst), Sub.prototype);
	same(kname + ' sub instanceof', inst instanceof Sub && inst instanceof C, true);
	same(kname + ' name', inst.name, 'anonymous');
	same(kname + ' name flags', flags(inst, 'name'), 'false,false,true');
	same(kname + ' length', inst.length, 1);
	same(kname + ' length flags', flags(inst, 'length'), 'false,false,true');
	same(kname + ' toString', inst.toString(), prefix + ' anonymous(a,b = 2\n) {\nreturn typeof anonymous;\n}');

	if (kname === 'Function') {
		same(kname + ' typeof anonymous', inst(), 'undefined');
		var sfn = new Sub('return new Error("boom").stack;');
		same(kname + ' stack', sfn().indexOf('anonymous') !== -1, true);
	} else if (kname === 'GeneratorFunction') {
		same(kname + ' typeof anonymous', inst().next().value, 'undefined');
	} else if (kname === 'AsyncFunction') {
		asyncChecks.push(inst().then(function (v) { same(kname + ' typeof anonymous', v, 'undefined'); }));
	} else {
		asyncChecks.push(inst().next().then(function (r) { same(kname + ' typeof anonymous', r.value, 'undefined'); }));
	}

	// Getter ordering: called once after parsing succeeds; 0 times on error.
	var log = [];
	var customProto = Object.create(C.prototype);
	var NT = (function () {}).bind(null);
	Object.defineProperty(NT, 'prototype', {
		get: function () {
			log.push('get');
			var junk = [];
			for (var i = 0; i < 64; i++)
				junk.push({ n: i, s: 'gc-' + i });
			return customProto;
		}
	});
	try {
		Reflect.construct(C, [{ toString: function () { log.push('toString'); throw new RangeError(); } }], NT);
	} catch (e) {
		log.push(e.name);
	}
	try {
		Reflect.construct(C, ['a', 'return ]'], NT);
	} catch (e) {
		log.push(e.name);
	}
	try {
		Reflect.construct(C, ['}); (function(){'], NT);
	} catch (e) {
		log.push(e.name);
	}
	var made = Reflect.construct(C, [
		{ toString: function () { log.push('p1'); return 'x'; } },
		{ toString: function () { log.push('body'); return 'return x;'; } }
	], NT);
	same(kname + ' getter order', log.join(','), 'toString,RangeError,SyntaxError,SyntaxError,p1,body,get');
	same(kname + ' getter proto', Object.getPrototypeOf(made), customProto);

	// Getter returning non-object falls back to constructor's prototype.
	var NT2 = (function () {}).bind(null);
	Object.defineProperty(NT2, 'prototype', { get: function () { return 42; } });
	var made2 = Reflect.construct(C, ['return 1;'], NT2);
	same(kname + ' fallback proto', Object.getPrototypeOf(made2), C.prototype);

	// Getter throwing propagates.
	var NT3 = (function () {}).bind(null);
	Object.defineProperty(NT3, 'prototype', { get: function () { throw new TypeError('stop'); } });
	var threw = 'none';
	try {
		Reflect.construct(C, ['return 1;'], NT3);
	} catch (e) {
		threw = e.name + ':' + e.message;
	}
	same(kname + ' getter throw', threw, 'TypeError:stop');
});

Promise.all(asyncChecks).then(function () {
	print('done');
});
JS

output=$(timeout 60 "$browser" --js "$work/sub.js" 2>&1)
if [ "$output" = done ]; then
	echo "PASS sub"
else
	printf '%s\n' "$output"
	echo "FAIL sub"
	status=1
fi

output=$(timeout 60 "$browser" --js --lazy-all "$work/sub.js" 2>&1)
if [ "$output" = done ]; then
	echo "PASS sub-lazy-all"
else
	printf '%s\n' "$output"
	echo "FAIL sub-lazy-all"
	status=1
fi

output=$(VM_GC_MOVE=1 VM_GC_VERIFY=1 timeout 60 "$browser" --js "$work/sub.js" 2>&1)
if [ "$output" = done ]; then
	echo "PASS gc-move"
else
	printf '%s\n' "$output"
	echo "FAIL gc-move"
	status=1
fi

output=$(VM_GC_YOUNG=64 VM_GC_AGE=1 VM_GC_VERIFY=1 timeout 60 "$browser" --js "$work/sub.js" 2>&1)
if [ "$output" = done ]; then
	echo "PASS gc-tenure"
else
	printf '%s\n' "$output"
	echo "FAIL gc-tenure"
	status=1
fi

cat > "$work/xrealm.py" <<'PY'
import http.server, subprocess, sys, threading

HTML = b'''<!DOCTYPE html><meta charset="utf-8"><iframe id="f"></iframe><script>
var w = document.getElementById('f').contentWindow;
var GF = (function* () {}).constructor;
var AF = (async function () {}).constructor;
var AGF = (async function* () {}).constructor;
var wGF = w.eval('(function* () {}).constructor');
var wAF = w.eval('(async function () {}).constructor');
var wAGF = w.eval('(async function* () {}).constructor');
var C = w.eval('function C() {} C.prototype = 42; C');
var results = [
  Object.getPrototypeOf(Reflect.construct(Function, ['return 1'], C)) === w.Function.prototype,
  Object.getPrototypeOf(Reflect.construct(GF, ['return 1'], C)) === wGF.prototype,
  Object.getPrototypeOf(Reflect.construct(AF, ['return 1'], C)) === wAF.prototype,
  Object.getPrototypeOf(Reflect.construct(AGF, ['return 1'], C)) === wAGF.prototype
];
console.log('XREALM=' + results.join(','));
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(HTML)))
        self.end_headers()
        self.wfile.write(HTML)
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
r = subprocess.run(
    [sys.argv[1], '--run', '--settle-ms=500', 'http://127.0.0.1:%d/' % srv.server_port],
    capture_output=True, text=True, errors='replace', timeout=30
)
out = r.stdout + r.stderr
if r.returncode != 0 or 'XREALM=true,true,true,true' not in out:
    print(out)
    sys.exit(1)
PY

if /usr/bin/python3 -I "$work/xrealm.py" "$browser"; then
	echo "PASS xrealm"
else
	echo "FAIL xrealm"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
