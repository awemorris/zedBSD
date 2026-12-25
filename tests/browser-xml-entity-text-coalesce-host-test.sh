#!/bin/sh
# Checks that XML internal general entity expansion coalesces adjacent text
# into a single Text node in O(N) time (including 4,096 consecutive entities),
# while keeping markup, CDATA, and comments as distinct nodes.
# Last line: browser-xml-entity-text-coalesce-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-xml-entity-text-coalesce.XXXXXX")}
[ -x "$browser" ] || { echo "browser-xml-entity-text-coalesce-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<script>
var p = new DOMParser();
function info(xml) {
  var d = p.parseFromString(xml, 'application/xml');
  var r = d.documentElement;
  var out = [];
  for (var n = r.firstChild; n; n = n.nextSibling) {
    out.push(n.nodeType + ':' + (n.nodeType === 1 ? n.tagName + '(' + n.childNodes.length + ')' : JSON.stringify(n.nodeValue)));
  }
  return r.childNodes.length + '[' + out.join(',') + ']';
}
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

T('text_ent', info('<!DOCTYPE r [<!ENTITY e "mid">]><r>t&e;t</r>'));
T('markup_ent', info('<!DOCTYPE r [<!ENTITY e "a<b>x</b>c">]><r>t&e;t</r>'));
T('empty_ent', info('<!DOCTYPE r [<!ENTITY e "">]><r>t&e;t</r>'));
T('empty_only', info('<!DOCTYPE r [<!ENTITY e "">]><r>&e;</r>'));
T('nested_text_ent', info('<!DOCTYPE r [<!ENTITY a "1"><!ENTITY b "x&a;y">]><r>p&b;q</r>'));
T('multi_ent', info('<!DOCTYPE r [<!ENTITY e "x">]><r>&e;&e;&e;</r>'));
T('ent_comment', info('<!DOCTYPE r [<!ENTITY e "a<!--c-->b">]><r>t&e;t</r>'));
T('ent_cdata', info('<!DOCTYPE r [<!ENTITY e "a<![CDATA[b]]>c">]><r>t&e;t</r>'));

/* Negative guard 1: CDATA remains a separate CDATASection node (nodeType 4). */
T('neg1_cdata', info('<r>a<![CDATA[b]]>c</r>'));

/* Negative guard 2: Comment splits surrounding text into 3 nodes. */
T('neg2_comment', info('<r>a<!--c-->b</r>'));

/* Negative guard 3: Numeric character reference and builtin entity merge into one Text node. */
T('neg3_charref', info('<r>a&#65;&amp;b</r>'));

/* 4,096 consecutive entities coalesce into 1 Text node in O(N). */
(function () {
  var xml = '<!DOCTYPE r [<!ENTITY e "x">]><r>' + '&e;'.repeat(4096) + '</r>';
  var t0 = performance.now();
  var d = p.parseFromString(xml, 'application/xml');
  var dt = performance.now() - t0;
  var r = d.documentElement;
  T('consec_4096', r.childNodes.length + '|' + r.firstChild.nodeValue.length + '|' + (dt < 5000));
  console.log('TIMING_4096_MS=' + dt.toFixed(2));
})();

onload = function () {
  T('post_render', info('<!DOCTYPE r [<!ENTITY e "Z">]><r>p&e;q</r>'));
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ text_ent = "1[3:\"tmidt\"]"
@@ markup_ent = "3[3:\"ta\",1:b(1),3:\"ct\"]"
@@ empty_ent = "1[3:\"tt\"]"
@@ empty_only = "0[]"
@@ nested_text_ent = "1[3:\"px1yq\"]"
@@ multi_ent = "1[3:\"xxx\"]"
@@ ent_comment = "3[3:\"ta\",8:\"c\",3:\"bt\"]"
@@ ent_cdata = "3[3:\"ta\",4:\"b\",3:\"ct\"]"
@@ neg1_cdata = "3[3:\"a\",4:\"b\",3:\"c\"]"
@@ neg2_comment = "3[3:\"a\",8:\"c\",3:\"b\"]"
@@ neg3_charref = "1[3:\"aA&b\"]"
@@ consec_4096 = "1|4096|true"
@@ post_render = "1[3:\"pZq\"]"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^TIMING_4096_MS=' "$work/out.log" || true
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-xml-entity-text-coalesce-host-test: PASS"
  exit 0
fi
echo "browser-xml-entity-text-coalesce-host-test: FAIL"
exit 1
