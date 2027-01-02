#!/bin/sh
# A change of an attribute of a row that no selector asks about styles the row alone again,
# not the whole list, when the sheet counts the rows by a selector (:nth-child(1 of S)) and
# asks a :has() of the siblings by a state (:has(+ :disabled)).  Two kinds of page are run:
#   changes: random steps of one to three changes each (attributes, classes, ids, states,
#     rows that come and go, long runs of siblings), a hundred with each selector alone in
#     the sheet, so that no other marks what it misses, and three hundred with all of them;
#     the styles after each are compared with what the selectors match when asked anew;
#   rows: a list of 60 rows of 50 elements whose rows are moved one by one by their style,
#     where the count of the styles computed stays small.
# Last line: browser-css-row-attribute-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-row-attribute-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-row-attribute.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-row-attribute-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# Writes the page of random changes: its seed.
changes_page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html>
<body>
<div id="top"></div>
<script>
let seed = $2;
HTML
	cat >> "$work/$1.html" <<'HTML'
/* Each rule gives a property of its own, which is not inherited. */
const selectors = [
	'.r:nth-child(1 of :not([data-g]))', ':nth-child(2 of .b) i', ':nth-last-child(1 of [data-g])', ':nth-last-child(2 of :not(#one, [title] .b))',
	':nth-child(1 of :disabled)', ':nth-child(even of :is(.b, [data-n="1"]))', ':nth-child(1 of :has(.b))', ':nth-child(1 of :empty)',
	':nth-child(1 of i, button)', ':nth-child(2 of [lang])', ':nth-child(1 of :checked)', ':nth-child(1 of [class~="b"])', ':nth-child(1 of .b > i)',
	':nth-child(1 of .r + .b)', ':nth-child(2 of :lang(ja))', ':nth-child(1 of :nth-child(2 of .b))', ':nth-child(2 of :read-write)',
	'.r:has(+ :disabled)', '.r:has(~ :checked) i', '.r:has(+ .b :disabled)', '.r:has(~ .b:lang(ja))', '.b:has(~ [data-g] input:enabled)',
	'.r:has(> :read-write)', '.r:has(:link)', '.r:has(~ :nth-child(1 of .b):enabled)', '.r:has(~ .r ~ .b:required)', '.r:has(:placeholder-shown) i',
	'.b:has(~ details:open)', '.r:has(~ [data-n="1"])', '#one:has(~ .b)'
];
const style = document.createElement('style');
document.head.append(style);
const sheet = list => list.map(index => '@property --r' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' +
    selectors[index] + ' { --r' + index + ': 1 }\n').join('');

/* A sequence of numbers that is the same each time. */
const random = limit => (seed = (seed * 1103515245 + 12345) % 2147483648, Math.floor(seed / 65536) % limit);
const top_ = document.getElementById('top'), all = () => [...top_.querySelectorAll('*')];
const any = () => { const list = all(); return list.length ? list[random(list.length)] : top_; };
const row = () => top_.children.length ? top_.children[random(top_.children.length)] : top_;
const toggle = (element, attribute, value) => element.hasAttribute(attribute) ? element.removeAttribute(attribute) : element.setAttribute(attribute, value);

/* Makes a row. */
function make() {
	const one = document.createElement(['div', 'div', 'fieldset', 'details', 'button'][random(5)]);
	one.className = ['r', 'r b', 'b', ''][random(4)];
	one.innerHTML = ['<i>x</i>', '<input type=checkbox><i class=b>x</i>', '<input placeholder=p>', '<a>x</a>', ''][random(5)];
	return one;
}

