#!/bin/sh
# Checks structuredClone, Worker.postMessage, window.postMessage (to the page
# itself and to a same-origin frame), MessageChannel.postMessage (in one
# heap: with and without a transferred ArrayBuffer, through a port given to a
# same-origin frame, with transferred ports, on a view with and without threads
# of its own) and history.state across built-in types,
# platform types, plain objects with spoofed toStringTag or DOM-like methods,
# proxies, cross-origin windows, and after the page overwrites prototype methods
# and Symbol.toStringTag.
# Last line: browser-clone-types-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clone-types-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd -- "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-clone-types.XXXXXX") || exit 1
fi
name=browser-clone-types-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><body><script>
// Capture originals before any tampering so the test harness can inspect results reliably.
var ORIG_TO_STRING = Function.prototype.call.bind(Object.prototype.toString);
var ORIG_DATE_TIME = Function.prototype.call.bind(Date.prototype.getTime);
var ORIG_MAP_GET = Function.prototype.call.bind(Map.prototype.get);
var ORIG_MAP_SIZE = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(Map.prototype, 'size').get);
var ORIG_SET_HAS = Function.prototype.call.bind(Set.prototype.has);
var ORIG_SET_SIZE = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(Set.prototype, 'size').get);
var ORIG_BIGINT_VALUE = Function.prototype.call.bind(BigInt.prototype.valueOf);
var ORIG_BOOL_VALUE = Function.prototype.call.bind(Boolean.prototype.valueOf);
var ORIG_NUM_VALUE = Function.prototype.call.bind(Number.prototype.valueOf);
var ORIG_STR_VALUE = Function.prototype.call.bind(String.prototype.valueOf);
var ORIG_RE_SOURCE = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(RegExp.prototype, 'source').get);
var ORIG_RE_FLAGS = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(RegExp.prototype, 'flags').get);
var ORIG_EXC_NAME = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(DOMException.prototype, 'name').get);
var ORIG_EXC_MSG = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(DOMException.prototype, 'message').get);
var ORIG_EXC_CODE = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(DOMException.prototype, 'code').get);
var ORIG_BLOB_TYPE = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(Blob.prototype, 'type').get);
var ORIG_BLOB_SIZE = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(Blob.prototype, 'size').get);
var ORIG_FILE_NAME = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(File.prototype, 'name').get);
var ORIG_FILE_MOD = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(File.prototype, 'lastModified').get);
var ORIG_IMG_W = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(ImageData.prototype, 'width').get);
var ORIG_IMG_H = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(ImageData.prototype, 'height').get);
var ORIG_IMG_CS = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(ImageData.prototype, 'colorSpace').get);
var ORIG_IMG_DATA = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(ImageData.prototype, 'data').get);
var ORIG_RECT_X = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(DOMRectReadOnly.prototype, 'x').get);
var ORIG_PT_X = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(DOMPointReadOnly.prototype, 'x').get);
var ORIG_MX_A = Function.prototype.call.bind(Object.getOwnPropertyDescriptor(DOMMatrixReadOnly.prototype, 'a').get);

function errName(e) {
  if (!e) return String(e);
  try { return ORIG_EXC_NAME(e); } catch (_) { return 'non-DOMException:' + (e.name || typeof e); }
}

class TagWin { constructor() { this.a = 1; } get [Symbol.toStringTag]() { return 'Window'; } }
class EvLike { constructor() { this.b = 2; } addEventListener() {} dispatchEvent() {} }
class EvLike2 { constructor() { this.c = 3; } preventDefault() {} stopPropagation() {} }

function makeBuffer(vals) {
  var b = new ArrayBuffer(vals.length), u = new Uint8Array(b);
  for (var i = 0; i < vals.length; i++) u[i] = vals[i];
  return b;
}

