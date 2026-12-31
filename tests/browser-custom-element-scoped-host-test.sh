#!/bin/sh
# Checks on the Linux host the scoped custom element registries, which the environment variable BROWSER_SCOPED_REGISTRY=1
# shows scripts: making one, its definitions and upgrades, createElement(), createElementNS() and attachShadow() with a
# registry, the customElementRegistry of documents, elements and shadow roots, a constructor that runs for one of several
# registries, registries that live through collections, initialize(), the registries of adopted, cloned and imported
# nodes, the order a scoped define() upgrades documents in, and the registries the parsers give (page, fragment, XML,
# declarative shadow roots) and serializing names.  Without the variable it checks that none of that is there.
# Last line: browser-custom-element-scoped-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-element-scoped-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-custom-element-scoped}
name=browser-custom-element-scoped-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/on.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scoped custom element registries</title>
<body>
<script>
var log = [];
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
function thrown(run) { try { run(); return 'none'; } catch (e) { return e.name; } }
function taken() { var all = log.join(' '); log = []; return all; }
function made(tag) { return class extends HTMLElement { constructor() { super(); log.push(tag); } }; }

// Making one.
var r = new CustomElementRegistry();
check('make', String(r instanceof CustomElementRegistry && r !== window.customElements), 'true');
check('make-call', thrown(function () { CustomElementRegistry(); }), 'TypeError');
class Sub extends CustomElementRegistry { }
check('make-subclass', String(new Sub() instanceof Sub), 'true');

// The registry of the documents.
check('document', String(document.customElementRegistry === customElements), 'true');
check('document-none', String(document.implementation.createHTMLDocument('').customElementRegistry), 'null');
check('document-parsed', String(new DOMParser().parseFromString('<p></p>', 'text/html').documentElement.customElementRegistry), 'null');
var frame = document.body.appendChild(document.createElement('iframe'));
var frameWindow = frame.contentWindow, frameDocument = frame.contentDocument;
check('frame', String(frameDocument.customElementRegistry === frameWindow.customElements), 'true');
var other = frameWindow.customElements;
frame.remove();
check('frame-detached', String(frameDocument.customElementRegistry === other), 'true');
frame = document.body.appendChild(document.createElement('iframe'));
var box = document.body.appendChild(document.createElement('div'));
check('element', String(box.customElementRegistry === customElements), 'true');
box.customElementRegistry = r;
check('readonly', String(box.customElementRegistry === customElements), 'true');

// define() of a scoped registry.
check('extends', thrown(function () { r.define('x-ext', class extends HTMLElement {}, { extends: 'div' }); }), 'NotSupportedError');
check('extends-undefined', thrown(function () { r.define('x-ext', class extends HTMLElement {}, { extends: undefined }); }), 'none');
var inner = [];
var nest = class extends HTMLElement {
	static get observedAttributes() {
		inner.push(thrown(function () { nestRegistry.define('x-inner', class extends HTMLElement {}); }));
		inner.push(thrown(function () { new CustomElementRegistry().define('x-inner', class extends HTMLElement {}); }));
		return [];
	}
	attributeChangedCallback() { }
};
var nestRegistry = new CustomElementRegistry();
nestRegistry.define('x-nest', nest);
check('during-define', inner.join(' '), 'NotSupportedError none');
var failing = class extends HTMLElement { static get disabledFeatures() { throw new RangeError('no'); } };
check('define-throws', thrown(function () { nestRegistry.define('x-fail', failing); }), 'RangeError');
check('define-after-throw', thrown(function () { nestRegistry.define('x-fail', class extends HTMLElement {}); }), 'none');

// One class in two registries, once in each.
var Shared = made('shared'), one = new CustomElementRegistry(), two = new CustomElementRegistry();
check('two-registries', thrown(function () { one.define('x-shared', Shared); two.define('x-shared-too', Shared); }), 'none');
check('twice', thrown(function () { one.define('x-again', Shared); }), 'NotSupportedError');
check('lookup', String(one.get('x-shared') === Shared && one.getName(Shared) === 'x-shared' && two.getName(Shared) === 'x-shared-too' && customElements.getName(Shared) === null), 'true');
taken();
check('new-scoped-only', thrown(function () { new Shared(); }), 'TypeError');
var whenOne = false, whenGlobal = false;
one.whenDefined('x-when').then(function () { whenOne = true; });
customElements.whenDefined('x-when').then(function () { whenGlobal = true; });
one.define('x-when', class extends HTMLElement {});

