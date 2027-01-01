#!/bin/sh
# Checks that RadioNodeList instances returned for duplicate form control names
# are cached per form and name, remain live, preserve expandos, and fall back
# to the single element when only one control matches.
# Last line: browser-radio-node-list-cache-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-radio-node-list-cache}
[ -x "$browser" ] || { echo "browser-radio-node-list-cache-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<form id=f>
  <input type=radio name=r value=1>
  <input type=radio name=r value=2>
  <input name=one>
</form>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

var e = f.elements;
T('same', [e.r === e.r, f.r === f.r, e.namedItem('r') === e.r, e.r.constructor.name, e.one === e.one].join(','));

e.r.zz = 5;
T('expando', f.elements.r.zz);

var a = f.elements.r;
var extra = document.createElement('input');
extra.type = 'radio';
extra.name = 'r';
f.append(extra);
var live = [a.length, a === f.elements.r];
extra.remove();
live.push(a.length);
f.children[0].name = '';
live.push(f.elements.r === a, f.elements.r.tagName);
f.children[0].name = 'r';
live.push(f.elements.r === a, f.elements.r.zz);
T('live', live.join(','));

T('single control', e.one.tagName);

onload = function () {
  var c = document.createElement('input');
  c.type = 'radio';
  c.name = 'r';
  f.append(c);
  var sameAfter = f.elements.r === a && a.length === 3 && a.zz === 5;
  c.remove();
  T('post-render mutate', sameAfter && a.length === 2);
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ same = "true,true,true,RadioNodeList,true"
@@ expando = 5
@@ live = "3,true,2,false,INPUT,true,5"
@@ single control = "INPUT"
@@ post-render mutate = true
EXPECTED

timeout 60 "$browser" --run --settle-ms=20000 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-radio-node-list-cache-host-test: PASS"
  exit 0
fi
echo "browser-radio-node-list-cache-host-test: FAIL"
exit 1