function makeCases(xwin, tamperTags) {
  var srcImg = new ImageData(new Uint8ClampedArray([10, 20, 30, 255]), 1, 1);
  var srcDate = new Date(123456);
  var srcRe = /ab/gi;
  var srcMap = new Map([['k', 7]]);
  var srcSet = new Set([3, 4]);
  var srcBig = Object(1n);
  var srcBigNeg = Object(-900719925474099312345n);
  var srcBool = Object(true);
  var srcNum = Object(42);
  var srcStr = Object('hi');
  var srcBlob = new Blob(['xy'], { type: 'text/plain' });
  var srcFile = new File(['abc'], 'hello.txt', { type: 'text/plain', lastModified: 4321 });
  var srcExc = new DOMException('bad', 'AbortError');
  var srcRect = new DOMRect(1, 2, 3, 4);
  var srcRectRo = new DOMRectReadOnly(5, 6, 7, 8);
  var srcPt = new DOMPoint(1, 2, 3, 4);
  var srcPtRo = new DOMPointReadOnly(5, 6, 7, 8);
  var srcQuad = new DOMQuad({ x: 1, y: 2 }, { x: 3, y: 4 }, { x: 5, y: 6 }, { x: 7, y: 8 });
  var srcMx = new DOMMatrix([1, 2, 3, 4, 5, 6]);
  var srcMx3d = new DOMMatrixReadOnly([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1]);
  if (tamperTags) {
    [srcImg, srcDate, srcRe, srcMap, srcSet, srcBig, srcBigNeg, srcBool, srcNum, srcStr,
     srcBlob, srcFile, srcExc, srcRect, srcRectRo, srcPt, srcPtRo, srcQuad, srcMx, srcMx3d].forEach(function (o) {
      Object.defineProperty(o, Symbol.toStringTag, { value: 'Window', configurable: true });
    });
  }
  var tagmap = Object.create(Object.defineProperty({}, Symbol.toStringTag, { value: 'Map' }));
  tagmap.x = 1;
  var ownTag = { x: 1 };
  Object.defineProperty(ownTag, Symbol.toStringTag, { value: 'Promise', enumerable: true, configurable: true });
  var sparse = [1, , 3];
  var props = [1, , 3];
  props.id = 7;
  props['01'] = 'z';
  props.self = props;
  var dvBuf = makeBuffer([1, 2, 3, 4]);
  var getterCount = 0;
  var withGetter = { get g() { getterCount++; return 9; } };
  var cyc = { v: 1 }; cyc.self = cyc;
  var sharedBuf = makeBuffer([5, 6, 7, 8]);
  var sharedViews = { u: new Uint8Array(sharedBuf, 0, 2), d: new DataView(sharedBuf, 2, 2) };

  return {
    clonable: [
      ['tag', new TagWin(), function (v) { return ORIG_TO_STRING(v) === '[object Object]' && v.a === 1 && !('Window' in v); }],
      ['tagmap', tagmap, function (v) { return ORIG_TO_STRING(v) === '[object Object]' && v.x === 1; }],
      ['own', ownTag, function (v) { return ORIG_TO_STRING(v) === '[object Object]' && v.x === 1; }],
      ['ev', new EvLike(), function (v) { return ORIG_TO_STRING(v) === '[object Object]' && v.b === 2 && v.addEventListener === undefined; }],
      ['ev2', new EvLike2(), function (v) { return ORIG_TO_STRING(v) === '[object Object]' && v.c === 3 && v.preventDefault === undefined; }],
      ['big', srcBig, function (v) { return typeof v === 'object' && v instanceof BigInt && ORIG_BIGINT_VALUE(v) === 1n; }],
      ['bigneg', srcBigNeg, function (v) { return typeof v === 'object' && v instanceof BigInt && ORIG_BIGINT_VALUE(v) === -900719925474099312345n; }],
      ['math', Math, function (v) { return ORIG_TO_STRING(v) === '[object Object]' && Object.keys(v).length === 0; }],
      ['json', JSON, function (v) { return ORIG_TO_STRING(v) === '[object Object]' && Object.keys(v).length === 0; }],
      ['bool', srcBool, function (v) { return typeof v === 'object' && v instanceof Boolean && ORIG_BOOL_VALUE(v) === true; }],
      ['num', srcNum, function (v) { return typeof v === 'object' && v instanceof Number && ORIG_NUM_VALUE(v) === 42; }],
      ['str', srcStr, function (v) { return typeof v === 'object' && v instanceof String && ORIG_STR_VALUE(v) === 'hi'; }],
      ['date', srcDate, function (v) { return v instanceof Date && ORIG_DATE_TIME(v) === 123456; }],
      ['re', srcRe, function (v) { return v instanceof RegExp && ORIG_RE_SOURCE(v) === 'ab' && ORIG_RE_FLAGS(v) === 'gi'; }],
      ['map', srcMap, function (v) { return v instanceof Map && ORIG_MAP_SIZE(v) === 1 && ORIG_MAP_GET(v, 'k') === 7; }],
      ['set', srcSet, function (v) { return v instanceof Set && ORIG_SET_SIZE(v) === 2 && ORIG_SET_HAS(v, 3) && ORIG_SET_HAS(v, 4); }],
      ['arr', sparse, function (v) { return Array.isArray(v) && v.length === 3 && (0 in v) && v[0] === 1 && !(1 in v) && v[2] === 3; }],
      ['arrprop', props, function (v) { return Array.isArray(v) && v.length === 3 && !(1 in v) && v[2] === 3 && v.id === 7 && v['01'] === 'z' && v.self === v && Object.keys(v).join() === '0,2,id,01,self'; }],
      ['buf', makeBuffer([9, 8]), function (v) { var u = new Uint8Array(v); return v instanceof ArrayBuffer && u.length === 2 && u[0] === 9 && u[1] === 8; }],
      ['ta', new Int16Array([10, -20]), function (v) { return v instanceof Int16Array && v.length === 2 && v[0] === 10 && v[1] === -20; }],
      ['dv', new DataView(dvBuf, 1, 2), function (v) { return v instanceof DataView && v.byteOffset === 1 && v.byteLength === 2 && v.getUint8(0) === 2 && v.getUint8(1) === 3; }],
      ['err', new TypeError('boom'), function (v) { return v instanceof TypeError && v.message === 'boom'; }],
      ['exc', srcExc, function (v) { return v instanceof DOMException && ORIG_EXC_NAME(v) === 'AbortError' && ORIG_EXC_MSG(v) === 'bad' && ORIG_EXC_CODE(v) === 20; }],
      ['blob', srcBlob, function (v) { return v instanceof Blob && !(v instanceof File) && ORIG_BLOB_SIZE(v) === 2 && ORIG_BLOB_TYPE(v) === 'text/plain'; }],
      ['file', srcFile, function (v) { return v instanceof File && ORIG_FILE_NAME(v) === 'hello.txt' && ORIG_BLOB_TYPE(v) === 'text/plain' && ORIG_FILE_MOD(v) === 4321 && ORIG_BLOB_SIZE(v) === 3; }],
      ['img', srcImg, function (v) { var d = ORIG_IMG_DATA(v); return v instanceof ImageData && ORIG_IMG_W(v) === 1 && ORIG_IMG_H(v) === 1 && ORIG_IMG_CS(v) === 'srgb' && d.length === 4 && d[0] === 10 && d[1] === 20 && d[2] === 30 && d[3] === 255; }],
      ['rect', srcRect, function (v) { return v instanceof DOMRect && ORIG_RECT_X(v) === 1 && v.y === 2 && v.width === 3 && v.height === 4; }],
      ['rectro', srcRectRo, function (v) { return !(v instanceof DOMRect) && v instanceof DOMRectReadOnly && ORIG_RECT_X(v) === 5 && v.y === 6 && v.width === 7 && v.height === 8; }],
      ['pt', srcPt, function (v) { return v instanceof DOMPoint && ORIG_PT_X(v) === 1 && v.y === 2 && v.z === 3 && v.w === 4; }],
      ['ptro', srcPtRo, function (v) { return !(v instanceof DOMPoint) && v instanceof DOMPointReadOnly && ORIG_PT_X(v) === 5 && v.y === 6 && v.z === 7 && v.w === 8; }],
      ['quad', srcQuad, function (v) { return v instanceof DOMQuad && ORIG_PT_X(v.p1) === 1 && ORIG_PT_X(v.p2) === 3 && ORIG_PT_X(v.p3) === 5 && ORIG_PT_X(v.p4) === 7; }],
      ['mx', srcMx, function (v) { return v instanceof DOMMatrix && v.is2D === true && ORIG_MX_A(v) === 1 && v.b === 2 && v.c === 3 && v.d === 4 && v.e === 5 && v.f === 6; }],
      ['mx3d', srcMx3d, function (v) { return !(v instanceof DOMMatrix) && v instanceof DOMMatrixReadOnly && v.is2D === false && v.m33 === 2; }],
      ['cyc', cyc, function (v) { return v !== cyc && v.v === 1 && v.self === v; }],
      ['shared', sharedViews, function (v) { return v.u.buffer === v.d.buffer && v.u[0] === 5 && v.d.getUint8(1) === 8; }],
      ['getter', withGetter, function (v) { return v.g === 9 && getterCount > 0; }]
    ],
    unclonable: [
      ['proxy', new Proxy({ q: 1 }, {})],
      ['proxyarr', new Proxy([1, 2], {})],
      ['fn', function () { return 1; }],
      ['sym', Object(Symbol('s'))],
      ['prom', Promise.resolve(1)],
      ['wm', new WeakMap()],
      ['ws', new WeakSet()],
      ['ref', new WeakRef({})],
      ['freg', new FinalizationRegistry(function () {})],
      ['args', (function () { return arguments; })(1, 2)],
      ['gen', (function* () {})()],
      ['it', [][Symbol.iterator]()],
      ['intl', new Intl.NumberFormat()],
      ['node', document.createElement('b')],
      ['frag', document.createDocumentFragment()],
      ['doc', document],
      ['win', window],
      ['xwin', xwin],
      ['nav', navigator],
      ['scr', screen],
      ['loc', location],
      ['perf', performance],
      ['histobj', history],
      ['crypto', crypto],
      ['subtle', crypto.subtle],
      ['et', new EventTarget()],
      ['event', new Event('x')],
      ['hdr', new Headers()],
      ['usp', new URLSearchParams('a=1')],
      ['fd', new FormData()],
      ['resp', new Response('ok')],
      ['req', new Request('http://127.0.0.1/')],
      ['ac', new AbortController()],
      ['abort', new AbortController().signal],
      ['mcobj', new MessageChannel()],
      ['port', new MessageChannel().port1],
      ['url', new URL('http://127.0.0.1/')]
    ],
    srcImg: srcImg
  };
}

