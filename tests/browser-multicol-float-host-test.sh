#!/bin/sh
# Checks floats in boxes with columns: cut beside the flow, which does not
# follow them (empty floats cut where a column ends, others moved to the next
# one, stacked floats staying one below another), with column-span: all,
# forced heights, lines, blocks holding floats only and right to left boxes,
# and that laying out again leaves no cut part behind.
# Last line: browser-multicol-float-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-multicol-float-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-multicol-float-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-multicol-float-host-test.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:16px/20px monospace}.c{position:relative;columns:2;column-gap:0;width:200px;margin-bottom:20px}.b{height:20px;background:#ccc}.f{float:left;width:30px;background:#f99}.s{column-span:all;height:10px}.x .c{padding-top:1px}</style>
<script>
var F=[
['a30 span','F30 S'],['a30','F30'],['a31','F31'],['a30 x2','F30 F30'],['50 B4','F50 B B B B'],['B 50 B3','B F50 B B B'],['B4 50','B B B B F50'],['20 20 span','F20 F20 S'],['i50','I50 B B B B'],['B i50 B B','B I50 B B'],['x3 span','F30 F20 F10 S B B'],['50 h40','F50 B B B B','height:40px'],['50 B3 h40 auto','F50 B B B','height:40px;column-fill:auto'],['90 h40 auto','F90 B B B','height:40px;column-fill:auto'],['B 50 span B','B F50 S B'],['30 mt','F30 B M B B'],['30in','D(F30 B B) B B'],['30 h100 span','F30 S','height:100px'],['60','F60'],['x','F60 S B B'],
['v30x3','V30 V30 V30'],['v30x5','V30 V30 V30 V30 V30'],['v10x12','V10 V10 V10 V10 V10 V10 V10 V10 V10 V10 V10 V10'],['w30x3','W30 W30 W30'],['w30x4','W30 W30 W30 W30'],['w30x5','W30 W30 W30 W30 W30'],['w20x6 three','W20 W20 W20 W20 W20 W20','columns:3;width:300px'],['v30x5 span','V30 V30 V30 V30 V30 S B'],['B w30x3 BB','B W30 W30 W30 B B'],['BB v30x4','B B V30 V30 V30 V30'],['h40 w30x4','W30 W30 W30 W30','height:40px;column-fill:auto'],['h40 v30x4','V30 V30 V30 V30','height:40px;column-fill:auto'],['h25 v10x7 B','V10 V10 V10 V10 V10 V10 V10 B','height:25px;column-fill:auto'],['w50 w20 w20','W50 W20 W20'],['w20 w50 w20','W20 W50 W20'],['B5 v100','B B B B B V100'],['v100 B5','V100 B B B B B'],['v30 B v30 B v30','V30 B V30 B V30'],
['only block','O(F30) B B B'],['lines','T(a<br>a X20 <br>a<br>a)'],['inline box','T(a<br><span>a X30 </span><br>a<br>a)'],['zero','B B F0 B','height:20px;column-fill:auto'],['rtl','F50 B B B B','direction:rtl']
];
var h='';F.forEach(function(t,n){function g(q){return q.replace(/T\(([^)]*)\)/,function(a,b){return b.replace(/ X(\d+) /g,function(c,v){return '<div class="f" style="height:'+v+'px"></div>'})}).replace(/O\(([^)]*)\)/,function(a,b){return '<div>'+g(b)+'</div>'}).replace(/D\(([^)]*)\)/,function(a,b){return '<div>'+g(b)+'</div>'}).replace(/\b([FIVW])(\d+)/g,function(a,k,v){return '<div class="f" style="height:'+v+'px'+(k=='I'||k=='W'?';overflow:hidden;break-inside:avoid':'')+(k=='V'||k=='W'?';width:100px':'')+'"></div>'}).replace(/\bB\b/g,'<div class="b"></div>').replace(/\bM\b/g,'<div class="b" style="margin-top:10px"></div>').replace(/\bS\b/g,'<div class="s"></div>')}
h+='<div class="c" id="i'+n+'" style="'+(t[2]||'')+'">'+g(t[1])+'</div>'});document.write(h);
F.forEach(function(t,n){var e=document.getElementById('i'+n),o=e.getBoundingClientRect(),s='';e.querySelectorAll('div').forEach(function(d){var k=d.className||'d',r=[].map.call(d.getClientRects(),function(q){return Math.round(q.left-o.left)+','+Math.round(q.top-o.top)+','+Math.round(q.height)}).join(';');s+=' '+k+r});console.log('CHK '+t[0]+' => h'+Math.round(o.height)+s)});
// Lays every box with columns out again, twice: a cut part must not stay behind.
for(var i=0;i<2;i++){document.body.className='x';document.body.getBoundingClientRect();F.forEach(function(t,n){document.getElementById('i'+n).getBoundingClientRect()});document.body.className='';F.forEach(function(t,n){document.getElementById('i'+n).getBoundingClientRect()})}
</script>
PAGE

