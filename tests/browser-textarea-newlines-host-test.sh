#!/bin/sh
# Verifies that HTML <textarea> normalizes CRLF and standalone CR to LF for
# value, textLength, selection offsets, setRangeText, maxlength/minlength
# validity, form.reset(), FormData, and form submission encodings while
# preserving raw defaultValue and textContent (HTML Standard section 4.10.13).
# Last line: browser-textarea-newlines-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-newlines-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-textarea-newlines-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-textarea-newlines.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body>
<form id="f1">
  <textarea id="t1" name="a" maxlength="7" minlength="7"></textarea>
</form>
<div id="box"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ' want ' + JSON.stringify(want));
		failed = 1;
	}
}

// 1. Initial child text node containing CRLF, standalone CR, and LF.
var t1 = document.getElementById('t1');
t1.appendChild(document.createTextNode('a\r\nb\rc\nd'));
check('init-value', t1.value, 'a\nb\nc\nd');
check('init-textLength', String(t1.textLength), '7');
check('init-defaultValue', t1.defaultValue, 'a\r\nb\rc\nd');
check('init-textContent', t1.textContent, 'a\r\nb\rc\nd');

// Selection positions count normalized characters.
t1.setSelectionRange(2, 5);
check('init-selection', t1.selectionStart + ',' + t1.selectionEnd, '2,5');
check('init-selection-slice', t1.value.slice(t1.selectionStart, t1.selectionEnd), 'b\nc');

// maxlength/minlength validity on normalized length 7.
check('init-validity', t1.validity.valid + ',' + t1.validity.tooLong + ',' + t1.validity.tooShort, 'true,false,false');

// FormData and URLSearchParams (urlencoded) consistency.
var fd1 = new FormData(document.getElementById('f1'));
check('init-formdata', fd1.get('a'), 'a\nb\nc\nd');
check('init-urlencoded', new URLSearchParams(fd1).toString(), 'a=a%0Ab%0Ac%0Ad');

// setRangeText with CRLF replacement.
t1.setRangeText('X\r\nY', 1, 3, 'select');
check('srt-value', t1.value, 'aX\nY\nc\nd');
check('srt-textLength', String(t1.textLength), '8');
check('srt-selection', t1.selectionStart + ',' + t1.selectionEnd, '1,5');

// form.reset() restores clean normalized value and collapses caret to normalized end.
document.getElementById('f1').reset();
check('reset-value', t1.value, 'a\nb\nc\nd');
check('reset-defaultValue', t1.defaultValue, 'a\r\nb\rc\nd');
check('reset-textLength', String(t1.textLength), '7');
check('reset-selection', t1.selectionStart + ',' + t1.selectionEnd, '7,7');

// 2. Script value setter normalizes CRLF and CR; defaultValue unchanged; caret at normalized end.
t1.value = '1\r\n2\r3\n4';
check('set-value', t1.value, '1\n2\n3\n4');
check('set-defaultValue', t1.defaultValue, 'a\r\nb\rc\nd');
check('set-textLength', String(t1.textLength), '7');
check('set-selection', t1.selectionStart + ',' + t1.selectionEnd, '7,7');
check('set-formdata', new FormData(document.getElementById('f1')).get('a'), '1\n2\n3\n4');

// 3. innerHTML with character references &#13;&#10; and &#13;.
document.getElementById('box').innerHTML = '<textarea id="t2">p&#13;&#10;q&#13;r&#10;s</textarea>';
var t2 = document.getElementById('t2');
check('inner-value', t2.value, 'p\nq\nr\ns');
check('inner-textLength', String(t2.textLength), '7');
check('inner-defaultValue', t2.defaultValue, 'p\r\nq\rr\ns');
check('inner-textContent', t2.textContent, 'p\r\nq\rr\ns');

// 4. Multipart serialization via Response(FormData).
new Response(fd1).text().then(function (mp) {
	var hasBody = mp.indexOf('\r\n\r\na\nb\nc\nd\r\n') !== -1 || mp.indexOf('\r\n\r\na\r\nb\r\nc\r\nd\r\n') !== -1;
	check('multipart-body', String(hasBody), 'true');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
});
</script>
</body>
HTML

cat > "$work/edit.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body>
<textarea id="ed" maxlength="8" minlength="8"></textarea>
<script>
var ed = document.getElementById('ed');
ed.appendChild(document.createTextNode('a\r\nb\rc\nd'));
ed.focus();
ed.setSelectionRange(7, 7);
document.addEventListener('keyup', function () {
	var ok = (ed.value === 'a\nb\nc\ndZ' && ed.textLength === 8 &&
	          ed.selectionStart === 8 && ed.selectionEnd === 8 &&
	          ed.defaultValue === 'a\r\nb\rc\nd' &&
	          ed.validity.valid === true && ed.validity.tooLong === false && ed.validity.tooShort === false);
	console.log((ok ? 'PASS' : 'FAIL') + ' direct-edit val=' + JSON.stringify(ed.value) +
	            ' len=' + ed.textLength + ' sel=' + ed.selectionStart + ',' + ed.selectionEnd +
	            ' valid=' + ed.validity.valid);
});
</script>
</body>
HTML

failed=0
for mode in single threads; do
	tflag=""
	[ "$mode" = "threads" ] && tflag="--threads"
	if [ -n "$tflag" ]; then
		timeout 60 "$browser" "$tflag" --run --settle-ms=500 --width=400 --height=300 "$work/test.html" > "$work/${mode}_test.out" 2>&1
		timeout 60 "$browser" "$tflag" --run --settle-ms=400 --width=400 --height=300 --key="Z" "$work/edit.html" > "$work/${mode}_edit.out" 2>&1
	else
		timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=300 "$work/test.html" > "$work/${mode}_test.out" 2>&1
		timeout 60 "$browser" --run --settle-ms=400 --width=400 --height=300 --key="Z" "$work/edit.html" > "$work/${mode}_edit.out" 2>&1
	fi
	grep -E '^(PASS|FAIL|DONE) ' "$work/${mode}_test.out" | sed "s/^/[$mode] /"
	grep -E '^(PASS|FAIL) ' "$work/${mode}_edit.out" | sed "s/^/[$mode] /"
	if ! grep -q '^DONE PASS$' "$work/${mode}_test.out"; then
		failed=1
	fi
	if ! grep -q '^PASS direct-edit ' "$work/${mode}_edit.out"; then
		failed=1
	fi
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
