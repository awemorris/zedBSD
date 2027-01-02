#!/bin/sh
# What is below an element whose :has() was told is not looked at again for the
# answers of the elements above it: a row that comes into and goes out of a long
# list deep in the page puts the answers of all the elements above it in doubt,
# and asking them again neither runs out of the count of elements one pass looks
# at (which would restyle the whole page) nor gives another answer.
# What a row holds but no rule looks for does not put them in doubt either.
# Two pages are run:
#   deep: sixty elements around six thousand, where rows come and go a hundred
#     times, with and without what the rules ask for; each answer is compared
#     with what the page holds, and the styles computed are counted;
#   brought: a hundred rules that name what the rows hold, for an element in them
#     that they have not, or have only while it has the focus, in a page of six
#     thousand elements; the answers and the count are looked at in the same way.
# Last line: browser-css-has-deep-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-has-deep-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-has-deep.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-has-deep-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/deep.html" <<'HTML'
<!DOCTYPE html>
<style>
.a:has(button:focus) .c { color: red }
.a:has([data-never], [data-not]) .c { color: blue }
.a:has([data-mark]) { top: 1px }
.a:has([data-mark].m, .n) { left: 1px }
.a:not(:has([data-mark])) { right: 1px }
</style>
<body>
<script>
/* The elements around, and the list in the last of them. */
const around = [];
let inner = document.body;
for (let n = 0; n < 60; n++) {
	const element = document.createElement('div');
	element.className = 'a';
	inner.append(element, document.createElement('p'));
	around.push(inner = element);
}
const list = document.createElement('div');
inner.append(list);
const row = (mark, name) => {
	const element = document.createElement('div');
	element.innerHTML = '<button class="c">x</button><i></i>';
	element.lastChild.toggleAttribute('data-mark', mark);
	element.lastChild.className = name;
	return element;
};
for (let n = 0; n < 2000; n++)
	list.append(row(false, ''));
document.body.getBoundingClientRect();

/* Rows come in at the end and go out at the start; now and then one at some depth holds what the rules ask for. */
let failures = 0;
const marked = [];
for (let n = 0; n < 100; n++) {
	list.firstChild.remove();
	list.append(row(false, ''));
	if (n % 10 === 3) {
		const element = row(n % 20 === 3, n % 30 === 3 ? 'n' : 'm');
		around[(n * 7) % 60].append(element);
		marked.push(element);
	}
	if (n % 10 === 8)
		marked.shift().remove();
	document.body.getBoundingClientRect();
	for (let at = 0; at < 60; at++) {
		const element = around[at], style = getComputedStyle(element);
		const mark = element.querySelector('[data-mark]') !== null, two = element.querySelector('[data-mark].m, .n') !== null;
		const have = ['top', 'left', 'right'].map(name => Number(style[name] === '1px')).join('');
		const want = '' + Number(mark) + Number(two) + Number(!mark);
		if (have !== want && failures++ < 10)
			console.log('FAIL round ' + n + ' depth ' + at + ' has ' + have + ', wants ' + want);
	}
}
console.log((failures ? 'FAIL ' : 'PASS ') + '100 rounds, ' + failures + ' answers wrong');
console.log('done');
</script>
HTML

cat > "$work/brought.html" <<'HTML'
<!DOCTYPE html>
<style id="sheet"></style>
<body>
<div class="a" id="frame"><div class="b" id="side"></div><div id="list"></div></div>
<script>
/* What the rules ask for is in no row, or is there while a button of a row has the focus. */
let text = '#frame:has(:is([data-kind] .open)) { top: 1px } #frame:has([data-kind] button:focus) { left: 1px } #frame:not(:has([data-kind] .open)) { right: 1px }\n';
for (let n = 0; n < 100; n++)
	text += '.a:has(:is([data-kind] .s' + n + ')) .c { color: red } .b:has(:not(.c .d).t' + n + ' > :is(.x .y)) * { color: red }\n';
document.getElementById('sheet').textContent = text;
const frame = document.getElementById('frame'), list = document.getElementById('list');
document.getElementById('side').innerHTML = '<p class="c"><i></i></p>'.repeat(3000);
const row = () => {
	const element = document.createElement('div');
	element.dataset.kind = 'row';
	element.innerHTML = '<button class="c d">x</button><i class="x"><b class="y"></b></i>';
	return element;
};
for (let n = 0; n < 20; n++)
	list.append(row());
document.body.getBoundingClientRect();

/* Rows come in at the end and go out at the start, now and then with what the rules ask for, or with the focus. */
let failures = 0;
for (let n = 0; n < 100; n++) {
	const element = row();
	list.firstChild.remove();
	if (n % 30 === 5)
		element.lastChild.className = 'x open';
	list.append(element);
	if (n % 30 === 15)
		element.firstChild.focus();
	frame.getBoundingClientRect();
	const style = getComputedStyle(frame), open = list.querySelector('.open') !== null;
	const have = ['top', 'left', 'right'].map(name => Number(style[name] === '1px')).join('');
	const want = '' + Number(open) + Number(list.contains(document.activeElement)) + Number(!open);
	if (have !== want && failures++ < 10)
		console.log('FAIL round ' + n + ' has ' + have + ', wants ' + want);
}
console.log((failures ? 'FAIL ' : 'PASS ') + '100 rounds, ' + failures + ' answers wrong');
console.log('done');
</script>
HTML

# Runs each page; the count of the styles computed is in its log: six thousand at first, and a few for each round.
failed=0
for page in deep brought; do
	BROWSER_LAYOUT_CACHE_STATS=1 timeout 120 "$browser" --run --width=800 --height=600 "$work/$page.html" >"$work/$page.log" 2>&1
	count=$(sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/$page.log" | tail -1)
	grep -E 'PASS |FAIL ' "$work/$page.log"
	grep -q 'done$' "$work/$page.log" || { echo "$name: $page did not end"; failed=1; }
	if grep -q 'FAIL ' "$work/$page.log"; then
		failed=1
	fi
	echo "$name: $page: styles computed ${count:-none}"
	[ "${count:-1000000}" -le 20000 ] || failed=1
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