# The layout dump has every part of a cut box, where getClientRects has the first.
BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --dump=layout --width=1000 --height=800 "$work/page.html" > "$work/out" 2> "$work/err"
rc=$?
grep '^ *block <div>' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
    block <div> 0.00 0.00 200.00 25.00
      block <div> 0.00 0.00 30.00 15.00
      block <div> 100.00 0.00 30.00 15.00
      block <div> 0.00 15.00 200.00 10.00
    block <div> 0.00 45.00 200.00 15.00
      block <div> 0.00 45.00 30.00 15.00
      block <div> 100.00 45.00 30.00 15.00
    block <div> 0.00 80.00 200.00 15.50
      block <div> 0.00 80.00 30.00 15.50
      block <div> 100.00 80.00 30.00 15.50
    block <div> 0.00 115.50 200.00 15.00
      block <div> 0.00 115.50 30.00 15.00
      block <div> 100.00 115.50 30.00 15.00
      block <div> 30.00 115.50 30.00 15.00
      block <div> 130.00 115.50 30.00 15.00
    block <div> 0.00 150.50 200.00 40.00
      block <div> 0.00 150.50 30.00 40.00
      block <div> 100.00 150.50 30.00 10.00
      block <div> 0.00 150.50 100.00 20.00
      block <div> 0.00 170.50 100.00 20.00
      block <div> 100.00 150.50 100.00 20.00
      block <div> 100.00 170.50 100.00 20.00
    block <div> 0.00 210.50 200.00 40.00
      block <div> 0.00 210.50 100.00 20.00
      block <div> 0.00 230.50 30.00 20.00
      block <div> 100.00 210.50 30.00 30.00
      block <div> 0.00 230.50 100.00 20.00
      block <div> 100.00 210.50 100.00 20.00
      block <div> 100.00 230.50 100.00 20.00
    block <div> 0.00 270.50 200.00 65.00
      block <div> 0.00 270.50 100.00 20.00
      block <div> 0.00 290.50 100.00 20.00
      block <div> 0.00 310.50 100.00 20.00
      block <div> 0.00 330.50 100.00 5.00
      block <div> 100.00 270.50 100.00 15.00
      block <div> 100.00 285.50 30.00 50.00
    block <div> 0.00 355.50 200.00 20.00
      block <div> 0.00 355.50 30.00 10.00
      block <div> 100.00 355.50 30.00 10.00
      block <div> 30.00 355.50 30.00 10.00
      block <div> 130.00 355.50 30.00 10.00
      block <div> 0.00 365.50 200.00 10.00
    block <div> 0.00 395.50 200.00 50.00
      block <div> 0.00 395.50 30.00 50.00
      block <div> 0.00 395.50 100.00 20.00
      block <div> 0.00 415.50 100.00 20.00
      block <div> 0.00 435.50 100.00 10.00
      block <div> 100.00 395.50 100.00 10.00
      block <div> 100.00 405.50 100.00 20.00
    block <div> 0.00 465.50 200.00 50.00
      block <div> 0.00 465.50 100.00 20.00
      block <div> 100.00 465.50 30.00 50.00
      block <div> 0.00 485.50 100.00 20.00
      block <div> 0.00 505.50 100.00 10.00
      block <div> 100.00 465.50 100.00 10.00
    block <div> 0.00 535.50 200.00 45.00
      block <div> 0.00 535.50 30.00 15.00
      block <div> 100.00 535.50 30.00 15.00
      block <div> 30.00 535.50 30.00 15.00
      block <div> 130.00 535.50 30.00 5.00
      block <div> 60.00 535.50 30.00 10.00
      block <div> 0.00 550.50 200.00 10.00
      block <div> 0.00 560.50 100.00 20.00
      block <div> 100.00 560.50 100.00 20.00
    block <div> 0.00 600.50 200.00 40.00
      block <div> 0.00 600.50 30.00 40.00
      block <div> 100.00 600.50 30.00 10.00
      block <div> 0.00 600.50 100.00 20.00
      block <div> 0.00 620.50 100.00 20.00
      block <div> 100.00 600.50 100.00 20.00
      block <div> 100.00 620.50 100.00 20.00
    block <div> 0.00 660.50 200.00 40.00
      block <div> 0.00 660.50 30.00 40.00
      block <div> 100.00 660.50 30.00 10.00
      block <div> 0.00 660.50 100.00 20.00
      block <div> 0.00 680.50 100.00 20.00
      block <div> 100.00 660.50 100.00 20.00
    block <div> 0.00 720.50 200.00 40.00
      block <div> 0.00 720.50 30.00 40.00
      block <div> 100.00 720.50 30.00 40.00
      block <div> 200.00 720.50 30.00 10.00
      block <div> 0.00 720.50 100.00 20.00
      block <div> 0.00 740.50 100.00 20.00
      block <div> 100.00 720.50 100.00 20.00
    block <div> 0.00 780.50 200.00 55.00
      block <div> 0.00 780.50 100.00 20.00
      block <div> 0.00 800.50 30.00 15.00
      block <div> 100.00 780.50 30.00 35.00
      block <div> 0.00 815.50 200.00 10.00
      block <div> 0.00 825.50 100.00 10.00
      block <div> 100.00 825.50 100.00 10.00
    block <div> 0.00 855.50 200.00 45.00
      block <div> 0.00 855.50 30.00 30.00
      block <div> 0.00 855.50 100.00 20.00
      block <div> 0.00 885.50 100.00 15.00
      block <div> 100.00 855.50 100.00 5.00
      block <div> 100.00 860.50 100.00 20.00
      block <div> 100.00 880.50 100.00 20.00
    block <div> 0.00 920.50 200.00 40.00
      block <div> 0.00 920.50 100.00 40.00
        block <div> 0.00 920.50 30.00 30.00
        block <div> 0.00 920.50 100.00 20.00
        block <div> 0.00 940.50 100.00 20.00
      block <div> 100.00 920.50 100.00 20.00
      block <div> 100.00 940.50 100.00 20.00
    block <div> 0.00 980.50 200.00 100.00
      block <div> 0.00 980.50 30.00 15.00
      block <div> 100.00 980.50 30.00 15.00
      block <div> 0.00 995.50 200.00 10.00
    block <div> 0.00 1100.50 200.00 30.00
      block <div> 0.00 1100.50 30.00 30.00
      block <div> 100.00 1100.50 30.00 30.00
    block <div> 0.00 1150.50 200.00 60.00
      block <div> 0.00 1150.50 30.00 30.00
      block <div> 100.00 1150.50 30.00 30.00
      block <div> 0.00 1180.50 200.00 10.00
      block <div> 0.00 1190.50 100.00 20.00
      block <div> 100.00 1190.50 100.00 20.00
    block <div> 0.00 1230.50 200.00 45.00
      block <div> 0.00 1230.50 100.00 30.00
      block <div> 0.00 1260.50 100.00 15.00
      block <div> 100.00 1230.50 100.00 15.00
      block <div> 100.00 1245.50 100.00 30.00
    block <div> 0.00 1295.50 200.00 75.00
      block <div> 0.00 1295.50 100.00 30.00
      block <div> 0.00 1325.50 100.00 30.00
      block <div> 0.00 1355.50 100.00 15.00
      block <div> 100.00 1295.50 100.00 15.00
      block <div> 100.00 1310.50 100.00 30.00
      block <div> 100.00 1340.50 100.00 30.00
    block <div> 0.00 1390.50 200.00 60.00
      block <div> 0.00 1390.50 100.00 10.00
      block <div> 0.00 1400.50 100.00 10.00
      block <div> 0.00 1410.50 100.00 10.00
      block <div> 0.00 1420.50 100.00 10.00
      block <div> 0.00 1430.50 100.00 10.00
      block <div> 0.00 1440.50 100.00 10.00
      block <div> 100.00 1390.50 100.00 10.00
      block <div> 100.00 1400.50 100.00 10.00
      block <div> 100.00 1410.50 100.00 10.00
      block <div> 100.00 1420.50 100.00 10.00
      block <div> 100.00 1430.50 100.00 10.00
      block <div> 100.00 1440.50 100.00 10.00
    block <div> 0.00 1470.50 200.00 60.00
      block <div> 0.00 1470.50 100.00 30.00
      block <div> 0.00 1500.50 100.00 30.00
      block <div> 100.00 1470.50 100.00 30.00
    block <div> 0.00 1550.50 200.00 60.00
      block <div> 0.00 1550.50 100.00 30.00
      block <div> 0.00 1580.50 100.00 30.00
      block <div> 100.00 1550.50 100.00 30.00
      block <div> 100.00 1580.50 100.00 30.00
    block <div> 0.00 1630.50 200.00 90.00
      block <div> 0.00 1630.50 100.00 30.00
      block <div> 0.00 1660.50 100.00 30.00
      block <div> 0.00 1690.50 100.00 30.00
      block <div> 100.00 1630.50 100.00 30.00
      block <div> 100.00 1660.50 100.00 30.00
    block <div> 0.00 1740.50 300.00 40.00
      block <div> 0.00 1740.50 100.00 20.00
      block <div> 0.00 1760.50 100.00 20.00
      block <div> 100.00 1740.50 100.00 20.00
      block <div> 100.00 1760.50 100.00 20.00
      block <div> 200.00 1740.50 100.00 20.00
      block <div> 200.00 1760.50 100.00 20.00
    block <div> 0.00 1800.50 200.00 95.00
      block <div> 0.00 1800.50 100.00 30.00
      block <div> 0.00 1830.50 100.00 30.00
      block <div> 0.00 1860.50 100.00 15.00
      block <div> 100.00 1800.50 100.00 15.00
      block <div> 100.00 1815.50 100.00 30.00
      block <div> 100.00 1845.50 100.00 30.00
      block <div> 0.00 1875.50 200.00 10.00
      block <div> 0.00 1885.50 100.00 10.00
      block <div> 100.00 1885.50 100.00 10.00
    block <div> 0.00 1915.50 200.00 60.00
      block <div> 0.00 1915.50 100.00 20.00
      block <div> 0.00 1935.50 100.00 30.00
      block <div> 100.00 1915.50 100.00 30.00
      block <div> 100.00 1945.50 100.00 30.00
      block <div> 0.00 1935.50 100.00 20.00
      block <div> 0.00 1955.50 100.00 20.00
    block <div> 0.00 1995.50 200.00 80.00
      block <div> 0.00 1995.50 100.00 20.00
      block <div> 0.00 2015.50 100.00 20.00
      block <div> 0.00 2035.50 100.00 30.00
      block <div> 0.00 2065.50 100.00 10.00
      block <div> 100.00 1995.50 100.00 20.00
      block <div> 100.00 2015.50 100.00 30.00
      block <div> 100.00 2045.50 100.00 30.00
    block <div> 0.00 2095.50 200.00 40.00
      block <div> 0.00 2095.50 100.00 30.00
      block <div> 100.00 2095.50 100.00 30.00
      block <div> 200.00 2095.50 100.00 30.00
      block <div> 300.00 2095.50 100.00 30.00
    block <div> 0.00 2155.50 200.00 40.00
      block <div> 0.00 2155.50 100.00 30.00
      block <div> 0.00 2185.50 100.00 10.00
      block <div> 100.00 2155.50 100.00 20.00
      block <div> 100.00 2175.50 100.00 20.00
      block <div> 200.00 2155.50 100.00 10.00
      block <div> 200.00 2165.50 100.00 30.00
    block <div> 0.00 2215.50 200.00 25.00
      block <div> 0.00 2215.50 100.00 10.00
      block <div> 0.00 2225.50 100.00 10.00
      block <div> 0.00 2235.50 100.00 5.00
      block <div> 100.00 2215.50 100.00 5.00
      block <div> 100.00 2220.50 100.00 10.00
      block <div> 100.00 2230.50 100.00 10.00
      block <div> 200.00 2215.50 100.00 10.00
      block <div> 200.00 2225.50 100.00 10.00
      block <div> 0.00 2215.50 100.00 20.00
    block <div> 0.00 2260.50 200.00 50.00
      block <div> 0.00 2260.50 100.00 50.00
      block <div> 100.00 2260.50 100.00 20.00
      block <div> 100.00 2280.50 100.00 20.00
    block <div> 0.00 2330.50 200.00 70.00
      block <div> 0.00 2330.50 100.00 20.00
      block <div> 0.00 2350.50 100.00 50.00
      block <div> 100.00 2330.50 100.00 20.00
    block <div> 0.00 2420.50 200.00 100.00
      block <div> 0.00 2420.50 100.00 20.00
      block <div> 0.00 2440.50 100.00 20.00
      block <div> 0.00 2460.50 100.00 20.00
      block <div> 0.00 2480.50 100.00 20.00
      block <div> 0.00 2500.50 100.00 20.00
      block <div> 100.00 2420.50 100.00 100.00
    block <div> 0.00 2540.50 200.00 50.00
      block <div> 0.00 2540.50 100.00 50.00
      block <div> 100.00 2540.50 100.00 50.00
      block <div> 0.00 2540.50 100.00 20.00
      block <div> 0.00 2560.50 100.00 20.00
      block <div> 0.00 2580.50 100.00 10.00
      block <div> 100.00 2540.50 100.00 10.00
      block <div> 100.00 2550.50 100.00 20.00
      block <div> 100.00 2570.50 100.00 20.00
    block <div> 0.00 2610.50 200.00 45.00
      block <div> 0.00 2610.50 100.00 30.00
      block <div> 0.00 2610.50 100.00 20.00
      block <div> 0.00 2640.50 100.00 15.00
      block <div> 100.00 2610.50 100.00 15.00
      block <div> 0.00 2630.50 100.00 20.00
      block <div> 100.00 2625.50 100.00 30.00
    block <div> 0.00 2675.50 200.00 30.00
      block <div> 0.00 2675.50 100.00 0.00
        block <div> 0.00 2675.50 30.00 30.00
      block <div> 0.00 2675.50 100.00 20.00
      block <div> 0.00 2695.50 100.00 10.00
      block <div> 100.00 2675.50 100.00 10.00
      block <div> 100.00 2685.50 100.00 20.00
    block <div> 0.00 2725.50 200.00 40.00
      block <div> 0.00 2745.50 30.00 20.00
    block <div> 0.00 2785.50 200.00 40.00
      block <div> 0.00 2805.50 30.00 20.00
      block <div> 100.00 2785.50 30.00 10.00
    block <div> 0.00 2845.50 200.00 20.00
      block <div> 0.00 2845.50 100.00 20.00
      block <div> 100.00 2845.50 100.00 20.00
      block <div> 100.00 2865.50 30.00 0.00
      block <div> 200.00 2845.50 100.00 20.00
    block <div> 0.00 2885.50 200.00 40.00
      block <div> 100.00 2885.50 30.00 40.00
      block <div> 0.00 2885.50 30.00 10.00
      block <div> 100.00 2885.50 100.00 20.00
      block <div> 100.00 2905.50 100.00 20.00
      block <div> 0.00 2885.50 100.00 20.00
      block <div> 0.00 2905.50 100.00 20.00
EXPECTED
if [ $rc -eq 0 ] && cmp -s "$work/expected" "$work/actual"; then
	echo "browser-multicol-float-host-test: PASS"
	exit 0
fi
diff "$work/expected" "$work/actual"
echo "browser-multicol-float-host-test: FAIL (exit $rc)"
exit 1