// createElement() with a registry.
var Card = made('card');
var cards = new CustomElementRegistry();
cards.define('x-card', Card);
var card = document.createElement('x-card', { customElementRegistry: cards });
check('create', taken() + ' ' + (card instanceof Card) + ' ' + (card.customElementRegistry === cards), 'card true true');
var cardNS = document.createElementNS('http://www.w3.org/1999/xhtml', 'x-card', { customElementRegistry: cards });
check('create-ns', taken() + ' ' + (cardNS instanceof Card), 'card true');
var later = document.createElement('x-later', { customElementRegistry: cards });
check('create-undefined', later.constructor.name + ' ' + (later.customElementRegistry === cards), 'HTMLElement true');
var plain = document.createElement('div', { customElementRegistry: cards });
check('create-builtin', String(plain.customElementRegistry === cards), 'true');
var nothing = document.createElement('x-card', { customElementRegistry: null });
check('create-null', String(nothing.customElementRegistry) + ' ' + taken(), 'null ');
check('create-default', String(document.createElement('x-card') instanceof Card), 'false');
check('other-document', thrown(function () { document.createElement('div', { customElementRegistry: frame.contentWindow.customElements }); }), 'NotSupportedError');
check('other-document-ns', thrown(function () { document.createElementNS('x', 'div', { customElementRegistry: frame.contentWindow.customElements }); }), 'NotSupportedError');
check('other-shadow', thrown(function () { document.createElement('div').attachShadow({ mode: 'open', customElementRegistry: frame.contentWindow.customElements }); }), 'NotSupportedError');
check('is-and-registry', thrown(function () { document.createElement('div', { is: 'x-card', customElementRegistry: cards }); }), 'NotSupportedError');
var bad = new CustomElementRegistry();
bad.define('x-throws', class extends HTMLElement { constructor() { super(); throw new Error('no'); } });
bad.define('x-wrong', class extends HTMLElement { constructor() { super(); return document.createElement('div'); } });
var threw = document.createElement('x-throws', { customElementRegistry: bad });
var wrong = document.createElement('x-wrong', { customElementRegistry: bad });
check('failed-keeps', threw.constructor.name + ' ' + (threw.customElementRegistry === bad) + ' ' + wrong.localName + ' ' + (wrong.customElementRegistry === bad), 'HTMLUnknownElement true x-wrong true');

// define() upgrades only the connected elements that have the registry.
var reg = new CustomElementRegistry(), Up = made('up');
var connected = document.body.appendChild(document.createElement('x-up', { customElementRegistry: reg }));
var away = document.createElement('x-up', { customElementRegistry: reg });
var global = document.body.appendChild(document.createElement('x-up'));
var none = document.body.appendChild(document.createElement('x-up', { customElementRegistry: null }));
taken();
reg.define('x-up', Up);
check('define-upgrade', taken() + ' ' + (connected instanceof Up) + (away instanceof Up) + (global instanceof Up) + (none instanceof Up), 'up truefalsefalsefalse');
document.body.appendChild(away);
check('insert-upgrade', taken() + ' ' + (away instanceof Up), 'up true');
var root = document.createElement('div'), loose = root.appendChild(document.createElement('x-up', { customElementRegistry: reg }));
reg.upgrade(root);
check('upgrade', taken() + ' ' + (loose instanceof Up), 'up true');
var Global = made('global-up');
customElements.define('x-up', Global);
check('global-define', taken() + ' ' + (global instanceof Global) + (none instanceof Global), 'global-up truefalse');
var lazy = new CustomElementRegistry(), again = document.createElement('x-up', { customElementRegistry: lazy }), held = document.createElement('div');
held.appendChild(again);
lazy.define('x-up', Up);
customElements.upgrade(held);
check('global-upgrade-other', taken() + ' ' + (again instanceof Up), ' false');
lazy.upgrade(held);
check('scoped-upgrade-own', taken() + ' ' + (again instanceof Up), 'up true');

