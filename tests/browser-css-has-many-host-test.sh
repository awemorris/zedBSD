#!/bin/sh
# A page whose sheets have more than a thousand :has() follows its changes as a
# page with a few does: the styles after each change are those the selectors
# give when asked anew, they are the same as when every style is computed again
# after each change, and a change no :has() looks at computes nothing again.
# Last line: browser-css-has-many-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-has-many-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-has-many.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-has-many-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# Writes a page with the count of :has() that no element of it comes near, after those the changes reach.
page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html>
<body>
<div id="top"></div>
<div id="many"></div>
<p id="far">Text</p>
<script>
const extra = $2, steps = $3;
HTML
	cat >> "$work/$1.html" <<'HTML'
/* What the changes reach: each rule gives a property of its own, which is not inherited. */
const selectors = [
	'.a:has(.b)', '.a:has(> .b)', '.a:has(+ .b)', '.a:has(~ .b)', '.a:has(.b .c)', '.a:has(> .b > .c)',
	'.a:has(.b + .c)', '.b:has(#one)', 'div:has(> [data-x])', 'div:has([data-x="1"])', 'div:has(> i)', '.c:has(:empty)',
	'.a:has(> :nth-child(3))', '.b:has(> :last-child.c)', '.a:has(.b):has(.c)', '.a:not(:has(.b))', ':is(.a, .c):has(> .b)',
	'.a:has(:is(.b, .c) > i)', '.a:has(.b) + .c', '.a:has(.b) > .c i', '.b:has(:checked)', 'div:has(:focus)', '.c:has(:not(.b))',
	'.a:has(> .b) ~ div .c', 'div:has(> .b:first-child)'
];
let text = selectors.map((selector, index) => '@property --r' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' +
    selector + ' { --r' + index + ': 1 }\n').join('');
for (let i = 0; i < extra; i++)
	text += '.n' + i + ':has(> .m' + i + ') .k { color: red }\n';
const style = document.createElement('style');
style.textContent = text;
document.head.append(style);

/* A sequence of numbers that is the same each time. */
let seed = 7;
const random = limit => (seed = (seed * 1103515245 + 12345) % 2147483648, Math.floor(seed / 65536) % limit);
const top_ = document.getElementById('top'), all = () => [...top_.querySelectorAll('*')], classes = ['a', 'b', 'c'];
const any = () => { const list = all(); return list.length ? list[random(list.length)] : top_; };

/* Makes an element with what the rules look at. */
function make() {
	const element = document.createElement(['div', 'div', 'i', 'input'][random(4)]);
	if (element.localName === 'input')
		element.type = 'checkbox';
	element.className = classes[random(3)];
	if (random(3) === 0 && element.localName !== 'input')
		element.append(make());
	return element;
}

/* The changes, one of them at each step. */
const changes = [
	() => any().classList.toggle(classes[random(3)]),
	() => { const to = any(); (to.localName === 'input' ? top_ : to).append(make()); },
	() => { const to = any(); if (to !== top_) to.before(make()); },
	() => { const to = any(); if (to !== top_) to.remove(); },
	() => { const to = any(); to.id = to.id === 'one' ? '' : 'one'; },
	() => any().toggleAttribute('data-x'),
	() => any().setAttribute('data-x', random(2)),
	() => { const to = any(); if (to.localName !== 'input' && !to.firstElementChild) to.textContent = random(2) ? 't' : ''; },
	() => { const to = any(); to.checked = !to.checked; },
	() => { const to = any(); to.tabIndex = 0; to.focus(); },
	() => { const to = any(), one = any(); if (!one.contains(to) && one !== top_ && to.localName !== 'input') to.prepend(one); }
];
let failures = 0;
for (let i = 0; i < 12; i++)
	top_.append(make());
for (let step = 0; step < steps; step++) {
	const which = random(changes.length);
	changes[which]();
	if (all().length > 40)
		top_.lastElementChild.remove();
	const marks = [];

	/* The styles that stand, against what the selectors match when asked now. */
	for (const element of [top_, ...all()]) {
		const computed = getComputedStyle(element);
		let mark = '';
		selectors.forEach((selector, index) => {
			const have = computed.getPropertyValue('--r' + index).trim(), want = element.matches(selector) ? '1' : '0';
			mark += have;
			if (have !== want && failures++ < 10)
				console.log('FAIL step ' + step + ' change ' + which + ' ' + selector + ' has ' + have + ', wants ' + want);
		});
		marks.push(mark);
	}
	console.log('styles ' + step + ' ' + marks.join(' '));
}
console.log((failures ? 'FAIL ' : 'PASS ') + steps + ' changes, ' + failures + ' styles not as the selectors match');

/* Changes that no :has() looks at (the count of the styles computed is looked at outside). */
document.getElementById('many').innerHTML = '<p><i>x</i></p>'.repeat(1000);
const far = document.getElementById('far');
for (let i = 0; i < 50; i++) {
	far.firstChild.data = 'Text ' + i;
	far.setAttribute('data-none', i);
	far.className = 'z' + i;
	getComputedStyle(top_).color;
	far.getBoundingClientRect();
}
console.log('done');
</script>
HTML
}

# Runs a page; its styles go to PAGE.styles.
run() {
	BROWSER_LAYOUT_CACHE_STATS=1 timeout 120 "$browser" --run --width=800 --height=600 "$work/$1.html" >"$work/$1.log" 2>&1
	sed -n 's/.*\(styles [0-9][0-9]* [01 ]*\)$/\1/p' "$work/$1.log" >"$work/$1.styles"
	grep -E 'PASS |FAIL ' "$work/$1.log"
	grep -q 'done$' "$work/$1.log" || { echo "$name: $1 did not end"; failed=1; }
	if grep -q 'FAIL ' "$work/$1.log"; then
		failed=1
	fi
}
failed=0

# A few :has(), more than a thousand, and so many that they are not traced (every change computes every style again).
page few 0 400
page many 3000 400
page untraced 66000 400
run few
run many
run untraced
lines=$(wc -l <"$work/many.styles")
[ "$lines" -eq 400 ] || { echo "$name: $lines steps told"; failed=1; }
cmp "$work/few.styles" "$work/many.styles" || failed=1
cmp "$work/untraced.styles" "$work/many.styles" || failed=1

# The changes nothing looks at computed no style of the 2000 elements again (each time would make 100000 more).
few=$(sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/few.log" | tail -1)
many=$(sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/many.log" | tail -1)
echo "$name: styles computed with few ${few:-none}, with many ${many:-none}"
if [ "${many:-999999}" -gt $((${few:-0} + 1000)) ]; then
	failed=1
fi
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
