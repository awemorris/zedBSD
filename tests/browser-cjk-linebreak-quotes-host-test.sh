#!/bin/sh
# Checks where a line may break beside curly and angle quotation marks: between
# East Asian characters, before an opening mark and after a closing one, and
# nowhere else beside a mark (UAX #14 LB19 and LB19a).
# Last line: browser-cjk-linebreak-quotes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cjk-linebreak-quotes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-cjk-linebreak-quotes}
name=browser-cjk-linebreak-quotes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A box of no width breaks wherever it may; each text is written back with a bar at each break.
cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<style>
#d { width: 0; font: 16px/20px sans-serif; }
textarea { width: 1px; overflow-wrap: normal; height: 20px; font: 16px/20px sans-serif; border: 0; padding: 0; overflow: hidden; }
</style>
<div id=d></div>
<textarea id=t>中“国”人</textarea>
<script>
var d = document.getElementById('d');
function broken(text, style) {
	var out = '', last = null, range = document.createRange();
	d.style.cssText = style || '';
	d.textContent = text;
	for (var at = 0; at < text.length; at++) {
		range.setStart(d.firstChild, at);
		range.setEnd(d.firstChild, at + 1);
		var top = range.getBoundingClientRect().top;
		if (last !== null && top > last + 3)
			out += '|';
		last = top;
		out += text[at];
	}
	return out;
}
['中“国”人', '中‘国’人', '中«国»人', '。“あ', '「“あ」', '中”。', '中”、“国', 'あ”ー', '「漢”漢', '中“a”人', 'a“中”b', '中"国"人',
    '中”％', '中”（国'].forEach(function (text) { console.log('AT ' + broken(text)); });
console.log('KEEP ' + broken('中国“人民”中国', 'word-break:keep-all'));
console.log('AREA ' + document.getElementById('t').scrollHeight);
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" 2>&1 | grep -o '\(AT\|KEEP\|AREA\) .*' > "$work/got"
cat > "$work/want" <<'WANT'
AT 中|“国”|人
AT 中|‘国’|人
AT 中|«国»|人
AT 。|“あ
AT 「“あ」
AT 中”。
AT 中”、|“国
AT あ”|ー
AT 「漢”|漢
AT 中“a”人
AT a“中”b
AT 中"国"人
AT 中”|％
AT 中”|（国
KEEP 中国|“人民”|中国
AREA 60
WANT
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