var workerCode = `
onmessage = function (e) {
  var m = e.data, n = m.n, v = m.v, ok = false;
  try {
    switch (n) {
    case 'tag': ok = Object.prototype.toString.call(v) === '[object Object]' && v.a === 1; break;
    case 'tagmap': ok = Object.prototype.toString.call(v) === '[object Object]' && v.x === 1; break;
    case 'own': ok = Object.prototype.toString.call(v) === '[object Object]' && v.x === 1; break;
    case 'ev': ok = Object.prototype.toString.call(v) === '[object Object]' && v.b === 2 && v.addEventListener === undefined; break;
    case 'ev2': ok = Object.prototype.toString.call(v) === '[object Object]' && v.c === 3 && v.preventDefault === undefined; break;
    case 'big': ok = typeof v === 'object' && v instanceof BigInt && v.valueOf() === 1n; break;
    case 'bigneg': ok = typeof v === 'object' && v instanceof BigInt && v.valueOf() === -900719925474099312345n; break;
    case 'math': ok = Object.prototype.toString.call(v) === '[object Object]' && Object.keys(v).length === 0; break;
    case 'json': ok = Object.prototype.toString.call(v) === '[object Object]' && Object.keys(v).length === 0; break;
    case 'bool': ok = typeof v === 'object' && v instanceof Boolean && v.valueOf() === true; break;
    case 'num': ok = typeof v === 'object' && v instanceof Number && v.valueOf() === 42; break;
    case 'str': ok = typeof v === 'object' && v instanceof String && v.valueOf() === 'hi'; break;
    case 'date': ok = v instanceof Date && v.getTime() === 123456; break;
    case 're': ok = v instanceof RegExp && v.source === 'ab' && v.flags === 'gi'; break;
    case 'map': ok = v instanceof Map && v.size === 1 && v.get('k') === 7; break;
    case 'set': ok = v instanceof Set && v.size === 2 && v.has(3) && v.has(4); break;
    case 'arr': ok = Array.isArray(v) && v.length === 3 && (0 in v) && v[0] === 1 && !(1 in v) && v[2] === 3; break;
    case 'arrprop': ok = Array.isArray(v) && v.length === 3 && !(1 in v) && v[2] === 3 && v.id === 7 && v['01'] === 'z' && v.self === v && Object.keys(v).join() === '0,2,id,01,self'; break;
    case 'buf': ok = v instanceof ArrayBuffer && new Uint8Array(v).join(',') === '9,8'; break;
    case 'ta': ok = v instanceof Int16Array && v.length === 2 && v[0] === 10 && v[1] === -20; break;
    case 'dv': ok = v instanceof DataView && v.byteOffset === 1 && v.byteLength === 2 && v.getUint8(0) === 2 && v.getUint8(1) === 3; break;
    case 'err': ok = v instanceof TypeError && v.message === 'boom'; break;
    case 'exc': ok = v instanceof DOMException && v.name === 'AbortError' && v.message === 'bad' && v.code === 20; break;
    case 'blob': ok = v instanceof Blob && !(v instanceof File) && v.size === 2 && v.type === 'text/plain'; break;
    case 'file': ok = v instanceof File && v.name === 'hello.txt' && v.type === 'text/plain' && v.lastModified === 4321 && v.size === 3; break;
    case 'img': ok = v instanceof ImageData && v.width === 1 && v.height === 1 && v.colorSpace === 'srgb' && v.data.join(',') === '10,20,30,255'; break;
    case 'rect': ok = v instanceof DOMRect && v.x === 1 && v.y === 2 && v.width === 3 && v.height === 4; break;
    case 'rectro': ok = !(v instanceof DOMRect) && v instanceof DOMRectReadOnly && v.x === 5 && v.y === 6 && v.width === 7 && v.height === 8; break;
    case 'pt': ok = v instanceof DOMPoint && v.x === 1 && v.y === 2 && v.z === 3 && v.w === 4; break;
    case 'ptro': ok = !(v instanceof DOMPoint) && v instanceof DOMPointReadOnly && v.x === 5 && v.y === 6 && v.z === 7 && v.w === 8; break;
    case 'quad': ok = v instanceof DOMQuad && v.p1.x === 1 && v.p2.x === 3 && v.p3.x === 5 && v.p4.x === 7; break;
    case 'mx': ok = v instanceof DOMMatrix && v.is2D === true && v.a === 1 && v.b === 2 && v.c === 3 && v.d === 4 && v.e === 5 && v.f === 6; break;
    case 'mx3d': ok = !(v instanceof DOMMatrix) && v instanceof DOMMatrixReadOnly && v.is2D === false && v.m33 === 2; break;
    case 'cyc': ok = v.v === 1 && v.self === v; break;
    case 'shared': ok = v.u.buffer === v.d.buffer && v.u[0] === 5 && v.d.getUint8(1) === 8; break;
    case 'getter': ok = v.g === 9; break;
    }
  } catch (err) { ok = false; }
  postMessage({ p: m.p, n: n, ok: ok });
};
`;

