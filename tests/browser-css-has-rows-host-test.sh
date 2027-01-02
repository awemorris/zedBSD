#!/bin/sh
# Rows that come into and go out of a long list, as it is scrolled, put the
# answers of the :has() of the elements above them in doubt: what hangs on an
# answer that stays is not styled again, and what hangs on one that changes is.
# Four pages are run:
#   told: an answer that was told once, and then altered where it is not followed;
#   changes: a thousand random steps of one to four changes each (rows, classes,
#     attributes, focus, moves, sheets, shadow trees, long runs of siblings), the
#     styles after each compared with the selectors asked anew, and with the same
#     page with so many :has() that every style is computed again each time;
#   hover: rows that come, go and are scrolled under a pointer that does not move,
#     compared in the same two ways;
#   rows: a deep page whose list takes in and puts out rows, where the count of
#     the styles computed is compared with the page without a :has().
# Last line: browser-css-has-rows-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-has-rows-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-has-rows.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-has-rows-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# Writes the page of random changes: its seed, and the count of :has() that nothing comes near.
changes_page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html>
<body>
<div id="top"></div>
<script>
let seed = $2;
const extra = $3;
HTML
	cat >> "$work/$1.html" <<'HTML'
/* Each rule gives a property of its own, which is not inherited. */
const selectors = [
	'.a:has(.b)', '.a:has(> .b)', '.a:has(+ .b)', '.a:has(~ .b)', '.a:has(+ .b) .c', '.a:has(~ .b .c) i', '.a:has(.b + .c)',
	'.a:has(:focus)', '.a:has(:focus-visible) .c', '.a:has(> :focus-within)', 'div:has(:focus) ~ .b', '.b:has(#one) *',
	'.a:has(:first-child.b)', '.a:has(> :last-child.c) .b', '.a:has(> .b:nth-child(2))', '.a:has(> :nth-last-child(2 of .c))',
	'.a:has(:empty)', '.a:has(> i:only-child)', '.a:not(:has(.b)) .c', '.a:has(:not(.b))', '.a:has([data-x] .c)', '.a[data-x]:has(.c)',
	'.a[data-x]:has(.c) .b', ':is(.a .b):has(.c)', '.a:has(:is(.b .c))', '.a:has(:is(.b + .c))', '.a:has(:checked) .b', '.a:has(a:any-link)',
	'#top:has(.b.c)', '#top:has(.b.c) .a', 'body:has(.a.b.c) i', '#top:has(> .c:first-child) .b', '.a:has(> .b):has(> .c)',
	'.a:has(:not(.a .b).c)', '.a:has(:is(.b .c, i.a) > .b)', '.a:has(.b:is(.a .c, #one)) .c', '.c:has([data-x]:not(.b .b))', '.a:has(.b:focus, i.c)'
];
let text = selectors.map((selector, index) => '@property --r' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' +
    selector + ' { --r' + index + ': 1 }\n').join('');
for (let i = 0; i < extra; i++)
	text += '.n' + i + ':has(> .m' + i + ') .k { color: red }\n';
const style = document.createElement('style');
style.textContent = text;
document.head.append(style);

/* A sequence of numbers that is the same each time. */
const random = limit => (seed = (seed * 1103515245 + 12345) % 2147483648, Math.floor(seed / 65536) % limit);
const top_ = document.getElementById('top'), all = () => [...top_.querySelectorAll('*')], classes = ['a', 'b', 'c'];
const any = () => { const list = all(); return list.length ? list[random(list.length)] : top_; };
const holds = element => element.localName !== 'input';
const kept = [];

/* Makes an element with what the rules look at. */
function make() {
	const element = document.createElement(['div', 'div', 'i', 'input', 'a'][random(5)]);
	if (element.localName === 'input')
		element.type = 'checkbox';
	if (element.localName === 'a' && random(2))
		element.href = '#x';
	for (let i = random(3); i >= 0; i--)
		element.classList.add(classes[random(3)]);
	if (random(3) === 0 && holds(element))
		element.append(make());
	return element;
}

