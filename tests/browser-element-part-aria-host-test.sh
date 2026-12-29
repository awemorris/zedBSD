#!/bin/sh
# Checks Element.part (a DOMTokenList of the part attribute that ::part() follows) and the ARIA element reflections
# (ariaActiveDescendantElement, ariaControlsElements and the others): IDs of the element's tree, elements set by a
# script, the trees a set element may be seen from, and the frozen arrays.
# Last line: browser-element-part-aria-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-element-part-aria-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-element-part-aria-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-element-part-aria.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=sl></div><p id=A><b id=m1></b></p><p id=B><i id=m2></i></p><div id=host></div>
<script>
function name(v) { return v && v.nodeType ? v.id || v.localName : Array.isArray(v) ? '[' + v.map(name).join(',') + ']' : String(v); }
function T(k, f) {
  var v;
  try { v = f(); } catch (e) { v = 'THROW ' + e.name; }
  console.log('@ ' + k + ' = ' + name(v));
}
var $ = function (i) { return document.getElementById(i); };
var sl = $('sl'), A = $('A'), B = $('B'), m1 = $('m1'), host = $('host');
var sh = sl.attachShadow({ mode: 'open' });
sh.innerHTML = '<style>::slotted(*){}</style><em part="a b">x</em>';
var em = sh.querySelector('em');
T('part', function () { em.part.add('c'); return em.part.length + ' ' + em.getAttribute('part') + ' ' + em.part.constructor.name; });
T('put', function () { em.part = 'z'; return em.getAttribute('part') + ' ' + (em.part === em.part) + ' ' + em.part.contains('z'); });
T('css', function () {
  var st = document.createElement('style');
  st.textContent = '#sl::part(z){color:rgb(1,2,3)}';
  document.head.append(st);
  return getComputedStyle(em).color;
});
T('labelled', function () {
  A.ariaLabelledByElements = [B, m1];
  return name(A.ariaLabelledByElements) + ' "' + A.getAttribute('aria-labelledby') + '" ' + B.ariaDetailsElements;
});
T('same', function () { var a = A.ariaLabelledByElements; return (a === A.ariaLabelledByElements) + ' ' + Object.isFrozen(a); });
T('by id', function () { B.setAttribute('aria-controls', 'A zz\tm1'); return B.ariaControlsElements; });
T('by id change', function () { var a = B.ariaControlsElements; B.setAttribute('aria-controls', 'm1'); return (a !== B.ariaControlsElements) + ' ' + name(B.ariaControlsElements); });
T('dropped', function () { A.setAttribute('aria-labelledby', 'm2'); return A.ariaLabelledByElements; });
T('removed', function () { A.removeAttribute('aria-labelledby'); return A.ariaLabelledByElements; });
T('empty', function () { A.ariaFlowToElements = []; return name(A.ariaFlowToElements) + ' "' + A.getAttribute('aria-flowto') + '"'; });
T('active', function () {
  B.ariaActiveDescendantElement = m1;
  return name(B.ariaActiveDescendantElement) + ' "' + B.getAttribute('aria-activedescendant') + '"';
});
T('active null', function () { B.ariaActiveDescendantElement = null; return name(B.ariaActiveDescendantElement) + ' ' + B.hasAttribute('aria-activedescendant'); });
T('active id', function () { B.setAttribute('aria-activedescendant', 'm2'); return B.ariaActiveDescendantElement; });
var sr = host.attachShadow({ mode: 'open' });
sr.innerHTML = '<span id=inside></span><u id=m1></u>';
var inside = sr.getElementById('inside');
T('hidden', function () { A.ariaDetailsElements = [inside, B]; return A.ariaDetailsElements; });
T('outer seen', function () { inside.ariaDetailsElements = [A]; return inside.ariaDetailsElements; });
T('tree ids', function () { inside.setAttribute('aria-describedby', 'm1 A'); return inside.ariaDescribedByElements.length + ' ' + inside.ariaDescribedByElements[0].localName; });
T('detached', function () { A.ariaErrorMessageElements = [B]; B.remove(); var r = name(A.ariaErrorMessageElements); document.body.append(B); return r + ' ' + name(A.ariaErrorMessageElements); });
T('actions', function () { A.ariaActionsElements = new Set([m1]); return A.ariaActionsElements; });
T('not element', function () { A.ariaControlsElements = [1]; });
T('not sequence', function () { A.ariaControlsElements = 1; });
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
@ part = 3 a b c DOMTokenList
@ put = z true true
@ css = rgb(1, 2, 3)
@ labelled = [B,m1] "" null
@ same = true true
@ by id = [A,m1]
@ by id change = true [m1]
@ dropped = [m2]
@ removed = null
@ empty = [] ""
@ active = m1 ""
@ active null = null false
@ active id = m2
@ hidden = [B]
@ outer seen = [A]
@ tree ids = 1 u
@ detached = [] [B]
@ actions = [m1]
@ not element = THROW TypeError
@ not sequence = THROW TypeError
EXPECTED

timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" 2>&1 | grep '^@ ' > "$work/out"
if diff "$work/expected" "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
