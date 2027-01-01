#!/bin/sh
# Checks which of several @keyframes and @property rules of one name counts (css/parser.c, css/cascade.c): one in no layer
# before all, then the one of the last layer whatever the order they are written in, and the last written within a layer;
# none that is in an @media or @supports that does not hold; also over two sheets, in a shadow tree and as sheets come and
# go.  On the Linux host, no other site.
# Last line: browser-keyframes-layer-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-keyframes-layer-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-keyframes-layer}
name=browser-keyframes-layer-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# red, blue and lime are the rules' colors; every animated element would be black without one.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>
@layer first, second;
@layer second { @keyframes order { from, to { color: red } } }
@layer first { @keyframes order { from, to { color: blue } } }
@keyframes bare { from, to { color: red } }
@layer second { @keyframes bare { from, to { color: blue } } }
@layer first { @keyframes inner { from, to { color: red } } @layer deep { @keyframes inner { from, to { color: blue } } } }
@layer first { @keyframes last { from, to { color: blue } } @keyframes last { from, to { color: red } } }
@layer second { @media print { @keyframes print { from, to { color: blue } } } }
@layer first { @keyframes print { from, to { color: red } } }
@keyframes supports { from, to { color: red } }
@supports (no-such: thing) { @keyframes supports { from, to { color: blue } } }
@layer second { @keyframes sheets { from, to { color: red } } }
@layer second { @property --order { syntax: '<color>'; inherits: false; initial-value: red } }
@layer first { @property --order { syntax: '<color>'; inherits: false; initial-value: blue } }
@property --bare { syntax: '<color>'; inherits: false; initial-value: red }
@layer second { @property --bare { syntax: '<color>'; inherits: false; initial-value: blue } }
@layer first { @property --last { syntax: '<color>'; inherits: false; initial-value: blue } }
@layer first { @property --last { syntax: '<color>'; inherits: false; initial-value: red } }
@layer second { @media print { @property --print { syntax: '<color>'; inherits: false; initial-value: blue } } }
@layer first { @property --print { syntax: '<color>'; inherits: false; initial-value: red } }
@layer second { @property --sheets { syntax: '<color>'; inherits: false; initial-value: red } }
</style><style>
@layer first { @keyframes sheets { from, to { color: blue } } }
@layer first { @property --sheets { syntax: '<color>'; inherits: false; initial-value: blue } }
</style><body><div id="host"></div><script>
var names = { 'rgb(255, 0, 0)': 'red', 'rgb(0, 0, 255)': 'blue', 'rgb(0, 255, 0)': 'lime', 'rgb(0, 0, 0)': 'black' };
function color(e) { var c = getComputedStyle(e).color; return names[c] || c; }
function make(into, style) { var d = document.createElement('div'); d.style.cssText = style; into.appendChild(d); return d; }
function sheet(text) { var s = document.createElement('style'); s.textContent = text; document.head.appendChild(s); return s; }

'order bare inner last print supports sheets'.split(' ').forEach(function (n) {
	console.log('keyframes ' + n + ' ' + color(make(document.body, 'animation:' + n + ' 9s')));
});
'order bare last print sheets'.split(' ').forEach(function (n) {
	console.log('property ' + n + ' ' + color(make(document.body, 'color:var(--' + n + ')')));
});

// A layer after them all comes and goes.
var moving = make(document.body, 'animation:order 9s'), plain = make(document.body, 'color:var(--order)'), told = [];
function tell() { told.push(color(moving) + ' ' + color(plain)); }
tell();
var third = sheet("@layer third{@keyframes order{from,to{color:lime}}@property --order{syntax:'<color>';inherits:false;initial-value:lime}}");
tell();
third.remove();
tell();
console.log('sheet ' + told.join(', '));

// A shadow tree has layers of its own.
var shadow = host.attachShadow({ mode: 'open' });
shadow.innerHTML = '<style>@layer second{@keyframes order{from,to{color:lime}}}@layer first{@keyframes order{from,to{color:red}}}</style>';
console.log('shadow ' + color(make(shadow, 'animation:order 9s')) + ' ' + color(make(shadow, 'animation:bare 9s')));
</script>
PAGE
cat > "$work/wanted" <<'WANTED'
keyframes order red
keyframes bare red
keyframes inner red
keyframes last red
keyframes print red
keyframes supports red
keyframes sheets red
property order red
property bare red
property last red
property print red
property sheets red
sheet red red, lime lime, red red
shadow red black
WANTED

# The page's lines are the ones wanted.
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" > "$work/out" 2> "$work/err"
grep -E '^(keyframes|property|sheet|shadow) ' "$work/out" > "$work/got"
if cmp -s "$work/wanted" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
diff "$work/wanted" "$work/got"
echo "$name: FAIL"
exit 1
