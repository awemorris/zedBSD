#!/bin/sh
# Checks how elements are found by their id: getElementById (of a document, a
# fragment, a shadow root and an svg element), querySelector and
# querySelectorAll of a single #id, label.control, input.form, and the names of
# a window.  They follow elements that come, go, move, change their id, are
# adopted or written by the parser; of several with an id the first in tree
# order is the answer, and the next one when it goes; ids that share a hash are
# told apart; a random run of changes agrees with a walk of the tree; and that
# in a large page finding one, or none, does not walk the page every time.
# Last line: browser-element-by-id-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-element-by-id-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-element-by-id-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
work=$(cd "$work" && pwd) || exit 1

cat > "$work/page.html" <<'HTML'
<!doctype html><body><script>
function say(n, v) { console.log('LINE ' + n + ' ' + v); }
function tell(x) { return x === undefined ? 'undefined' : x === null ? 'null' : x.length !== undefined && !x.tagName ? 'list' + x.length : x.tagName.toLowerCase() + (x.title ? '.' + x.title : ''); }
function all(id, d) { d = d || document; return tell(d.getElementById(id)) + ' ' + tell(d.querySelector('#' + id)) + ' ' + d.querySelectorAll('#' + id).length; }
function make(tag, id, title) { var e = document.createElement(tag); if (id) e.id = id; if (title) e.title = title; return e; }
say('parsing before', all('later') + ' ' + tell(window.later));
</script><p id=later title=p><script>say('parsing after', all('later') + ' ' + tell(window.later));</script>
<script>document.write('<i id=written title=w></i>'); say('written', all('written'));</script>
<div id=d></div><div id=e></div>
<script>
var d = document.getElementById('d'), e = document.getElementById('e'), a, b, c, o, s, t, i, f, w;
say('none', all('nope') + ' ' + tell(document.getElementById('')) + ' ' + tell(window.nope));
a = make('a', 'x', '1'); say('not in', all('x'));
d.appendChild(a); say('in', all('x') + ' ' + tell(window.x));
a.id = 'y'; say('renamed', all('x') + ' / ' + all('y'));
a.setAttribute('id', 'x'); say('set', all('x') + ' / ' + all('y'));
a.getAttributeNode('id').value = 'z'; say('by attr', all('x') + ' / ' + all('z'));
b = document.createAttribute('id'); b.value = 'x'; a.setAttributeNode(b); say('attr node', all('x') + ' / ' + all('z'));
a.removeAttributeNode(b); say('attr gone', all('x')); b.value = 'w'; a.id = 'x';
a.setAttributeNS('urn:other', 'o:id', 'w'); say('other space', all('w') + ' / ' + all('x')); a.removeAttributeNS('urn:other', 'id');
say('other space gone', all('x')); a.setAttributeNS(null, 'id', 'v'); say('null space', all('v') + ' / ' + all('x'));
a.toggleAttribute('id'); say('toggled', all('v')); a.toggleAttribute('id'); say('empty', tell(document.getElementById('')) + ' ' + all('v')); a.id = 'x';
b = make('b', 'x', '2'); e.appendChild(b); c = make('b', 'x', '0'); document.body.insertBefore(c, d);
say('three', all('x') + ' ' + tell(window.x)); c.remove(); say('first went', all('x') + ' ' + tell(window.x));
a.remove(); say('second went', all('x') + ' ' + tell(window.x)); d.appendChild(a); say('came before', all('x'));
e.appendChild(a); say('moved after', all('x')); document.body.insertBefore(e, d); d.appendChild(b); say('parent moved', all('x'));
if (d.moveBefore) document.body.moveBefore(d, e); else document.body.insertBefore(d, e); say('moved before', all('x'));
b.id = 'q'; say('first renamed', all('x') + ' / ' + all('q')); b.id = 'x'; say('named again', all('x')); b.removeAttribute('id'); say('first lost it', all('x')); a.remove(); say('last went', all('x'));
d.innerHTML = '<u id=x title=u><i id=x title=i></i></u>'; say('inner', all('x')); d.firstChild.replaceWith(d.firstChild.firstChild); say('replaced', all('x'));
d.innerHTML = ''; say('emptied', all('x')); d.insertAdjacentHTML('beforeend', '<u id=x title=j></u>'); say('adjacent', all('x'));
d.outerHTML = '<div id=d><s id=x title=s></s></div>'; d = document.getElementById('d'); say('outer', all('x') + ' ' + (d.isConnected)); d.textContent = ''; say('text', all('x'));
f = document.createDocumentFragment(); f.append(make('a', 'x', 'f1'), make('a', 'x', 'f2')); say('fragment', tell(f.getElementById('x')) + ' ' + all('x')); f.firstChild.remove(); say('fragment first went', tell(f.getElementById('x')));
d.append(f); say('fragment in', all('x') + ' ' + tell(f.getElementById('x'))); d.append(d.firstChild.cloneNode(true)); say('cloned', all('x')); d.textContent = '';
t = document.createElement('template'); t.innerHTML = '<a id=x title=t></a>'; d.append(t); say('template', all('x') + ' ' + tell(t.content.getElementById('x'))); t.remove();
s = d.attachShadow({ mode: 'open' }); s.innerHTML = '<a id=x title=s1></a><a id=x title=s2></a>';
say('shadow', all('x') + ' / ' + all('x', s)); s.firstChild.remove(); say('shadow first went', all('x', s)); s.firstChild.id = 'y'; say('shadow renamed', all('x', s) + ' / ' + all('y', s) + ' / ' + all('y'));
d.append(s.firstChild); say('out of the shadow', all('y', s) + ' / ' + all('y')); s.append(d.firstChild); say('into the shadow', all('y', s) + ' / ' + all('y'));
a = make('a', 'x', 'h'); d.append(a); say('of the host', all('x') + ' / ' + all('x', s)); d.remove(); say('host went', all('x') + ' / ' + all('y', s)); document.body.append(d); say('host came', all('x') + ' / ' + all('y'));
o = document.implementation.createHTMLDocument('o'); say('other before', all('x', o)); o.adoptNode(a); say('adopted', all('x') + ' / ' + all('x', o)); o.body.append(a); say('adopted in', all('x') + ' / ' + all('x', o));
a.id = 'k'; say('adopted renamed', all('k') + ' / ' + all('k', o) + ' / ' + all('x', o)); document.body.append(a); say('back', all('k') + ' / ' + all('k', o)); o.body.append(document.importNode(a, true)); say('imported', all('k') + ' / ' + all('k', o)); a.remove();
o = o.cloneNode(true); say('document cloned', all('k', o));
e.innerHTML = '<div><b id=row title=r1></b></div><div><b id=row title=r2></b></div><div></div>';
say('below', tell(e.children[0].querySelector('#row')) + ' ' + tell(e.children[1].querySelector('#row')) + ' ' + tell(e.children[2].querySelector('#row')) + ' ' + e.children[1].querySelectorAll('#row').length + ' ' + tell(e.children[1].firstChild.querySelector('#row')) + ' ' + tell(e.querySelector('#d')) + ' ' + e.querySelectorAll('#d').length + ' ' + tell(document.body.querySelector('#row')));
e.remove(); say('below detached', tell(e.querySelector('#row')) + ' ' + tell(e.children[1].querySelector('#row')) + ' ' + all('row')); document.body.append(e);
e.innerHTML = '<label for=box>l</label><input id=box title=b1 form=fm><form id=fm title=f1></form>';
say('label', tell(e.children[0].control) + ' ' + tell(e.children[1].form) + ' ' + e.children[1].labels.length); e.children[1].id = 'bix'; e.children[2].id = 'fn'; say('label none', tell(e.children[0].control) + ' ' + tell(e.children[1].form) + ' ' + e.children[1].labels.length);
e.insertAdjacentHTML('afterbegin', '<p id=box>'); say('label first', tell(e.querySelector('label').control)); e.textContent = '';
e.innerHTML = '<svg id=v><g id=in><title>g</title></g></svg><svg><g id=in></g></svg>';
say('svg', e.children[0].getElementById('in').tagName + ' ' + (e.children[1].getElementById('in') === e.children[1].firstChild) + ' ' + e.children[1].getElementById('v') + ' ' + e.children[0].getElementById('v') + ' ' + document.getElementById('in').tagName); e.textContent = '';
// Ids of one hash, and ids whose places in the table meet at its end.
var same = [['kmtzx', 'k31cd'], ['kmtzy', 'k31ce']], near = ['kbhtf', 'kbk0q', 'kb5fi', 'kc96j', 'kdi8y', 'kd673', 'ke8sn', 'kkkaa', 'klrue', 'kmn7x', 'ktcb1', 'kt8e3'];
e.append(make('a', same[0][0], 'm')); say('one hash', all(same[0][0]) + ' / ' + all(same[0][1]) + ' ' + tell(window[same[0][1]]) + ' ' + tell(window[same[0][0]]));
e.append(make('b', same[0][1], 'n')); say('one hash two', all(same[0][0]) + ' / ' + all(same[0][1]) + ' ' + tell(window[same[0][1]]) + ' ' + tell(window[same[0][0]]));
e.firstChild.remove(); say('one hash left', all(same[0][0]) + ' / ' + all(same[0][1]) + ' ' + tell(window[same[0][0]])); e.textContent = '';
say('emptied hash', all(same[0][0]) + ' / ' + all(same[0][1]));
// A run of changes at random agrees with a walk after each.
var seed = 7, ids = ['x', 'y', 'z', 'Up', 'q1'].concat(same[0], same[1], near), wrong = 0, checks = 0, pool = [], all2, k;
function rnd(n) { seed = (Math.imul(1664525, seed) + 1013904223) >>> 0; return Math.floor(seed / 4294967296 * n); }
function walk(r, id, out) { for (var n = r.firstElementChild; n; n = n.nextElementSibling) { if (n.getAttribute('id') === id) out.push(n); walk(n, id, out); } return out; }
function check(id) { var w = walk(document, id, []), b, g = document.getElementById(id), q = document.querySelectorAll('#' + id), named = window[id], r; checks++;
  r = g === (w[0] || null) && document.querySelector('#' + id) === g && q.length === w.length && (w.length === 0 || q[w.length - 1] === w[w.length - 1]) && (w.length === 0 ? named === undefined : w.length === 1 ? named === w[0] : named.length === w.length);
  b = e.children[rnd(e.children.length || 1)]; if (b) { w = walk(b, id, []); r = r && b.querySelector('#' + id) === (w[0] || null) && b.querySelectorAll('#' + id).length === w.length; }
  if (!r && wrong++ < 3) say('WRONG', k + ' ' + id); }