function runPhase(phase, xwin, worker, tamperTags, done) {
  var set = makeCases(xwin, tamperTags);
  var failures = [];
  var pending = 0;

  function fail(where, name, detail) {
    failures.push(phase + ':' + where + ':' + name + ':' + detail);
  }

  // 1. structuredClone
  set.clonable.forEach(function (entry) {
    var n = entry[0], val = entry[1], check = entry[2];
    try {
      var r = structuredClone(val);
      if (!check(r)) fail('sc', n, 'mismatch');
      if (n === 'img') {
        var orig = ORIG_IMG_DATA(set.srcImg);
        var saved = orig[0];
        orig[0] = 99;
        if (ORIG_IMG_DATA(r)[0] !== 10) fail('sc', 'img-copy', 'aliased');
        orig[0] = saved;
      }
    } catch (e) {
      fail('sc', n, 'THREW:' + errName(e));
    }
  });
  set.unclonable.forEach(function (entry) {
    var n = entry[0], val = entry[1];
    try {
      structuredClone(val);
      fail('sc', n, 'ALLOWED');
    } catch (e) {
      if (errName(e) !== 'DataCloneError') fail('sc', n, 'WRONG_ERR:' + errName(e));
    }
  });

  // 2. history.state
  set.clonable.forEach(function (entry) {
    var n = entry[0], val = entry[1], check = entry[2];
    try {
      history.pushState(val, '');
      var st = history.state;
      if (!check(st)) fail('hist', n, 'mismatch');
    } catch (e) {
      fail('hist', n, 'THREW:' + errName(e));
    }
  });
  set.unclonable.forEach(function (entry) {
    var n = entry[0], val = entry[1];
    try {
      history.pushState(val, '');
      fail('hist', n, 'ALLOWED');
    } catch (e) {
      if (errName(e) !== 'DataCloneError') fail('hist', n, 'WRONG_ERR:' + errName(e));
    }
  });

  // 3. MessageChannel (same heap, forcing serialization with a transferred ArrayBuffer)
  var mc = new MessageChannel();
  var mcChecks = Object.create(null);
  mc.port2.onmessage = function (e) {
    var d = e.data, check = mcChecks[d.n];
    if (!check || !check(d.v)) fail('mc', d.n, 'mismatch');
    if (!(d.b instanceof ArrayBuffer) || d.b.byteLength !== 1) fail('mc', d.n, 'buf');
    pending--;
    if (pending === 0) done(failures);
  };
  set.clonable.forEach(function (entry) {
    var n = entry[0], val = entry[1], check = entry[2];
    var b = makeBuffer([7]);
    mcChecks[n] = check;
    try {
      pending++;
      mc.port1.postMessage({ n: n, v: val, b: b }, [b]);
      if (b.byteLength !== 0) fail('mc', n, 'not-detached');
    } catch (e) {
      pending--;
      fail('mc', n, 'THREW:' + errName(e));
    }
  });
  set.unclonable.forEach(function (entry) {
    var n = entry[0], val = entry[1];
    var b = makeBuffer([7]);
    try {
      mc.port1.postMessage({ n: n, v: val, b: b }, [b]);
      fail('mc', n, 'ALLOWED');
    } catch (e) {
      if (errName(e) !== 'DataCloneError') fail('mc', n, 'WRONG_ERR:' + errName(e));
      if (b.byteLength !== 1) fail('mc', n, 'detached-on-throw');
    }
  });

  // 4. Worker (other heap)
  worker.onmessage = function (e) {
    var d = e.data;
    if (d.p !== phase) return;
    if (!d.ok) fail('worker', d.n, 'mismatch');
    pending--;
    if (pending === 0) done(failures);
  };
  set.clonable.forEach(function (entry) {
    var n = entry[0], val = entry[1];
    try {
      pending++;
      worker.postMessage({ p: phase, n: n, v: val });
    } catch (e) {
      pending--;
      fail('worker', n, 'THREW:' + errName(e));
    }
  });
  set.unclonable.forEach(function (entry) {
    var n = entry[0], val = entry[1];
    try {
      worker.postMessage({ p: phase, n: n, v: val });
      fail('worker', n, 'ALLOWED');
    } catch (e) {
      if (errName(e) !== 'DataCloneError') fail('worker', n, 'WRONG_ERR:' + errName(e));
    }
  });

  if (pending === 0) done(failures);
}

