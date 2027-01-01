#!/bin/sh
# Checks the names of a form (form.NAME, form.elements.NAME and namedItem): they
# follow controls and images that come, go, move, change their id, name, form or
# type, or are adopted by another document; and that in a large page reading them
# again and again does not walk the page every time.
# Last line: browser-form-names-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-form-names-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-form-names-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!doctype html><body><form id=f><input name=a id=a1><img name=pic><input type=image name=im></form><input form=f name=out><form id=g></form><div id=d></div><script>
function say(n, v) { console.log('LINE ' + n + ' ' + v); }
function tell(x) { return x === undefined ? 'undefined' : x === null ? 'null' : x.length !== undefined && !x.tagName ? 'list' + x.length : x.tagName + '#' + (x.id || x.name); }
var f = document.getElementById('f'), g = document.getElementById('g'), d = document.getElementById('d'), n, i;
say('control', tell(f.a) + ' ' + tell(f.a1) + ' ' + tell(f.elements.a) + ' ' + tell(f.elements.namedItem('a')));
say('outside', tell(f.out) + ' ' + tell(f.elements.out) + ' ' + tell(g.out));
say('image', tell(f.pic) + ' ' + tell(f.elements.pic) + ' ' + tell(f.elements.namedItem('pic')) + ' ' + tell(f.im));
say('none', tell(f.nothing) + ' ' + tell(f.elements.nothing) + ' ' + tell(f.elements.namedItem('nothing')) + ' ' + typeof f.getAttribute + ' ' + typeof f.elements);
n = document.createElement('input'); n.name = 'late'; f.appendChild(n);
say('inserted', tell(f.late));
n.name = 'later';
say('renamed', tell(f.later) + ' ' + tell(f.late) + ' ' + tell(f.elements.late));
n.id = 'byid';
say('id', tell(f.byid));
n.removeAttribute('id');
say('no id', tell(f.byid) + ' ' + tell(f.elements.byid));
n.setAttribute('form', 'g');
say('given away', tell(f.later) + ' ' + tell(g.later));
n.removeAttribute('form'); n.type = 'image';
say('image type', tell(f.elements.later) + ' ' + tell(f.elements.namedItem('later')));
n.type = 'text'; i = document.createElement('input'); i.name = 'later'; f.insertBefore(i, f.firstChild);
say('two', tell(f.later) + ' ' + (f.later === f.later) + ' ' + (f.later[0] === i) + ' ' + tell(f.elements.later));
i.remove(); n.remove();
say('removed', tell(f.later) + ' ' + tell(f.elements.later));
d.appendChild(f);
say('moved', tell(f.a) + ' ' + tell(f.out) + ' ' + tell(f.elements.out));
d.remove();
say('detached', tell(f.a) + ' ' + tell(f.elements.out));
n = document.implementation.createHTMLDocument('x'); n.body.appendChild(f);
say('adopted', tell(f.a) + ' ' + tell(f.elements.a));
f.a.id = 'adopted';
say('adopted id', tell(f.adopted) + ' ' + tell(f.a1));
g.innerHTML = '<input name=elements><input name=submit>';
say('hides', tell(g.elements) + ' ' + tell(g.submit));
say('in', ('adopted' in f) + ' ' + ('a1' in f) + ' ' + ('zz' in f));
f = document.createElement('form'); f.innerHTML = '<input name=q>';
say('never in', tell(f.q) + ' ' + tell(f.r));
for (i = 0; i < 300; i++) { n = document.createElement('input'); n.name = 'k' + i; f.appendChild(n); if (f['k' + i] !== n || (i > 0 && f.k0.name !== 'k0')) say('grown', 'wrong at ' + i); }
say('grown', f.elements.length + ' ' + tell(f.k299));
// In a large page a name is looked for among the form's own elements: many reads cost less than a few that each follow a change.
document.body.insertAdjacentHTML('beforeend', '<b></b>'.repeat(20000));
function spent(work) { var t = performance.now(); work(); return performance.now() - t; }
g.innerHTML = '<input name=q>';
var few = spent(function () { for (i = 0; i < 20; i++) { g.firstChild.name = 'q' + i; if (!g['q' + i]) say('speed', 'lost ' + i); } });
var many = spent(function () { for (i = 0; i < 2000; i++) if (g.nothing || !g.getAttribute || !g.elements.q19) say('speed', 'wrong'); });
say('speed', many < few * 10);
</script>
HTML

cat > "$work/want" <<'WANT'
LINE control INPUT#a1 INPUT#a1 INPUT#a1 INPUT#a1
LINE outside INPUT#out INPUT#out undefined
LINE image IMG#pic undefined null undefined
LINE none undefined undefined null function object
LINE inserted INPUT#late
LINE renamed INPUT#later INPUT#later undefined
LINE id INPUT#byid
LINE no id INPUT#later undefined
LINE given away undefined INPUT#later
LINE image type undefined null
LINE two list2 true true list2
LINE removed undefined undefined
LINE moved INPUT#a1 INPUT#out INPUT#out
LINE detached INPUT#a1 undefined
LINE adopted INPUT#a1 INPUT#a1
LINE adopted id INPUT#adopted INPUT#adopted
LINE hides INPUT#elements INPUT#submit
LINE in true true false
LINE never in INPUT#q undefined
LINE grown 301 INPUT#k299
LINE speed true
WANT

timeout 90 "$browser" --run --threads --settle-ms=20000 "$work/page.html" > "$work/log" 2>&1
status=$?
grep '^LINE ' "$work/log" > "$work/got"
if [ $status -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "exit status $status, output in $work"
echo "$name: FAIL"
exit 1
