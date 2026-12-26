#!/bin/sh
# Checks native AbortSignal brand checking (isSignal) in NavigateEvent,
# ReadableStream.prototype.pipeTo, and Request constructor: cross-realm
# AbortSignal succeeds, Object.create(AbortSignal.prototype) and {} throw
# TypeError, pipeTo rejects signal:null with TypeError, Request accepts
# signal:null/undefined, and overwriting window.AbortSignal does not break it.
# Last line: browser-abort-signal-brand-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-abort-signal-brand-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-abort-signal-brand}
name=browser-abort-signal-brand-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>AbortSignal brand checks</title>
<iframe id="f" srcdoc=""></iframe>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

function makeRS() {
	return new ReadableStream({ start: function (c) { c.close(); } });
}
function makeWS() {
	return new WritableStream({});
}

window.addEventListener('load', function () {
	var origAbortSignal = window.AbortSignal;
	var origAbortController = window.AbortController;
	var crossSignal = document.getElementById('f').contentWindow.AbortSignal.abort('x');
	var crossLiveSignal = new (document.getElementById('f').contentWindow.AbortController)().signal;
	var ownLiveSignal = new origAbortController().signal;
	var fakeSignal = Object.create(origAbortSignal.prototype);

	// Capture a genuine NavigationDestination via a hash navigation.
	var dest = null;
	if (window.navigation) {
		window.navigation.addEventListener('navigate', function (ev) {
			dest = ev.destination;
			ev.preventDefault();
		}, { once: true });
		location.hash = '#nav-test';
	}

	// Overwrite window.AbortSignal and window.AbortController to ensure page tampering does not break checks.
	window.AbortSignal = function FakeAS() {};
	window.AbortController = function FakeAC() { throw new Error('tampered AC'); };

	var tests = [];

	// 1. NavigateEvent
	if (dest !== null && typeof NavigateEvent === 'function') {
		var ok1 = false;
		try {
			var ne1 = new NavigateEvent('navigate', { destination: dest, signal: crossLiveSignal });
			ok1 = ne1.signal === crossLiveSignal;
		} catch (e) {}
		check('nav-cross-realm', ok1, 'failed for cross-realm signal');

		var ok2 = false;
		try {
			var ne2 = new NavigateEvent('navigate', { destination: dest, signal: ownLiveSignal });
			ok2 = ne2.signal === ownLiveSignal;
		} catch (e) {}
		check('nav-own-after-tamper', ok2, 'failed after window.AbortSignal tamper');

		var err3 = null;
		try { new NavigateEvent('navigate', { destination: dest, signal: fakeSignal }); } catch (e) { err3 = e; }
		check('nav-reject-fake', err3 instanceof TypeError, 'got ' + err3);
	} else {
		check('nav-available', false, 'NavigationDestination unavailable');
	}

	// 2. Request constructor
	var rq1 = false;
	try {
		var r1 = new Request('http://example.com/', { signal: crossLiveSignal });
		rq1 = r1.signal !== crossLiveSignal && r1.signal instanceof origAbortSignal && !r1.signal.aborted;
	} catch (e) {}
	check('request-cross-realm', rq1, 'failed for cross-realm signal');

	var rq2 = false;
	try {
		var r2 = new Request('http://example.com/', { signal: ownLiveSignal });
		rq2 = r2.signal !== ownLiveSignal && r2.signal instanceof origAbortSignal && !r2.signal.aborted;
	} catch (e) {}
	check('request-own-after-tamper', rq2, 'failed after tamper');

	var rqNull = false;
	try {
		var rNull = new Request('http://example.com/', { signal: null });
		rqNull = rNull.signal !== null && rNull.signal !== undefined;
	} catch (e) { rqNull = false; }
	check('request-signal-null', rqNull, 'signal:null threw or gave invalid signal');

	var rqUndef = false;
	try {
		var rUndef = new Request('http://example.com/', { signal: undefined });
		rqUndef = rUndef.signal !== null && rUndef.signal !== undefined;
	} catch (e) { rqUndef = false; }
	check('request-signal-undefined', rqUndef, 'signal:undefined threw or gave invalid signal');

	var rqObjErr = null;
	try { new Request('http://example.com/', { signal: {} }); } catch (e) { rqObjErr = e; }
	check('request-reject-object', rqObjErr instanceof TypeError, 'got ' + rqObjErr);

	var rqFakeErr = null;
	try { new Request('http://example.com/', { signal: fakeSignal }); } catch (e) { rqFakeErr = e; }
	check('request-reject-fake', rqFakeErr instanceof TypeError, 'got ' + rqFakeErr);

	// 3. ReadableStream.prototype.pipeTo
	tests.push(
		makeRS().pipeTo(makeWS(), { signal: crossLiveSignal }).then(
			function () { check('pipeTo-cross-realm', true, ''); },
			function (e) { check('pipeTo-cross-realm', false, 'rejected: ' + e); }
		)
	);
	tests.push(
		makeRS().pipeTo(makeWS(), { signal: ownLiveSignal }).then(
			function () { check('pipeTo-own-after-tamper', true, ''); },
			function (e) { check('pipeTo-own-after-tamper', false, 'rejected: ' + e); }
		)
	);
	tests.push(
		makeRS().pipeTo(makeWS(), { signal: fakeSignal }).then(
			function () { check('pipeTo-reject-fake', false, 'unexpectedly resolved'); },
			function (e) { check('pipeTo-reject-fake', e instanceof TypeError, 'got ' + e); }
		)
	);
	tests.push(
		makeRS().pipeTo(makeWS(), { signal: null }).then(
			function () { check('pipeTo-reject-null', false, 'unexpectedly resolved'); },
			function (e) { check('pipeTo-reject-null', e instanceof TypeError, 'got ' + e); }
		)
	);

	Promise.all(tests).then(function () {
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	});
});
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
