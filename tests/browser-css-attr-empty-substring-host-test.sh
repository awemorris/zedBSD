#!/bin/sh
# Checks that CSS substring attribute selectors with empty values (^=, $=, *=,
# with or without i/s flags) match nothing, even on empty attribute values,
# while exact (=), dash (|=), and non-empty substring selectors keep working.
# Last line: browser-css-attr-empty-substring-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-attr-empty-substring-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-attr-empty-substring-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-css-attr-empty-substring.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Empty substring attribute selectors</title>
<style>
[data-a$="" i] { --p: hit1; }
[data-a*="" i] { --q: hit2; }
[data-a^="" i] { --r: hit3; }
[data-a$=""] { --p2: hit4; }
[data-a*=""] { --q2: hit5; }
[data-a^=""] { --r2: hit6; }
[data-a=""] { --eq: eq-hit; }
[data-a|=""] { --dash: dash-hit; }
[data-a^="a" i] { --pre: pre-hit; }
[data-a$="c" i] { --suf: suf-hit; }
[data-a*="b" i] { --sub: sub-hit; }
</style>
<body>
<div id="c1" data-a="ABC">c1</div>
<div id="c2" data-a="">c2</div>
<div id="c3" data-a="-x">c3</div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
var s1 = getComputedStyle(c1);
var s2 = getComputedStyle(c2);
var s3 = getComputedStyle(c3);

/* Empty substring selectors never match non-empty or empty attributes. */
check('c1-suffix-empty-i', s1.getPropertyValue('--p'), '');
check('c1-substr-empty-i', s1.getPropertyValue('--q'), '');
check('c1-prefix-empty-i', s1.getPropertyValue('--r'), '');
check('c1-suffix-empty', s1.getPropertyValue('--p2'), '');
check('c1-substr-empty', s1.getPropertyValue('--q2'), '');
check('c1-prefix-empty', s1.getPropertyValue('--r2'), '');
check('c2-empty-attr-suffix-i', s2.getPropertyValue('--p'), '');
check('c2-empty-attr-substr-i', s2.getPropertyValue('--q'), '');
check('c2-empty-attr-prefix-i', s2.getPropertyValue('--r'), '');

/* Negative guard 1: exact empty attribute selector [data-a=""] matches empty only. */
check('neg1-eq-empty-on-empty', s2.getPropertyValue('--eq').trim(), 'eq-hit');
check('neg1-eq-empty-on-nonempty', s1.getPropertyValue('--eq'), '');

/* Negative guard 2: dash empty attribute selector [data-a|=""] matches "" and "-x". */
check('neg2-dash-empty-on-empty', s2.getPropertyValue('--dash').trim(), 'dash-hit');
check('neg2-dash-empty-on-hyphen', s3.getPropertyValue('--dash').trim(), 'dash-hit');
check('neg2-dash-empty-on-abc', s1.getPropertyValue('--dash'), '');

/* Negative guard 3: non-empty case-insensitive substring selectors still match. */
check('neg3-prefix-nonempty-i', s1.getPropertyValue('--pre').trim(), 'pre-hit');
check('neg3-suffix-nonempty-i', s1.getPropertyValue('--suf').trim(), 'suf-hit');
check('neg3-substr-nonempty-i', s1.getPropertyValue('--sub').trim(), 'sub-hit');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
