#!/bin/sh
# Checks the baseline of table rows and of inline flex, grid and table boxes:
# a row is tall enough for the cells its baseline moves down, a table stands on
# its first row in the order seen, an inline flex, grid or table stands on its
# first baseline even when it hides its overflow, and a column flex takes its
# first and last items'.  Each line is a box's distance to the baseline, its
# height and its line's height (then the boxes' left edges in a vertical one),
# or a table's size and the places of the boxes in it; the last two are the
# computed display of a header and a footer group.
# Last line: browser-table-row-baseline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-row-baseline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-row-baseline}
[ -x "$browser" ] || { echo "browser-table-row-baseline-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:0/0 monospace}.o{position:relative}.r{display:inline-block;width:10px;height:0}i{display:block;height:10px;width:10px}u{display:inline-block;width:10px;height:10px}table,.t{border-spacing:0;border-collapse:separate}td{padding:0}.t{display:inline-table}.tr{display:table-row}.td{display:table-cell;vertical-align:baseline}.y{border-spacing:0}.y td{vertical-align:baseline}u.t{height:30px}</style><div id=r></div><script>
/* the ruler .r (height 0) stands on the baseline; u boxes are 10 tall on it. value: top of each .m from ruler's bottom */
var X=[
['inline table tall empty row','<span class=r></span><div class="t m"><div class=tr style="height:20px"></div><div class=tr><div class=td><i></i><u></u></div></div></div>'],
['inline table empty group','<span class=r></span><div class="t m"><div style="display:table-row-group"></div><div style="display:table-row-group"><div class=tr><div class=td><i></i><u></u></div></div></div></div>'],
['inline table empty head','<span class=r></span><div class="t m"><div style="display:table-row-group"><div class=tr><div class=td><i></i><u></u></div></div></div><div style="display:table-header-group"></div></div>'],
['flex table last empty row','<div style="display:flex;align-items:last baseline"><span class=r></span><div class=m style="display:table"><div class=tr><div class=td><i></i><u></u></div></div><div class=tr style="height:20px"></div></div></div>'],
['flex table last two','<div style="display:flex;align-items:last baseline"><span class=r></span><div class=m style="display:table"><div class=tr><div class=td><i></i><u></u></div></div><div class=tr><div class=td><i></i><u></u></div></div></div></div>'],
['inline flex table hidden','<span class=r></span><div class=m style="display:inline-flex;overflow:hidden;height:5px"><div><u></u><br><u></u></div></div>'],
['inline table contained','<span class=r></span><div class="t m" style="overflow:hidden"><div class=tr><div class=td style="vertical-align:bottom"><u></u></div><div class=td><u></u><br><u></u></div></div></div>'],
['line rl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;"><u></u><u style="width:30px"></u></div>'],
['table two lines rl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;"><table><tr><td style="vertical-align:baseline"><u></u><br><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['table nested rl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;"><table><tr><td style="vertical-align:baseline"><div><div style="border:0 solid;border-width:2px 5px 1px 3px"><u></u></div></div><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['line rl turned','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;text-orientation:sideways"><u></u><u style="width:30px"></u></div>'],
['table two lines rl turned','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;text-orientation:sideways"><table><tr><td style="vertical-align:baseline"><u></u><br><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['table nested rl turned','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;text-orientation:sideways"><table><tr><td style="vertical-align:baseline"><div><div style="border:0 solid;border-width:2px 5px 1px 3px"><u></u></div></div><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['line lr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-lr;"><u></u><u style="width:30px"></u></div>'],
['table two lines lr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-lr;"><table><tr><td style="vertical-align:baseline"><u></u><br><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['table nested lr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-lr;"><table><tr><td style="vertical-align:baseline"><div><div style="border:0 solid;border-width:2px 5px 1px 3px"><u></u></div></div><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['line srl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-rl;"><u></u><u style="width:30px"></u></div>'],
['table two lines srl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-rl;"><table><tr><td style="vertical-align:baseline"><u></u><br><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['table nested srl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-rl;"><table><tr><td style="vertical-align:baseline"><div><div style="border:0 solid;border-width:2px 5px 1px 3px"><u></u></div></div><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['line slr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-lr;"><u></u><u style="width:30px"></u></div>'],
['table two lines slr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-lr;"><table><tr><td style="vertical-align:baseline"><u></u><br><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['table nested slr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-lr;"><table><tr><td style="vertical-align:baseline"><div><div style="border:0 solid;border-width:2px 5px 1px 3px"><u></u></div></div><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['inline flex hidden','<span class=r></span><div class=m style="display:inline-flex;overflow:hidden"><div style=""><u></u><br><u></u></div></div>'],
['inline flex clip','<span class=r></span><div class=m style="display:inline-flex;overflow:clip"><div style=""><u></u><br><u></u></div></div>'],
['inline grid hidden','<span class=r></span><div class=m style="display:inline-grid;overflow:hidden"><div style=""><u></u><br><u></u></div></div>'],
['inline grid clip','<span class=r></span><div class=m style="display:inline-grid;overflow:clip"><div style=""><u></u><br><u></u></div></div>'],
['inline table hidden','<span class=r></span><div class=m style="display:inline-table;overflow:hidden"><div style="display:table-cell;vertical-align:baseline"><u></u><br><u></u></div></div>'],
['inline table clip','<span class=r></span><div class=m style="display:inline-table;overflow:clip"><div style="display:table-cell;vertical-align:baseline"><u></u><br><u></u></div></div>'],
['inline block hidden','<span class=r></span><div class=m style="display:inline-block;overflow:hidden"><div style=""><u></u><br><u></u></div></div>'],
['inline block clip','<span class=r></span><div class=m style="display:inline-block;overflow:clip"><div style=""><u></u><br><u></u></div></div>'],
['inline table foot head','<span class=r></span><div class="t m"><div style="display:table-row-group"><div class=tr><div class=td><u></u></div></div></div><div style="display:table-header-group"><div class=tr><div class=td><i></i><u></u></div></div></div></div>'],
['flex table foot','<div style="display:flex;align-items:last baseline"><span class=r></span><div class=m style="display:table"><div style="display:table-footer-group"><div class=tr><div class=td><u></u></div></div></div><div style="display:table-row-group"><div class=tr><div class=td><i></i><u></u><br><u></u></div></div></div></div></div>'],
['flex table empty last','<div style="display:flex;align-items:last baseline"><span class=r></span><div class=m style="display:table"><div class=tr><div class=td><u></u></div></div><div class=tr></div></div></div>'],
['vertical table rl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl"><table><tr><td style="vertical-align:baseline"><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['vertical table sideways rl','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-rl;text-orientation:sideways"><table><tr><td style="vertical-align:baseline"><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['vertical table lr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:vertical-lr"><table><tr><td style="vertical-align:baseline"><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['vertical table slr','<span class=r></span><div class="m v" style="display:inline-block;writing-mode:sideways-lr"><table><tr><td style="vertical-align:baseline"><u></u><td style="vertical-align:baseline"><u style="width:30px"></u></table></div>'],
['inline table two lines','<span class=r></span><div class="t m"><div class=tr><div class=td><u></u><br><u></u></div></div></div>'],
['inline table two rows','<span class=r></span><div class="t m"><div class=tr><div class=td><u></u></div></div><div class=tr><div class=td><u></u></div></div></div>'],
['inline table far cell','<span class=r></span><div class="t m"><div class=tr><div class=td><u></u></div><div class=td><i></i><u></u></div></div></div>'],
['inline table far first','<span class=r></span><div class="t m"><div class=tr><div class=td><i></i><u></u></div><div class=td><u></u></div></div></div>'],
['inline table top cell','<span class=r></span><div class="t m"><div class=tr><div class=td style="vertical-align:top"><i></i><i></i><u></u></div><div class=td><u></u></div></div></div>'],
['inline table all top','<span class=r></span><div class="t m"><div class=tr><div class=td style="vertical-align:top"><i></i><u></u></div><div class=td style="vertical-align:middle"><i></i><i></i><u></u></div></div></div>'],
['inline table empty cell','<span class=r></span><div class="t m"><div class=tr><div class=td style="height:30px"></div><div class=td><u></u></div></div></div>'],
['inline table no lines','<span class=r></span><div class="t m"><div class=tr><div class=td><i></i></div></div></div>'],
['inline table spacing','<span class=r></span><div class="t m" style="border-spacing:5px;border:2px solid;padding:3px"><div class=tr><div class=td><u></u></div></div></div>'],
['inline table caption','<span class=r></span><div class="t m"><div style="display:table-caption;height:15px"></div><div class=tr><div class=td><u></u></div></div></div>'],
['inline table empty','<span class=r></span><div class="t m" style="height:20px;width:10px"></div>'],
['inline table header','<span class=r></span><div class="t m"><div style="display:table-footer-group"><div class=tr><div class=td><u></u></div></div></div><div style="display:table-row-group"><div class=tr><div class=td><i></i><u></u></div></div></div></div>'],
['inline table hidden','<span class=r></span><div class="t m" style="overflow:hidden"><div class=tr><div class=td><u></u><br><u></u></div></div></div>'],
['inline table in block','<span class=r></span><div class="m" style="display:inline-block"><u></u><div class=t><div class=tr><div class=td><u></u><br><u></u></div></div></div></div>'],
['table in inline block','<span class=r></span><div class="m" style="display:inline-block"><table><tr><td><u></u><br><u></u></table></div>'],
['flex table','<div style="display:flex;align-items:baseline"><span class=r></span><table class=m><tr><td style="vertical-align:baseline"><u></u><td style="vertical-align:baseline"><i></i><u></u></table></div>'],
['flex table last','<div style="display:flex;align-items:last baseline"><span class=r></span><table class=m><tr><td style="vertical-align:baseline"><i></i><u></u><td style="vertical-align:baseline"><u></u></table></div>'],
['grid table','<div style="display:grid;grid-template-columns:10px auto;align-items:baseline"><span class=r></span><table class=m><tr><td style="vertical-align:baseline"><u></u><td style="vertical-align:baseline"><i></i><u></u></table></div>'],
['column flex','<span class=r></span><div class=m style="display:inline-flex;flex-direction:column"><u></u><u style="align-self:baseline"></u></div>'],
['column flex text','<span class=r></span><div class=m style="display:inline-flex;flex-direction:column"><div><u></u></div><div style="align-self:baseline"><u></u></div></div>'],
['column flex reverse','<span class=r></span><div class=m style="display:inline-flex;flex-direction:column-reverse"><div><u></u></div><div style="align-self:baseline"><u></u></div></div>'],
['column flex last','<div style="display:flex;align-items:last baseline"><span class=r></span><div class=m style="display:flex;flex-direction:column"><div style="align-self:last baseline"><u></u></div><div><u></u></div></div></div>'],
['row flex','<span class=r></span><div class=m style="display:inline-flex"><div><u></u></div><div style="align-self:baseline;margin-top:10px"><u></u></div></div>'],
['inline table second row','<span class=r></span><div class="t m"><div class=tr></div><div class=tr><div class=td><i></i><u></u></div></div></div>'],
['column flex rtl','<span class=r></span><div class=m dir=rtl style="display:inline-flex;flex-direction:column"><div><u></u></div><div style="align-self:baseline"><u></u></div></div>'],
['column flex wrap','<span class=r></span><div class=m style="display:inline-flex;flex-flow:column wrap;height:20px"><div><u></u></div><div><u></u></div><div style="align-self:baseline"><i></i><u></u></div></div>'],
['column flex last reverse','<div style="display:flex;align-items:last baseline"><span class=r></span><div class=m style="display:flex;flex-direction:column-reverse"><div style="align-self:last baseline"><u></u></div><div><u></u></div></div></div>'],
['grid column','<span class=r></span><div class=m style="display:inline-grid"><div><u></u></div><div style="align-self:baseline"><i></i><u></u></div></div>'],
['grid row aligned','<span class=r></span><div class=m style="display:inline-grid;grid-template-columns:10px 10px"><div><u></u></div><div style="align-self:baseline"><i></i><u></u></div></div>'],
['nested table','<span class=r></span><div class="t m"><div class=tr><div class=td><table><tr><td><u></u><br><u></u></table></div></div></div>']
];
var A='<u></u><br><u></u>',B='<u class=t></u>';
var Y=[['row',"<tr><td>"+A+"<td>"+B],
['row other order',"<tr><td>"+B+"<td>"+A],
['row middle',"<tr><td style='vertical-align:middle'>"+A+"<td>"+B+"<td>"+A],
['row cell height',"<tr><td style='height:50px'>"+A+"<td>"+B],
['row cell height other',"<tr><td>"+A+"<td style='height:50px'>"+B],
['row height',"<tr style='height:50px'><td>"+A+"<td>"+B],
['row small height',"<tr style='height:35px'><td>"+A+"<td>"+B],
['row padding',"<tr><td style='padding:3px 0 7px'>"+A+"<td style='padding:1px 0'>"+B],
['row empty cell',"<tr><td><td>"+B+"<td>"+A],
['row block cell',"<tr><td><div style='height:20px;width:10px'></div><td>"+B+"<td>"+A],
['row text-top',"<tr><td style='vertical-align:text-top'>"+A+"<td>"+B],
['row length',"<tr><td style='vertical-align:4px'>"+A+"<td>"+B],
['row two rows',"<tr><td>"+A+"<td>"+B+"<tr><td>"+B+"<td>"+A],
['row span',"<tr><td rowspan=2>"+A+"<td>"+B+"<tr><td>"+A],
['row span tall',"<tr><td rowspan=2>"+B+"<td>"+A+"<tr><td>"+A],
['row table height',"<tr><td>"+A+"<td>"+B,"height:100px"],
['row collapsed',"<tr><td style='border:2px solid'>"+A+"<td style='border:6px solid'>"+B,"border-collapse:collapse"]];

function run(){var o=[];for(var x of X){r.innerHTML='<div class=o>'+x[1]+'</div>';var a=r.querySelector('.r').getBoundingClientRect(),b=r.querySelector('.m').getBoundingClientRect(),n=r.firstChild.getBoundingClientRect();var z=[].map.call(r.querySelectorAll('.v u'),function(e){return e.getBoundingClientRect().left-n.left}).join(',');o.push(x[0]+' = '+(a.bottom-b.top)+' '+b.height+' '+n.height+(z?' '+z:''))}
for(var x of Y){r.innerHTML='<table class=y style="'+(x[2]||'')+'">'+x[1]+'</table>';var b=r.firstChild.getBoundingClientRect(),n=b;o.push(x[0]+' = '+b.width+'x'+b.height+' '+[].map.call(r.querySelectorAll('u'),function(e){var q=e.getBoundingClientRect();return (q.left-b.left)+','+(q.top-b.top)}).join(' '))}
for(var k of ['header','footer']){r.innerHTML='<div style="display:table"><div style="display:table-'+k+'-group"></div></div>';o.push('computed '+k+' group = '+getComputedStyle(r.firstChild.firstChild).display)}
r.innerHTML='';for(var l of o)console.log(l);var p=document.createElement('pre');p.id='o';p.textContent=o.join('\n');document.body.append(p)}
run()</script>
HTML

cat > "$work/expected" <<'WANT'
inline table tall empty row = 0 40 40
inline table empty group = 20 20 20
inline table empty head = 20 20 20
flex table last empty row = 20 40 40
flex table last two = 40 40 40
inline flex table hidden = 5 5 5
inline table contained = 10 20 20
line rl = 20 20 20 20,10
table two lines rl = 20 20 20 20,10,10
table nested rl = 23 23 23 20,10
line rl turned = 20 20 20 10,10
table two lines rl turned = 20 20 20 20,10,20
table nested rl turned = 23 23 23 13,13
line lr = 20 20 20 20,10
table two lines lr = 20 20 20 20,30,10
table nested lr = 23 23 23 20,10
line srl = 20 20 20 10,10
table two lines srl = 20 20 20 20,10,20
table nested srl = 23 23 23 13,13
line slr = 20 20 20 30,10
table two lines slr = 20 20 20 30,40,10
table nested slr = 23 23 23 30,10
inline flex hidden = 10 20 20
inline flex clip = 10 20 20
inline grid hidden = 10 20 20
inline grid clip = 10 20 20
inline table hidden = 10 20 20
inline table clip = 10 20 20
inline block hidden = 20 20 20
inline block clip = 20 20 20
inline table foot head = 20 30 30
flex table foot = 40 40 40
flex table empty last = 10 10 10
vertical table rl = 20 20 20 20,10
vertical table sideways rl = 20 20 20 10,10
vertical table lr = 20 20 20 20,10
vertical table slr = 20 20 20 30,10
inline table two lines = 10 20 20
inline table two rows = 10 20 20
inline table far cell = 20 20 20
inline table far first = 20 20 20
inline table top cell = 10 30 30
inline table all top = 30 30 30
inline table empty cell = 10 30 30
inline table no lines = 10 10 10
inline table spacing = 20 30 30
inline table caption = 25 25 25
inline table empty = 20 20 20
inline table header = 20 30 30
inline table hidden = 10 20 20
inline table in block = 10 20 20
table in inline block = 20 20 20
flex table = 20 20 20
flex table last = 20 20 20
grid table = 20 20 20
column flex = 10 20 20
column flex text = 10 20 20
column flex reverse = 10 20 20
column flex last = 20 20 20
row flex = 20 20 20
inline table second row = 0 20 20
column flex rtl = 10 20 20
column flex wrap = 10 20 20
column flex last reverse = 20 20 20
grid column = 10 30 30
grid row aligned = 20 20 20
nested table = 20 20 20
row = 20x40 0,20 0,30 10,0
row other order = 20x40 0,0 10,20 10,30
row middle = 30x40 0,10 0,20 10,0 20,20 20,30
row cell height = 20x50 0,20 0,30 10,0
row cell height other = 20x50 0,20 0,30 10,0
row height = 20x50 0,20 0,30 10,0
row small height = 20x40 0,20 0,30 10,0
row padding = 20x48 0,21 0,31 10,1
row empty cell = 20x40 0,0 10,20 10,30
row block cell = 30x40 10,0 20,20 20,30
row text-top = 20x40 0,20 0,30 10,0
row length = 20x40 0,20 0,30 10,0
row two rows = 20x80 0,20 0,30 10,0 0,40 10,60 10,70
row span = 20x50 0,20 0,30 10,0 10,30 10,40
row span tall = 20x60 0,0 10,20 10,30 10,40 10,50
row table height = 20x100 0,20 0,30 10,0
row collapsed = 34x50 2,26 2,36 18,6
computed header group = table-header-group
computed footer group = table-footer-group
WANT

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -E '^[a-z -]+ = ([-0-9]|table-)' "$work/out" > "$work/actual"
if diff "$work/expected" "$work/actual" > "$work/diff"; then
	echo "browser-table-row-baseline-host-test: PASS"
	exit 0
fi
cat "$work/diff"
echo "browser-table-row-baseline-host-test: FAIL"
exit 1