// A port's message is copied as it is sent: on one page, through a port given to a same-origin frame, with ports
// transferred, and after the page replaces the built-ins the ports are kept with.
function runPorts(xwin, done) {
  var failures = [], ORIG_PUSH = Function.prototype.call.bind(Array.prototype.push);
  function fail(name, detail) { ORIG_PUSH(failures, 'port:' + name + ':' + detail); }
  function refused(name, send) {
    try { send(); fail(name, 'ALLOWED'); }
    catch (e) { if (errName(e) !== 'DataCloneError') fail(name, 'WRONG_ERR:' + errName(e)); }
  }
  // The values of both tables, sent in turn over a port, with primitives and a value that changes after it is sent.
  function tables(where, port, listen, next) {
    var set = makeCases(xwin, false), checks = Object.create(null), want = [], got = [], primitives = [null, true, 7, 'text', 10n];
    var seen = [], value = { n: 'change', v: { k: 1 }, list: [1] };
    listen(function (d) {
      if (d === null || typeof d !== 'object') { ORIG_PUSH(seen, d); return; }
      if (d.n === 'end') {
        if (got.join() !== want.join()) fail(where, 'order:' + got.join());
        if (seen.length !== primitives.length || !primitives.every(function (x, i) { return seen[i] === x; })) fail(where, 'primitives');
        if (value.v.k !== 2) fail(where, 'sender-changed');
        next();
        return;
      }
      ORIG_PUSH(got, d.n);
      if (d.n === 'change') {
        if (d.v.k !== 1 || d.list.length !== 1) fail(where, 'change-seen');
        d.v.k = 3;
      } else if (!checks[d.n](d.v)) {
        fail(where, d.n + ':mismatch');
      }
    });
    set.clonable.forEach(function (entry, i) {
      checks[entry[0]] = entry[2];
      ORIG_PUSH(want, entry[0]);
      try { port.postMessage({ n: entry[0], v: entry[1] }); } catch (e) { fail(where, entry[0] + ':THREW:' + errName(e)); }
      if (i < set.unclonable.length) {
        refused(where + ':' + set.unclonable[i][0], function () { port.postMessage({ n: 'bad', v: set.unclonable[i][1] }); });
      }
    });
    set.unclonable.slice(set.clonable.length).forEach(function (entry) {
      refused(where + ':' + entry[0], function () { port.postMessage({ n: 'bad', v: entry[1] }); });
    });
    refused(where + ':symbol', function () { port.postMessage(Symbol('s')); });
    refused(where + ':function', function () { port.postMessage(function () {}); });
    primitives.forEach(function (x) { port.postMessage(x); });
    ORIG_PUSH(want, 'change');
    port.postMessage(value);
    value.v.k = 2;
    value.list.push(2);
    port.postMessage({ n: 'end' });
  }
  // What a frame received is made of the frame's own objects; the copy made here has this page's, for the checks.
  function of(where, child, x) {
    if (x !== null && typeof x === 'object' && !(x instanceof child.contentWindow.Object)) fail(where, 'realm');
    return structuredClone(x);
  }
  function onePage(next) {
    var c = new MessageChannel();
    tables('page', c.port1, function (handler) { c.port2.onmessage = function (e) { handler(e.data); }; }, next);
  }
  function sameOriginFrame(next) {
    var c = new MessageChannel(), child = document.createElement('iframe');
    child.srcdoc = '<script>var port = null;' +
      'onmessage = function (e) { port = e.ports[0]; port.onmessage = function (m) { parent.__portGot(m.data); }; parent.__portReady(); };' +
      'function reply() { var o = { k: "before" }; port.postMessage(o); o.k = "after";' +
      ' try { port.postMessage(function () {}); return "sent"; } catch (e) { return e; } }' +
      '<\/script>';
    window.__portReady = function () {
      tables('frame', c.port1, function (handler) { window.__portGot = function (x) { handler(of('frame', child, x)); }; }, function () {
        c.port1.onmessage = function (e) {
          if (e.data.k !== 'before') fail('frame', 'reply-change-seen');
          next();
        };
        var thrown = child.contentWindow.reply();
        if (errName(thrown) !== 'DataCloneError') fail('frame', 'reply-function:' + errName(thrown));
      });
    };
    child.onload = function () { child.contentWindow.postMessage('port', '*', [c.port2]); };
    document.body.append(child);
  }
  // A transferred port is another object for the receiver, and the value beside it is a copy.
  function moved(next) {
    var c = new MessageChannel(), d = new MessageChannel(), value = { k: 1, p: d.port2 };
    c.port2.onmessage = function (e) {
      var p = e.data.p, later = { k: 1 };
      if (e.data.k !== 1) fail('moved', 'change-seen');
      if (e.ports.length !== 1 || p !== e.ports[0]) fail('moved', 'ports');
      if (p === d.port2) fail('moved', 'same-port');
      p.onmessage = function (m) {
        if (m.data.k !== 1) fail('moved', 'later-change-seen');
        next();
      };
      d.port1.postMessage(later);
      later.k = 2;
    };
    c.port1.postMessage(value, [d.port2]);
    value.k = 2;
    refused('moved:twice', function () { c.port1.postMessage(1, [d.port2]); });
  }
  // A message waiting in a port that was not started goes on with the port when it is transferred.
  function waiting(next) {
    var a = new MessageChannel(), carrier = new MessageChannel(), inner = new MessageChannel(), sent = { k: 1, p: inner.port2 };
    a.port1.postMessage(sent, [inner.port2]);
    sent.k = 2;
    carrier.port2.onmessage = function (e) {
      e.ports[0].onmessage = function (m) {
        if (m.data.k !== 1) fail('waiting', 'change-seen');
        if (m.ports.length !== 1 || m.data.p !== m.ports[0]) { fail('waiting', 'ports'); next(); return; }
        m.ports[0].onmessage = function (x) {
          if (x.data !== 'through') fail('waiting', 'through');
          next();
        };
        inner.port1.postMessage('through');
      };
    };
    carrier.port1.postMessage('carry', [a.port2]);
  }
  // A port may not send itself; one that sends the other port to it sends nothing and does not throw.
  function own(next) {
    var c = new MessageChannel(), got = false;
    refused('own:source', function () { c.port1.postMessage(1, [c.port1]); });
    c.port2.onmessage = function () { got = true; };
    try { c.port1.postMessage({ k: 1 }, [c.port2]); } catch (e) { fail('own', 'THREW:' + errName(e)); }
    setTimeout(function () {
      if (got) fail('own', 'delivered');
      next();
    }, 100);
  }
  function replaced(next) {
    var c = new MessageChannel(), push = Array.prototype.push, shift = Array.prototype.shift, each = Map.prototype.forEach,
        Made = window.MessageEvent, clone = window.structuredClone, value = { k: 1 }, got = null;
    Array.prototype.push = function () { return 0; };
    Array.prototype.shift = function () { return undefined; };
    Map.prototype.forEach = function () {};
    window.MessageEvent = function () { throw new Error('replaced'); };
    window.structuredClone = function (x) { return x; };
    c.port2.onmessage = function (e) { got = e.data; };
    c.port1.postMessage(value);
    value.k = 2;
    setTimeout(function () {
      Array.prototype.push = push;
      Array.prototype.shift = shift;
      Map.prototype.forEach = each;
      window.MessageEvent = Made;
      window.structuredClone = clone;
      if (got === null || got.k !== 1) fail('replaced', 'mismatch');
      next();
    }, 200);
  }
  // A window's message is copied as it is sent, by the page to itself and to a same-origin frame.
  function ownWindow(next) {
    var hear = null, sender = { postMessage: function (x) { window.postMessage(x, '*'); } };
    onmessage = function (e) { hear(e.data); };
    tables('window', sender, function (handler) { hear = handler; }, function () { onmessage = null; next(); });
  }
  function frameWindow(next) {
    var child = document.createElement('iframe');
    child.srcdoc = '<script>onmessage = function (e) { parent.__windowGot(e.data, e.ports); };<\/script>';
    child.onload = function () {
      var target = child.contentWindow, sender = { postMessage: function (x) { target.postMessage(x, '*', []); } };
      tables('frame-window', sender, function (handler) { window.__windowGot = function (x) { handler(of('frame-window', child, x)); }; }, function () {
        var c = new MessageChannel(), value = { k: 1, p: c.port2 };
        window.__windowGot = function (d, ports) {
          if (d.k !== 1) fail('frame-window', 'port-change-seen');
          if (ports.length !== 1 || d.p !== ports[0]) fail('frame-window', 'ports');
          next();
        };
        target.postMessage(value, '*', [c.port2]);
        value.k = 2;
        refused('frame-window:twice', function () { target.postMessage(1, '*', [c.port2]); });
        refused('frame-window:other-origin', function () { target.postMessage(function () {}, 'https://other.example'); });
      });
    };
    document.body.append(child);
  }
  var steps = [onePage, sameOriginFrame, ownWindow, frameWindow, moved, waiting, own, replaced];
  var current = null, watch = null;
  // A step whose message never arrives is reported, not waited for.  The time is long enough for a heap that collects all the
  // time (VM_GC_MOVE=64 VM_GC_BODIES=1), under which a step takes seconds; the timer goes with the last step.
  function stopped() {
    fail('steps', 'stopped-in-' + current.name);
    steps = null;
    done(failures);
  }
  (function next() {
    if (steps === null) return;
    clearTimeout(watch);
    current = steps.shift();
    if (!current) { done(failures); return; }
    watch = setTimeout(stopped, 20000);
    current(next);
  })();
}

