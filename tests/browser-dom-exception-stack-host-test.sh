#!/bin/sh
# Checks that engine-thrown DOMExceptions carry a non-enumerable own stack
# property whose first line is "<name>: <message>", while new DOMException()
# does not, and that what the page puts in DOMException.prototype.constructor
# changes neither the property nor the function put there.
# Last line: browser-dom-exception-stack-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-dom-exception-stack.XXXXXX")}
[ -x "$browser" ] || { echo "browser-dom-exception-stack-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<script>
function T(k, f) {
  var v;
  try { v = f(); } catch (e) { v = 'EX ' + e.name; }
  console.log('@@ ' + k + ' = ' + JSON.stringify(v));
}

T('engine throw stack', function () {
  try {
    document.createElement('1bad');
  } catch (e) {
    var first = String(e.stack).split('\n')[0];
    return [
      e.name,
      e.hasOwnProperty('stack'),
      typeof e.stack,
      Object.keys(e).indexOf('stack') === -1,
      first === e.name + ': ' + e.message,
      String(e.stack).indexOf('\n    at ') !== -1
    ].join('|');
  }
});

T('stack writable', function () {
  try {
    document.querySelector('$');
  } catch (e) {
    e.stack = 'custom';
    return e.stack;
  }
});

T('shared getter across throws', function () {
  var e1, e2;
  try { document.createElement('1a'); } catch (e) { e1 = e; }
  try { document.createElement('div').removeChild(document.createElement('p')); } catch (e) { e2 = e; }
  var d1 = Object.getOwnPropertyDescriptor(e1, 'stack');
  var d2 = Object.getOwnPropertyDescriptor(e2, 'stack');
  return d1.get === d2.get && d1.set === d2.set && typeof d1.get === 'function';
});

T('redefined on one', function () {
  var e1 = thrown();
  var e2 = thrown();
  var before = Object.getOwnPropertyDescriptor(e2, 'stack');
  var after;
  Object.defineProperty(e1, 'stack', { get: function () { return 'mine'; } });
  Object.defineProperty(e1, 'stack', { set: undefined });
  after = Object.getOwnPropertyDescriptor(e2, 'stack');
  return [e1.stack, before.get === after.get, before.set === after.set,
    e2.stack.split('\n')[0] === e2.name + ': ' + e2.message, thrown().stack !== 'mine'].join('|');
});

T('new DOMException control', function () {
  var e = new DOMException('m', 'n');
  return [e.name, e.message, e.hasOwnProperty('stack'), typeof e.stack].join('|');
});

T('clone refusals', function () {
  var buffer = new ArrayBuffer(4);
  var channel = new MessageChannel();
  var refused = [];
  structuredClone(buffer, { transfer: [buffer] });
  [function () { channel.port1.postMessage(buffer, [buffer]); }, function () { structuredClone(function () {}); }].forEach(function (run) {
    try {
      run();
    } catch (e) {
      refused.push([e.name, e instanceof DOMException, e.stack.split('\n')[0] === e.name + ': ' + e.message].join(':'));
    }
  });
  return refused.join('|');
});

function thrown() {
  try { document.createElement('1bad'); } catch (e) { return e; }
}

T('replaced constructors', function () {
  var proto = DOMException.prototype;
  var own = proto.constructor;
  var resolve;
  var done = new Promise(function (r) { resolve = r; });
  var bad = [];
  var used;
  var list = {
    error: Error, date: Date, math: Math.max, plain: function () {}, bound: function () { return 7; }.bind(null),
    cls: class {}, resolve: resolve, revoke: Proxy.revocable({}, {}).revoke,
    getter: Object.getOwnPropertyDescriptor(Node.prototype, 'nodeType').get, number: 1, none: null
  };
  Object.keys(list).forEach(function (k) {
    var e;
    proto.constructor = list[k];
    e = thrown();
    if (e.name !== 'InvalidCharacterError' || String(e.stack).split('\n')[0] !== e.name + ': ' + e.message)
      bad.push(k);
  });
  used = [Error('m').message, typeof Date(), Math.max(1, 2), list.bound()];
  Object.defineProperty(proto, 'constructor', { configurable: true, get: function () { bad.push('called'); throw 1; } });
  if (typeof thrown().stack !== 'string')
    bad.push('throwing getter');
  delete proto.constructor;
  if (typeof thrown().stack !== 'string')
    bad.push('deleted');
  Object.defineProperty(proto, 'constructor', { configurable: true, writable: true, value: own });
  resolve(1);
  return [bad, used];
});

onload = function () {
  T('post-render throw', function () {
    try {
      document.body.appendChild(document.documentElement);
    } catch (e) {
      return [
        e.name,
        e.hasOwnProperty('stack'),
        String(e.stack).split('\n')[0] === e.name + ': ' + e.message
      ].join('|');
    }
  });

  /* The exceptions of a removed frame keep their stacks across collections. */
  T('removed frame', function () {
    var frame = document.body.appendChild(document.createElement('iframe'));
    var win = frame.contentWindow;
    var kept = [];
    var waste = [];
    var i;
    for (i = 0; i < 20; i++) {
      try { win.document.createElement('1bad'); } catch (e) { kept.push(e); }
    }
    frame.remove();
    win = frame = null;
    for (i = 0; i < 100000; i++)
      waste[i % 50] = { a: [i] };
    return kept.every(function (e) { return String(e.stack).indexOf(e.name + ': ') === 0; });
  });
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ engine throw stack = "InvalidCharacterError|true|string|true|true|true"
@@ stack writable = "custom"
@@ shared getter across throws = true
@@ redefined on one = "mine|true|true|true|true"
@@ new DOMException control = "n|m|false|undefined"
@@ clone refusals = "DataCloneError:true:true|DataCloneError:true:true"
@@ replaced constructors = [[],["m","string",2,7]]
@@ post-render throw = "HierarchyRequestError|true|true"
@@ removed frame = true
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-dom-exception-stack-host-test: PASS"
  exit 0
fi
echo "browser-dom-exception-stack-host-test: FAIL"
exit 1
