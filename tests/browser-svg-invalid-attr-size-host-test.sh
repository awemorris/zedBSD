#!/bin/sh
# Checks outermost <svg> sizing for invalid width/height attributes (falling
# back to 100% of the containing block) and zero width with a viewBox, and
# replaced items sized by a percentage in a vertical grid.
# Last line: browser-svg-invalid-attr-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-invalid-attr-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-invalid-attr-size}
[ -x "$browser" ] || { echo "browser-svg-invalid-attr-size-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-attr-size</title>
<style>body{margin:0;width:800px}svg{display:block}</style>
<svg id="w_abc" width="abc" height="10"></svg>
<svg id="w_empty" width="" height="10"></svg>
<svg id="w_comma" width=",96" height="10"></svg>
<svg id="w_pct" width="%" height="10"></svg>
<svg id="vb_zero" viewBox="0 0 2 1" width="0"></svg>
<div style="width:400px;height:200px"><svg id="h_abc_def" width="30" height="abc"></svg></div>
<svg id="ctrl_none"></svg>
<svg id="ctrl_50" width="50" height="10"></svg>
<svg id="ctrl_neg" width="-5" height="10"></svg>
<svg id="ctrl_h_auto" width="30" height="abc"></svg>
<svg id="ctrl_vb_50" viewBox="0 0 2 1" width="50"></svg>
<svg id="ctrl_neg_pct" width="-5%" height="10"></svg>
<div style="width:400px;height:200px"><svg id="ctrl_h_neg_pct" width="30" height="-5%"></svg></div>
<div style="width:400px;height:200px"><svg id="css_w_auto" width="abc" height="20" style="width:auto"></svg></div>
<div style="width:400px;height:200px"><svg id="css_h_auto" width="30" height="auto" style="height:auto"></svg></div>
<div style="display:inline-grid;width:200px;height:100px;writing-mode:vertical-rl;align-items:center"><svg id="vrl_pct" width="%" viewBox="0 0 2 1"></svg></div>
<div style="display:inline-grid;width:200px;height:100px;writing-mode:vertical-rl"><canvas id="vrl_canvas" width="40" height="20" style="width:50%"></canvas></div>
<div style="display:inline-grid;height:90px;writing-mode:vertical-lr"><img id="vrl_img" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='40' height='20'/%3E" style="width:100%;height:auto"></div>
<svg id="dyn_w" width="50" height="10"></svg>
<svg id="dyn_vb" viewBox="0 0 2 1" width="50"></svg>
<script>
function box(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.width) + 'x' + Math.round(r.height);
}
onload = function () {
	['w_abc','w_empty','w_comma','w_pct','vb_zero','h_abc_def',
	 'ctrl_none','ctrl_50','ctrl_neg','ctrl_h_auto','ctrl_vb_50',
	 'ctrl_neg_pct','ctrl_h_neg_pct','css_w_auto','css_h_auto','vrl_pct','vrl_canvas','vrl_img'].forEach(function (id) {
		console.log('SIZE ' + id + ' ' + box(id));
	});
	var dw = document.getElementById('dyn_w');
	var dv = document.getElementById('dyn_vb');
	console.log('SIZE dyn_w_before ' + box('dyn_w'));
	console.log('SIZE dyn_vb_before ' + box('dyn_vb'));
	setTimeout(function () {
		dw.setAttribute('width', 'abc');
		dv.setAttribute('width', '0');
		console.log('SIZE dyn_w_after ' + box('dyn_w'));
		console.log('SIZE dyn_vb_after ' + box('dyn_vb'));
	}, 50);
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'SIZE .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
SIZE w_abc 800x10
SIZE w_empty 800x10
SIZE w_comma 800x10
SIZE w_pct 800x10
SIZE vb_zero 0x0
SIZE h_abc_def 30x200
SIZE ctrl_none 300x150
SIZE ctrl_50 50x10
SIZE ctrl_neg 0x10
SIZE ctrl_h_auto 30x150
SIZE ctrl_vb_50 50x25
SIZE ctrl_neg_pct 300x10
SIZE ctrl_h_neg_pct 30x150
SIZE css_w_auto 300x20
SIZE css_h_auto 30x150
SIZE vrl_pct 200x100
SIZE vrl_canvas 100x50
SIZE vrl_img 40x20
SIZE dyn_w_before 50x10
SIZE dyn_vb_before 50x25
SIZE dyn_w_after 800x10
SIZE dyn_vb_after 0x0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-svg-invalid-attr-size-host-test: PASS"
	exit 0
fi
echo "browser-svg-invalid-attr-size-host-test: FAIL"
exit 1