var globals = ids.filter(function (i) { return Object.prototype.hasOwnProperty.call(window, i); }); ids = ids.filter(function (i) { return globals.indexOf(i) < 0 || (delete window[i]); });
for (k = 0; k < 6000; k++) {
  all2 = e.getElementsByTagName('*'); a = all2[rnd(all2.length || 1)]; b = all2[rnd(all2.length || 1)] || e; c = ids[rnd(ids.length)];
  switch (rnd(12)) {
  case 0: case 1: case 2: (rnd(3) ? b : e).append(make('div', c)); break;
  case 3: if (a) { a.remove(); pool.push(a); } break;
  case 4: if (pool.length) b.prepend(pool.splice(rnd(pool.length), 1)[0]); break;
  case 5: case 6: if (a) a.id = c; break;
  case 7: if (a) a.removeAttribute('id'); break;
  case 8: if (a && !a.contains(b)) b.parentNode.insertBefore(a, b); break;
  case 9: if (a && all2.length > 60) a.innerHTML = '<i id=' + c + '></i><i id=u' + k + '></i>'; break;
  case 10: if (a) b.after(a.cloneNode(true)); break;
  case 11: if (a) a.id = 'n' + k; check('n' + k); break;
  }
  if (all2.length > 120) e.textContent = '';
  check(c); check(ids[rnd(ids.length)]);
}
say('random', checks + ' ' + wrong);
// Elements that went are collected, and the ids they had are not found.
e.textContent = ''; pool = []; a = b = null;
for (k = 0; k < 40; k++) { for (i = 0; i < 500; i++) { a = make('a', 'g' + i); e.append(a); if (i % 7 === 0) document.getElementById('g' + i); a.remove(); } if (typeof gc === 'function') gc(); else for (i = 0, w = []; i < 20000; i++) w.push({ v: i }); }
for (i = 0, w = 0; i < 500; i++) if (document.getElementById('g' + i) || document.querySelector('#g' + i)) w++;
say('collected', w);
document.open(); document.write('<!doctype html><p id=x title=n></p>'); document.close(); console.log('LINE reopened ' + tell(document.getElementById('x')) + ' ' + document.getElementById('d'));
console.log('LINE end');
</script>
HTML

