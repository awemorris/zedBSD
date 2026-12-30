#!/bin/sh
# Checks the counter styles that write a decimal number in the digits of
# another script (arabic-indic, thai, khmer and others) on the Linux host, as
# list markers, in counter() and in what getComputedStyle tells of them (CSS
# Counter Styles 3 section 6.1).
# Last line: browser-list-style-digits-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-style-digits-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-style-digits}
name=browser-list-style-digits-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>ol { margin: 0; padding: 0 80px; } p::before { counter-reset: n 42; content: counter(n, thai); }</style>
<body><script>
['arabic-indic', 'persian', 'urdu', 'devanagari', 'bengali', 'gurmukhi', 'gujarati', 'oriya', 'tamil', 'telugu', 'kannada',
	'malayalam', 'thai', 'lao', 'tibetan', 'myanmar', 'khmer', 'cambodian', 'mongolian'].forEach(function (type) {
	document.body.insertAdjacentHTML('beforeend', '<ol style="list-style-type: ' + type + '"><li value=1890></li></ol>');
	if (getComputedStyle(document.body.lastChild).listStyleType !== type)
		console.log('MARK not known: ' + type);
});
</script>
<ol style="list-style-type: arabic-indic"><li value="-5"></li></ol>
<ol dir="rtl" style="list-style-type: arabic-indic"><li value="-5"></li></ol>
<p></p>
HTML

cat > "$work/expected" <<'TEXT'
MARK ١٨٩٠.
MARK ۱۸۹۰.
MARK ۱۸۹۰.
MARK १८९०.
MARK ১৮৯০.
MARK ੧੮੯੦.
MARK ૧૮૯૦.
MARK ୧୮୯୦.
MARK ௧௮௯௦.
MARK ౧౮౯౦.
MARK ೧೮೯೦.
MARK ൧൮൯൦.
MARK ๑๘๙๐.
MARK ໑໘໙໐.
MARK ༡༨༩༠.
MARK ၁၈၉၀.
MARK ១៨៩០.
MARK ១៨៩០.
MARK ᠑᠘᠙᠐.
MARK -٥.
MARK .٥-
MARK ๔๒
TEXT

timeout 60 "$browser" --dump=paint --width=400 --height=900 "$work/test.html" > "$work/dump.txt" 2>&1
grep -a -o 'MARK .*' "$work/dump.txt" > "$work/actual"
sed -n -e 's/^text .* "\(.*\)"$/MARK \1/p' "$work/dump.txt" >> "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
