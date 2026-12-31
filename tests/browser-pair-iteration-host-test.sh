#!/bin/sh
# URLSearchParams, Headers and FormData are walked live: an entry removed while
# forEach or an iterator goes on is passed over, and one added is met.
# Last line: browser-pair-iteration-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-pair-iteration-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-pair-iteration.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-pair-iteration-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<script>
const check = (name, got, want) => console.log((JSON.stringify(got) === JSON.stringify(want) ? 'PASS ' : 'FAIL ') + name + ' ' + JSON.stringify(got));
const fails = (name, work) => { try { work(); console.log('FAIL ' + name + ' (nothing thrown)'); } catch (e) { console.log((e instanceof TypeError ? 'PASS ' : 'FAIL ') + name + ' ' + e); } };
const fill = object => { for (const name of ['a', 'b', 'c']) object.append(name, '1' + name); return object; };
for (const C of [URLSearchParams, Headers, FormData]) {
	const n = C.name;
	let seen = '', o = fill(new C());
	o.forEach((value, name, self) => { if (self === o) seen += name + value; o.delete('b'); });
	check(n + ' forEach meets no entry removed under way', seen, 'a1ac1c');
	seen = '', o = fill(new C());
	for (const [name, value] of o) { seen += name + value; if (name === 'a') o.delete('b'); if (name === 'c' && !o.has('d')) o.append('d', 'new'); }
	check(n + ' for-of meets what is added and not what is removed', seen, 'a1ac1cdnew');
	seen = '', o = fill(new C());
	const later = o.keys();
	o.delete('a');
	check(n + ' keys made before a removal', [...later], ['b', 'c']);
	check(n + ' values', [...o.values()], ['1b', '1c']);
	check(n + ' entries', Array.from(o.entries()), [['b', '1b'], ['c', '1c']]);
	const it = o.entries(), proto = Object.getPrototypeOf(it);
	check(n + ' iterator', [String(it), it[Symbol.iterator]() === it, Object.keys(proto), Object.getPrototypeOf(proto) === Iterator.prototype, C.prototype[Symbol.iterator] === C.prototype.entries],
		['[object ' + n + ' Iterator]', true, ['next'], true, true]);
	it.next(); it.next();
	check(n + ' end', it.next(), { done: true });
	fails(n + ' next of another object', () => proto.next.call({}));
	fails(n + ' forEach without a function', () => new C().forEach());
	fails(n + ' keys of another object', () => C.prototype.keys.call({}));
}
/* The check a widely used polyfill makes before it keeps the URL of the browser. */
const url = new URL('b?a=1&b=2&c=3', 'http://a'), params = url.searchParams;
let walk = '';
url.pathname = 'c%20d';
params.forEach((value, name) => { params.delete('b'); walk += name + value; });
check('a URL whose parameters are walked', [walk, url.href, String(new URLSearchParams(new URLSearchParams('a=b')))], ['a1c3', 'http://a/c%20d?a=1&c=3', 'a=b']);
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