// A constructor that makes elements of another registry of the same class, before and after super().
var first = new CustomElementRegistry(), second = new CustomElementRegistry(), inside = [];
class Twice extends HTMLElement {
	constructor(leaf) {
		if (!leaf && !Twice.nested) {
			Twice.nested = true;
			inside.push(document.createElement('x-second', { customElementRegistry: second }));
		}
		super();
		log.push('twice');
	}
}
first.define('x-first', Twice);
second.define('x-second', Twice);
var outer = document.createElement('x-first', { customElementRegistry: first });
check('reentry', taken() + ' ' + outer.localName + ' ' + inside[0].localName + ' ' + (outer instanceof Twice) + (inside[0] instanceof Twice), 'twice twice x-first x-second truetrue');
check('reentry-registries', String(outer.customElementRegistry === first && inside[0].customElementRegistry === second), 'true');
// A class of both the global registry and a scoped one: each construction has the registry that makes it, at every depth.
var deep = new CustomElementRegistry(), layers = [];
class Both extends HTMLElement {
	constructor() {
		var step = Both.step++;
		if (step === 0) layers.push(document.createElement('x-scoped-both', { customElementRegistry: deep }));
		if (step === 1) layers.push(document.createElement('x-global-both'));
		super();
	}
}
Both.step = 0;
customElements.define('x-global-both', Both);
deep.define('x-scoped-both', Both);
var upper = document.createElement('x-global-both');
function seen(e) { return e.localName + ':' + (e instanceof Both) + ':' + (e.customElementRegistry === deep ? 'scoped' : e.customElementRegistry === customElements ? 'global' : 'other'); }
check('reentry-global', seen(upper) + ' ' + seen(layers[1]) + ' ' + seen(layers[0]), 'x-global-both:true:global x-scoped-both:true:scoped x-global-both:true:global');
var selves = new CustomElementRegistry(), early = [];
class Early extends HTMLElement {
	constructor() {
		if (!Early.nested) {
			Early.nested = true;
			early.push(thrown(function () { new Early(); }));
		}
		super();
	}
}
selves.define('x-early', Early);
var self = document.createElement('x-early', { customElementRegistry: selves });
check('new-inside', early.join(' ') + ' ' + self.constructor.name + ' ' + (self.customElementRegistry === selves), 'none HTMLUnknownElement true');

// attachShadow().
var host = document.createElement('x-card', { customElementRegistry: cards });
document.body.appendChild(host);
taken();
var plainRoot = document.createElement('div').attachShadow({ mode: 'open' });
var shadowHost = document.body.appendChild(document.createElement('div', { customElementRegistry: cards }));
var shadow = shadowHost.attachShadow({ mode: 'open' });
check('shadow-document', String(shadow.customElementRegistry === customElements && plainRoot.customElementRegistry === customElements), 'true');
var scopedShadow = document.body.appendChild(document.createElement('div')).attachShadow({ mode: 'open', customElementRegistry: cards });
check('shadow-option', String(scopedShadow.customElementRegistry === cards), 'true');
var nullShadow = document.body.appendChild(document.createElement('div')).attachShadow({ mode: 'open', customElementRegistry: null });
check('shadow-null', String(nullShadow.customElementRegistry), 'null');

// A registry held only by the nodes lives through collections.
var keptElement = (function () { var k = new CustomElementRegistry(); k.define('x-kept', class extends HTMLElement {}); return document.createElement('x-kept', { customElementRegistry: k }); })();
var keptShadow = (function () { var k = new CustomElementRegistry(); k.define('x-kept', class extends HTMLElement {}); return document.createElement('div').attachShadow({ mode: 'open', customElementRegistry: k }); })();
var keptHost = keptShadow.host;
for (var i = 0; i < 100000; i++) { var garbage = { a: [i, 'x' + i], b: new Map() }; }
check('kept-element', String(keptElement.customElementRegistry.getName(keptElement.constructor)), 'x-kept');
check('kept-shadow', String(keptShadow.customElementRegistry.get('x-kept') !== undefined), 'true');

setTimeout(function () {
	check('when', whenOne + ' ' + whenGlobal, 'true false');
	console.log('DONE');
}, 50);
</script>
<div id=declared><template shadowrootmode=open><p></p></template></div>
<script>
var declaredHost = document.getElementById('declared');
var adopted = declaredHost.attachShadow({ mode: 'open', customElementRegistry: new CustomElementRegistry() });
check('shadow-declared', String(adopted.customElementRegistry === customElements), 'true');
</script>
</body>
HTML

