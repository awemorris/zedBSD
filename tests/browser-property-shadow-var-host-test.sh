#!/bin/sh
# Checks that @property rules inside shadow roots are ignored (both initially
# and when added after render), and that malformed var() calls are rejected as
# syntax errors while valid var() forms are preserved.
# Last line: browser-property-shadow-var-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-property-shadow-var-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-property-shadow-var}
name=browser-property-shadow-var-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# 1. Shadow @property ignored + var() syntax validation.
cat > "$work/prop.html" <<'HTML'
<!DOCTYPE html>
<style>
@property --o { syntax: "<length>"; inherits: false; initial-value: 3px; }
</style>
<body><div id=h></div><div id=e></div><script>
var r = h.attachShadow({ mode: 'open' });
r.innerHTML = '<style>@property --z { syntax: "<length>"; inherits: false; initial-value: 7px; }</style><p id=q></p>';
var G = (el, p) => JSON.stringify(getComputedStyle(el).getPropertyValue(p));
var out = [G(e, '--o'), G(e, '--z'), G(r.getElementById('q'), '--z')];
for (const v of ['var()', 'var(x)', 'var(--)', 'var(--x)', 'var(--x,)', 'var( --x )', 'var(--x y)', 'var(--a, var())', 'var(--a, var(--b, 2px))']) {
  e.style.setProperty('--u', '');
  e.style.setProperty('--u', v);
  out.push(e.style.getPropertyValue('--u'));
}
e.style.setProperty('color', 'red');
e.style.setProperty('color', 'var()');
out.push(e.style.getPropertyValue('color'));
console.log('CHK', out.join('|'));
</script></body>
HTML
timeout 60 "$browser" --run --settle-ms=300 "$work/prop.html" > "$work/prop.out" 2>&1 || {
	echo "FAIL prop (run)"
	failed=1
}
got=$(grep '^CHK ' "$work/prop.out" | head -n 1)
want='CHK "3px"|""|""||||var(--x)|var(--x,)|var( --x )|||var(--a, var(--b, 2px))|red'
if [ "$got" = "$want" ]; then
	echo "PASS prop"
else
	echo "FAIL prop"
	echo "  want: $want"
	echo "  got:  $got"
	failed=1
fi

# 2. Post-render dynamic @property added to shadow root vs document.
cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><body><div id=h></div><div id=e></div><script>
var r = h.attachShadow({ mode: 'open' });
r.innerHTML = '<p id=q></p>';
requestAnimationFrame(() => setTimeout(() => {
  var s1 = document.createElement('style');
  s1.textContent = '@property --sh { syntax: "<length>"; inherits: false; initial-value: 9px; }';
  r.appendChild(s1);
  var s2 = document.createElement('style');
  s2.textContent = '@property --doc { syntax: "<length>"; inherits: false; initial-value: 11px; }';
  document.head.appendChild(s2);
  console.log('CHK',
    JSON.stringify(getComputedStyle(e).getPropertyValue('--sh')),
    JSON.stringify(getComputedStyle(r.getElementById('q')).getPropertyValue('--sh')),
    JSON.stringify(getComputedStyle(e).getPropertyValue('--doc')));
}, 50));
</script></body>
HTML
timeout 60 "$browser" --run --settle-ms=400 "$work/dyn.html" > "$work/dyn.out" 2>&1 || {
	echo "FAIL dyn (run)"
	failed=1
}
got=$(grep '^CHK ' "$work/dyn.out" | head -n 1)
want='CHK "" "" "11px"'
if [ "$got" = "$want" ]; then
	echo "PASS dyn"
else
	echo "FAIL dyn"
	echo "  want: $want"
	echo "  got:  $got"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