cat > "$work/quirks.html" <<'HTML'
<body><p id=Mixed title=1></p><p id=mixed title=2></p><script>
function tell(x) { return x ? x.title : 'null'; }
console.log('LINE quirks ' + tell(document.getElementById('mixed')) + ' ' + tell(document.getElementById('Mixed')) + ' ' + tell(document.getElementById('MIXED')) + ' ' + tell(document.querySelector('#mixed')) + ' ' + tell(document.querySelector('#MIXED')) + ' ' + document.querySelectorAll('#mixed').length);
console.log('LINE end');
</script>
HTML

cat > "$work/page.expected" <<'EOF'
LINE parsing before null null 0 undefined
LINE parsing after p.p p.p 1 p.p
LINE written i.w i.w 1
LINE none null null 0 null undefined
LINE not in null null 0
LINE in a.1 a.1 1 a.1
LINE renamed null null 0 / a.1 a.1 1
LINE set a.1 a.1 1 / null null 0
LINE by attr null null 0 / a.1 a.1 1
LINE attr node a.1 a.1 1 / null null 0
LINE attr gone null null 0
LINE other space null null 0 / a.1 a.1 1
LINE other space gone a.1 a.1 1
LINE null space a.1 a.1 1 / null null 0
LINE toggled null null 0
LINE empty null null null 0
LINE three b.0 b.0 3 list3
LINE first went a.1 a.1 2 list2
LINE second went b.2 b.2 1 b.2
LINE came before a.1 a.1 2
LINE moved after b.2 b.2 2
LINE parent moved a.1 a.1 2
LINE moved before b.2 b.2 2
LINE first renamed a.1 a.1 1 / b.2 b.2 1
LINE named again b.2 b.2 2
LINE first lost it a.1 a.1 1
LINE last went null null 0
LINE inner u.u u.u 2
LINE replaced i.i i.i 1
LINE emptied null null 0
LINE adjacent u.j u.j 1
LINE outer s.s s.s 1 true
LINE text null null 0
LINE fragment a.f1 null null 0
LINE fragment first went a.f2
LINE fragment in a.f2 a.f2 1 null
LINE cloned a.f2 a.f2 2
LINE template null null 0 a.t
LINE shadow null null 0 / a.s1 a.s1 2
LINE shadow first went a.s2 a.s2 1
LINE shadow renamed null null 0 / a.s2 a.s2 1 / null null 0
LINE out of the shadow null null 0 / a.s2 a.s2 1
LINE into the shadow a.s2 a.s2 1 / null null 0
LINE of the host a.h a.h 1 / null null 0
LINE host went null null 0 / a.s2 a.s2 1
LINE host came a.h a.h 1 / null null 0
LINE other before null null 0
LINE adopted null null 0 / null null 0
LINE adopted in null null 0 / a.h a.h 1
LINE adopted renamed null null 0 / a.h a.h 1 / null null 0
LINE back a.h a.h 1 / null null 0
LINE imported a.h a.h 1 / a.h a.h 1
LINE document cloned a.h a.h 1
LINE below b.r1 b.r2 null 1 null null 0 b.r1
LINE below detached b.r1 b.r2 null null 0
LINE label input.b1 form.f1 1
LINE label none null null 0
LINE label first null
LINE svg g true null null g
LINE one hash a.m a.m 1 / null null 0 undefined a.m
LINE one hash two a.m a.m 1 / b.n b.n 1 b.n a.m
LINE one hash left null null 0 / b.n b.n 1 undefined
LINE emptied hash null null 0 / null null 0
LINE random 12520 0
LINE collected 0
LINE reopened p.n [object HTMLDivElement]
LINE end
EOF
cat > "$work/quirks.expected" <<'EOF'
LINE quirks 2 1 null 1 1 2
LINE end
EOF

