#!/bin/sh
# Checks that innerHTML of HTML void elements (including legacy void elements)
# returns the empty string even when children are appended, while outerHTML,
# SVG elements, and XML serialization remain unchanged.
# Last line: browser-void-inner-html-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-void-inner-html}
[ -x "$browser" ] || { echo "browser-void-inner-html-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=box><br id=b></div>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

var voids = ['br','img','input','area','wbr','link','meta','hr','source','track','embed','col','base','param','frame','basefont','bgsound','keygen'];
T('void', voids.map(function (n) {
  var e = document.createElement(n);
  e.appendChild(document.createElement('b'));
  var w = document.createElement('div');
  w.append(e);
  return n + ':' + e.innerHTML + ':' + w.innerHTML;
}).join(' '));

var svgBr = document.createElementNS('http://www.w3.org/2000/svg', 'br');
svgBr.append('x');
var w2 = document.createElement('div');
w2.append(svgBr);
T('svg control', svgBr.innerHTML + '|' + w2.innerHTML);

var xmlBr = document.createElement('br');
xmlBr.append('x');
T('xml control', new XMLSerializer().serializeToString(xmlBr));

onload = function () {
  var b = document.getElementById('b');
  b.appendChild(document.createElement('span'));
  T('post-render mutate', b.innerHTML + '|' + b.outerHTML);
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ void = "br::<br> img::<img> input::<input> area::<area> wbr::<wbr> link::<link> meta::<meta> hr::<hr> source::<source> track::<track> embed::<embed> col::<col> base::<base> param::<param> frame::<frame> basefont::<basefont> bgsound::<bgsound> keygen::<keygen>"
@@ svg control = "x|<br>x</br>"
@@ xml control = "<br xmlns=\"http://www.w3.org/1999/xhtml\">x</br>"
@@ post-render mutate = "|<br id=\"b\">"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-void-inner-html-host-test: PASS"
  exit 0
fi
echo "browser-void-inner-html-host-test: FAIL"
exit 1
