#!/bin/sh
# Checks that submitting a form with method="dialog" or a submitter with
# formmethod="dialog" closes the nearest open ancestor dialog with the
# submitter's value, fires submit before a queued close task, ignores
# tampered HTMLDialogElement.prototype.close, and leaves non-dialog,
# closed-dialog, and disconnected forms unchanged.
# Last line: browser-dialog-form-submit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-dialog-form-submit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-dialog-form-submit}
name=browser-dialog-form-submit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>dialog form submit</title>
<dialog id="dg" open>
  <form method="dialog">
    <button id="b1" value="v1">ok</button>
    <button id="b2" formmethod="dialog" value="v2">ok2</button>
    <button id="b_noval">noval</button>
  </form>
</dialog>
<dialog id="dg2">
  <form>
    <input type="submit" formmethod="dialog" id="b3" value="v3">
  </form>
</dialog>
<dialog id="dg_closed">
  <form method="dialog">
    <button id="b_closed" value="closed">closed</button>
  </form>
</dialog>
<form id="f_outside" method="dialog">
  <button id="b_outside" value="out">out</button>
</form>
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

var ev = [];
var dg = document.getElementById('dg');
var dg2 = document.getElementById('dg2');
var dgClosed = document.getElementById('dg_closed');
[dg, dg2, dgClosed].forEach(function (x) {
	['close', 'cancel', 'submit'].forEach(function (n) {
		x.addEventListener(n, function (e) {
			ev.push(n + (e.submitter ? ':' + e.submitter.id : ''));
		});
	});
});

(async function () {
	var closeBeforeMicrotask = null;
	document.getElementById('b1').click();
	check('method-dialog-closed', dg.open === false && dg.returnValue === 'v1', 'open=' + dg.open + ' rv=' + dg.returnValue);
	Promise.resolve().then(function () {
		closeBeforeMicrotask = ev.indexOf('close') >= 0;
	});
	await new Promise(function (r) { setTimeout(r, 50); });
	check('close-after-microtask', closeBeforeMicrotask === false, 'closeBeforeMicrotask=' + closeBeforeMicrotask);

	dg.close();
	dg.showModal();
	document.getElementById('b2').click();
	check('formmethod-button', dg.open === false && dg.returnValue === 'v2', 'open=' + dg.open + ' rv=' + dg.returnValue);

	dg2.showModal();
	document.getElementById('b3').click();
	dg2.close();
	check('formmethod-input', dg2.open === false && dg2.returnValue === 'v3', 'open=' + dg2.open + ' rv=' + dg2.returnValue);
	await new Promise(function (r) { setTimeout(r, 100); });
	check('event-order', ev.join(' ') === 'submit:b1 close submit:b2 submit:b3 close close', 'got ' + ev.join(' '));

	// Submitter without value attribute preserves existing returnValue.
	dg.returnValue = 'keep';
	dg.show();
	document.getElementById('b_noval').click();
	check('no-value-preserves-rv', dg.open === false && dg.returnValue === 'keep', 'open=' + dg.open + ' rv=' + dg.returnValue);

	// Closed dialog does not fire close or update returnValue.
	var closedCount = 0;
	dgClosed.addEventListener('close', function () { closedCount++; });
	document.getElementById('b_closed').click();
	check('closed-dialog-noop', dgClosed.open === false && dgClosed.returnValue === '', 'open=' + dgClosed.open + ' rv=' + dgClosed.returnValue);

	// Form outside any dialog does nothing without throwing.
	var outsideErr = null;
	try { document.getElementById('b_outside').click(); } catch (e) { outsideErr = String(e); }
	check('outside-dialog-noop', outsideErr === null, 'err=' + outsideErr);

	// Disconnected form inside an open dialog does nothing.
	var detDialog = document.createElement('dialog');
	detDialog.setAttribute('open', '');
	var detForm = document.createElement('form');
	detForm.setAttribute('method', 'dialog');
	detDialog.appendChild(detForm);
	detForm.submit();
	check('disconnected-form-noop', detDialog.open === true, 'open=' + detDialog.open);

	// Tampering with HTMLDialogElement.prototype.close must not hijack submission.
	var tamperCalls = 0;
	var origClose = HTMLDialogElement.prototype.close;
	HTMLDialogElement.prototype.close = function () { tamperCalls++; };
	dg.show();
	document.getElementById('b1').click();
	HTMLDialogElement.prototype.close = origClose;
	check('tamper-close-ignored', dg.open === false && dg.returnValue === 'v1' && tamperCalls === 0, 'open=' + dg.open + ' rv=' + dg.returnValue + ' tamperCalls=' + tamperCalls);

	await new Promise(function (r) { setTimeout(r, 50); });
	check('closed-dialog-no-event', closedCount === 0, 'closedCount=' + closedCount);
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
})();
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