/* The changes: those of what the selectors read, and as many of what none does. */
const changes = [
	() => { row().style.transform = 'translateY(' + random(9) + 'px)'; },
	() => { row().dataset.index = random(9); },
	() => row().setAttribute('aria-setsize', random(9)),
	() => toggle(any(), 'data-g', ''),
	() => toggle(any(), 'DATA-G', ''),
	() => toggle(any(), 'data-n', random(3)),
	() => toggle(any(), 'title', 't'),
	() => toggle(any(), 'disabled', ''),
	() => toggle(any(), 'lang', ['ja', 'en'][random(2)]),
	() => toggle(any(), 'contenteditable', ''),
	() => toggle(any(), 'readonly', ''),
	() => toggle(any(), 'required', ''),
	() => toggle(any(), 'href', '#x'),
	() => toggle(any(), 'open', ''),
	() => toggle(any(), 'placeholder', 'p'),
	() => toggle(any(), 'checked', ''),
	() => toggle(any(), 'type', ['checkbox', 'text', 'radio'][random(3)]),
	() => { const to = any(); if (to.localName === 'input') to.checked = !to.checked; },
	() => { const to = any(); if (to.localName === 'input') to.value = to.value ? '' : 'v'; },
	() => any().classList.toggle('b'),
	() => any().classList.toggle('r'),
	() => { const to = any(); to.id = to.id === 'one' ? '' : 'one'; },
	() => top_.append(make()),
	() => row().before(make()),
	() => { const to = row(); if (to !== top_) to.remove(); },
	() => { const to = row(); if (to !== top_) top_.append(to); },
	() => { const to = any(); if (to.localName !== 'input' && !to.firstElementChild) to.textContent = random(2) ? 't' : ''; },
	() => { if (random(8) === 0) for (let i = 0; i < 40; i++) row().before(document.createElement('b')); },
	() => { if (random(3) === 0) for (const b of [...top_.querySelectorAll('b')]) b.remove(); }
];
let failures = 0, steps = 0;
for (let i = 0; i < 12; i++)
	top_.append(make());

/* Runs some steps with the selectors of a list in the sheet. */
function run(list, count) {
	style.textContent = sheet(list);
	for (let step = 0; step < count; step++, steps++) {
		const done = [];
		for (let i = random(3); i >= 0; i--) {
			const which = random(changes.length);
			done.push(which);
			changes[which]();
		}
		while (top_.children.length > 90 || (top_.children.length > 20 && !top_.querySelector('b')))
			top_.lastElementChild.remove();

		/* The styles that stand, against what the selectors match when asked now. */
		for (const element of all()) {
			if (element.localName === 'b')
				continue;
			const computed = getComputedStyle(element);
			for (const index of list) {
				const have = computed.getPropertyValue('--r' + index).trim(), want = element.matches(selectors[index]) ? '1' : '0';
				if (have !== want && failures++ < 10)
					console.log('FAIL step ' + steps + ' changes ' + done + ' ' + selectors[index] + ' has ' + have + ', wants ' + want);
			}
		}
	}
}
selectors.forEach((selector, index) => run([index], 100));
run(selectors.map((selector, index) => index), 300);
console.log((failures ? 'FAIL ' : 'PASS ') + steps + ' steps, ' + failures + ' styles not as the selectors match');
console.log('done');
</script>
HTML
}

# Writes the page of the list.
cat > "$work/rows.html" <<'HTML'
<!DOCTYPE html>
<style>
.tab:nth-child(1 of :not([data-guard])) { color: red }
.row:has(+ .row :disabled) { color: blue }
</style>
<div id="list"></div>
<script>
const list = document.getElementById('list');
list.innerHTML = ('<div class="row">' + '<span class="tab">x</span>'.repeat(50) + '</div>').repeat(60);
list.getBoundingClientRect();

/* Each step moves a row, and the layout is read. */
for (let i = 0; i < 120; i++) {
	const row = list.children[i % 60];
	row.style.transform = 'translateY(' + i + 'px)';
	row.dataset.index = i;
	list.getBoundingClientRect();
}
console.log('PASS the rows were moved');
console.log('done');
</script>
HTML
sed 's/class="row">/class="row tab">/' "$work/rows.html" > "$work/counted.html"

# Runs a page; the count of the styles computed goes to PAGE.count.
run() {
	BROWSER_LAYOUT_CACHE_STATS=1 timeout 300 "$browser" --run --width=800 --height=600 "$work/$1.html" >"$work/$1.log" 2>&1
	sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/$1.log" | tail -1 >"$work/$1.count"
	grep -E 'PASS |FAIL ' "$work/$1.log"
	grep -q 'done$' "$work/$1.log" || { echo "$name: $1 did not end"; failed=1; }
	if grep -q 'FAIL ' "$work/$1.log"; then
		failed=1
	fi
}
failed=0
for seed in 1 2 3; do
	changes_page "changes-$seed" $seed
	run "changes-$seed"
done

# The list: the styles of the 3000 elements once, and of the rows that were moved.
for page in rows counted; do
	run $page
	count=$(cat "$work/$page.count")
	echo "$name: $page: styles computed ${count:-none}"
	if [ "${count:-999999}" -gt 8000 ]; then
		failed=1
	fi
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
