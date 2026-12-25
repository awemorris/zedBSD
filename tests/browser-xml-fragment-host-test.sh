#!/bin/sh
# Checks XML fragment parsing for innerHTML, insertAdjacentHTML, and
# Range.createContextualFragment on the Linux host.
# Last line: browser-xml-fragment-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xml-fragment}
[ -x "$browser" ] || { echo "browser-xml-fragment-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=ctrl></div>
<script>
function T(k, f) {
  var v;
  try { v = f(); } catch (e) { v = 'EX ' + e.name; }
  console.log('@@ ' + k + ' = ' + JSON.stringify(v));
}
function xp(s, t) { return new DOMParser().parseFromString(s, t || 'application/xml'); }
var S = new XMLSerializer();

T('xml innerHTML case', function () {
  var d = xp('<a/>'), e = d.documentElement;
  e.innerHTML = '<B x="1"/>';
  return e.firstChild.nodeName + '|' + e.innerHTML;
});
T('xml innerHTML bad keeps tree', function () {
  var d = xp('<a><k/></a>'), e = d.documentElement, errs = [];
  try { e.innerHTML = '<br>'; errs.push('no'); } catch (x) { errs.push(x.name); }
  try { e.innerHTML = '&nbsp;'; errs.push('no'); } catch (x) { errs.push(x.name); }
  return errs.join(',') + '|' + e.innerHTML;
});
T('xml multi root and text', function () {
  var d = xp('<a xmlns="u"/>'), e = d.documentElement;
  e.innerHTML = 'hi<B/><C/>bye';
  return e.childNodes.length + '|' + e.childNodes[1].namespaceURI + '|' + S.serializeToString(d);
});
T('xml adj ns', function () {
  var d = xp('<a xmlns="u"/>');
  d.documentElement.insertAdjacentHTML('beforeend', '<c/>');
  return S.serializeToString(d);
});
T('xml adj prefix', function () {
  var d = xp('<p:a xmlns:p="u1"><b/></p:a>');
  d.documentElement.firstChild.insertAdjacentHTML('afterend', '<p:c/>');
  return d.documentElement.lastChild.namespaceURI + '|' + S.serializeToString(d);
});
T('xml contextual fragment', function () {
  var d = xp('<a xmlns="u"/>'), r = d.createRange();
  r.selectNode(d.documentElement.appendChild(d.createElement('q')));
  var f = r.createContextualFragment('<b/>');
  return f.firstChild.nodeName + '|' + f.firstChild.namespaceURI;
});
T('html control', function () {
  var c = document.getElementById('ctrl');
  c.innerHTML = '<B>a&nbsp;b<br></B>';
  return c.firstChild.nodeName + '|' + c.innerHTML;
});

onload = function () {
  T('post-render xml mutate', function () {
    var d = xp('<r xmlns="u2"><x/></r>');
    d.documentElement.insertAdjacentHTML('afterbegin', '<Y/>');
    var r = d.createRange();
    r.selectNodeContents(d.documentElement);
    var f = r.createContextualFragment('t<Z/>');
    d.documentElement.appendChild(f);
    return S.serializeToString(d);
  });
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ xml innerHTML case = "B|<B x=\"1\"/>"
@@ xml innerHTML bad keeps tree = "SyntaxError,SyntaxError|<k/>"
@@ xml multi root and text = "4|u|<a xmlns=\"u\">hi<B/><C/>bye</a>"
@@ xml adj ns = "<a xmlns=\"u\"><c/></a>"
@@ xml adj prefix = "u1|<p:a xmlns:p=\"u1\"><b/><p:c/></p:a>"
@@ xml contextual fragment = "b|u"
@@ html control = "B|<b>a&nbsp;b<br></b>"
@@ post-render xml mutate = "<r xmlns=\"u2\"><Y/><x/>t<Z/></r>"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-xml-fragment-host-test: PASS"
  exit 0
fi
echo "browser-xml-fragment-host-test: FAIL"
exit 1