cat > "$work/tree.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scoped registries across documents</title>
<body>
<template id=parts><x-late><x-late></x-late></x-late></template>
<iframe id=frame></iframe>
<script>
var log = [];
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
function thrown(run) { try { run(); return 'none'; } catch (e) { return e.name; } }
function taken() { var all = log.join(' '); log = []; return all; }
var frameDocument = document.getElementById('frame').contentDocument;
var frameRegistry = document.getElementById('frame').contentWindow.customElements;
var windowless = document.implementation.createHTMLDocument('w');
function of(e) {
	var r = e.customElementRegistry;
	return r === null ? 'null' : r === customElements ? 'global' : r === frameRegistry ? 'frame' : r === scoped ? 'scoped' : r === other ? 'other' : 'unknown';
}
class Late extends HTMLElement { constructor() { super(); log.push('late:' + this.id); } }
var scoped = new CustomElementRegistry(), other = new CustomElementRegistry();
scoped.define('x-late', Late);
customElements.define('x-global', class extends HTMLElement {});

// initialize().
var bare = document.createElement('div', { customElementRegistry: null });
var inner = bare.appendChild(document.createElement('x-late', { customElementRegistry: null }));
var kept = bare.appendChild(document.createElement('x-late', { customElementRegistry: other }));
var shut = inner.parentNode.appendChild(document.createElement('div', { customElementRegistry: null })).attachShadow({ mode: 'closed' });
var hidden = shut.appendChild(document.createElement('p', { customElementRegistry: null }));
inner.id = 'i';
taken();
scoped.initialize(bare);
check('initialize', of(bare) + ' ' + of(inner) + ' ' + of(kept) + ' ' + of(hidden) + ' ' + (inner instanceof Late) + ' ' + taken(), 'scoped scoped other null true late:i');
var plain = document.createElement('x-global', { customElementRegistry: null });
customElements.initialize(plain);
check('initialize-global', of(plain) + ' ' + (plain instanceof customElements.get('x-global')), 'global true');
check('initialize-elsewhere', thrown(function () { customElements.initialize(windowless.body); }) + ' ' + thrown(function () { customElements.initialize(windowless); }), 'NotSupportedError NotSupportedError');
var fresh = document.implementation.createHTMLDocument('f');
scoped.initialize(fresh);
check('initialize-document', of(fresh) + ' ' + of(fresh.body) + ' ' + of(fresh.createElement('p')), 'scoped scoped scoped');

// Adoption.
var a = document.createElement('p', { customElementRegistry: scoped });
windowless.adoptNode(a);
var scopedAway = of(a);
frameDocument.adoptNode(a);
check('adopt-scoped', scopedAway + ' ' + of(a), 'scoped scoped');
var g = document.createElement('p');
windowless.adoptNode(g);
var away = of(g);
frameDocument.adoptNode(g);
var inFrame = of(g);
document.adoptNode(g);
check('adopt-global', away + ' ' + inFrame + ' ' + of(g), 'null frame global');
var nul = document.createElement('p', { customElementRegistry: null });
frameDocument.adoptNode(nul);
check('adopt-null-top', of(nul), 'frame');
var under = document.createElement('div'), child = under.appendChild(document.createElement('p', { customElementRegistry: null }));
var underScoped = document.createElement('div', { customElementRegistry: scoped }), held = underScoped.appendChild(document.createElement('p', { customElementRegistry: null }));
frameDocument.adoptNode(under);
frameDocument.adoptNode(underScoped);
check('adopt-null-child', of(child) + ' ' + of(held), 'frame null');

