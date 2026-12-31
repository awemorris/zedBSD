#!/bin/sh
# Checks on the Linux host what define() takes and refuses, where the custom elements of a copied range, of a moved
# iframe's document and of a template's contents hear of their reactions, that a declarative shadow root is not
# attached to an element whose definition disables it, that commitStyles() writes the style attribute it finds
# unchanged, that document.open() with three arguments is window.open(), and that an iframe whose srcdoc is empty
# loads.
# Last line: browser-custom-element-edges-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-element-edges-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-custom-element-edges}
name=browser-custom-element-edges-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>custom elements at their edges</title>
<body>
<script>
var log = [], serial = 0;
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
function thrown(run) { try { run(); return 'none'; } catch (e) { return e.name; } }
function taken() { var all = log.join(' '); log = []; return all; }
function named(value, method) {
	var C = class extends HTMLElement {};
	C.prototype[method] = value;
	return thrown(function () { customElements.define('named-' + ++serial, C); });
}

// The names and the constructors define() takes.
check('name-cjk', thrown(function () { customElements.define('a-\u6f22\u5b57', class extends HTMLElement {}); }), 'none');
check('name-astral', thrown(function () { customElements.define('a-\ud840\udc0b', class extends HTMLElement {}); }), 'none');
check('name-short', thrown(function () { customElements.define('a-', class extends HTMLElement {}); }), 'none');
check('name-space', thrown(function () { customElements.define('a- b', class extends HTMLElement {}); }), 'SyntaxError');
check('name-upper', thrown(function () { customElements.define('a-B', class extends HTMLElement {}); }), 'SyntaxError');
check('name-none', thrown(function () { customElements.define('ab', class extends HTMLElement {}); }), 'SyntaxError');
check('arrow', thrown(function () { customElements.define('an-arrow', () => {}); }), 'TypeError');
check('method', thrown(function () { customElements.define('a-method', ({ m() {} }).m); }), 'TypeError');
check('prototype', thrown(function () { customElements.define('a-bound', (function () {}).bind({})); }), 'TypeError');
check('callback-null', named(null, 'connectedCallback'), 'TypeError');
check('callback-object', named({}, 'attributeChangedCallback'), 'TypeError');
check('callback-undefined', named(undefined, 'adoptedCallback'), 'none');

// An element the parser reads by a name with a character out of ASCII.
document.body.appendChild(document.createElement('div')).innerHTML = '<a-\u6f22\u5b57></a-\u6f22\u5b57>';
check('parsed-cjk', String(document.body.lastChild.firstChild.constructor === customElements.get('a-\u6f22\u5b57')), 'true');

class Edge extends HTMLElement {
	static get observedAttributes() { return ['style']; }
	constructor() { super(); log.push('constructed'); }
	connectedCallback() { log.push('connected'); }
	disconnectedCallback() { log.push('disconnected'); }
	adoptedCallback() { log.push('adopted'); }
	attributeChangedCallback(name) { log.push(name); }
}
customElements.define('an-edge', Edge);

// The copy of a range, and what a range extracts, are built before the call returns.
var box = document.body.appendChild(document.createElement('div')), range = document.createRange();
box.innerHTML = '<an-edge></an-edge>';
taken();
range.selectNodeContents(box);
var copy = range.cloneContents();
check('range-copy', taken() + ' ' + (copy.firstChild instanceof Edge), 'constructed true');

// A template's contents have no definitions.
var template = document.createElement('template');
template.innerHTML = '<an-edge></an-edge>';
customElements.upgrade(template.content);
check('template', taken() + '|' + (template.content.firstChild instanceof Edge), '|false');
check('upgrade-no-node', thrown(function () { customElements.upgrade({}); }), 'TypeError');

// The style attribute is written once more with the values it has.
var styled = document.body.appendChild(new Edge());
styled.setAttribute('style', 'width: 10px;');
taken();
styled.animate([{ width: '10px' }, { width: '10px' }], 1000).commitStyles();
check('commit-same', taken() + ' ' + styled.getAttribute('style'), 'style width: 10px;');

// document.open() with three arguments.
var made = document.implementation.createHTMLDocument('');
check('open-none', thrown(function () { made.open('about:blank', 'x', ''); }), 'InvalidAccessError');
check('open-self', String(document.open('', '_self', '') === window), 'true');

// An iframe with an empty srcdoc loads; an element moved into its document hears of it before the call returns.
var frame = document.createElement('iframe');
frame.srcdoc = '';
frame.onload = function () {
	var moved = new Edge();
	check('srcdoc-empty', frame.contentDocument.URL, 'about:srcdoc');
	taken();
	frame.contentDocument.body.appendChild(moved);
	check('adopted', taken(), 'adopted connected');
	frame.contentDocument.body.removeChild(moved);
	check('removed', taken(), 'disconnected');
	console.log('DONE');
};
document.body.appendChild(frame);

customElements.define('no-shadow', class extends HTMLElement { static get disabledFeatures() { return ['shadow']; } });
</script>
<no-shadow id=bare><template shadowrootmode=open><p></p></template></no-shadow>
<script>
var bare = document.getElementById('bare');
check('declarative-disabled', String(bare.shadowRoot) + ' ' + bare.firstChild.localName, 'null template');
</script>
</body>
HTML

timeout 120 "$browser" --run --settle-ms=1500 --width=800 --height=600 "$work/test.html" > "$work/out.txt" 2> "$work/err.txt"
status=$?
grep '^FAIL' "$work/out.txt"
passed=$(grep -c '^PASS' "$work/out.txt")
if [ "$status" -eq 0 ] && [ "$passed" -eq 23 ] && ! grep -q '^FAIL' "$work/out.txt" && grep -q '^DONE' "$work/out.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "exit $status, $passed passed"
echo "$name: FAIL"
exit 1
