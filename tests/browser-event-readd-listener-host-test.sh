#!/bin/sh
# Checks DOM section 2.9 inner invoke: a listener removed and re-added during
# dispatch must not be invoked in that same dispatch, while nested dispatch,
# once listeners, capture vs bubble with the same function, and active on*
# handler replacement behave per DOM / HTML section 8.1.8.1.
# Last line: browser-event-readd-listener-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-readd-listener-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-event-readd-listener}
name=browser-event-readd-listener-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>event re-add listener</title>
<div id="host"><button id="btn">x</button></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label + ' (' + got + ')');
	} else {
		console.log('FAIL ' + label + ': got "' + got + '", want "' + want + '"');
		failed = 1;
	}
}

// 1. Basic: a removes b and re-adds b; c follows. 1st dispatch: "ac", 2nd dispatch: "ac".
(function () {
	var t = new EventTarget();
	var log = '';
	function a() {
		log += 'a';
		t.removeEventListener('x', b);
		t.addEventListener('x', b);
	}
	function b() { log += 'b'; }
	function c() { log += 'c'; }
	t.addEventListener('x', a);
	t.addEventListener('x', b);
	t.addEventListener('x', c);

	t.dispatchEvent(new Event('x'));
	check('basic-first', log, 'ac');
	log = '';
	t.dispatchEvent(new Event('x'));
	check('basic-second', log, 'ac');
})();

// 2. Nested dispatch: a removes & re-adds b, then dispatches inner event.
// Inner dispatch sees newly-added b; outer dispatch must still skip b.
(function () {
	var t = new EventTarget();
	var log = '';
	var depth = 0;
	function a() {
		depth++;
		if (depth === 1) {
			log += 'A1(';
			t.removeEventListener('x', b);
			t.addEventListener('x', b);
			t.dispatchEvent(new Event('x'));
			log += ')';
		} else {
			log += 'A2';
		}
		depth--;
	}
	function b() { log += 'B' + depth; }
	function c() { log += 'C' + depth; }
	t.addEventListener('x', a);
	t.addEventListener('x', b);
	t.addEventListener('x', c);

	t.dispatchEvent(new Event('x'));
	// Inner runs A2, C2, B2 (b was moved to end when re-added); outer skips b and runs C1.
	check('nested-dispatch', log, 'A1(A2C1B1)C0');
})();

// 3. once listener: removed and re-added during dispatch is skipped AND not consumed by once.
(function () {
	var t = new EventTarget();
	var log = '';
	var doReadd = true;
	function a() {
		log += 'a';
		if (doReadd) {
			t.removeEventListener('x', b);
			t.addEventListener('x', b, { once: true });
		}
	}
	function b() { log += 'b'; }
	t.addEventListener('x', a);
	t.addEventListener('x', b, { once: true });

	t.dispatchEvent(new Event('x'));
	check('once-first', log, 'a');
	log = '';
	doReadd = false;
	t.dispatchEvent(new Event('x'));
	check('once-second', log, 'ab');
	log = '';
	t.dispatchEvent(new Event('x'));
	check('once-third', log, 'a');
})();

// 4. Capture vs bubble with the same function: re-adding bubble does not affect capture.
(function () {
	var host = document.getElementById('host');
	var btn = document.getElementById('btn');
	var log = '';
	function shared(e) {
		log += (e.eventPhase === 1 ? 'CAP' : e.eventPhase === 3 ? 'BUB' : 'AT');
	}
	function a() {
		log += 'a';
		host.removeEventListener('z', shared, false);
		host.addEventListener('z', shared, false);
	}
	host.addEventListener('z', shared, true);
	host.addEventListener('z', a, false);
	host.addEventListener('z', shared, false);

	btn.dispatchEvent(new Event('z', { bubbles: true }));
	check('capture-vs-bubble', log, 'CAPa');
})();

// 5. Active on* handler replaced with another function and back keeps its sequence.
(function () {
	var btn = document.getElementById('btn');
	var log = '';
	function h1() { log += 'h1'; }
	function h2() { log += 'h2'; }
	btn.addEventListener('click', function () {
		log += 'a';
		btn.onclick = h2;
		btn.onclick = h1;
	});
	btn.onclick = h1;

	btn.dispatchEvent(new Event('click'));
	check('on-handler-replace', log, 'ah1');
})();

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=200 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