/* The changes. */
const changes = [
	() => any().classList.toggle(classes[random(3)]),
	() => any().classList.toggle('a'),
	() => { const to = any(); (holds(to) ? to : top_).append(make()); },
	() => { const to = any(); if (to !== top_) to.before(make()); },
	() => top_.prepend(make()),
	() => { const to = any(); if (to !== top_) { to.remove(); kept.push(to); } },
	() => { const to = kept.pop(); if (to) any().after(to); if (to && !to.isConnected) top_.append(to); },
	() => { const to = kept[kept.length - 1]; if (to) to.append(make()); },
	() => { const to = any(); to.id = to.id === 'one' ? '' : 'one'; },
	() => any().toggleAttribute('data-x'),
	() => { const to = any(); if (holds(to) && !to.firstElementChild) to.textContent = random(2) ? 't' : ''; },
	() => { const to = any(); to.checked = !to.checked; },
	() => { const to = any(); to.tabIndex = 0; to.focus(); },
	() => { const to = any(); to.tabIndex = 0; to.focus({ focusVisible: true }); },
	() => { if (document.activeElement !== document.body) document.activeElement.remove(); },
	() => { if (document.activeElement !== document.body) document.activeElement.blur(); },
	() => { const to = any(), one = any(); if (!one.contains(to) && one !== top_ && holds(to)) to.prepend(one); },
	() => { const to = any(), one = any(); if (to.moveBefore && !one.contains(to) && one !== top_ && holds(to)) to.moveBefore(one, null); },
	() => { const to = any(); if (holds(to) && random(4) === 0) to.innerHTML = '<div class="b"><i class="c"></i></div><i class="c">t</i>'; },
	() => { if (random(6) === 0) { const more = document.createElement('style'); more.textContent = '.z:has(.a) { color: red }'; document.head.append(more); } },
	() => { if (random(4) === 0) for (let i = 0; i < 40; i++) top_.prepend(document.createElement('b')); },
	() => { for (const b of [...top_.querySelectorAll('b')]) b.remove(); },
	() => { const to = any(); if (to.localName === 'div' && !to.shadowRoot && random(8) === 0) to.attachShadow({ mode: 'open' }).innerHTML =
	    '<style>.a:has(.b) { color: red }</style><div class="a"><slot></slot></div>'; },
	() => { const to = all().find(element => element.shadowRoot); if (to) to.shadowRoot.querySelector('div').append(make()); },
	() => getComputedStyle(any()).color
];
let failures = 0, lines = 0;
for (let i = 0; i < 12; i++)
	top_.append(make());
for (let step = 0; step < 1000; step++) {
	const done = [];
	for (let i = random(4); i >= 0; i--) {
		const which = random(changes.length);
		done.push(which);
		changes[which]();
	}
	while (top_.children.length > 60 || (all().length > 60 && !top_.querySelector('b')))
		top_.lastElementChild.remove();

	/* The styles that stand, against what the selectors match when asked now. */
	const marks = [];
	for (const element of [top_, ...all()]) {
		if (element.localName === 'b')
			continue;
		const computed = getComputedStyle(element);
		let mark = '';
		selectors.forEach((selector, index) => {
			const have = computed.getPropertyValue('--r' + index).trim(), want = element.matches(selector) ? '1' : '0';
			mark += have;
			if (have !== want && failures++ < 10)
				console.log('FAIL step ' + step + ' changes ' + done + ' ' + selector + ' has ' + have + ', wants ' + want);
		});
		marks.push(mark);
	}
	console.log('styles ' + step + ' ' + marks.join(' '));
}
console.log((failures ? 'FAIL ' : 'PASS ') + '1000 steps, ' + failures + ' styles not as the selectors match');
console.log('done');
</script>
HTML
}