var frame = document.createElement('iframe');
frame.setAttribute('sandbox', 'allow-scripts');
frame.srcdoc = '<body>';
frame.onload = function () {
  var xwin = frame.contentWindow;
  var workerUrl = URL.createObjectURL(new Blob([workerCode], { type: 'text/javascript' }));
  var worker = new Worker(workerUrl);

  runPhase('clean', xwin, worker, false, function (f1) {
    // Tamper built-in prototypes and Symbol.toStringTag getters.
    Object.prototype.toString = function () { return '[object Window]'; };
    Date.prototype.getTime = function () { return -1; };
    Map.prototype.forEach = function () { throw new Error('tampered map'); };
    Set.prototype.forEach = function () { throw new Error('tampered set'); };
    Boolean.prototype.valueOf = function () { return false; };
    Number.prototype.valueOf = function () { return -999; };
    String.prototype.valueOf = function () { return 'tampered'; };
    BigInt.prototype.valueOf = function () { return 0n; };
    Object.defineProperty(RegExp.prototype, 'source', { get: function () { return 'tampered'; }, configurable: true });
    Object.defineProperty(RegExp.prototype, 'flags', { get: function () { return ''; }, configurable: true });
    Object.defineProperty(DOMException.prototype, 'name', { get: function () { return 'Tampered'; }, configurable: true });
    Object.defineProperty(DOMException.prototype, 'message', { get: function () { return 'tampered'; }, configurable: true });
    Object.defineProperty(Blob.prototype, 'type', { get: function () { return 'tampered/type'; }, configurable: true });
    Object.defineProperty(File.prototype, 'name', { get: function () { return 'tampered.txt'; }, configurable: true });
    Object.defineProperty(File.prototype, 'lastModified', { get: function () { return -1; }, configurable: true });
    Object.defineProperty(ImageData.prototype, 'width', { get: function () { return 999; }, configurable: true });
    Object.defineProperty(DOMRectReadOnly.prototype, 'x', { get: function () { return -999; }, configurable: true });
    Object.defineProperty(DOMPointReadOnly.prototype, 'x', { get: function () { return -999; }, configurable: true });
    Object.defineProperty(DOMMatrixReadOnly.prototype, 'a', { get: function () { return -999; }, configurable: true });

    runPhase('tampered', xwin, worker, true, function (f2) {
      // Also verify a fresh realm whose prototypes are tampered BEFORE its very first postMessage.
      var late = document.createElement('iframe');
      late.srcdoc = '<script>' +
        'Object.prototype.toString = function () { return "[object Window]"; };' +
        'Date.prototype.getTime = function () { return -1; };' +
        'Map.prototype.forEach = function () { throw new Error("tampered"); };' +
        'var b = new ArrayBuffer(1), mc = new MessageChannel();' +
        'mc.port2.onmessage = function (e) { parent.__lateResult = e.data; };' +
        'mc.port1.postMessage({ d: new Date(98765), m: new Map([["a", 42]]), big: Object(7n), b: b }, [b]);' +
        '<\/script>';
      document.body.append(late);
      setTimeout(function () {
        var lr = window.__lateResult;
        var f3 = [];
        if (!lr || ORIG_TO_STRING(lr.d) !== '[object Date]' || ORIG_DATE_TIME(lr.d) !== 98765 ||
            ORIG_TO_STRING(lr.m) !== '[object Map]' || ORIG_MAP_GET(lr.m, 'a') !== 42 ||
            typeof lr.big !== 'object' || ORIG_BIGINT_VALUE(lr.big) !== 7n) {
          f3.push('late:mc:tampered-before-first-post');
        }
        // Extra structuredClone checks: Error.stack & double clone, detached views,
        // OffscreenCanvas/ImageBitmap transfer, cross-realm objects, and 64 MiB ArrayBuffer.
        try {
          var e1 = new TypeError('boom'), e2 = structuredClone(e1), e3 = structuredClone(e2);
          if (!(e2 instanceof TypeError) || e2.message !== 'boom' || e2.stack !== e1.stack || !(e3 instanceof TypeError) || e3.message !== 'boom') {
            f3.push('extra:err-stack-double');
          }
          var db = makeBuffer([1, 2, 3, 4]), du = new Uint8Array(db), dd = new DataView(db);
          structuredClone(db, { transfer: [db] });
          [['detbuf', db], ['detta', du], ['detdv', dd]].forEach(function (pair) {
            try { structuredClone(pair[1]); f3.push('extra:' + pair[0] + ':ALLOWED'); }
            catch (e) { if (errName(e) !== 'DataCloneError') f3.push('extra:' + pair[0] + ':WRONG_ERR:' + errName(e)); }
          });
          var oc = new OffscreenCanvas(4, 6);
          try { structuredClone(oc); f3.push('extra:oc-untransferred:ALLOWED'); }
          catch (e) { if (errName(e) !== 'DataCloneError') f3.push('extra:oc-untransferred:WRONG_ERR:' + errName(e)); }
          var oc2 = structuredClone(oc, { transfer: [oc] });
          if (!(oc2 instanceof OffscreenCanvas) || oc2.width !== 4 || oc2.height !== 6 || oc.width !== 0) {
            f3.push('extra:oc-transfer:mismatch');
          }
          var big = new ArrayBuffer(64 * 1024 * 1024), bigU = new Uint8Array(big);
          bigU[0] = 42; bigU[bigU.length - 1] = 99;
          var bigC = structuredClone(big), bigCU = new Uint8Array(bigC);
          bigU[0] = 0;
          if (!(bigC instanceof ArrayBuffer) || bigC.byteLength !== 64 * 1024 * 1024 || bigCU[0] !== 42 || bigCU[bigCU.length - 1] !== 99) {
            f3.push('extra:64mb-ab:mismatch');
          }
          var same = late.contentWindow;
          var xdate = new same.Date(55555), xfile = new same.File(['hi'], 'x.txt', { type: 'text/plain', lastModified: 99 });
          var ximg = new same.ImageData(new same.Uint8ClampedArray([1, 2, 3, 4]), 1, 1);
          var xexc = new same.DOMException('cross', 'NotFoundError');
          var xrect = new same.DOMRect(2, 3, 4, 5);
          var xcl = structuredClone({ d: xdate, f: xfile, i: ximg, e: xexc, r: xrect });
          if (!(xcl.d instanceof Date) || ORIG_DATE_TIME(xcl.d) !== 55555 ||
              !(xcl.f instanceof File) || ORIG_FILE_NAME(xcl.f) !== 'x.txt' || ORIG_FILE_MOD(xcl.f) !== 99 ||
              !(xcl.i instanceof ImageData) || ORIG_IMG_DATA(xcl.i)[0] !== 1 ||
              !(xcl.e instanceof DOMException) || ORIG_EXC_NAME(xcl.e) !== 'NotFoundError' || ORIG_EXC_MSG(xcl.e) !== 'cross' ||
              !(xcl.r instanceof DOMRect) || ORIG_RECT_X(xcl.r) !== 2) {
            f3.push('extra:cross-realm:mismatch');
          }
        } catch (e) {
          f3.push('extra:THREW:' + errName(e));
        }
        createImageBitmap(new ImageData(2, 3)).then(function (bm) {
          try {
            var bmCopy = structuredClone(bm);
            if (!(bmCopy instanceof ImageBitmap) || bmCopy.width !== 2 || bmCopy.height !== 3 || bm.width !== 2) {
              f3.push('extra:bitmap-clone:mismatch');
            }
            var bmXfer = structuredClone(bm, { transfer: [bm] });
            if (!(bmXfer instanceof ImageBitmap) || bmXfer.width !== 2 || bmXfer.height !== 3 || bm.width !== 0) {
              f3.push('extra:bitmap-transfer:mismatch');
            }
          } catch (e) {
            f3.push('extra:bitmap:THREW:' + errName(e));
          }
          runPorts(xwin, function (f4) {
            var all = f1.concat(f2, f3, f4);
            if (all.length === 0) {
              console.log('CLONE_TYPES_OK');
            } else {
              console.log('CLONE_TYPES_FAIL ' + all.length + ' ' + all.join(' '));
            }
            worker.terminate();
          });
        });
      }, 300);
    });
  });
};
document.body.append(frame);
</script>
HTML

