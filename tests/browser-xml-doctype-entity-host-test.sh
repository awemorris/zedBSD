#!/bin/sh
# Checks XML DOCTYPE preservation, internal subset general entities (including
# nesting, cycle rejection, and expansion limit), and DOMParser error document
# shape on the Linux host.
# Last line: browser-xml-doctype-entity-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-xml-doctype-entity.XXXXXX")}
[ -x "$browser" ] || { echo "browser-xml-doctype-entity-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<script>
function T(k, f) {
  var v;
  try { v = f(); } catch (e) { v = 'EX ' + e.name; }
  console.log('@@ ' + k + ' = ' + JSON.stringify(v));
}
function xp(s, t) { return new DOMParser().parseFromString(s, t || 'application/xml'); }
var X = 'http://www.w3.org/1999/xhtml';

T('doctype pub sys', function () {
  var d = xp('<!DOCTYPE foo PUBLIC "a" "b"><foo/>');
  return [d.doctype && d.doctype.name, d.doctype && d.doctype.publicId, d.doctype && d.doctype.systemId, d.childNodes.length, new XMLSerializer().serializeToString(d)].join('|');
});
T('entity simple', function () {
  var d = xp('<!DOCTYPE foo [<!ENTITY x "y">]><foo>&x;</foo>');
  return [d.doctype && d.doctype.name, d.documentElement.textContent, d.childNodes.length].join('|');
});
T('entity nested and first wins', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY a "ok"><!ENTITY a "no"><!ENTITY b "[&a;]">]><r>&b;</r>');
  return d.documentElement.textContent;
});
T('entity cycle rejected', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY a "&b;"><!ENTITY b "&a;">]><r>&a;</r>');
  return d.getElementsByTagName('parsererror').length;
});
T('entity expansion cap', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY a "0123456789"><!ENTITY b "&a;&a;&a;&a;&a;&a;&a;&a;&a;&a;"><!ENTITY c "&b;&b;&b;&b;&b;&b;&b;&b;&b;&b;"><!ENTITY d "&c;&c;&c;&c;&c;&c;&c;&c;&c;&c;"><!ENTITY e "&d;&d;&d;&d;&d;&d;&d;&d;&d;&d;">]><r>&e;</r>');
  return d.getElementsByTagName('parsererror').length;
});
T('entity empty nested cap', function () {
  var decls = ['<!ENTITY e0 "">'];
  for (var i = 1; i <= 9; i++) {
    var prev = '&e' + (i - 1) + ';';
    decls.push('<!ENTITY e' + i + ' "' + prev.repeat(10) + '">');
  }
  var d = xp('<!DOCTYPE r [' + decls.join('') + ']><r>&e9;</r>');
  return d.getElementsByTagName('parsererror').length;
});
T('entity markup element', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY e "<b>x</b>y">]><r>&e;</r>');
  var r = d.documentElement;
  return [r.childNodes.length, r.firstChild.nodeName, r.firstChild.textContent, r.lastChild.data].join('|');
});
T('entity charref markup and comment', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY e "&#60;b/>"><!ENTITY c "<!--hi-->">]><r>&e;&c;</r>');
  var r = d.documentElement;
  return [r.childNodes.length, r.firstChild.nodeName, r.lastChild.nodeType, r.lastChild.data].join('|');
});
T('entity unclosed rejected', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY u "<b>">]><r>&u;</b></r>');
  return d.getElementsByTagName('parsererror').length;
});
T('entity lt in attr rejected', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY a "&#60;">]><r k="&a;"/>');
  return d.getElementsByTagName('parsererror').length;
});
T('partial before start-tag error', function () {
  var d1 = xp('<r><a>1</a><b k="&z;"></b></r>'), r1 = d1.documentElement;
  var d2 = xp('<r><p:a/></r>'), r2 = d2.documentElement;
  return [
    r1.nodeName, r1.childNodes.length, r1.firstChild.nodeName, r1.childNodes[1].nodeName, r1.childNodes[1].textContent,
    r2.nodeName, r2.childNodes.length, r2.firstChild.nodeName
  ].join('|');
});
T('entity external ignored', function () {
  var d = xp('<!DOCTYPE r [<!ENTITY ext SYSTEM "file:///etc/passwd">]><r>&ext;</r>');
  return d.getElementsByTagName('parsererror').length;
});
T('bad partial root', function () {
  var d = xp('<a><b></a>'), r = d.documentElement;
  return [r.nodeName, r.namespaceURI, d.getElementsByTagName('parsererror').length, r.childNodes.length, r.firstChild.nodeName].join('|');
});
T('bad no root', function () {
  var d = xp('<a b/>'), r = d.documentElement;
  return [r.nodeName, r.namespaceURI, d.getElementsByTagName('parsererror').length, r.childNodes.length, r.firstChild.nodeName].join('|');
});
T('bad svg', function () {
  var d = xp('<svg xmlns="http://www.w3.org/2000/svg"><g></svg>'), r = d.documentElement;
  return [r.nodeName, r.namespaceURI, d.getElementsByTagName('parsererror').length, r.childNodes.length, r.firstChild.nodeName].join('|');
});
T('bad xhtml', function () {
  var d = xp('<html xmlns="' + X + '"><body><p></body></html>', 'application/xhtml+xml');
  return [d.documentElement.nodeName, d.querySelector('parsererror') && d.querySelector('parsererror').parentNode.nodeName].join('|');
});
T('plain xml control', function () {
  var d = xp('<r>a&amp;b</r>');
  return [d.doctype === null, d.documentElement.textContent, d.childNodes.length].join('|');
});

onload = function () {
  T('post-render parse and mutate', function () {
    var d = xp('<!DOCTYPE r SYSTEM "s" [<!ENTITY g "hi">]><r>&g;</r>');
    d.documentElement.appendChild(d.createElement('c'));
    return [d.doctype.systemId, d.documentElement.firstChild.data, d.documentElement.childNodes.length].join('|');
  });
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ doctype pub sys = "foo|a|b|2|<!DOCTYPE foo PUBLIC \"a\" \"b\"><foo/>"
@@ entity simple = "foo|y|2"
@@ entity nested and first wins = "[ok]"
@@ entity cycle rejected = 1
@@ entity expansion cap = 1
@@ entity empty nested cap = 1
@@ entity markup element = "2|b|x|y"
@@ entity charref markup and comment = "2|b|8|hi"
@@ entity unclosed rejected = 1
@@ entity lt in attr rejected = 1
@@ partial before start-tag error = "r|2|parsererror|a|1|r|1|parsererror"
@@ entity external ignored = 1
@@ bad partial root = "a||1|2|parsererror"
@@ bad no root = "html|http://www.w3.org/1999/xhtml|1|1|body"
@@ bad svg = "html|http://www.w3.org/1999/xhtml|1|2|head"
@@ bad xhtml = "html|html"
@@ plain xml control = "true|a&b|1"
@@ post-render parse and mutate = "s|hi|2"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-xml-doctype-entity-host-test: PASS"
  exit 0
fi
echo "browser-xml-doctype-entity-host-test: FAIL"
exit 1