# Writes the page of the answers that are followed no more for a while: each step tells what the last element must be.
cat > "$work/told.html" <<'HTML'
<!DOCTYPE html>
<style>
p, div { color: rgb(1, 1, 1) }
.a:has(.b), .s:has(~ .b) { color: rgb(2, 2, 2) }
</style>
<div id="one"><i id="in"></i></div>
<section id="row"><p id="far" class="s">x</p><p id="end">x</p></section>
<script>
const id = name => document.getElementById(name);
function check(name, element, want, change) {
	change();
	const have = getComputedStyle(element).color === 'rgb(2, 2, 2)';
	console.log((have === want ? 'PASS ' : 'FAIL ') + name + ': ' + have);
}

/* The element loses the class the rule asks of it, what is in it changes, and the class comes back. */
const one = id('one'), inside = id('in');
check('no answer yet', one, false, () => one.className = 'a');
for (const round of [1, 2]) {
	check('a class below comes ' + round, one, true, () => inside.className = 'b');
	check('the rule reaches it no more ' + round, one, false, () => one.className = '');
	check('the class below goes unseen ' + round, one, false, () => inside.className = '');
	check('the rule reaches it again ' + round, one, false, () => one.className = 'a');
}
check('a class below comes at last', one, true, () => inside.className = 'b');

/* A run of siblings too long to be looked at one by one comes in between, and goes. */
const far = id('far'), end = id('end'), row = id('row');
const fill = () => { for (let i = 0; i < 50; i++) end.before(document.createElement('b')); };
const empty = () => { for (const b of [...row.querySelectorAll('b')]) b.remove(); };
for (const round of [1, 2]) {
	check('a class after comes ' + round, far, true, () => end.className = 'b');
	check('a long run comes between ' + round, far, true, fill);
	check('the class goes past the run ' + round, far, false, () => end.className = '');
	check('the run goes ' + round, far, false, empty);
}
check('a class after comes at last', far, true, () => end.className = 'b');

/* The element moves away from what it was asked by, and that comes to it again. */
check('it moves away', far, false, () => row.before(far));
check('what it asked for comes to it', far, true, () => row.after(end));
check('it goes out', far, false, () => far.remove());
end.className = '';
check('it comes back beside none', far, false, () => end.before(far));
check('the class comes', far, true, () => end.className = 'b');
console.log('done');
</script>
HTML

# Writes the page of the rows under a still pointer, with the count of :has() that nothing comes near.
hover_page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html>
<script>const extra = $2;</script>
HTML
	cat >> "$work/$1.html" <<'HTML'
<style>
body { margin: 0 }
#list { width: 300px; height: 200px; overflow-y: scroll; overflow-anchor: none }
#list > div { height: 30px }
#list > .c { height: 50px }
i { display: inline-block; width: 200px; height: 20px }
</style>
<div id="outer" class="a"><div id="list" class="a"></div><p id="beside" class="b"><i>x</i></p></div>
<script>
/* Each rule gives a property of its own, which is not inherited. */
const selectors = [
	'.a:has(:hover)', '.a:has(> :hover) .b', '.a:has(.b:hover)', '.a:has(.b:hover) ~ .b i', '#outer:has(i:hover) .c', '.b:has(:hover)',
	'.a:has(> .c:hover + .b)', '.b:has(+ :hover)', '.b:has(~ .c:hover) i', '.a:not(:has(:hover))', '.a:not(:has(:hover)) ~ .b', '.a:has(> :hover:last-child)',
	'.a:has(> .b:nth-child(2):hover)', '.a:has(:focus-visible:hover)', '.a:has([data-x]:hover)', 'body:has(.c:hover > i:hover) .b', '.a:has(:is(.b :hover)) .c',
	'.a:has(.b:not(:hover))', '.a:has(:is(.b, .c):hover) .b', '.a:has(.b i:hover)', '.a:has(.b:hover > i) .c', '#outer:has(i:focus-within) .b'
];
let text = selectors.map((selector, index) => '@property --r' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' +
    selector + ' { --r' + index + ': 1 }\n').join('');
