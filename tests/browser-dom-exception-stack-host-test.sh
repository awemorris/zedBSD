#!/bin/sh
# Checks that engine-thrown DOMExceptions carry a non-enumerable own stack
# property whose first line is "<name>: <message>", while new DOMException()
# does not.
# Last line: browser-dom-exception-stack-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-dom-exception-stack}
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

T('new DOMException control', function () {
  var e = new DOMException('m', 'n');
  return [e.name, e.message, e.hasOwnProperty('stack'), typeof e.stack].join('|');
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
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ engine throw stack = "InvalidCharacterError|true|string|true|true|true"
@@ stack writable = "custom"
@@ new DOMException control = "n|m|false|undefined"
@@ post-render throw = "HierarchyRequestError|true|true"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-dom-exception-stack-host-test: PASS"
  exit 0
fi
echo "browser-dom-exception-stack-host-test: FAIL"
exit 1
