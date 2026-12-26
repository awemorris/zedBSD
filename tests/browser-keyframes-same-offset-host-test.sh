#!/bin/sh
# Verifies merging of CSS @keyframes with identical offset, effective timing
# function, and explicit composition, while keeping distinct timing/composition
# keyframes and Element.animate keyframes separate and CSSOM rules intact.
# Last line: browser-keyframes-same-offset-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-keyframes-same-offset-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-keyframes-same-offset-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-keyframes-same-offset.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style id=st></style>
<style>.k{width:200px;height:100px;font-size:10px}</style>
<div id=root></div>
<script>
var n=0;
function L(k,v){console.log('CASE '+k+' = '+v)}
function T(l,p,kf,own,ex){
  [.25,.5,.75].forEach(function(t){
    n++;st.textContent='@keyframes s'+n+'{'+kf+'}';
    var e=document.createElement('div');e.className='k';
    e.style.cssText=own+';animation:s'+n+' 1s linear -'+t+'s paused both;'+(ex||'');
    root.append(e);
    var c=getComputedStyle(e);
    L(l+' '+t,p.split(' ').map(function(q){return c.getPropertyValue(q)}).join(' / '));
    e.remove();
  });
}
onload=function(){
  T('end_twice','margin-left','0%{margin-left:0px}100%{margin-left:100px}100%{margin-left:200px}','');
  T('middle_twice','margin-left','0%{margin-left:0px}50%{margin-left:10px}50%{margin-left:80px}100%{margin-left:100px}','');
  T('middle_out_of_order','margin-left','50%{margin-left:10px}100%{margin-left:100px}50%{margin-left:80px}0%{margin-left:0px}','');
  T('opacity_end_twice','opacity','0%{opacity:0}100%{opacity:0.4}100%{opacity:1}','');
  T('opacity_diff_easing','opacity','0%{opacity:0}50%{opacity:0.2}50%{opacity:0.8;animation-timing-function:step-end}100%{opacity:1}','');
  T('transform_end_twice','transform','0%{transform:translateX(0px)}100%{transform:translateX(100px)}100%{transform:translateX(200px)}','');
  T('filter_end_twice','filter','0%{filter:blur(0px)}100%{filter:blur(4px)}100%{filter:blur(8px)}','');
  T('custom_end_twice','--a','0%{--a:one}100%{--a:two}100%{--a:three}','');
  T('longhand_then_shorthand','margin-left','0%{margin-left:0px}100%{margin-left:100px}100%{margin:200px}','');
  T('diff_easing_no_merge','margin-left','0%{margin-left:0px}50%{margin-left:10px}50%{margin-left:80px;animation-timing-function:step-end}100%{margin-left:100px}','');
  T('comp_unspec_vs_replace','margin-left','0%{margin-left:0px}50%{margin-left:10px}50%{margin-left:80px;animation-composition:replace}100%{margin-left:100px}','margin-left:7px');
  T('same_easing_written_once','margin-left','0%{margin-left:0px}50%{margin-left:10px}50%{margin-left:80px;animation-timing-function:linear}100%{margin-left:100px}','');
  T('important_ignored','margin-left','0%{margin-left:0px}100%{margin-left:100px}100%{margin-left:200px !important}','');
  T('revert_layer','margin-left','0%{margin-left:0px}100%{margin-left:100px}100%{margin-left:revert-layer}','margin-left:20px');
  T('opacity_to_written_twice','opacity','from{opacity:1}to{opacity:.2;opacity:.8}','');
  T('opacity_from_written_twice','opacity','from{opacity:.2;opacity:.8}to{opacity:0}','');
  T('later_keyframe_wins','margin-left','0%{margin-left:10px;animation-timing-function:step-end}0%{margin-left:20px}0%{opacity:.5;animation-timing-function:step-end}100%{margin-left:120px}','');
  T('custom_later_keyframe_wins','--a','0%{--a:one}0%{--a:two;animation-composition:add}0%{opacity:.5}100%{--a:three}','');

  var ea=document.createElement('div');ea.className='k';root.append(ea);
  [250,500,750].forEach(function(t){
    var a=ea.animate([{marginLeft:'0px'},{marginLeft:'10px',offset:.5},{marginLeft:'80px',offset:.5},{marginLeft:'100px'}],{duration:1000,fill:'both'});
    a.pause();a.currentTime=t;
    L('animate_no_merge '+t,getComputedStyle(ea).marginLeft);
    a.cancel();
  });
  ea.remove();

  st.textContent='@keyframes om{0%{margin-left:0px}100%{margin-left:100px}100%{margin-left:200px}}';
  var r=st.sheet.cssRules[0];
  var beforeLen=r.cssRules.length, beforeText=r.cssText;
  var eo=document.createElement('div');eo.className='k';
  eo.style.cssText='animation:om 1s linear -0.5s paused both';root.append(eo);
  var v1=getComputedStyle(eo).marginLeft;
  var afterLen=r.cssRules.length, afterText=r.cssText;
  L('cssom_intact',(beforeLen===3 && afterLen===3 && beforeText===afterText)+' '+v1);
  st.sheet.insertRule('@keyframes om{0%{margin-left:0px}100%{margin-left:100px}100%{margin-left:40px}}',1);
  var v2=getComputedStyle(eo).marginLeft;
  st.sheet.deleteRule(1);
  var v3=getComputedStyle(eo).marginLeft;
  L('cssom_mutate',v2+' / '+v3);
  eo.remove();

  st.textContent='@keyframes sh{0%{margin-left:0px}50%{margin-left:10px}50%{margin-left:80px;animation-timing-function:linear}100%{margin-left:100px}}';
  var e1=document.createElement('div');e1.className='k';e1.style.cssText='animation:sh 1s linear -0.25s paused both';root.append(e1);
  var e2=document.createElement('div');e2.className='k';e2.style.cssText='animation:sh 1s step-end -0.25s paused both';root.append(e2);
  L('shared_rule_diff_timing',getComputedStyle(e1).marginLeft+' / '+getComputedStyle(e2).marginLeft);
  e1.remove();e2.remove();
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE end_twice 0.25 = 50px
CASE end_twice 0.5 = 100px
CASE end_twice 0.75 = 150px
CASE middle_twice 0.25 = 40px
CASE middle_twice 0.5 = 80px
CASE middle_twice 0.75 = 90px
CASE middle_out_of_order 0.25 = 40px
CASE middle_out_of_order 0.5 = 80px
CASE middle_out_of_order 0.75 = 90px
CASE opacity_end_twice 0.25 = 0.25
CASE opacity_end_twice 0.5 = 0.5
CASE opacity_end_twice 0.75 = 0.75
CASE opacity_diff_easing 0.25 = 0.1
CASE opacity_diff_easing 0.5 = 0.8
CASE opacity_diff_easing 0.75 = 0.8
CASE transform_end_twice 0.25 = matrix(1, 0, 0, 1, 50, 0)
CASE transform_end_twice 0.5 = matrix(1, 0, 0, 1, 100, 0)
CASE transform_end_twice 0.75 = matrix(1, 0, 0, 1, 150, 0)
CASE filter_end_twice 0.25 = blur(2px)
CASE filter_end_twice 0.5 = blur(4px)
CASE filter_end_twice 0.75 = blur(6px)
CASE custom_end_twice 0.25 = one
CASE custom_end_twice 0.5 = three
CASE custom_end_twice 0.75 = three
CASE longhand_then_shorthand 0.25 = 50px
CASE longhand_then_shorthand 0.5 = 100px
CASE longhand_then_shorthand 0.75 = 150px
CASE diff_easing_no_merge 0.25 = 5px
CASE diff_easing_no_merge 0.5 = 80px
CASE diff_easing_no_merge 0.75 = 80px
CASE comp_unspec_vs_replace 0.25 = 5px
CASE comp_unspec_vs_replace 0.5 = 80px
CASE comp_unspec_vs_replace 0.75 = 90px
CASE same_easing_written_once 0.25 = 40px
CASE same_easing_written_once 0.5 = 80px
CASE same_easing_written_once 0.75 = 90px
CASE important_ignored 0.25 = 25px
CASE important_ignored 0.5 = 50px
CASE important_ignored 0.75 = 75px
CASE revert_layer 0.25 = 5px
CASE revert_layer 0.5 = 10px
CASE revert_layer 0.75 = 15px
CASE opacity_to_written_twice 0.25 = 0.95
CASE opacity_to_written_twice 0.5 = 0.9
CASE opacity_to_written_twice 0.75 = 0.85
CASE opacity_from_written_twice 0.25 = 0.6
CASE opacity_from_written_twice 0.5 = 0.4
CASE opacity_from_written_twice 0.75 = 0.2
CASE later_keyframe_wins 0.25 = 45px
CASE later_keyframe_wins 0.5 = 70px
CASE later_keyframe_wins 0.75 = 95px
CASE custom_later_keyframe_wins 0.25 = two
CASE custom_later_keyframe_wins 0.5 = three
CASE custom_later_keyframe_wins 0.75 = three
CASE animate_no_merge 250 = 5px
CASE animate_no_merge 500 = 80px
CASE animate_no_merge 750 = 90px
CASE cssom_intact = true 100px
CASE cssom_mutate = 20px / 100px
CASE shared_rule_diff_timing = 40px / 0px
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
	echo "browser-keyframes-same-offset-host-test: PASS"
	exit 0
fi
echo "browser-keyframes-same-offset-host-test: FAIL"
exit 1
