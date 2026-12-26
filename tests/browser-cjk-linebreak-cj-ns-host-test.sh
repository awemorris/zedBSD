#!/bin/sh
# Checks UAX #14 CJ (prolonged sound mark, small kana) and NS (iteration marks,
# wave dash, middle dot) line-breaking behavior under default line-break, plus
# closing/opening punctuation and word-break: keep-all / break-all controls,
# the breaks before U+301C and U+30A0 that Chinese text alone allows, and the
# fullwidth signs that stay with the digits, letters and ideographs beside them.
# Last line: browser-cjk-linebreak-cj-ns-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cjk-linebreak-cj-ns-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-cjk-linebreak-cj-ns-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cjk-linebreak-cj-ns.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>cjk-linebreak-cj-ns</title>
<style>
body{margin:0}
.t{width:40px;font:20px/20px sans-serif}
.n{width:1px;font:20px/20px sans-serif}
textarea{width:32px;font:16px/20px monospace;padding:0;border:0;overflow:hidden}
</style>
<div class="t" id="cj_bar"><span>あいーうえーお</span></div>
<div class="t" id="cj_tsu"><span>あいっうえっお</span></div>
<div class="t" id="cj_kat"><span>アイッウエャオ</span></div>
<div class="t" id="ns_iter"><span>あい々うえゝお</span></div>
<div class="t" id="ns_kata"><span>あいヽうえヾお</span></div>
<div class="t" id="ns_wave"><span>あい〜うえ・お</span></div>
<div class="t" id="cl_punc"><span>あい、うえ。お</span></div>
<div class="t" id="op_brkt"><span>あい「うえ」お</span></div>
<div class="t" id="keep_all" style="word-break:keep-all"><span>あいーうえーお</span></div>
<div class="t" id="keep_dot" style="word-break:keep-all"><span>あい・うえ</span></div>
<div class="t" id="brk_all" style="word-break:break-all"><span>あいーうえ々お</span></div>
<div class="t" id="ovf_any" style="overflow-wrap:anywhere"><span>あいーうえ々お</span></div>
<div class="n" id="wave_none">&#x6F22;&#x301C;</div>
<div class="n" id="wave_ja" lang="ja">&#x6F22;&#x301C;</div>
<div class="n" id="wave_ko" lang="ko">&#x6F22;&#x301C;</div>
<div class="n" id="wave_cmn" lang="cmn">&#x6F22;&#x301C;</div>
<div class="n" id="wave_zh" lang="zh">&#x6F22;&#x301C;</div>
<div class="n" id="wave_tw" lang="zh-TW">&#x6F22;&#x301C;</div>
<div class="n" id="wave_hans" lang="ZH-hans">&#x6F22;&#x301C;</div>
<div class="n" id="wave_cn" lang="zh_CN">&#x6F22;&#x301C;</div>
<div class="n" id="wave_zho" lang="zho">&#x6F22;&#x301C;</div>
<div class="n" id="dbl_none">&#x6F22;&#x30A0;</div>
<div class="n" id="dbl_zh" lang="zh">&#x6F22;&#x30A0;</div>
<div class="n" id="before_zh"><span lang="zh">&#x6F22;</span>&#x301C;</div>
<div class="n" id="after_zh">&#x6F22;<span lang="zh">&#x301C;</span></div>
<div class="n" id="yen_small">&#xFFE5;&#x30E3;</div>
<div class="n" id="yen_long">&#xFFE5;&#x30FC;</div>
<div class="n" id="yen_han">&#xFFE5;&#x6F22;</div>
<div class="n" id="yen_digit">&#xFFE5;1</div>
<div class="n" id="digit_yen">1&#xFFE5;</div>
<div class="n" id="a_yen">a&#xFFE5;</div>
<div class="n" id="pct">10&#xFF05;</div>
<div class="n" id="cent">&#x6F22;&#xFFE0;</div>
<div class="n" id="celsius">&#x6F22;&#x2103;</div>
<div class="n" id="close_yen">&#x300D;&#xFFE5;</div>
<div lang="zh"><div class="n" id="inherit">&#x6F22;&#x301C;</div></div>
<div lang="zh"><div class="n" id="override" lang="ja">&#x6F22;&#x301C;</div></div>
<div class="n" id="keep_zh" lang="zh" style="word-break:keep-all">&#x6F22;&#x301C;</div>
<textarea id="ta_zh" rows="1" lang="zh">&#x6F22;&#x6F22;&#x301C;&#x6F22;</textarea>
<textarea id="ta_none" rows="1">&#x6F22;&#x6F22;&#x301C;&#x6F22;</textarea>
<div class="n" id="change" lang="ko">&#x6F22;&#x301C;</div>
<script>
for (const t of document.querySelectorAll('.t')) {
	const rects = [...t.firstElementChild.getClientRects()];
	console.log('LB ' + t.id + ' ' + rects.map(function (r) { return Math.round(r.width); }).join(','));
}
// A box 1px wide breaks wherever it may: the number of its lines.
for (const d of document.querySelectorAll('.n'))
	console.log('LN ' + d.id + ' ' + Math.round(d.getBoundingClientRect().height / 20));
for (const a of document.querySelectorAll('textarea'))
	console.log('LN ' + a.id + ' ' + a.scrollHeight);
const change = document.getElementById('change');
change.lang = 'zh';
console.log('LN change-zh ' + Math.round(change.getBoundingClientRect().height / 20));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'L[BN] .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
LB cj_bar 40,40,40,20
LB cj_tsu 40,40,40,20
LB cj_kat 40,40,40,20
LB ns_iter 20,40,20,40,20
LB ns_kata 20,40,20,40,20
LB ns_wave 20,40,20,40,20
LB cl_punc 20,40,20,40,20
LB op_brkt 40,40,40,20
LB keep_all 140
LB keep_dot 60,40
LB brk_all 40,40,40,20
LB ovf_any 40,40,40,20
LN wave_none 1
LN wave_ja 1
LN wave_ko 1
LN wave_cmn 1
LN wave_zh 2
LN wave_tw 2
LN wave_hans 2
LN wave_cn 2
LN wave_zho 2
LN dbl_none 1
LN dbl_zh 2
LN before_zh 2
LN after_zh 1
LN yen_small 1
LN yen_long 1
LN yen_han 1
LN yen_digit 1
LN digit_yen 1
LN a_yen 1
LN pct 1
LN cent 1
LN celsius 1
LN close_yen 2
LN inherit 2
LN override 1
LN keep_zh 2
LN change 1
LN ta_zh 40
LN ta_none 60
LN change-zh 2
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-cjk-linebreak-cj-ns-host-test: PASS"
	exit 0
fi
echo "browser-cjk-linebreak-cj-ns-host-test: FAIL"
exit 1
