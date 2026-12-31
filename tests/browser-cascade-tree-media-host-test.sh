#!/bin/sh
# # Checks which rules reach an element of a deep tree, of nested shadow trees,
# # a slot and a part, before and after its host moves, and the rules of @media
# # blocks that hold and do not hold in turn.
# Last line: browser-cascade-tree-media-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cascade-tree-media-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-cascade-tree-media.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-cascade-tree-media-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
.a .b{color:rgb(1,0,0)}
@media (min-width:1px){.m{border-top-width:3px}.n{border-top-width:3px}}
@media (min-width:9999px){.m{border-top-width:9px}.n{border-top-width:9px}}
@media (min-width:1px){.m{margin-left:4px}}
@media (min-width:9999px){.m{margin-left:9px}}
.n{margin-left:5px}
.m,.n{border-top-style:solid}
x-in::part(p){color:rgb(2,0,0)}
</style><body><div class="a"><div id="deep"></div><div class="m" id="m"></div><div class="n" id="n"></div></div><script>
const check = (name, got, want) => console.log((got === want ? 'PASS ' : 'FAIL ') + name + (got === want ? '' : ': ' + got + ' not ' + want));
const color = e => getComputedStyle(e).color;
let at = deep;
for (let i = 0; i < 100; i++) { const d = document.createElement('div'); at.append(d); at = d; }
at.className = 'b';
check('a deep descendant', color(at), 'rgb(1, 0, 0)');
const host = document.createElement('div');
host.className = 'b';
at.append(host);
const outer = host.attachShadow({mode: 'open'});
outer.innerHTML = '<style>:host(.b){background-color:rgb(9,0,0)}.b{color:rgb(3,0,0)}::slotted(.s){color:rgb(4,0,0)}x-in::part(p){color:rgb(5,0,0)}</style>' +
    '<div class="a"><i class="b"></i><x-in class="b"></x-in></div><slot></slot>';
const inner = outer.querySelector('x-in').attachShadow({mode: 'open'});
inner.innerHTML = '<style>.a .b{color:rgb(6,0,0)}</style><i class="b"></i><u class="a"><i class="b"></i></u><b part="p"></b>';
const slotted = document.createElement('i');
slotted.className = 's';
host.append(slotted);
check('the host, by the document\'s rule', color(host), 'rgb(1, 0, 0)');
check('the host, by its own tree\'s :host()', getComputedStyle(host).backgroundColor, 'rgb(9, 0, 0)');
check('in the outer tree', color(outer.querySelector('i')), 'rgb(3, 0, 0)');
check('slotted', color(slotted), 'rgb(4, 0, 0)');
check('in the inner tree, no .a of another tree', color(inner.querySelector('i')), 'rgb(3, 0, 0)');
check('in the inner tree, its own .a', color(inner.querySelector('u i')), 'rgb(6, 0, 0)');
check('a part, by the outer tree', color(inner.querySelector('b')), 'rgb(5, 0, 0)');
const mm = getComputedStyle(m), nn = getComputedStyle(n);
check('media blocks in turn', [mm.borderTopWidth, mm.marginLeft, nn.borderTopWidth, nn.marginLeft].join(), '3px,4px,3px,5px');
document.body.append(host);
check('moved out of .a', color(host), 'rgb(0, 0, 0)');
check('its tree after the move', color(inner.querySelector('u i')), 'rgb(6, 0, 0)');
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
