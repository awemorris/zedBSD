#!/bin/sh
# Checks that a submission the user (a button, Enter in a field) or
# requestSubmit() asks for checks the form's constraints first: an invalid
# control gets invalid, stops the submission before submit and takes the
# focus, unless novalidate or formnovalidate skips the check; form.submit()
# checks nothing.
# Last line: browser-form-submit-validation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-form-submit-validation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-form-submit-validation}
name=browser-form-submit-validation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>form submit validation</title>
<style>#far { margin-top: 2000px; }</style>
<form id="req"><input id="req_text" required><input id="req_two" required><button id="req_go">go</button></form>
<form id="mail"><input id="mail_text" type="email" value="nobody"><input id="mail_go" type="submit"></form>
<form id="nov" novalidate><input required><button id="nov_go">go</button></form>
<form id="fnv"><input required><button id="fnv_go" formnovalidate>skip</button><button id="fnv_check">check</button></form>
<dialog id="dg" open><form id="dgf" method="dialog"><input id="dg_text" required><button id="dg_go" value="v">go</button></form></dialog>
<form id="cancel"><input id="cancel_text" required><button id="cancel_go">go</button></form>
<form id="good"><input required value="x"><input type="email" value="a@example.com"><input type="checkbox" required checked><button id="good_go">go</button></form>
<form id="img"><input required><input id="img_go" type="image" alt="go"></form>
<div id="far"></div>
<form id="low"><input id="low_text" required><button id="low_go">go</button></form>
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
function $(id) { return document.getElementById(id); }
document.addEventListener('submit', function (e) { ev.push('submit:' + e.target.id); e.preventDefault(); });
document.addEventListener('invalid', function (e) { ev.push('invalid:' + e.target.id); }, true);
function take() { var out = ev.join(' '); ev.length = 0; return out; }

// A required empty field stops the button: invalid at each, in order, and the first takes the focus.
$('req_go').click();
var got = take();
check('required-empty', got === 'invalid:req_text invalid:req_two' && document.activeElement === $('req_text'), got + ' active=' + document.activeElement.id);

// requestSubmit() checks the same way.
document.activeElement.blur();
$('req').requestSubmit();
got = take();
check('request-submit', got === 'invalid:req_text invalid:req_two', got);

// A wrong email address.
$('mail_go').click();
got = take();
check('email-mismatch', got === 'invalid:mail_text' && $('mail_text').validationMessage === 'Please enter an email address.', got);

// novalidate and the button's formnovalidate skip the check.
$('nov_go').click();
got = take();
check('novalidate', got === 'submit:nov', got);
$('fnv_go').click();
got = take();
check('formnovalidate', got === 'submit:fnv', got);
$('fnv_check').click();
got = take();
check('formnovalidate-other-button', got === 'invalid:', got);
$('fnv').requestSubmit($('fnv_go'));
got = take();
check('request-submit-formnovalidate', got === 'submit:fnv', got);

// form.submit() checks nothing (the dialog closes); requestSubmit() leaves it open.
$('dgf').requestSubmit();
got = take();
check('dialog-request-submit', got === 'invalid:dg_text' && $('dg').open === true, got + ' open=' + $('dg').open);
$('dgf').submit();
got = take();
check('form-submit-method', got === '' && $('dg').open === false, got + ' open=' + $('dg').open);

// A canceled invalid takes no focus and still stops the submission; a second submission from the listener does nothing.
document.activeElement.blur();
$('cancel_text').addEventListener('invalid', function (e) { e.preventDefault(); $('cancel').requestSubmit(); });
$('cancel_go').click();
got = take();
check('invalid-prevented', got === 'invalid:cancel_text' && document.activeElement === document.body, got + ' active=' + document.activeElement.id);

// All valid: submit and no invalid.
$('good_go').click();
got = take();
check('all-valid', got === 'submit:good', got);
$('img_go').click();
got = take();
check('image-button', got === 'invalid:', got);

// The invalid control is brought into view.
window.scrollTo(0, 0);
$('low_go').click();
take();
var r = $('low_text').getBoundingClientRect();
check('scrolled-into-view', window.scrollY > 0 && r.top >= 0 && r.bottom <= window.innerHeight, 'scrollY=' + window.scrollY + ' top=' + r.top);

// Enter in a field, a key the user presses (sent after the scripts): the page reports what it saw.
window.scrollTo(0, 0);
document.addEventListener('keyup', function () {
	var got = take();
	check('enter-key', got === 'invalid:req_text invalid:req_two', got);
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
});
$('req_two').focus();
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 --key=Enter "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
