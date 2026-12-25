#!/bin/sh
# Checks FormData / form entry list dirname entries for auto-directionality
# form-associated controls, including dir="auto", empty dirname, disabled/unnamed
# controls, non-auto-directionality controls, and resilience against page
# overrides of Element.prototype.matches.
# Last line: browser-form-dirname-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-form-dirname-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-form-dirname}
name=browser-form-dirname-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/form-dirname.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>form dirname</title>
<form id="f">
  <input name="a" dirname="a.dir" dir="auto" value="שלום">
  <input name="b" dirname="b.dir" dir="auto" value="hello">
  <textarea name="c" dirname="c.dir" dir="rtl">hello</textarea>
  <input name="empty" dirname="" value="x">
  <input dirname="unnamed.dir" value="x">
  <input name="dis" dirname="dis.dir" disabled value="שלום">
  <input type="checkbox" name="chk" dirname="chk.dir" checked value="1">
  <select name="sel" dirname="sel.dir"><option selected value="v">v</option></select>
  <input type="hidden" name="hid" dirname="hid.dir" dir="auto" value="שלום">
  <input id="sub" type="submit" name="sub" dirname="sub.dir" dir="auto" value="שלום">
</form>
<script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}

function serialize(fd) {
	var out = [];
	fd.forEach(function (v, k) { out.push(k + '=' + v); });
	return out.join('&');
}

var f = document.getElementById('f');
var sub = document.getElementById('sub');

/* 1. Basic FormData without submitter. */
var got1 = serialize(new FormData(f));
var want1 = 'a=שלום&a.dir=rtl&b=hello&b.dir=ltr&c=hello&c.dir=rtl&empty=x&chk=1&sel=v&hid=שלום&hid.dir=rtl';
check('formdata-basic', got1, want1);

/* 2. With submitter button that has dirname. */
var got2 = serialize(new FormData(f, sub));
var want2 = want1 + '&sub=שלום&sub.dir=rtl';
check('formdata-submitter', got2, want2);

/* 3. Dynamic value change updates dirname entry. */
f.elements.a.value = 'abc';
f.elements.b.value = 'שלום';
var got3 = serialize(new FormData(f));
var want3 = 'a=abc&a.dir=ltr&b=שלום&b.dir=rtl&c=hello&c.dir=rtl&empty=x&chk=1&sel=v&hid=שלום&hid.dir=rtl';
check('formdata-dynamic', got3, want3);

/* 4. Page overwriting Element.prototype.matches must not break dirname. */
Element.prototype.matches = function () { throw new Error('hijacked'); };
var got4 = '';
try {
	got4 = serialize(new FormData(f));
} catch (e) {
	got4 = 'THREW:' + e.message;
}
check('formdata-hijacked-matches', got4, want3);

/* 5. Regression: plain form without dirname stays unchanged. */
var f2 = document.createElement('form');
var inp2 = document.createElement('input');
inp2.name = 'plain';
inp2.value = 'val';
f2.appendChild(inp2);
document.body.appendChild(f2);
check('formdata-plain-regression', serialize(new FormData(f2)), 'plain=val');
</script>
HTML

timeout 60 "$browser" --run "$work/form-dirname.html" > "$work/form-dirname.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/form-dirname.out" > "$work/form-dirname.got" || true
cat "$work/form-dirname.got"

if [ ! -s "$work/form-dirname.got" ] || grep -q '^FAIL ' "$work/form-dirname.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
