#!/bin/sh
# Verifies @keyframes interpolation of mask-position and mask-size across layers,
# including discrete fallbacks, animation-composition: add, background parity,
# shared-style isolation, and restoration after removing the animation.
# Last line: browser-mask-keyframes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-keyframes-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-mask-keyframes-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-mask-keyframes.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
@keyframes k1{from{mask-position:0px 0px;mask-size:10px 10px}to{mask-position:100px 50%;mask-size:110px 50px}}
@keyframes k2{from{mask-position:0px 0px, 10px 10px}to{mask-position:100px 0px}}
@keyframes k3{from{mask-size:auto}to{mask-size:10px 10px}}
@keyframes k4{from{mask-size:cover, 10px 10px}to{mask-size:cover, 20px 20px}}
@keyframes k5{from{mask-position:0px 0px}to{mask-position:right 10px bottom 20px}}
@keyframes k6{from{mask-size:10px 10px, 20px 20px}to{mask-size:20px 20px, 40px 40px, 60px 60px}}
@keyframes k7{from{mask-size:auto 10px}to{mask-size:auto 50px}}
@keyframes k8{to{mask-position:100px 100px}}
@keyframes k9{from{mask-composite:add}to{mask-composite:exclude}}
@keyframes b1{from{background-position:0px 0px;background-size:10px 10px}to{background-position:100px 50%;background-size:110px 50px}}
@keyframes b2{from{background-position:0px 0px, 10px 10px}to{background-position:100px 0px}}
@keyframes ma{from{mask-position:10px 20px}to{mask-position:50px 60px}}
@keyframes ms{from{mask-size:10px 20px}to{mask-size:50px 60px}}
@keyframes mt{to{mask-size:50px 60px}}
@keyframes bt{to{background-size:50px 60px}}
@keyframes mv{from{mask-position:revert-layer;mask-size:revert-layer}to{mask-position:21px 22px, 43px 44px;mask-size:21px 22px, 43px 44px}}
@keyframes bv{from{background-position:revert-layer;background-size:revert-layer}to{background-position:21px 22px, 43px 44px;background-size:21px 22px, 43px 44px}}
@keyframes bs{from{background-size:10px 20px}to{background-size:50px 60px}}
.k{width:50px;height:50px}
.shared{width:50px;height:50px;mask-image:linear-gradient(red,blue);mask-position:10px 20px;mask-size:30px 40px;mask-composite:exclude}
</style><div id=root style="width:200px"></div>
<script>
function L(k,v){console.log('CASE '+k+' = '+v)}
var m='linear-gradient(red,blue)';
function E(css){var e=document.createElement('div');e.className='k';e.style.cssText=css;root.append(e);return e}
onload=function(){
  [['k1',m],['k2',m+','+m],['k3',m],['k4',m+','+m],['k5',m],['k6',m+','+m],['k7',m],['k8',m],['k8',m+','+m],['k9',m]].forEach(function(p,i){
    ['-0.25s','-0.75s'].forEach(function(d){
      var e=E('mask-image:'+p[1]+';animation:'+p[0]+' 1s linear '+d+' paused both'),c=getComputedStyle(e);
      L(p[0]+'_'+i+'_'+d,c.maskPosition+' / '+c.maskSize+' / '+c.maskComposite);
    });
  });
  ['b1','b2'].forEach(function(n){
    var e=E('background-image:'+m+(n=='b2'?','+m:'')+';animation:'+n+' 1s linear -0.25s paused both'),c=getComputedStyle(e);
    L(n,c.backgroundPosition+' / '+c.backgroundSize);
  });
  var a1=E('mask-image:'+m+';mask-position:100px 200px;animation:ma 1s linear -0.25s paused both;animation-composition:add');
  L('add_pos',getComputedStyle(a1).maskPosition);
  var a2=E('mask-image:'+m+';mask-size:100px 200px;animation:ms 1s linear -0.25s paused both;animation-composition:add');
  L('add_size',getComputedStyle(a2).maskSize);
  [['mask','10px auto'],['mask','10px 20px, cover'],['background','10px auto'],['background','10px 20px, cover']].forEach(function(p,i){
    var e=E(p[0]+'-image:'+m+','+m+';'+p[0]+'-size:'+p[1]+';animation:'+(p[0]=='mask'?'ms':'bs')+' 1s linear -0.25s paused both;animation-composition:add');
    L('add_none_'+i,getComputedStyle(e).getPropertyValue(p[0]+'-size'));
  });
  ['mask','background'].forEach(function(p){
    ['s','t'].forEach(function(k){
      var e=E(p+'-image:'+m+';'+p+'-size:10px 20px, auto 40px;animation:'+p[0]+k+' 1s linear -0.25s paused both;animation-composition:add');
      L('extra_layer_'+p+'_'+k,getComputedStyle(e).getPropertyValue(p+'-size'));
    });
    var e=E(p+'-image:'+m+','+m+';'+p+'-position:1px 2px, 3px 4px;'+p+'-size:1px 2px, 3px 4px;animation:'+p[0]+'v 1s linear -0.25s paused both'),c=getComputedStyle(e);
    L('revert_layer_'+p,c.getPropertyValue(p+'-position')+' / '+c.getPropertyValue(p+'-size'));
  });

  var s1=document.createElement('div');s1.className='shared';root.append(s1);
  var s2=document.createElement('div');s2.className='shared';s2.style.animation='k1 1s linear -0.25s paused both';root.append(s2);
  var cs2=getComputedStyle(s2);
  L('shared_anim',cs2.maskPosition+' / '+cs2.maskSize+' / '+cs2.maskComposite);
  var cs1=getComputedStyle(s1);
  L('shared_plain',cs1.maskPosition+' / '+cs1.maskSize+' / '+cs1.maskComposite);

  s2.style.animation='none';
  var cr=getComputedStyle(s2);
  L('restored',cr.maskPosition+' / '+cr.maskSize+' / '+cr.maskComposite);
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE k1_0_-0.25s = 25px 12.5% / 35px 20px / add
CASE k1_0_-0.75s = 75px 37.5% / 85px 40px / add
CASE k2_1_-0.25s = 25px 0px, 32.5px 7.5px / auto, auto / add, add
CASE k2_1_-0.75s = 75px 0px, 77.5px 2.5px / auto, auto / add, add
CASE k3_2_-0.25s = 0% 0% / auto / add
CASE k3_2_-0.75s = 0% 0% / 10px 10px / add
CASE k4_3_-0.25s = 0% 0%, 0% 0% / cover, 12.5px 12.5px / add, add
CASE k4_3_-0.75s = 0% 0%, 0% 0% / cover, 17.5px 17.5px / add, add
CASE k5_4_-0.25s = calc(25% - 2.5px) calc(25% - 5px) / auto / add
CASE k5_4_-0.75s = calc(75% - 7.5px) calc(75% - 15px) / auto / add
CASE k6_5_-0.25s = 0% 0%, 0% 0% / 12.5px 12.5px, 25px 25px / add, add
CASE k6_5_-0.75s = 0% 0%, 0% 0% / 17.5px 17.5px, 35px 35px / add, add
CASE k7_6_-0.25s = 0% 0% / auto 20px / add
CASE k7_6_-0.75s = 0% 0% / auto 40px / add
CASE k8_7_-0.25s = calc(0% + 25px) calc(0% + 25px) / auto / add
CASE k8_7_-0.75s = calc(0% + 75px) calc(0% + 75px) / auto / add
CASE k8_8_-0.25s = calc(0% + 25px) calc(0% + 25px), calc(0% + 25px) calc(0% + 25px) / auto, auto / add, add
CASE k8_8_-0.75s = calc(0% + 75px) calc(0% + 75px), calc(0% + 75px) calc(0% + 75px) / auto, auto / add, add
CASE k9_9_-0.25s = 0% 0% / auto / add
CASE k9_9_-0.75s = 0% 0% / auto / exclude
CASE b1 = 25px 12.5% / 35px 20px
CASE b2 = 25px 0px, 32.5px 7.5px / auto, auto
CASE add_pos = 120px 230px
CASE add_size = 120px 230px
CASE add_none_0 = 20px 30px, 20px 30px
CASE add_none_1 = 20px 30px, 20px 30px
CASE add_none_2 = 20px 30px, 20px 30px
CASE add_none_3 = 20px 30px, 20px 30px
CASE extra_layer_mask_s = 30px 50px
CASE extra_layer_mask_t = 22.5px 35px
CASE revert_layer_mask = 6px 7px, 13px 14px / 6px 7px, 13px 14px
CASE extra_layer_background_s = 30px 50px
CASE extra_layer_background_t = 22.5px 35px
CASE revert_layer_background = 6px 7px, 13px 14px / 6px 7px, 13px 14px
CASE shared_anim = 25px 12.5% / 35px 20px / exclude
CASE shared_plain = 10px 20px / 30px 40px / exclude
CASE restored = 10px 20px / 30px 40px / exclude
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
	echo "browser-mask-keyframes-host-test: PASS"
	exit 0
fi
echo "browser-mask-keyframes-host-test: FAIL"
exit 1