// cloneNode() and importNode().
var source = document.createElement('x-late', { customElementRegistry: scoped });
source.id = 's';
taken();
var copy = source.cloneNode(true);
check('clone-scoped', of(copy) + ' ' + taken() + ' ' + (copy instanceof Late), 'scoped late:s true');
var nothing = document.createElement('p', { customElementRegistry: null }).cloneNode();
check('clone-null', of(nothing) + ' ' + of(document.createElement('p').cloneNode()), 'null global');
var stamped = document.importNode(document.getElementById('parts').content, { customElementRegistry: scoped });
check('import-option', of(stamped.firstChild) + ' ' + of(stamped.firstChild.firstChild) + ' ' + (stamped.firstChild.firstChild instanceof Late), 'scoped scoped true');
var plainStamp = document.importNode(document.getElementById('parts').content, true);
check('import-document', of(plainStamp.firstChild) + ' ' + (plainStamp.firstChild instanceof Late), 'global false');
check('import-scoped-source', of(document.importNode(source, true)) + ' ' + of(windowless.importNode(source)), 'scoped scoped');
check('import-global-source', of(windowless.importNode(document.createElement('p'))) + ' ' + of(fresh.importNode(document.createElement('p'))) + ' ' + of(frameDocument.importNode(document.createElement('p'))), 'null null frame');
var tree = document.createElement('div');
tree.appendChild(document.createElement('p'));
check('import-options', document.importNode(tree, {}).childNodes.length + ' ' + document.importNode(tree, { selfOnly: true }).childNodes.length + ' ' + document.importNode(tree).childNodes.length, '1 0 0');
check('import-refused', thrown(function () { document.importNode(tree, { customElementRegistry: null }); }) + ' ' + thrown(function () { frameDocument.importNode(tree, { customElementRegistry: customElements }); }), 'TypeError NotSupportedError');

// A scoped define() upgrades in the documents its nodes were connected in, in the order they came.
var ordered = new CustomElementRegistry();
function waiting(id) { var e = document.createElement('x-order', { customElementRegistry: ordered }); e.id = id; return e; }
var first = document.body.appendChild(waiting('here'));
var moved = document.body.appendChild(waiting('moved'));
frameDocument.body.appendChild(moved);
var straight = waiting('straight');
frameDocument.body.appendChild(straight);
document.body.appendChild(waiting('later'));
taken();
ordered.define('x-order', class extends HTMLElement { constructor() { super(); log.push(this.id); } });
check('define-order', taken(), 'here later moved straight');

// A document that went away is left out.
var gone = new CustomElementRegistry();
(function () {
	var other = document.body.appendChild(document.createElement('iframe'));
	var e = document.body.appendChild(document.createElement('x-gone', { customElementRegistry: gone }));
	other.contentDocument.body.appendChild(e);
	other.remove();
})();
for (var i = 0; i < 100000; i++) { var garbage = { a: [i, 'x' + i], b: new Map() }; }
check('define-after-frame', thrown(function () { gone.define('x-gone', class extends HTMLElement {}); }), 'none');
console.log('DONE');
</script>
</body>
HTML

cat > "$work/parse.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scoped registries and parsing</title>
<body>
<script>
var log = [];
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
var scoped = new CustomElementRegistry();
function of(e) {
	var r = e.customElementRegistry;
	return r === null ? 'null' : r === customElements ? 'global' : r === scoped ? 'scoped' : 'unknown';
}
class Parsed extends HTMLElement { constructor() { super(); log.push('parsed:' + this.id + ':' + of(this)); } }
class Global extends HTMLElement { constructor() { super(); log.push('global:' + this.id); } }
scoped.define('x-p', Parsed);
customElements.define('x-g', Global);
function shadowOf(registry) {
	var host = document.body.appendChild(document.createElement('div'));
	return host.attachShadow({ mode: 'open', customElementRegistry: registry });
}
</script>
<div customelementregistry id=nulled><x-g id=a></x-g><b></b></div>
<div customelementregistry id=later><script>scoped.initialize(document.getElementById('later'));</script><x-p id=b></x-p></div>
<div id=plain><template shadowrootmode=open shadowrootcustomelementregistry><x-g id=c></x-g></template></div>
<div customelementregistry id=outer><template shadowrootmode=open><p></p></template></div>
<script>
var nulled = document.getElementById('nulled');
check('page-attribute', of(nulled) + ' ' + of(nulled.firstElementChild) + ' ' + of(nulled.lastElementChild), 'null null null');
// Built as it is read, before its attributes are put on.
check('page-scoped-parent', log.join(' '), 'parsed::scoped');
var later = document.getElementById('later');
check('page-initialized', of(later) + ' ' + of(later.lastElementChild), 'scoped scoped');
var plain = document.getElementById('plain').shadowRoot;
check('declarative-named', of(plain) + ' ' + of(plain.firstElementChild), 'null null');
var outer = document.getElementById('outer').shadowRoot;
check('declarative-unnamed', of(outer) + ' ' + of(outer.firstElementChild), 'global global');
log = [];
customElements.define('x-late', class extends HTMLElement { constructor() { super(); log.push('late'); } });
document.body.appendChild(nulled);
check('null-not-upgraded', log.join(' '), '');
var moved = document.body.appendChild(nulled.firstElementChild);
check('attribute-kept', of(moved), 'null');
var set = document.body.appendChild(document.createElement('div'));
set.setAttribute('customelementregistry', '');
check('attribute-later', of(set), 'global');

