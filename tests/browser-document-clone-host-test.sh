#!/bin/sh
# Checks on the Linux host cloneNode() of a Document: the shallow and the deep copy of an HTML, a quirks mode,
# an XML and a new Document(), their URL, base URL, encoding, content type and mode, the doctype and the clonable
# shadow roots of a deep copy, the custom element registry of the copy, a script that does not run again, and
# adoptedCallback when an element moves into the copy.
# Last line: browser-document-clone-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-document-clone-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-document-clone}
name=browser-document-clone-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>cloning a document</title>
<body>
<div id=host></div>
<script>
window.runs = (window.runs || 0) + 1;
function check(label, got, expected) {
	console.log((got === expected ? 'PASS ' : 'FAIL ') + label + (got === expected ? '' : ': expected ' + expected + ', got ' + got));
}
function thrown(run) { try { run(); return 'none'; } catch (e) { return e.name; } }
function proto(node) { return Object.getPrototypeOf(node); }

// The window's document, shallow.
var copy = document.cloneNode(false);
check('shallow-new', String(copy !== document), 'true');
check('shallow-children', String(copy.childNodes.length), '0');
check('shallow-kind', String(proto(copy) === HTMLDocument.prototype), 'true');
check('shallow-url', copy.URL, document.URL);
check('shallow-document-uri', copy.documentURI, document.URL);
check('shallow-base', copy.baseURI, document.baseURI);
check('shallow-charset', copy.characterSet, 'UTF-8');
check('shallow-type', copy.contentType, 'text/html');
check('shallow-mode', copy.compatMode, 'CSS1Compat');
check('shallow-view', String(copy.defaultView), 'null');
check('shallow-registry', String(copy.customElementRegistry), 'null');
check('shallow-implementation', String(copy.implementation.createHTMLDocument('').body !== null), 'true');
check('shallow-no-argument', String(document.cloneNode().childNodes.length), '0');

// A parsed document, deep.
var parsed = new DOMParser().parseFromString('<!DOCTYPE html><!--c--><html><head><title>t</title></head><body><p class=a>x<script>window.runs++;</' + 'script></p></body></html>', 'text/html');
var deep = parsed.cloneNode(true);
check('deep-count', String(deep.childNodes.length), String(parsed.childNodes.length));
check('deep-doctype', deep.doctype.name, 'html');
check('deep-doctype-own', String(deep.doctype !== parsed.doctype), 'true');
check('deep-markup', deep.documentElement.outerHTML, parsed.documentElement.outerHTML);
check('deep-owner', String(deep.querySelector('p').ownerDocument === deep), 'true');
check('deep-title', deep.title, 't');
check('deep-shallow-source', String(parsed.querySelector('p').ownerDocument === parsed), 'true');

// A script of the copy does not run, the window's own ones among them.
var whole = document.cloneNode(true);
check('script-not-run', String(window.runs), '1');
check('whole-host', String(whole.getElementById('host') !== null && whole.getElementById('host') !== document.getElementById('host')), 'true');

// Quirks mode goes with the copy.
var quirks = new DOMParser().parseFromString('<p>x</p>', 'text/html');
check('quirks-source', quirks.compatMode, 'BackCompat');
check('quirks', quirks.cloneNode(false).compatMode, 'BackCompat');

// XML documents stay XML documents; a new Document() stays a Document.
var xml = document.implementation.createDocument('urn:x', 'root', null);
var xmlCopy = xml.cloneNode(true);
check('xml-kind', String(proto(xmlCopy) === XMLDocument.prototype), 'true');
check('xml-type', xmlCopy.contentType, xml.contentType);
check('xml-root', xmlCopy.documentElement.namespaceURI + ' ' + xmlCopy.documentElement.localName, 'urn:x root');
var xhtml = new DOMParser().parseFromString('<html xmlns="http://www.w3.org/1999/xhtml"><body/></html>', 'application/xhtml+xml');
check('xhtml-type', xhtml.cloneNode(false).contentType, 'application/xhtml+xml');
var plain = new Document();
check('plain-kind', String(proto(plain.cloneNode(false)) === Document.prototype), 'true');
check('plain-url', plain.cloneNode(false).URL, plain.URL);

// Clonable shadow roots are copied; the others are not.
var made = document.implementation.createHTMLDocument('');
var open = made.body.appendChild(made.createElement('div'));
open.attachShadow({ mode: 'open', clonable: true }).innerHTML = '<span>s</span>';
var kept = made.body.appendChild(made.createElement('div'));
kept.attachShadow({ mode: 'open' }).innerHTML = '<span>n</span>';
var shadowed = made.cloneNode(true);
var hosts = shadowed.querySelectorAll('div');
check('shadow-clonable', hosts[0].shadowRoot === null ? 'none' : hosts[0].shadowRoot.innerHTML, '<span>s</span>');
check('shadow-not-clonable', String(hosts[1].shadowRoot), 'null');

// A copy of a copy.
check('twice-url', copy.cloneNode(false).URL, document.URL);
check('twice-base', copy.cloneNode(false).baseURI, document.baseURI);

// An about:blank frame keeps the base URL it took from its parent.
var frame = document.body.appendChild(document.createElement('iframe'));
var blank = frame.contentDocument.cloneNode(false);
check('blank-url', blank.URL, 'about:blank');
check('blank-base', blank.baseURI, document.baseURI);
check('blank-base-twice', blank.cloneNode(false).baseURI, document.baseURI);
frame.remove();

// A base element of a deep copy gives its base URL, as in the source.
var based = document.implementation.createHTMLDocument('');
var base = based.head.appendChild(based.createElement('base'));
base.href = 'http://example.test/dir/';
check('base-element', based.cloneNode(true).baseURI, 'http://example.test/dir/');

// The custom element registry: a scoped one goes with the copy, the window's own does not.
var registry = new CustomElementRegistry();
var scoped = document.implementation.createHTMLDocument('');
registry.initialize(scoped);
check('registry-scoped', String(scoped.cloneNode(false).customElementRegistry === registry), 'true');

// Moving an element into the copy adopts it.
var log = [];
customElements.define('x-moved', class extends HTMLElement {
	adoptedCallback(from, to) { log.push(String(from === document) + ' ' + String(to === target)); }
});
var target = document.cloneNode(false);
target.appendChild(target.createElement('html'));
var moved = document.body.appendChild(document.createElement('x-moved'));
target.documentElement.appendChild(moved);
check('adopted', log.join(','), 'true true');
check('adopted-owner', String(moved.ownerDocument === target), 'true');

// A document is still not imported or adopted.
check('import-document', thrown(function () { document.importNode(parsed, true); }), 'NotSupportedError');
check('adopt-document', thrown(function () { document.adoptNode(parsed); }), 'NotSupportedError');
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

run on page.html 43
run on-collected page.html 43 VM_GC_MOVE=64 VM_GC_BODIES=1

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
