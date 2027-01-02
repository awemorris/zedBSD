#!/bin/sh
# A rule is tried on the elements that have the id, the class, the type or the
# attribute its last compound names (also in an :is() of one selector), or on
# the root, and only there; which rules apply stays what the selectors say.
#   html, quirks, xhtml: random changes of the classes, attributes, places and
#     sheets of elements of three namespaces, with the styles after each step
#     compared with the answers of matches(), which looks nothing up;
#   count: the rules tried for an element when thousands name attributes that it, or what is around it, has not, or has with another value.
# Last line: browser-css-index-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-index-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-index-keys.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-index-keys-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# The script of the random changes.
script() {
	cat <<'JS'
let seed = 7;
const html = 'http://www.w3.org/1999/xhtml', svg = 'http://www.w3.org/2000/svg';

/* Each rule gives a property of its own, which is not inherited: the selector alone, or what the rule is and the selector it comes to. */
const rules = [
	'[data-x]', '[DATA-X]', '[data-x="1"]', 'div[data-x]', '.a[data-x]', '[data-x][data-y]', '[data-y]:is(*, .a)', '[data-y]:is(*, #one)',
	'[viewBox]', '[viewbox]', '[*|href]', '[*|data-x]', '[|data-x]', '[class]', '[id]', '[class~="a"]', '[type="TEXT"]', '[type="TEXT" s]',
	'[data-x]:not([data-y])', ':not([data-x])', '[data-x] > :not(:first-child)', '.a :nth-child(2)', '.a *', '.a > *', '[data-x] *',
	':root', 'html:root', ':root .a', ':root[data-x]', ':root:root[data-y]:not([data-x]) [data-y]', ':is(:root)', ':where(:root) > * [data-x]',
	':root > body > :root', ':is([data-x])', ':is(.a)', ':where(#one)', ':is(i)', ':is(I)', ':is(.a .b)', ':is(.a > .b) + .c', ':is(.a .b) [data-x]',
	'.a :is(.b) > [data-y]', ':is(:is(.a))', ':is(.a[data-x]):not(.b)', ':is([data-x], .a)', ':is(:root, .a)', ':is(.a:is([data-y]))',
	'.a ~ .b .c', ':is(.a) ~ :is(.b) :is(.c)', ':is(.a ~ .b) > :is(.c)', '.a + :is(.b .c)', ':is(.a + .b)', ':is(.a .b + .c) ~ i', ':is([data-x] *)', ':is(.a *) + *', ':is(:is(.a) > *) *',
	'[data-x]:has(.b)', ':is(.a .b):has([data-y])', ':is(.a):has(+ [data-x])', '[data-x]:first-child', ':is([data-y]:last-child) *',
	'[data-x]:focus', ':is(:focus)[data-y]', 'g[data-x]', ':is(g) > [viewBox]', '#one[data-x] .b', '*|*[data-x]', ':is(#one, .b)[data-x]:is(.c)',
	['.a { &[data-x] {P} }', '.a[data-x]'], ['.a { [data-x] & {P} }', '[data-x] .a'], ['.a .b { & > [data-y] {P} }', '.a .b > [data-y]'],
	['.a, .b { & [data-x] {P} }', ':is(.a, .b) [data-x]'], ['.a { .b & + & {P} }', '.b .a + .a'], ['[data-x] { & & {P} }', '[data-x] [data-x]'],
	[':root { &[data-x] .a, & {P} }', ':root[data-x] .a, :root'], ['.a { :is(&) > i {P} }', '.a > i'],
	['@scope (.a) { [data-x] {P} }', '.a [data-x]'], ['@scope (.a) { :scope > [data-y] {P} }', '.a > [data-y]'],
	['@scope ([data-x]) { & {P} }', '[data-x]'], ['@media all { [data-x] .b {P} }', '[data-x] .b'],
	['@layer l { [data-y] i {P} }', '[data-y] i'], ['@container (min-width: 0px) { [data-y] {P} }', null],
	'i[data-y]:is(*, .a)', 'I[DATA-X]', 'p[data-x][type]', 'i[type]', 'i:is([data-x])', '[data-x] i', '[DATA-Y] i[data-x]', '[data-x][data-y] > p', '[data-x] .a ~ i',
	'[data-x] + [data-y] i', ':is([data-x] > i) + *', ':is([data-x], [data-y]) i', 'i:not([data-x] i)', '[*|data-y] i', '[viewBox] g', '[viewbox] *', '[type] + * > *',
	'[data-x="1"] i', '[data-y="0"] > [data-x] *', ':root[data-y] [data-x] .b', '[id] i', '[class] i', ':is([data-x]:not(.a)) :is([data-y] .b)',
	'[type="TEXT"] *', '[type="TEXT" s] *', '[type="text" i] > *', '[data-x="a" i] *', '[data-x="A"] *', '[data-y=""] *', '[DATA-X="1"] I', '[*|data-y="1"] *',
	'[data-x="' + 'l'.repeat(70) + '"] *', '[data-x^="l"] *', '[id="one"] *', '[class="a"] *', '[data-x="1"][data-y="0"] .a + *', ':is([data-x="1"] > i) ~ *', 'i:not([data-x="0"] *)',
	['@scope ([data-x="1"]) { .b {P} }', '[data-x="1"] .b'], ['@scope (i, .a[data-y]) { :scope {P} }', 'i, .a[data-y]'],
	['@scope (.a) { @scope (.b) { i {P} } }', '.a .b i'], ['@scope ([data-x]) { @scope (:scope > .b) { i {P} } }', '[data-x] > .b i'],
	['@scope (.a i, [data-y="0"]) { * {P} }', ':is(.a i, [data-y="0"]) *'], ['@scope (#one > [DATA-X]) { & {P} .c {P} }', '#one > [DATA-X], #one > [DATA-X] .c'],
	['@scope (:nth-child(2)) { .b {P} }', ':nth-child(2) .b'], ['@scope (:is(.a, .b)) { i {P} }', ':is(.a, .b) i']
].map(rule => typeof rule === 'string' ? [rule + ' {P}', rule] : rule).filter(rule => rule[1] !== null);
const style = (text, into) => {
	const one = document.createElementNS(html, 'style');
	one.textContent = text;
	(into || document.documentElement.firstElementChild).append(one);
	return one;
};
const put = (text, name) => text.replaceAll('{P}', '{ --' + name + ': 1 }');
style(rules.map((rule, index) => '@property --r' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' + put(rule[0], 'r' + index)).join('\n'));

/* The same on the element's ::before, for those a pseudo-element can follow. */
const befores = ['[data-x]', ':is(.a)', ':is([data-y] *)', ':root', '.a > *', '*'];
style(befores.map((rule, index) => '@property --b' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' +
    rule + '::before { content: ""; --b' + index + ': 1 }').join('\n'));

/* Sheets that come and go. */
const passing = ['[data-x]', ':root', ':is([data-y])', ':is(.a)', '.c [data-x]', '*', ':is(:root)[data-x]'].map((selector, index) =>
    ({ selector, sheet: null, text: '@property --s' + index + ' { syntax: "*"; inherits: false; initial-value: 0 }\n' + selector + ' { --s' + index + ': 1 }' }));

/* A shadow tree: its own elements, its host, what is put in its slot; and its part, from outside. */
style('@property --p0 { syntax: "*"; inherits: false; initial-value: 0 }\n::part(p) { --p0: 1 }');
const inner = ['[data-x]', ':is([data-y]) > i', ':root', ':is(.a)', ':is([data-x] .b)'];
const shadowText = inner.map((rule, index) => rule + ' { --r' + index + ': 2 }').join('\n') +
    ':host([data-x]) { --r20: 3 } ::slotted([data-y]) { --r21: 4 } ::slotted(:is(.a)) { --r22: 5 }' +
    ':host [data-y] { --r23: 6 } :host([data-x]) [data-x] { --r24: 7 } :is(:host) .a { --r25: 8 }';

const random = limit => (seed = (seed * 1103515245 + 12345) % 2147483648, Math.floor(seed / 65536) % limit);
const top_ = document.createElementNS(html, 'div'), all = () => [...top_.querySelectorAll('*')], classes = ['a', 'b', 'c'];
document.documentElement.lastElementChild.append(top_);
const any = () => { const list = all(); return list.length ? list[random(list.length)] : top_; };
function make() {
	const kind = random(8), element = kind === 0 ? document.createElementNS(svg, 'svg') : kind === 1 ? document.createElementNS(svg, 'g') :
	    kind === 2 ? document.createElementNS('urn:x', 'i') : kind === 3 ? document.createElementNS(html, 'I') : document.createElementNS(html, ['div', 'i', 'p', 'input'][kind - 4]);
	for (let i = random(3); i > 0; i--)
		element.classList.add(classes[random(3)]);
	for (let i = random(3); i > 0; i--)
		attribute(element);
	if (random(2) && kind !== 7)
		element.append(make());
	return element;
}
function attribute(element) {
	const names = [[null, 'data-x'], [null, 'data-y'], [null, 'viewBox'], [null, 'viewbox'], [null, 'Data-X'], ['urn:x', 'q:data-x'], ['urn:x', 'q:DATA-Y'],
	    ['http://www.w3.org/1999/xlink', 'xlink:href'], [null, 'type'], [null, 'id'], [null, 'data-x'], [null, 'data-y']];
	const [space, name] = names[random(names.length)], local = name.slice(name.indexOf(':') + 1);
	if (element.hasAttributeNS(space, local))
		element.removeAttributeNS(space, local);
	else
		element.setAttributeNS(space, name, name === 'id' ? 'one' : name === 'type' ? ['text', 'TEXT'][random(2)] :
		    random(4) ? String(random(2)) : ['', 'a', 'A', 'l'.repeat(70)][random(4)]);
}
const changes = [
	() => attribute(any()), () => attribute(any()), () => attribute(any()), () => attribute(any()),
	() => any().classList.toggle(classes[random(3)]), () => any().classList.toggle(classes[random(3)]),
	() => document.documentElement.toggleAttribute(['data-x', 'data-y'][random(2)]),
	() => top_.append(make()), () => any().before(make()), () => { const to = any(); if (to !== top_) to.remove(); },
	() => { const to = any(), one = any(); if (!one.contains(to) && one !== top_ && to.localName !== 'input') to.prepend(one); },
	() => { const to = any(); if (to.focus) { to.setAttribute('tabindex', '0'); to.focus(); } },
	() => { const one = passing[random(passing.length)]; if (one.sheet) { one.sheet.remove(); one.sheet = null; } else one.sheet = style(one.text); },
	() => { const one = passing[random(passing.length)]; if (one.sheet) { one.sheet.remove(); one.sheet = null; } else one.sheet = style(one.text); },
	() => { const to = any(); if (to.localName === 'div' && !to.shadowRoot && random(3) === 0) {
		const shadow = to.attachShadow({ mode: 'open' }), one = document.createElementNS(html, 'p');
		style(shadowText, shadow); one.append(document.createElementNS(html, 'i'), document.createElementNS(html, 'slot')); shadow.append(one); } },
	() => { const to = all().find(element => element.shadowRoot); if (to) { const in_ = [...to.shadowRoot.querySelectorAll('p, i')], one = in_[random(in_.length)];
		if (random(3) === 0) one.setAttribute('part', 'p'); else if (random(2)) attribute(one); else one.classList.toggle(classes[random(3)]); } }
];
let failures = 0, asked = 0, matched = 0;
function check(step, element, pseudo, property, want, what) {
	const have = getComputedStyle(element, pseudo).getPropertyValue(property).trim() || '0';
	asked++;
	if (want !== '0')
		matched++;
	if (have !== want && failures++ < 10)
		console.log('FAIL step ' + step + ' ' + what + ' on ' + element.localName + (pseudo || '') + ' has ' + have + ', wants ' + want);
}
const yes = (element, selector) => element.matches(selector) ? '1' : '0';
for (let i = 0; i < 8; i++)
	top_.append(make());
for (let step = 0; step < 300; step++) {
	for (let i = random(4); i >= 0; i--)
		changes[random(changes.length)]();
	while (all().length > 30)
		top_.lastElementChild.remove();
	for (const element of [document.documentElement, document.body, top_, ...all()].filter(one => one)) {
		const host = element.shadowRoot, slotted = element.parentNode.shadowRoot;
		rules.forEach((rule, index) => {
			let want = yes(element, rule[1]);

			/* What the shadow trees give stands behind what the document gives. */
			if (want === '0' && host && index === 20 && element.matches('[data-x]'))
				want = '3';
			if (want === '0' && slotted && ((index === 21 && element.matches('[data-y]')) || (index === 22 && element.matches('.a'))))
				want = index === 21 ? '4' : '5';
			check(step, element, null, '--r' + index, want, rule[0]);
		});
		if (element.namespaceURI === html && element.localName !== 'input')
			befores.forEach((rule, index) => check(step, element, '::before', '--b' + index, yes(element, rule), rule + '::before'));
		passing.forEach((one, index) => check(step, element, null, '--s' + index, one.sheet ? yes(element, one.selector) : '0', 'the passing ' + one.selector));
		if (!host)
			continue;
		for (const one of host.querySelectorAll('p, i')) {
			inner.forEach((rule, index) => check(step, one, null, '--r' + index, yes(one, rule) === '1' ? '2' : '0', rule + ' in the shadow tree'));
			check(step, one, null, '--r23', one.matches('[data-y]') ? '6' : '0', ':host [data-y]');
			check(step, one, null, '--r24', one.matches('[data-x]') && element.matches('[data-x]') ? '7' : '0', ':host([data-x]) [data-x]');
			check(step, one, null, '--p0', one.getAttribute('part') === 'p' ? '1' : '0', '::part(p)');
		}
	}
}
console.log((failures ? 'FAIL ' : 'PASS ') + document.contentType + ' ' + document.compatMode + ': ' + failures + ' of ' + asked + ' answers wrong, ' + matched + ' matched');
console.log('done');
JS
}

# The three documents.
{ echo '<!DOCTYPE html><html><head></head><body></body><script>'; script; echo '</script></html>'; } >"$work/html.html"
{ echo '<html><head></head><body><script>'; script; echo '</script></body></html>'; } >"$work/quirks.html"
{ echo '<html xmlns="http://www.w3.org/1999/xhtml"><head></head><body><script><![CDATA['; script; echo ']]></script></body></html>'; } >"$work/xhtml.xhtml"

# An app's sheet: thousands of rules that name an attribute (of the element, whatever its type, or of one around it), the root or a class in an :is().
cat >"$work/count.html" <<'HTML'
<!DOCTYPE html>
<style id="sheet"></style>
<body>
<script>
let text = '';
for (let i = 0; i < 500; i++)
	text += '[data-n' + i + '] { top: 1px } :is(.n' + i + ') > i { top: 1px } :root { --n' + i + ': 1 } :where(.n' + i + ') { left: 1px } ' +
	    '.n' + i + ' [data-n' + i + ']:is(*, .x) { left: 1px } :root[data-n' + i + '] .m' + i + ' { left: 1px } ' +
	    'i[data-h' + i + '] { left: 1px } [data-g' + i + '] > i { left: 1px } [data-g' + i + '] .a ~ [data-h] { left: 1px } ' +
	    '[data-v="w' + i + '"] i { left: 1px }\n';
document.getElementById('sheet').textContent = text;
for (let i = 0; i < 300; i++) {
	const one = document.createElement('p');
	one.id = 'e' + i;
	one.dataset['n' + i] = 'x';
	one.dataset.v = 'x' + i;
	one.className = 'n' + i;
	one.innerHTML = '<i data-h="x">x</i>';
	document.body.append(one);
}
document.body.getBoundingClientRect();
console.log('PASS the page was laid out');
console.log('done');
</script>
HTML

# Runs a page.
run() {
	BROWSER_LAYOUT_PAR_PROFILE=1 BROWSER_LAYOUT_PAR_PROFILE_MIN_US=0 timeout 300 "$browser" --run --width=800 --height=600 "$work/$1" >"$work/$1.log" 2>&1
	grep -E 'PASS |FAIL ' "$work/$1.log"
	grep -q 'done$' "$work/$1.log" || { echo "$name: $1 did not end"; failed=1; }
	if grep -q 'FAIL ' "$work/$1.log"; then
		failed=1
	fi
}
failed=0
run html.html
run quirks.html
run xhtml.xhtml
run count.html

# The rules tried for each element of the last page.
tried=$(sed -n 's/.* c_cascades=\([0-9]*\) c_candidates=\([0-9]*\).*/\1 \2/p' "$work/count.html.log" | awk '{ c += $1; t += $2 } END { if (c) printf "%d", t / c }')
echo "$name: rules tried for an element ${tried:-none}"
[ "${tried:-9999}" -le 60 ] || failed=1
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
