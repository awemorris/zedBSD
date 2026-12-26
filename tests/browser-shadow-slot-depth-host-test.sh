#!/bin/sh
# Checks that dom_slot_first walks shadow trees non-recursively (200,000 depth
# without stack overflow), preserves tree order, and respects slot removal.
# Last line: browser-shadow-slot-depth-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-shadow-slot-depth.XXXXXX")}
[ -x "$browser" ] || { echo "browser-shadow-slot-depth-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=ctrl></div>
<script>
function T(k, v) { console.log('@@ ' + k + ' = ' + JSON.stringify(v)); }

(function () {
  var h = document.createElement('div');
  var sr = h.attachShadow({ mode: 'open' });
  var depth = 200000, step = 5000, root = null, sl = null, i, piece, leaf;
  for (i = 0; i < depth; i += step) {
    piece = document.createElement('div');
    piece.innerHTML = '<div>'.repeat(step) + (i === 0 ? '<slot></slot>' : '');
    piece = piece.firstChild;
    leaf = piece;
    while (leaf.firstChild) leaf = leaf.firstChild;
    if (i === 0) {
      sl = leaf;
    } else {
      leaf.appendChild(root);
    }
    root = piece;
  }
  sr.appendChild(root);
  var txt = document.createTextNode('x');
  h.appendChild(txt);
  T('depth 200k', txt.assignedSlot === sl);
  sl.remove();
})();

(function () {
  var h = document.getElementById('ctrl');
  var sr = h.attachShadow({ mode: 'open' });
  var a = document.createElement('div');
  var s1 = document.createElement('slot');
  s1.id = 'first';
  var s2 = document.createElement('slot');
  s2.id = 'second';
  a.appendChild(s1);
  sr.appendChild(a);
  sr.appendChild(s2);
  var span = document.createElement('span');
  h.appendChild(span);
  var firstId = span.assignedSlot && span.assignedSlot.id;
  a.remove();
  var afterId = span.assignedSlot && span.assignedSlot.id;
  T('tree order control', firstId + '|' + afterId);
})();

onload = function () {
  var h = document.getElementById('ctrl');
  var s0 = document.createElement('slot');
  s0.id = 'prepended';
  h.shadowRoot.insertBefore(s0, h.shadowRoot.firstChild);
  T('post-render prepend', h.firstChild.assignedSlot && h.firstChild.assignedSlot.id);
};
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@@ depth 200k = true
@@ tree order control = "first|second"
@@ post-render prepend = "prepended"
EXPECTED

timeout 120 "$browser" --run --settle-ms=600 "file://$work/page.html" > "$work/out.log" 2>&1
grep '^@@' "$work/out.log" > "$work/out"
if diff "$work/expected" "$work/out"; then
  echo "browser-shadow-slot-depth-host-test: PASS"
  exit 0
fi
echo "browser-shadow-slot-depth-host-test: FAIL"
exit 1