# The times of a large page: each is of one lookup while the page stays, or changes at each.
cat > "$work/large.html" <<'HTML'
<!doctype html><body><div id=big></div><script>
var n = 0, big = document.getElementById('big'), s = '', i, far, near, M = 500;
for (i = 0; i < 20000; i++) s += '<b id=n' + i + '></b>';
big.innerHTML = s;
function best(f) { var k, t, b = 1e9; for (k = 0; k < 5; k++) { t = performance.now(); f(); b = Math.min(b, performance.now() - t); } return b; }
var b = big.children[10000], lb = document.createElement('label');
lb.htmlFor = 'n19999'; document.body.append(lb);
function at(name, f) { var t = best(function () { for (var k = 0; k < M; k++) f(k); }); console.log('TIME ' + name + ' ' + (t * 1e6 / M).toFixed(0)); }
at('last', function () { if (document.getElementById('n19999')) n++; });
at('none', function () { if (!document.getElementById('nope')) n++; });
at('selector', function () { if (document.querySelector('#n19999')) n++; });
at('control', function () { if (!lb.control) n++; });
at('renamed', function (k) { b.id = 'r' + k; if (document.getElementById('r' + k)) n++; });
at('added', function (k) { var a = document.createElement('a'); a.id = 'a' + k; document.body.append(a); if (document.getElementById('a' + k)) n++; a.remove(); });
console.log('LINE end');
</script>
HTML

fail=0
for page in page quirks; do
	timeout 300 "$browser" --run --settle-ms=60000 "file://$work/$page.html" > "$work/$page.out" 2>&1
	grep -o 'LINE .*' "$work/$page.out" > "$work/$page.lines"
	if ! diff "$work/$page.expected" "$work/$page.lines" > "$work/$page.diff"; then
		echo "$page: not as expected"
		head -20 "$work/$page.diff"
		fail=1
	fi
done

# A walk of the large page is some hundreds of thousands of nanoseconds; the table's answer a few thousand at most.
timeout 300 "$browser" --run --threads --settle-ms=60000 "file://$work/large.html" > "$work/large.out" 2>&1
grep -o 'TIME .*' "$work/large.out" > "$work/large.times"
[ "$(wc -l < "$work/large.times")" -eq 6 ] || { echo "large: not finished"; fail=1; }
awk '$3 > 100000 { print "large: " $2 " takes " $3 " ns"; slow = 1 } END { exit slow }' "$work/large.times" || fail=1

if [ "$fail" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
