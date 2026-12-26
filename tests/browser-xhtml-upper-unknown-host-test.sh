#!/bin/sh
# Checks that uppercase HTML-namespace elements created with createElementNS
# use HTMLUnknownElement (including after cloneNode/importNode) while
# createElement() and lowercase createElementNS() keep their HTML interfaces.
# Last line: browser-xhtml-upper-unknown-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xhtml-upper-unknown}
[ -x "$browser" ] || { echo "browser-xhtml-upper-unknown-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=root></div>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }
var X = 'http://www.w3.org/1999/xhtml';

var e = document.createElementNS(X, 'IMG');
var o = [e.constructor.name, e.draggable, e.localName, e.tagName];
['A', 'INPUT', 'Div', 'TABLE', 'SCRIPT', 'TEMPLATE', 'Style'].forEach(function (n) {
  o.push(document.createElementNS(X, n).constructor.name);
});
T('upper', o.join(','));

var cl = e.cloneNode(true);
var d2 = document.implementation.createHTMLDocument('');
var im = d2.importNode(e, true);
T('clone and import', [cl.constructor.name, im.constructor.name].join(','));

var low = document.createElementNS(X, 'img');
T('control html', low.constructor.name + low.draggable + ',' + document.createElement('IMG').constructor.name);

var ta = document.createElementNS(X, 'TEXTAREA');
ta.append('q');
var tbl = root.appendChild(document.createElementNS(X, 'TABLE'));
T('text and table', [ta.value, getComputedStyle(tbl).display].join(','));

onload = function () {
  var post = document.createElementNS(X, 'IMG');
  root.appendChild(post);
  T('post-render', [post.constructor.name, post.draggable].join(','));
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ upper = "HTMLUnknownElement,false,IMG,IMG,HTMLUnknownElement,HTMLUnknownElement,HTMLUnknownElement,HTMLUnknownElement,HTMLUnknownElement,HTMLUnknownElement,HTMLUnknownElement"
@@ clone and import = "HTMLUnknownElement,HTMLUnknownElement"
@@ control html = "HTMLImageElementtrue,HTMLImageElement"
@@ text and table = ",inline"
@@ post-render = "HTMLUnknownElement,false"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-xhtml-upper-unknown-host-test: PASS"
  exit 0
fi
echo "browser-xhtml-upper-unknown-host-test: FAIL"
exit 1