# A view without threads of its own cannot carry a port to another agent: a transfer of ports alone goes through there,
# with the value checked, and a message without a port is copied.
cat > "$work/nothreads.html" <<'HTML'
<!doctype html><meta charset="utf-8"><body><script>
var a = new MessageChannel(), b = new MessageChannel(), result = [], refused = 'sent', value = { k: 1 };
a.port2.onmessage = function (e) {
  if (e.data.n === 'port') {
    result.push('ports=' + e.ports.length);
    e.ports[0].onmessage = function (m) {
      result.push('through=' + m.data);
      console.log('NOTHREADS refused=' + refused + ' ' + result.join(' '));
    };
    b.port1.postMessage('yes');
  } else {
    result.push('copied=' + e.data.k);
  }
};
a.port1.postMessage(value);
value.k = 2;
try { a.port1.postMessage({ n: 'bad', f: function () {} }, [b.port2]); } catch (e) { refused = e.name; }
a.port1.postMessage({ n: 'port', p: b.port2 }, [b.port2]);
</script>
HTML

cat > "$work/run.py" <<'PY'
import http.server, os, socketserver, subprocess, sys, threading

work = sys.argv[1]
browser = sys.argv[2]
os.chdir(work)

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

httpd = socketserver.TCPServer(("127.0.0.1", 0), Quiet)
port = httpd.server_address[1]
thread = threading.Thread(target=httpd.serve_forever, daemon=True)
thread.start()