for (let i = 0; i < extra; i++)
	text += '.n' + i + ':has(> .m' + i + ') .k { color: red }\n';
const style = document.createElement('style');
style.textContent = text;
document.head.append(style);

let seed = 5;
const random = limit => (seed = (seed * 1103515245 + 12345) % 2147483648, Math.floor(seed / 65536) % limit);
const list = document.getElementById('list');
const row = () => {
	const one = document.createElement('div');
	one.className = ['b', 'c', 'b c', ''][random(4)];
	one.innerHTML = '<i>x</i>';
	if (random(3) === 0)
		one.dataset.x = '1';
	return one;
};
const at = () => list.children[random(list.children.length)], under = () => list.querySelector(':scope > :hover');
for (let i = 0; i < 20; i++)
	list.append(row());

/* What a virtual list does as it is scrolled, and what takes the element under the pointer away. */
const changes = [
	() => { list.firstElementChild.remove(); list.append(row()); },
	() => { list.lastElementChild.remove(); list.prepend(row()); },
	() => { list.scrollTop = random(12) * 30; },
	() => { const one = under(); if (one) one.remove(); },
	() => { const one = under(); if (one) one.replaceWith(row()); },
	() => { const one = under(); if (one) one.innerHTML = '<i>y</i>'; },
	() => at().before(row()),
	() => at().classList.toggle('b'),
	() => { const one = under(); if (one) one.toggleAttribute('data-x'); },
	() => { const one = under(); if (one) { one.tabIndex = 0; one.focus({ focusVisible: true }); } },
	() => { const one = under(); if (one) list.append(one); },
	() => { list.hidden = !list.hidden; }
];
let failures = 0, hovers = new Set();
const frame = () => new Promise(done => requestAnimationFrame(() => setTimeout(done, 0)));
const settled = () => { const one = document.elementFromPoint(100, 70); return one.matches(':hover') && one.querySelector(':hover') === null; };
addEventListener('mousemove', async () => {
	for (let step = 0; step < 150; step++) {
		for (let i = random(3); i >= 0; i--)
			changes[random(changes.length)]();
		while (list.children.length > 24)
			list.lastElementChild.remove();
		while (list.children.length < 12)
			list.append(row());

		/* The styles as the change left them, and after the frames that put the pointer over what came under it. */
		for (const when of ['at once', 'later']) {
			const marks = [];
			for (const element of document.body.querySelectorAll('*')) {
				if (element.localName === 'script')
					continue;
				const computed = getComputedStyle(element);
				let mark = '';
				selectors.forEach((selector, index) => {
					const have = computed.getPropertyValue('--r' + index).trim(), want = element.matches(selector) ? '1' : '0';
					mark += have;
					if (have !== want && failures++ < 10)
						console.log('FAIL step ' + step + ' ' + when + ' ' + selector + ' has ' + have + ', wants ' + want);
				});
				marks.push(mark);
			}
			if (under())
				hovers.add(under());
			console.log('styles ' + step + ' ' + marks.join(' '));
			if (when === 'at once') {
				await frame();
				for (let waits = 0; waits < 60 && settled() === false; waits++)
					await frame();
			}
		}
	}
	console.log((failures || hovers.size < 30 ? 'FAIL ' : 'PASS ') + hovers.size + ' rows came under the pointer, ' + failures + ' styles not as the selectors match');
	console.log('done');
}, { once: true });
</script>
HTML
}

# Writes the page of the list; with 1, its sheet has the :has() of an app's frame.
rows_page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html>
<style id="sheet"></style>
<body>
<script>
const has = $2;
HTML
	cat >> "$work/$1.html" <<'HTML'
