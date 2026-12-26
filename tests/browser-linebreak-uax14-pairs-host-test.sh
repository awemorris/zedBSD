#!/bin/sh
# Checks adjacent two-character UAX #14 line-breaking rules (Unicode 15.1.0)
# across opening/closing brackets, ideographic space, halfwidth CJK
# punctuation, inseparable leaders, prefix/postfix numeric signs, LB25 numeric
# closing context, Hebrew maqaf, non-CJK PR/PO before OP, soft hyphen before
# glue, ruby justification beside numeric punctuation, element boundaries,
# vertical writing mode, textarea, word-break modes, Chinese U+301C/U+30A0,
# and ASCII pairs.
# Last line: browser-linebreak-uax14-pairs-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-linebreak-uax14-pairs-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-linebreak-uax14-pairs-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-linebreak-uax14-pairs.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>linebreak-uax14-pairs</title>
<style>
body{margin:0;font:16px/20px sans-serif}
.n{width:1px}
.v{writing-mode:vertical-rl;height:1px;line-height:20px}
.ka{width:1px;word-break:keep-all}
.ba{width:1px;word-break:break-all}
.ba5{font:16px/20px monospace;word-break:break-all}
textarea{width:32px;font:16px/20px monospace;padding:0;border:0;overflow:hidden}
</style>
<div class="n" id="op_dbl">&#x3042;&#x300A;&#x3044;</div>
<div class="n" id="cl_dbl">&#x3042;&#x300B;&#x3044;</div>
<div class="n" id="ba_idsp">&#x3042;&#x3000;&#x3044;</div>
<div class="n" id="cl_hw_period">&#x3042;&#xFF61;&#x3044;</div>
<div class="n" id="cl_hw_comma">&#x3042;&#xFF64;&#x3044;</div>
<div class="n" id="in_two_dot">&#x3042;&#x2025;&#x3044;</div>
<div class="n" id="po_prime">&#x3042;&#x2032;&#x3044;</div>
<div class="n" id="po_dprime">&#x3042;&#x2033;&#x3044;</div>
<div class="n" id="pr_minus_fw">&#x2212;&#xFF11;</div>
<div class="n" id="pr_yen_eq">&#xFFE5;&#xFF1D;</div>
<div class="n" id="lb25_cl_pr">1&#x3001;&#xFFE1;</div>
<div class="n" id="lb25_cp_pr">1)&#x20AC;</div>
<div class="n" id="cp_pr_nonu">)&#x20AC;</div>
<div class="n" id="span_op"><span>&#x3042;</span><span>&#x300A;</span><span>&#x3044;</span></div>
<div class="n" id="span_cl"><span>&#x3042;</span><span>&#x300B;</span><span>&#x3044;</span></div>
<div class="n" id="ascii_slash">a/b</div>
<div class="n" id="ascii_bang">!a</div>
<div class="n" id="ascii_brace">}a</div>
<div class="n" id="ascii_bar">|a</div>
<div class="n" id="zh_wave" lang="zh">&#x3042;&#x301C;&#x3044;</div>
<div class="n" id="ja_wave" lang="ja">&#x3042;&#x301C;&#x3044;</div>
<div class="n" id="zh_dbl" lang="zh">&#x3042;&#x30A0;&#x3044;</div>
<div class="v" id="vert_op">&#x3042;&#x300A;&#x3044;</div>
<div class="v" id="vert_cl">&#x3042;&#x300B;&#x3044;</div>
<div class="ka" id="keep_op">&#x3042;&#x3044;&#x300A;&#x3046;&#x3048;</div>
<div class="ba" id="break_all_op">a&#x300A;b</div>
<span id="m5" style="font:16px/20px monospace">aaaaa</span>
<div class="ba5" id="break_all_bar">aaaaa|aaaa</div>
<div class="n" id="cjk_bar">&#x6F22;|</div>
<div class="n" id="hb_num">&#x05D1;&#x05BE;1948</div>
<div class="n" id="hb_lat">&#x05D1;&#x05BE;IBM</div>
<div class="n" id="hb_heb">&#x05D1;&#x05D9;&#x05EA;&#x05BE;&#x05E1;&#x05E4;&#x05E8;</div>
<div class="n" id="pr_op_eur">&#x20AC;(12)</div>
<div class="n" id="pr_op_min">a&#x2212;(5)b</div>
<div class="n" id="shy_nbsp">a&#x00AD;&#x00A0;b</div>
<div class="n" id="shy_nbhy">a&#x00AD;&#x2011;b</div>
<div class="n" id="shy_nnbsp">a&#x00AD;&#x202F;b</div>
<ruby><span id="rb_num_eur">1&#x3001;&#x20AC;</span><rt>WWWWWWWWWWWWWWWW</rt></ruby>
<textarea id="ta_op" rows="1">&#x3042;&#x300A;&#x3044;</textarea>
<textarea id="ta_cl" rows="1">&#x3042;&#x300B;&#x3044;</textarea>
<script>
document.getElementById('break_all_bar').style.width =
	Math.ceil(document.getElementById('m5').getBoundingClientRect().width) + 'px';
for (const d of document.querySelectorAll('div')) {
	const r = d.getBoundingClientRect();
	const lines = d.classList.contains('v') ? Math.round(r.width / 20) : Math.round(r.height / 20);
	console.log('LN ' + d.id + ' ' + lines);
}
const rb = document.getElementById('rb_num_eur').firstChild;
const r1 = document.createRange();
r1.setStart(rb, 1);
r1.setEnd(rb, 2);
const r2 = document.createRange();
r2.setStart(rb, 2);
r2.setEnd(rb, 3);
console.log('RB rb_num_eur ' + (r2.getBoundingClientRect().left - r1.getBoundingClientRect().left > 20 ? 1 : 0));
for (const a of document.querySelectorAll('textarea'))
	console.log('TA ' + a.id + ' ' + a.scrollHeight);
</script>
PAGE

cat > "$work/expected" <<'EXPECTED'
LN op_dbl 2
LN cl_dbl 2
LN ba_idsp 2
LN cl_hw_period 2
LN cl_hw_comma 2
LN in_two_dot 2
LN po_prime 2
LN po_dprime 2
LN pr_minus_fw 1
LN pr_yen_eq 1
LN lb25_cl_pr 1
LN lb25_cp_pr 1
LN cp_pr_nonu 2
LN span_op 2
LN span_cl 2
LN ascii_slash 1
LN ascii_bang 1
LN ascii_brace 1
LN ascii_bar 1
LN zh_wave 3
LN ja_wave 2
LN zh_dbl 3
LN vert_op 2
LN vert_cl 2
LN keep_op 2
LN break_all_op 3
LN break_all_bar 2
LN cjk_bar 1
LN hb_num 1
LN hb_lat 1
LN hb_heb 2
LN pr_op_eur 1
LN pr_op_min 1
LN shy_nbsp 1
LN shy_nbhy 1
LN shy_nnbsp 1
RB rb_num_eur 1
TA ta_op 40
TA ta_cl 40
EXPECTED

run_mode() {
	tag=$1
	shift
	timeout 60 "$browser" --run --settle-ms=200 --width=400 --height=800 "$@" "$work/page.html" > "$work/out-$tag" 2>&1
	grep -o '\(LN\|RB\|TA\) .*' "$work/out-$tag" > "$work/actual-$tag"
	if ! diff -u "$work/expected" "$work/actual-$tag"; then
		echo "browser-linebreak-uax14-pairs-host-test: FAIL ($tag)"
		exit 1
	fi
}

run_mode single
run_mode threads --threads
echo "browser-linebreak-uax14-pairs-host-test: PASS"
exit 0