// innerHTML of a scoped shadow root: elements of every namespace, those the parser implies, and template contents.
var shadow = shadowOf(scoped);
shadow.innerHTML = '<x-p id=d></x-p><svg><circle></circle></svg><table><tr><td></td></tr></table><template><i></i></template>';
check('inner-html', of(shadow.firstElementChild) + ' ' + of(shadow.querySelector('circle')) + ' ' + of(shadow.querySelector('tbody')), 'scoped scoped scoped');
var template = shadow.querySelector('template');
check('inner-template', of(template) + ' ' + of(template.content.firstElementChild), 'scoped null');
shadow.innerHTML = '<table><x-p id=e></x-p></table>';
check('foster', of(shadow.firstElementChild), 'scoped');
shadow.innerHTML = '<p><b id=f></p><span></span>';
check('formatting-copy', of(shadow.lastElementChild) + ' ' + of(shadow.lastElementChild.previousElementSibling), 'scoped scoped');
shadow.innerHTML = '<b customelementregistry><p>x</b></p>';
var bold = shadow.querySelectorAll('b');
check('agency-copy', bold.length + ' ' + of(bold[0]) + ' ' + of(bold[1]), '2 null null');
shadow.innerHTML = '<div customelementregistry><span></span></div>';
check('inner-attribute', of(shadow.firstElementChild) + ' ' + of(shadow.firstElementChild.firstElementChild), 'null null');

// The other calls, by the place the nodes go.
var box = document.body.appendChild(document.createElement('div', { customElementRegistry: scoped }));
box.innerHTML = '<i></i>';
check('element-inner', of(box.firstElementChild), 'scoped');
box.insertAdjacentHTML('beforeend', '<u></u>');
check('adjacent-inside', of(box.lastElementChild), 'scoped');
box.firstElementChild.insertAdjacentHTML('beforebegin', '<s></s>');
check('adjacent-before', of(box.firstElementChild), 'scoped');
box.firstElementChild.outerHTML = '<em></em>';
check('outer-html', of(box.firstElementChild), 'scoped');
box.insertAdjacentHTML('beforebegin', '<q></q>');
check('adjacent-outside', of(box.previousElementSibling), 'global');
box.setHTMLUnsafe('<div><template shadowrootmode=open><i></i></template></div>');
check('set-unsafe', of(box.firstElementChild) + ' ' + of(box.firstElementChild.shadowRoot), 'scoped global');
var range = document.createRange();
range.selectNodeContents(box);
check('contextual', of(range.createContextualFragment('<i></i>').firstElementChild), 'scoped');
var held = document.createElement('template', { customElementRegistry: scoped });
range.selectNodeContents(held);
check('contextual-template', of(range.createContextualFragment('<i></i>').firstElementChild), 'null');
held.innerHTML = '<i></i>';
document.body.appendChild(held.content.firstElementChild);
check('template-inner', of(document.body.lastElementChild), 'global');

// XML: an XHTML document's elements and fragments.
var xml = new DOMParser().parseFromString('<html xmlns="http://www.w3.org/1999/xhtml"><body><div customelementregistry=""><span/></div></body></html>', 'application/xhtml+xml');
var div = xml.querySelector('div');
check('xhtml-attribute', of(div) + ' ' + of(div.firstElementChild), 'null null');
scoped.initialize(xml);
xml.body.innerHTML = '<p><i/></p>';
check('xml-fragment', of(xml.body.firstElementChild) + ' ' + of(xml.body.firstElementChild.firstElementChild), 'scoped scoped');
var made = xml.createElement('section');
var root = made.attachShadow({ mode: 'open' });
check('scoped-document', of(made) + ' ' + of(root), 'scoped scoped');