/* What an app asks of its frame: whether something in it has the focus, is open, is of a kind, is empty, or stands at a place. */
let text = '.row { height: 20px }\n';
for (let i = 0; has && i < 40; i++) {
	text += '.f' + i + ':has(:focus-visible) { color: red } .f' + i + ':has(:focus) .x { color: red }\n' +
	    '.f' + i + ':has([data-kind] [data-part]) { top: 1px } .f' + i + ':has([role]) .x { top: 1px }\n' +
	    '.f' + i + ':has([data-open], [aria-busy]) { left: 1px } .f' + i + ':has([data-act]:not([hidden]) span:empty) { left: 2px }\n' +
	    '.f' + i + ':has(.row:last-child) { right: 1px } .f' + i + ':not(:has(td:not(:empty))) .x { right: 2px }\n';
}
for (let i = 0; has && i < 1000; i++)
	text += '.n' + i + ':has(> .m' + i + ':nth-child(2)) .k { color: red }\n';
document.getElementById('sheet').textContent = text;

/* A frame forty deep, with a side of its own at each depth, and the list in the deepest. */
let frame = document.body;
for (let i = 0; i < 40; i++) {
	const next = document.createElement('div');
	next.className = 'f' + i;
	next.innerHTML = '<p class="x"><i>x</i></p>'.repeat(20);
	frame.append(next);
	frame = next;
}
const list = document.createElement('div');
frame.append(list);
const row = number => {
	const one = document.createElement('div');
	one.className = 'row';
	one.dataset.kind = 'row';
	one.innerHTML = '<div role="button" data-act="a"><span data-part="t">' + number + '</span><span></span></div>';
	return one;
};
for (let i = 0; i < 20; i++)
	list.append(row(i));
document.body.getBoundingClientRect();

/* Each step is a scroll by a row: one comes in, one goes out, and the layout is read. */
for (let i = 0; i < 100; i++) {
	list.firstElementChild.remove();
	list.append(row(20 + i));
	list.getBoundingClientRect();
}
console.log('PASS the list was scrolled');
console.log('done');
</script>
HTML
}

# Runs a page, with the options that follow its name; its styles go to PAGE.styles and the count of the styles computed to PAGE.count.
run() {
	page=$1
	shift
	BROWSER_LAYOUT_CACHE_STATS=1 timeout 300 "$browser" --run --width=800 --height=600 "$@" "$work/$page.html" >"$work/$page.log" 2>&1
	sed -n 's/.*\(styles [0-9][0-9]* [01 ]*\)$/\1/p' "$work/$page.log" >"$work/$page.styles"
	sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/$page.log" | tail -1 >"$work/$page.count"
	grep -E 'PASS |FAIL ' "$work/$page.log"
	grep -q 'done$' "$work/$page.log" || { echo "$name: $page did not end"; failed=1; }
	if grep -q 'FAIL ' "$work/$page.log"; then
		failed=1
	fi
}
failed=0

# The answers that are followed no more for a while.
run told

# The random changes, with the answers followed and with every style computed again.
for seed in 1 2; do
	changes_page "changes-$seed" $seed 1100
	changes_page "every-$seed" $seed 66000
	run "changes-$seed"
	run "every-$seed"
	lines=$(wc -l <"$work/changes-$seed.styles")
	[ "$lines" -eq 1000 ] || { echo "$name: $lines steps told"; failed=1; }
	cmp "$work/changes-$seed.styles" "$work/every-$seed.styles" || failed=1
done

# The rows under the pointer, in the same two ways.
hover_page hover 1100
hover_page hover-every 66000
run hover --threads --settle-ms=20000 --steps=move:100,70
run hover-every --threads --settle-ms=60000 --steps=move:100,70
cmp "$work/hover.styles" "$work/hover-every.styles" || failed=1

# The list: the styles of the rows, and not of the 1700 elements of the frame at each step.
rows_page plain 0
rows_page rows 1
run plain
run rows
plain=$(cat "$work/plain.count")
rows=$(cat "$work/rows.count")
echo "$name: styles computed without a :has() ${plain:-none}, with them ${rows:-none}"
if [ "${rows:-999999}" -gt $((${plain:-0} + 10000)) ]; then
	failed=1
fi
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
