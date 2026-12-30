#!/bin/sh
# Checks the list markers of list-style-type beyond the bullets and decimal: the
# counter styles that number the items with letters, Roman numerals, kana and
# ideographs, a string, the type attribute's letters, and what getComputedStyle
# tells of them (CSS Lists 3 section 3, CSS Counter Styles 3).
# Last line: browser-list-style-types-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-style-types-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-style-types}
name=browser-list-style-types-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>body { margin: 8px; font: 16px/20px sans-serif; } ol { margin: 0; padding: 0 80px; }</style>
<body><script>
// The marker is all the text an empty item paints.
var lists = [['lower-roman', 9], ['upper-roman', 1999], ['upper-roman', 4000], ['lower-alpha', 27], ['upper-latin', 26], ['lower-greek', 18],
	['decimal-leading-zero', 9], ['hiragana', 48], ['hiragana', 49], ['hiragana-iroha', 2], ['katakana', 1], ['katakana-iroha', 47],
	['cjk-ideographic', 10], ['cjk-ideographic', 21], ['cjk-ideographic', 110], ['cjk-ideographic', 1005], ['cjk-ideographic', 0],
	['trad-chinese-informal', 101], ['japanese-informal', 1111], ['japanese-informal', 101], ['cjk-decimal', 120], ["'→ '", 1], ["'- '", 1, 'rtl'],
	['upper-roman', 4, 'rtl'], ['decimal', -7, 'rtl'], ['decimal', 7]];
lists.forEach(function (list) {
	var ol = document.createElement('ol');
	ol.start = list[1];
	ol.style.listStyleType = list[0];
	if (list[2])
		ol.dir = list[2];
	ol.appendChild(document.createElement('li'));
	document.body.appendChild(ol);
	console.log('TYPE ' + getComputedStyle(ol.firstChild).listStyleType);
});
['a', 'A', 'i', 'I', '1'].forEach(function (type) {
	var ol = document.createElement('ol');
	ol.type = type;
	ol.appendChild(document.createElement('li'));
	document.body.appendChild(ol);
	console.log('TYPE ' + getComputedStyle(ol.firstChild).listStyleType);
});
</script>
<ol style="list-style: 'x' inside; list-style: no-such-style"><li></li></ol>
<ol style="list-style: upper-roman inside"><li style="list-style-type: disc"></li><li></li></ol>
HTML

cat > "$work/expected" <<'TEXT'
TYPE lower-roman
TYPE upper-roman
TYPE upper-roman
TYPE lower-alpha
TYPE upper-latin
TYPE lower-greek
TYPE decimal-leading-zero
TYPE hiragana
TYPE hiragana
TYPE hiragana-iroha
TYPE katakana
TYPE katakana-iroha
TYPE cjk-ideographic
TYPE cjk-ideographic
TYPE cjk-ideographic
TYPE cjk-ideographic
TYPE cjk-ideographic
TYPE trad-chinese-informal
TYPE japanese-informal
TYPE japanese-informal
TYPE cjk-decimal
TYPE "→ "
TYPE "- "
TYPE upper-roman
TYPE decimal
TYPE decimal
TYPE lower-alpha
TYPE upper-alpha
TYPE lower-roman
TYPE upper-roman
TYPE decimal
MARK ix.
MARK MCMXCIX.
MARK 4000.
MARK aa.
MARK Z.
MARK σ.
MARK 09.
MARK ん、
MARK ああ、
MARK ろ、
MARK ア、
MARK ス、
MARK 十、
MARK 二十一、
MARK 一百一十、
MARK 一千零五、
MARK 零、
MARK 一百零一、
MARK 千百十一、
MARK 百一、
MARK 一二〇、
MARK → 
MARK  -
MARK .IV
MARK .7-
MARK 7.
MARK a.
MARK A.
MARK i.
MARK I.
MARK 1.
MARK 1.
MARK •
MARK II.
TEXT

timeout 60 "$browser" --dump=paint --width=400 --height=900 "$work/test.html" > "$work/dump.txt" 2>&1
grep -o 'TYPE .*' "$work/dump.txt" > "$work/actual"
sed -n -e 's/^text .* "\(.*\)"$/MARK \1/p' -e 's/^rect .* #ff000000 radius .*/MARK •/p' "$work/dump.txt" >> "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
