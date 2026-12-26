#!/bin/sh
# Checks HTMLTemplateElement reflected declarative shadow DOM attributes
# (shadowRootMode, shadowRootDelegatesFocus, shadowRootClonable,
# shadowRootSerializable, shadowRootSlotAssignment) on the Linux host.
# Last line: browser-template-shadow-attrs-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-template-shadow-attrs}
[ -x "$browser" ] || { echo "browser-template-shadow-attrs-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<template id=tpl><span>hi</span></template>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

var t = document.createElement('template');
var o = [t.shadowRootMode, t.shadowRootDelegatesFocus, t.shadowRootClonable, t.shadowRootSerializable, t.shadowRootSlotAssignment];
t.shadowRootMode = 'OPEN';
o.push(t.getAttribute('shadowrootmode'), t.shadowRootMode);
t.shadowRootMode = 'zz';
o.push(t.shadowRootMode);
t.shadowRootClonable = true;
t.shadowRootDelegatesFocus = 1;
t.shadowRootSerializable = 'x';
o.push(t.outerHTML);
t.shadowRootClonable = false;
o.push(t.hasAttribute('shadowrootclonable'));
t.shadowRootSlotAssignment = 'MANUAL';
o.push(t.shadowRootSlotAssignment);
t.shadowRootSlotAssignment = 'bad';
o.push(t.shadowRootSlotAssignment);
T('idl', o.join('|'));

T('control content', document.getElementById('tpl').content.firstChild.textContent);

onload = function () {
  var el = document.getElementById('tpl');
  el.shadowRootMode = 'closed';
  el.shadowRootClonable = true;
  T('post-render mutate', [el.shadowRootMode, el.getAttribute('shadowrootmode'), el.shadowRootClonable].join('|'));
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ idl = "|false|false|false||OPEN|open||<template shadowrootmode=\"zz\" shadowrootclonable=\"\" shadowrootdelegatesfocus=\"\" shadowrootserializable=\"\"></template>|false|manual|"
@@ control content = "hi"
@@ post-render mutate = "closed|closed|true"
EXPECTED

timeout 60 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-template-shadow-attrs-host-test: PASS"
  exit 0
fi
echo "browser-template-shadow-attrs-host-test: FAIL"
exit 1
