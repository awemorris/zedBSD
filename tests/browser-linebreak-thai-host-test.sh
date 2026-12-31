#!/bin/sh
# Checks where lines break in Thai and Lao text, which write no spaces between words: between orthographic clusters
# only (a leading vowel with its consonant, the vowels and tone marks with theirs, the following vowels, the
# repetition and abbreviation signs with what is before them), also under word-break: keep-all, so that a long run
# stays in its box.  Each box is 1px wide, so that its lines are its clusters.
# Last line: browser-linebreak-thai-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-linebreak-thai-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-linebreak-thai-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-linebreak-thai.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>thai</title>
<style>
body{margin:0}
.n{width:1px;font:20px/20px sans-serif}
.w{width:150px;font:16px/20px sans-serif}
</style>
<div class="n" id="thai">&#x0E20;&#x0E32;&#x0E29;&#x0E32;&#x0E44;&#x0E17;&#x0E22;</div>
<div class="n" id="thai_keep" style="word-break:keep-all">&#x0E20;&#x0E32;&#x0E29;&#x0E32;&#x0E44;&#x0E17;&#x0E22;</div>
<div class="n" id="marks">&#x0E40;&#x0E1B;&#x0E47;&#x0E19;</div>
<div class="n" id="repeat">&#x0E21;&#x0E32;&#x0E01;&#x0E46;</div>
<div class="n" id="abbrev">&#x0E01;&#x0E23;&#x0E38;&#x0E07;&#x0E40;&#x0E17;&#x0E1E;&#x0E2F;</div>
<div class="n" id="baht">&#x0E3F;&#x0E01;</div>
<div class="n" id="digits">&#x0E51;&#x0E52;&#x0E53;</div>
<div class="n" id="lao">&#x0E9E;&#x0EB2;&#x0EAA;&#x0EB2;&#x0EA5;&#x0EB2;&#x0EA7;</div>
<div class="n" id="lao_marks">&#x0EC0;&#x0E9B;&#x0EB1;&#x0E99;</div>
<div class="w" id="long">&#x0E20;&#x0E32;&#x0E29;&#x0E32;&#x0E44;&#x0E17;&#x0E22;&#x0E40;&#x0E1B;&#x0E47;&#x0E19;&#x0E20;&#x0E32;&#x0E29;&#x0E32;&#x0E23;&#x0E32;&#x0E0A;&#x0E01;&#x0E32;&#x0E23;&#x0E41;&#x0E25;&#x0E30;&#x0E20;&#x0E32;&#x0E29;&#x0E32;&#x0E1B;&#x0E23;&#x0E30;&#x0E08;&#x0E33;&#x0E0A;&#x0E32;&#x0E15;&#x0E34;&#x0E02;&#x0E2D;&#x0E07;&#x0E1B;&#x0E23;&#x0E30;&#x0E40;&#x0E17;&#x0E28;&#x0E44;&#x0E17;&#x0E22;</div>
<script>
for (const d of document.querySelectorAll('.n'))
	console.log('LN ' + d.id + ' ' + Math.round(d.getBoundingClientRect().height / 20));
// No line of the long run starts with a mark or a following vowel, and none ends with a leading vowel.
const box = document.getElementById('long');
const node = box.firstChild;
const text = node.data;
const range = document.createRange();
let lineTop = null, bad = 0, lines = 1;
for (let i = 0; i < text.length; i++) {
	range.setStart(node, i);
	range.setEnd(node, i + 1);
	const rect = range.getClientRects()[0];
	if (!rect) continue;
	if (lineTop !== null && rect.top > lineTop + 5) {
		lines++;
		const first = text.charCodeAt(i), before = text.charCodeAt(i - 1);
		if ((first >= 0x0E2F && first <= 0x0E3A) || (first >= 0x0E45 && first <= 0x0E4E) || (before >= 0x0E40 && before <= 0x0E44))
			bad++;
	}
	lineTop = rect.top;
}
console.log('LN long-bad ' + bad);
console.log('LN long-wraps ' + (lines >= 2));
console.log('LN long-fits ' + (box.scrollWidth <= box.clientWidth));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=2000 "$work/page.html" > "$work/out" 2>&1
grep -o 'LN .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
LN thai 4
LN thai_keep 4
LN marks 2
LN repeat 2
LN abbrev 5
LN baht 1
LN digits 1
LN lao 4
LN lao_marks 2
LN long-bad 0
LN long-wraps true
LN long-fits true
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-linebreak-thai-host-test: PASS"
	exit 0
fi
echo "browser-linebreak-thai-host-test: FAIL"
exit 1
