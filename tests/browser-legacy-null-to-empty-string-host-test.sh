#!/bin/sh
# Checks Web IDL [LegacyNullToEmptyString] behavior for Element.innerHTML,
# Element.outerHTML, ShadowRoot.innerHTML, HTMLObjectElement.border,
# HTMLIFrameElement.marginWidth/marginHeight, and related DOM/HTML setters,
# while ensuring undefined still converts to "undefined" and non-annotated
# APIs (insertAdjacentHTML, setHTMLUnsafe, createContextualFragment, etc.)
# still convert null to "null".
# Last line: browser-legacy-null-to-empty-string-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-legacy-null-to-empty-string-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-legacy-null-to-empty-string.XXXXXX")}
name=browser-legacy-null-to-empty-string-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>LegacyNullToEmptyString</title>
<body>
<script>
var failed = 0;
var vals = [
  ['null', null],
  ['undef', undefined],
  ['empty', ''],
  ['num', 42],
  ['obj', { toString: function () { return 'obj'; } }]
];

function checkAll(label, fn, wantNull) {
  var wants = {
    null: wantNull,
    undef: 'undefined',
    empty: '',
    num: '42',
    obj: 'obj'
  };
  for (var i = 0; i < vals.length; i++) {
    var k = vals[i][0];
    var v = vals[i][1];
    var got = fn(v);
    if (got !== wants[k]) {
      console.log('FAIL ' + label + '[' + k + ']: got=' + JSON.stringify(got) + ' want=' + JSON.stringify(wants[k]));
      failed = 1;
    }
  }
}

// [LegacyNullToEmptyString] setters:
checkAll('Element.innerHTML', function (v) {
  var d = document.createElement('div');
  d.innerHTML = '<span>x</span>';
  d.innerHTML = v;
  return d.innerHTML;
}, '');

checkAll('Element.outerHTML', function (v) {
  var p = document.createElement('div');
  var c = document.createElement('span');
  c.textContent = 'x';
  p.appendChild(c);
  c.outerHTML = v;
  return p.innerHTML;
}, '');

checkAll('ShadowRoot.innerHTML', function (v) {
  var h = document.createElement('div');
  var sr = h.attachShadow({ mode: 'open' });
  sr.innerHTML = '<span>x</span>';
  sr.innerHTML = v;
  return sr.innerHTML;
}, '');

checkAll('HTMLElement.innerText', function (v) {
  var d = document.createElement('div');
  d.textContent = 'x';
  d.innerText = v;
  return d.textContent;
}, '');

checkAll('HTMLElement.outerText', function (v) {
  var p = document.createElement('div');
  var c = document.createElement('span');
  c.textContent = 'x';
  p.appendChild(c);
  c.outerText = v;
  return p.textContent;
}, '');

checkAll('CharacterData.data', function (v) {
  var t = document.createTextNode('x');
  t.data = v;
  return t.data;
}, '');

checkAll('HTMLInputElement.value', function (v) {
  var el = document.createElement('input');
  el.value = 'x';
  el.value = v;
  return el.value;
}, '');

checkAll('HTMLTextAreaElement.value', function (v) {
  var el = document.createElement('textarea');
  el.value = 'x';
  el.value = v;
  return el.value;
}, '');

checkAll('HTMLObjectElement.border', function (v) {
  var el = document.createElement('object');
  el.border = '1';
  el.border = v;
  return el.border;
}, '');

checkAll('HTMLIFrameElement.marginWidth', function (v) {
  var el = document.createElement('iframe');
  el.marginWidth = '4';
  el.marginWidth = v;
  return el.marginWidth;
}, '');

checkAll('HTMLIFrameElement.marginHeight', function (v) {
  var el = document.createElement('iframe');
  el.marginHeight = '4';
  el.marginHeight = v;
  return el.marginHeight;
}, '');

// Non-[LegacyNullToEmptyString] controls must still convert null to "null":
checkAll('Element.insertAdjacentHTML', function (v) {
  var d = document.createElement('div');
  d.insertAdjacentHTML('beforeend', v);
  return d.innerHTML;
}, 'null');

checkAll('Element.setHTMLUnsafe', function (v) {
  var d = document.createElement('div');
  d.setHTMLUnsafe(v);
  return d.innerHTML;
}, 'null');

checkAll('Range.createContextualFragment', function (v) {
  var r = document.createRange();
  r.selectNodeContents(document.body);
  return r.createContextualFragment(v).textContent;
}, 'null');

checkAll('HTMLInputElement.defaultValue', function (v) {
  var el = document.createElement('input');
  el.defaultValue = v;
  return el.defaultValue;
}, 'null');

checkAll('HTMLTextAreaElement.defaultValue', function (v) {
  var el = document.createElement('textarea');
  el.defaultValue = v;
  return el.defaultValue;
}, 'null');

checkAll('HTMLOptionElement.text', function (v) {
  var el = document.createElement('option');
  el.text = v;
  return el.text;
}, 'null');

checkAll('HTMLTableElement.border', function (v) {
  var el = document.createElement('table');
  el.border = v;
  return el.border;
}, 'null');

// Template innerHTML = null clears template contents:
var tpl = document.createElement('template');
tpl.innerHTML = '<b>hi</b>';
tpl.innerHTML = null;
if (tpl.innerHTML !== '' || tpl.content.childNodes.length !== 0) {
  console.log('FAIL template.innerHTML: got=' + JSON.stringify(tpl.innerHTML));
  failed = 1;
}

console.log(failed ? 'LEGACY_NULL_FAIL' : 'LEGACY_NULL_PASS');
</script>
</body>
HTML

out=$(timeout 30 "$browser" --run --settle-ms=200 "$work/test.html" 2>&1) || {
	echo "$out"
	echo "$name: FAIL (run)"
	exit 1
}
echo "$out" | grep -q '^LEGACY_NULL_PASS$' || {
	echo "$out"
	echo "$name: FAIL"
	exit 1
}

echo "$name: PASS"
