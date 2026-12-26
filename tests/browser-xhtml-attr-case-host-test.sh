#!/bin/sh
# Checks that attribute name operations preserve case on XHTML elements in
# XML documents and fold to lowercase after adoption into HTML documents.
# Last line: browser-xhtml-attr-case-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xhtml-attr-case}
[ -x "$browser" ] || { echo "browser-xhtml-attr-case-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=ctrl></div>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }
var X = 'http://www.w3.org/1999/xhtml';

(function () {
  var d = new DOMParser().parseFromString('<div xmlns="' + X + '"/>', 'application/xhtml+xml');
  var e = d.documentElement, o = [];
  e.setAttribute('FOO', '1');
  o.push(e.attributes[e.attributes.length - 1].name, e.hasAttribute('FOO'), e.hasAttribute('foo'), e.getAttribute('foo'));
  e.toggleAttribute('BAR');
  o.push(e.hasAttribute('BAR'), e.getAttributeNames().join('+'));
  e.removeAttribute('foo');
  o.push(e.hasAttribute('FOO'));
  e.removeAttribute('FOO');
  o.push(e.hasAttribute('FOO'));
  o.push(d.createElement('DIV').localName, d.createAttribute('ABC').name, e.getAttributeNode('BAR') !== null, e.getAttributeNode('bar') === null);
  T('xhtml', o.join('|'));
})();

(function () {
  var d = new DOMParser().parseFromString('<div xmlns="' + X + '"/>', 'application/xhtml+xml');
  var e = document.adoptNode(d.documentElement);
  e.setAttribute('FOO', '1');
  T('adopted to html', e.getAttributeNames().join(','));
})();

(function () {
  var c = document.getElementById('ctrl');
  c.setAttribute('FOO', '1');
  T('html control', [c.getAttribute('foo'), c.hasAttribute('FOO'), c.getAttributeNames().join(',')].join('|'));
})();

onload = function () {
  var d = document.implementation.createDocument(X, 'div', null);
  var e = d.documentElement;
  e.setAttribute('MixedCase', 'v');
  T('post-render createDocument', [e.getAttribute('MixedCase'), e.getAttribute('mixedcase')].join('|'));
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ xhtml = "FOO|true|false||true|xmlns+FOO+BAR|true|false|DIV|ABC|true|true"
@@ adopted to html = "xmlns,foo"
@@ html control = "1|true|id,foo"
@@ post-render createDocument = "v|"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-xhtml-attr-case-host-test: PASS"
  exit 0
fi
echo "browser-xhtml-attr-case-host-test: FAIL"
exit 1
