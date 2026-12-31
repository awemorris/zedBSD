#!/bin/sh
# Checks that Element.prototype.attachShadow() and Document.prototype.createElement()
# (and createElementNS()) validate the nullable CustomElementRegistry dictionary
# member: rejecting non-CustomElementRegistry objects and primitives with TypeError,
# accepting null, undefined and the document's own registry, refusing another
# window's global one with NotSupportedError, and keeping legacy string options
# for createElement().
# Last line: browser-custom-element-registry-option-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-element-registry-option-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-custom-element-registry-option}
name=browser-custom-element-registry-option-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>customElementRegistry option validation</title>
<body>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + expected + ', got ' + got);
		failed = 1;
	}
}

function tryShadow(v) {
	var host = document.createElement('div');
	try {
		host.attachShadow({ mode: 'open', customElementRegistry: v });
		return 'ok';
	} catch (e) {
		return e.name + (host.shadowRoot ? ':attached' : '');
	}
}

function tryCreate(v) {
	try {
		document.createElement('div', { customElementRegistry: v });
		return 'ok';
	} catch (e) {
		return e.name;
	}
}

function tryCreateNS(v) {
	try {
		document.createElementNS('http://www.w3.org/1999/xhtml', 'div', { customElementRegistry: v });
		return 'ok';
	} catch (e) {
		return e.name;
	}
}

var fakeProto = Object.create(CustomElementRegistry.prototype);
var iframe = document.createElement('iframe');
document.body.appendChild(iframe);
var otherRegistry = iframe.contentWindow.customElements;

// Invalid values must throw TypeError (and attachShadow must not attach a shadowRoot).
check('shadow-obj', tryShadow({}), 'TypeError');
check('shadow-num', tryShadow(5), 'TypeError');
check('shadow-str', tryShadow('x'), 'TypeError');
check('shadow-fake-proto', tryShadow(fakeProto), 'TypeError');
check('create-obj', tryCreate({}), 'TypeError');
check('create-num', tryCreate(5), 'TypeError');
check('create-str', tryCreate('x'), 'TypeError');
check('create-fake-proto', tryCreate(fakeProto), 'TypeError');
check('createNS-obj', tryCreateNS({}), 'TypeError');

// Valid nullable interface values: null, undefined, own registry.  Another window's global registry is neither a scoped
// one nor the document's own.
check('shadow-null', tryShadow(null), 'ok');
check('shadow-undef', tryShadow(undefined), 'ok');
check('shadow-own-reg', tryShadow(window.customElements), 'ok');
check('shadow-other-reg', tryShadow(otherRegistry), 'NotSupportedError');
check('create-null', tryCreate(null), 'ok');
check('create-undef', tryCreate(undefined), 'ok');
check('create-own-reg', tryCreate(window.customElements), 'ok');
check('create-other-reg', tryCreate(otherRegistry), 'NotSupportedError');
check('createNS-null', tryCreateNS(null), 'ok');

// Legacy string second argument to createElement must still work.
var legacyOk = 'ok';
try {
	var el = document.createElement('div', 'x-legacy');
	if (!el || el.localName !== 'div') legacyOk = 'bad-el';
} catch (e) {
	legacyOk = e.name;
}
check('create-legacy-string', legacyOk, 'ok');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
