#!/bin/sh
# Verifies stacked CSS animations of background-size, mask-size,
# background-position, and mask-position layer lists, including additive
# and accumulative composition, image-count changes, non-filling neighbors,
# and independent property stacks.
# Last line: browser-animation-layer-stack-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-layer-stack-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-animation-layer-stack-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-animation-layer-stack.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style id=st></style>
<style>.k{width:200px;height:100px}</style>
<div id=root></div>
<script>
var n=0,G='linear-gradient(red,blue)';
function L(k,v){console.log('CASE '+k+' = '+v)}
function T(l,p,im,own,list,t){
  var b=p.split('-')[0],names=[],comps=[],css='';
  list.forEach(function(a){
    n++;
    css+='@keyframes z'+n+'{'+a[0].replace(/@I/g,b+'-image').replace(/@/g,p)+'}';
    var dur=a[2]||'1s linear -'+t+'s paused both';
    names.push('z'+n+' '+dur);
    comps.push(a[1]);
  });
  st.sheet;st.textContent=css;
  var e=document.createElement('div');e.className='k';
  e.style.cssText=b+'-image:'+im+';'+p+':'+own+';animation:'+names.join(',')+';animation-composition:'+comps.join(',');
  root.append(e);
  var c=getComputedStyle(e);
  L(l+' '+p+' '+t,c.getPropertyValue(p)+' # '+(c.getPropertyValue(b+'-image').split('gradient(').length-1));
  e.remove();
}
function W(x){return 'from{@:'+x+'}to{@:'+x+'}'}
onload=function(){
  ['background-size','mask-size','background-position','mask-position'].forEach(function(p){
    var z=/size/.test(p),A=z?'auto':'0px',other=p.split('-')[0]+(z?'-position':'-size');
    T('two_over_one',p,G,'7px 7px',[[W('1px 2px, '+A+' 4px'),'replace'],[W('10px 10px, '+A+' 10px'),'add']],0.25);
    T('three_over_one',p,G,'7px 7px',[[W('1px 2px, 3px 4px, 5px 6px'),'replace'],[W('10px 10px'),'add']],0.5);
    T('images_1_to_2_then_add',p,G,'7px 7px, 9px 9px',[['from{@I:'+[G,G]+'}to{@I:'+[G,G]+'}','replace'],[W('10px 10px'),'add']],0.25);
    T('images_3_to_1_then_add',p,[G,G,G],'7px 7px, 9px 9px, 5px 5px',[['from{@I:'+G+'}to{@I:'+G+'}','replace'],[W('10px 10px'),'add']],0.25);
    T('second_no_from',p,G,'7px 7px',[[W('1px 2px, 3px 4px'),'replace'],['to{@:10px 10px}','replace']],0.25);
    T('single_add',p,G,'7px 7px, 9px 9px',[[W('10px 10px'),'add']],0.25);
    T('accumulate',p,G,'7px 7px',[[W('1px 2px, 3px 4px'),'replace'],[W('10px 10px'),'accumulate']],0.5);
    T('no_image',p,'none','7px 7px, 9px 9px',[[W('1px 2px, 3px 4px'),'add'],[W('10px 10px'),'add']],0.25);
    T('different_prop',p,G,'7px 7px, 9px 9px',[['from{'+other+':1px 2px, 3px 4px}to{'+other+':1px 2px, 3px 4px}','replace'],[W('10px 10px'),'add']],0.25);
    T('grow',p,G,'1px 1px, 2px 2px, 3px 3px',[['from{@I:'+[G,G,G]+'}to{@I:'+[G,G,G]+'}','replace']],0.25);
    T('finished_no_fill_between',p,G,'7px 7px, 9px 9px',[[W('1px 2px, 3px 4px'),'replace','1s linear -2s paused none'],[W('10px 10px'),'add']],0.25);
    T('three_stacked',p,G,'7px 7px',[[W('1px 2px, 3px 4px'),'replace'],[W('10px 10px'),'add'],[W('100px 100px, 200px 200px'),'accumulate']],0.5);
  });
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE two_over_one background-size 0.25 = 11px 12px # 1
CASE three_over_one background-size 0.5 = 11px 12px # 1
CASE images_1_to_2_then_add background-size 0.25 = 17px 17px, 17px 17px # 2
CASE images_3_to_1_then_add background-size 0.25 = 17px 17px # 1
CASE second_no_from background-size 0.25 = 3.25px 4px # 1
CASE single_add background-size 0.25 = 17px 17px # 1
CASE accumulate background-size 0.5 = 11px 12px # 1
CASE no_image background-size 0.25 = 18px 19px # 0
CASE different_prop background-size 0.25 = 17px 17px # 1
CASE grow background-size 0.25 = 1px 1px, 2px 2px, 3px 3px # 3
CASE finished_no_fill_between background-size 0.25 = 17px 17px # 1
CASE three_stacked background-size 0.5 = 111px 112px # 1
CASE two_over_one mask-size 0.25 = 11px 12px # 1
CASE three_over_one mask-size 0.5 = 11px 12px # 1
CASE images_1_to_2_then_add mask-size 0.25 = 17px 17px, 17px 17px # 2
CASE images_3_to_1_then_add mask-size 0.25 = 17px 17px # 1
CASE second_no_from mask-size 0.25 = 3.25px 4px # 1
CASE single_add mask-size 0.25 = 17px 17px # 1
CASE accumulate mask-size 0.5 = 11px 12px # 1
CASE no_image mask-size 0.25 = 18px 19px # 0
CASE different_prop mask-size 0.25 = 17px 17px # 1
CASE grow mask-size 0.25 = 1px 1px, 2px 2px, 3px 3px # 3
CASE finished_no_fill_between mask-size 0.25 = 17px 17px # 1
CASE three_stacked mask-size 0.5 = 111px 112px # 1
CASE two_over_one background-position 0.25 = 11px 12px # 1
CASE three_over_one background-position 0.5 = 11px 12px # 1
CASE images_1_to_2_then_add background-position 0.25 = 17px 17px, 17px 17px # 2
CASE images_3_to_1_then_add background-position 0.25 = 17px 17px # 1
CASE second_no_from background-position 0.25 = 3.25px 4px # 1
CASE single_add background-position 0.25 = 17px 17px # 1
CASE accumulate background-position 0.5 = 11px 12px # 1
CASE no_image background-position 0.25 = 18px 19px # 0
CASE different_prop background-position 0.25 = 17px 17px # 1
CASE grow background-position 0.25 = 1px 1px, 2px 2px, 3px 3px # 3
CASE finished_no_fill_between background-position 0.25 = 17px 17px # 1
CASE three_stacked background-position 0.5 = 111px 112px # 1
CASE two_over_one mask-position 0.25 = 11px 12px # 1
CASE three_over_one mask-position 0.5 = 11px 12px # 1
CASE images_1_to_2_then_add mask-position 0.25 = 17px 17px, 17px 17px # 2
CASE images_3_to_1_then_add mask-position 0.25 = 17px 17px # 1
CASE second_no_from mask-position 0.25 = 3.25px 4px # 1
CASE single_add mask-position 0.25 = 17px 17px # 1
CASE accumulate mask-position 0.5 = 11px 12px # 1
CASE no_image mask-position 0.25 = 18px 19px # 0
CASE different_prop mask-position 0.25 = 17px 17px # 1
CASE grow mask-position 0.25 = 1px 1px, 2px 2px, 3px 3px # 3
CASE finished_no_fill_between mask-position 0.25 = 17px 17px # 1
CASE three_stacked mask-position 0.5 = 111px 112px # 1
EXP

for mode in "" "--threads"; do
	label=${mode:-single}
	timeout 60 "$browser" --run --settle-ms=600 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/test.html" 2>&1 | sed -n 's/.*\(CASE .*\)/\1/p' > "$work/got-$label.txt"
	if ! diff -u "$work/expected.txt" "$work/got-$label.txt"; then
		echo "FAIL: mode=$label"
		failures=$((failures + 1))
	fi
done

if [ "$failures" -eq 0 ]; then
	echo "browser-animation-layer-stack-host-test: PASS"
	exit 0
fi
echo "browser-animation-layer-stack-host-test: FAIL"
exit 1
