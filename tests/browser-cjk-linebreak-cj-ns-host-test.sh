#!/bin/sh
# Checks UAX #14 CJ (prolonged sound mark, small kana) and NS (iteration marks,
# wave dash, middle dot) line-breaking behavior under default line-break, plus
# closing/opening punctuation and word-break: keep-all / break-all controls.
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
<script>
for (const t of document.querySelectorAll('.t')) {
	const rects = [...t.firstElementChild.getClientRects()];
	console.log('LB ' + t.id + ' ' + rects.map(function (r) { return Math.round(r.width); }).join(','));
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'LB .*' "$work/out" > "$work/actual"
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
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-cjk-linebreak-cj-ns-host-test: PASS"
	exit 0
fi
echo "browser-cjk-linebreak-cj-ns-host-test: FAIL"
exit 1