// The template's attribute, and what serializing a shadow root names.
var named = document.createElement('template');
named.shadowRootCustomElementRegistry = 'x';
check('reflected', named.getAttribute('shadowrootcustomelementregistry') + ' ' + named.shadowRootCustomElementRegistry, 'x x');
var writer = document.body.appendChild(document.createElement('div'));
writer.attachShadow({ mode: 'open', serializable: true, customElementRegistry: scoped });
check('serialized-scoped', writer.getHTML({ serializableShadowRoots: true }), '<template shadowrootmode="open" shadowrootserializable="" shadowrootcustomelementregistry=""></template>');
var usual = document.body.appendChild(document.createElement('div'));
usual.attachShadow({ mode: 'open', serializable: true });
check('serialized-global', usual.getHTML({ serializableShadowRoots: true }), '<template shadowrootmode="open" shadowrootserializable=""></template>');

// A frame's scoped shadow tree, connected before the definition: the later define() upgrades it in the order connected.
var fresh = new CustomElementRegistry();
var frame = document.body.appendChild(document.createElement('iframe'));
var other = frame.contentDocument;
var far = other.createElement('div');
var farShadow = far.attachShadow({ mode: 'open', customElementRegistry: fresh });
other.body.appendChild(far);
farShadow.innerHTML = '<x-far id=g></x-far>';
var near = shadowOf(fresh);
near.innerHTML = '<x-far id=h></x-far>';
log = [];
fresh.define('x-far', class extends HTMLElement { constructor() { super(); log.push(this.id); } });
check('frame-order', log.join(' '), 'g h');
console.log('DONE');
</script>
</body>
HTML

cat > "$work/off.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>no scoped custom element registries</title>
<body>
<script>
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
function thrown(run) { try { run(); return 'none'; } catch (e) { return e.name; } }
check('constructor', thrown(function () { new CustomElementRegistry(); }), 'TypeError');
check('document', String('customElementRegistry' in document), 'false');
check('element', String('customElementRegistry' in document.body), 'false');
check('shadow', String('customElementRegistry' in document.createElement('div').attachShadow({ mode: 'open' })), 'false');
var built = 0;
customElements.define('a-b', class extends HTMLElement { constructor() { super(); built++; } });
var made = document.createElement('a-b', { customElementRegistry: null });
check('null-option', built + ' ' + (made instanceof customElements.get('a-b')), '1 true');
check('initialize', String('initialize' in customElements), 'false');
var tree = document.createElement('div');
tree.appendChild(document.createElement('p'));
check('import-object', String(document.importNode(tree, {}).childNodes.length), '1');
console.log('DONE');
</script>
</body>
HTML

run() {
	label=$1
	page=$2
	expected=$3
	shift 3
	log=$work/$label.out
	env "$@" timeout 180 "$browser" --run --settle-ms=2000 --width=800 --height=600 "$work/$page" > "$log" 2> "$work/$label.err"
	status=$?
	grep '^FAIL' "$log"
	passed=$(grep -c '^PASS' "$log")
	if [ "$status" -ne 0 ] || [ "$passed" -ne "$expected" ] || grep -q '^FAIL' "$log" || ! grep -q '^DONE' "$log"; then
		echo "$label: exit $status, $passed of $expected passed"
		failed=1
	fi
}

run on on.html 47 BROWSER_SCOPED_REGISTRY=1
run on-collected on.html 47 BROWSER_SCOPED_REGISTRY=1 VM_GC_MOVE=64 VM_GC_BODIES=1
run tree tree.html 18 BROWSER_SCOPED_REGISTRY=1
run tree-collected tree.html 18 BROWSER_SCOPED_REGISTRY=1 VM_GC_MOVE=64 VM_GC_BODIES=1
run parse parse.html 30 BROWSER_SCOPED_REGISTRY=1
run parse-collected parse.html 30 BROWSER_SCOPED_REGISTRY=1 VM_GC_MOVE=64 VM_GC_BODIES=1
run off off.html 7 -u BROWSER_SCOPED_REGISTRY

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
