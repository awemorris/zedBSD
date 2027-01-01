#!/bin/sh
# Checks the iteration (for-of, spread, patterns, Array.from, Set) of NodeList,
# HTMLCollection and the other lists of the browser: lists that change while they
# are iterated, a loop left early, and a script that replaces the length, the
# Symbol.iterator, or the array iterators' next and return.
# Last line: browser-list-iteration-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-iteration-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-list-iteration-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!doctype html><body><p>1</p><p>2</p><p>3</p><script>
function say(n, v) { console.log('LINE ' + n + ' ' + v); }
function all(l) { var out = []; for (var e of l) out.push(e.textContent || e); return out.join(','); }
var live = document.getElementsByTagName('p'), fixed = document.querySelectorAll('p'), kids = document.body.childNodes, n = 0, e, it;
say('kinds', all(live) + ' ' + all(fixed) + ' ' + [...live].length + ' ' + Array.from(fixed).length + ' ' + Math.max(...Array.from(fixed, function (x) { return +x.textContent; })) + ' ' + ([...kids].length === kids.length));
for (e of live) { if (++n === 1) { document.body.appendChild(document.createElement('p')).textContent = 'new'; } if (n > 9) break; }
say('grows', n + ' ' + fixed.length);
n = 0; for (e of live) { n++; e.remove(); }
say('shrinks', n + ' ' + live.length);
document.body.innerHTML = '<p>a</p><p>b</p><p>c</p>';
n = ''; for (e of live) { n += e.textContent; if (e.textContent === 'b') break; }
say('break', n);
var [x, , z] = live; say('pattern', x.textContent + z.textContent);
var [r, ...rest] = document.querySelectorAll('p'); say('rest', rest.length);
say('lists', [...document.body.classList].length + ' ' + [...document.styleSheets].length + ' ' + [...document.body.attributes].length + ' ' + [...document.forms].length);
document.body.className = 'u v'; say('tokens', [...document.body.classList].join());
say('map set', new Set(live).size + ' ' + new Map(Array.from(live, function (p) { return [p, 1]; })).size);
say('params', [...new URLSearchParams('a=1&b=2')].join(';') + ' ' + [...new Headers({ h: '1' })].join());
fixed = document.querySelectorAll('p');
Object.defineProperty(fixed, 'length', { value: 2, configurable: true });
say('own length', all(fixed)); delete fixed.length;
fixed[Symbol.iterator] = function* () { yield 'mine'; }; say('own iterator', all(fixed));
it = NodeList.prototype[Symbol.iterator]; say('same', (it === Array.prototype.values) + ' ' + (HTMLCollection.prototype[Symbol.iterator] === it));
NodeList.prototype[Symbol.iterator] = function () { return ['z'][Symbol.iterator](); };
say('prototype', all(document.querySelectorAll('p')) + ' ' + all(live)); NodeList.prototype[Symbol.iterator] = it;
var proto = Object.getPrototypeOf([][Symbol.iterator]()), next = proto.next; n = 0;
proto.next = function () { n++; return next.call(this); }; all(live); proto.next = next; say('next seen', n);
proto.return = function () { n = 'returned'; return {}; }; for (e of live) break; delete proto.return; say('return', n);
function thrower() { try { for (var q of document.querySelectorAll('p')) throw new Error(q.textContent); } catch (w) { return w.message; } } say('throw', thrower());
</script>
HTML

cat > "$work/want" <<'WANT'
LINE kinds 1,2,3 1,2,3 3 3 3 true
LINE grows 4 3
LINE shrinks 2 2
LINE break ab
LINE pattern ac
LINE rest 2
LINE lists 0 0 0 0
LINE tokens u,v
LINE map set 3 3
LINE params a,1;b,2 h,1
LINE own length a,b
LINE own iterator mine
LINE same true true
LINE prototype z a,b,c
LINE next seen 4
LINE return returned
LINE throw a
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