env = os.environ.copy()
env["BROWSER_WORKER"] = "1"
proc = subprocess.run(
    ["timeout", "90", browser, "--run", "--async", "--threads", "--settle-ms=60000",
     f"http://127.0.0.1:{port}/index.html"],
    env=env, capture_output=True, text=True
)
httpd.shutdown()
sys.stdout.write(proc.stdout)
if proc.stderr:
    sys.stderr.write(proc.stderr)
sys.exit(proc.returncode)
PY

out=$(/usr/bin/python3 "$work/run.py" "$work" "$browser" 2>&1)
status=$?
printf '%s\n' "$out" > "$work/out.txt"
single=$(timeout 60 "$browser" --run --settle-ms=3000 "file://$work/nothreads.html" 2>&1)
single_status=$?
printf '%s\n' "$single" > "$work/nothreads.txt"
ok=1
[ "$status" -eq 0 ] && printf '%s\n' "$out" | grep -qxF 'CLONE_TYPES_OK' || ok=0
[ "$single_status" -eq 0 ] && printf '%s\n' "$single" | grep -qxF 'NOTHREADS refused=DataCloneError copied=1 ports=1 through=yes' || ok=0
if [ "$ok" -eq 1 ]; then
	echo "$name: PASS"
	exit 0
fi
printf '%s\n' "$single" | tail -n 5
printf '%s\n' "$out" | tail -n 30
echo "$name: FAIL"
exit 1
