#!/bin/sh
# Verifies @keyframes interpolation and composition of offset-distance,
# offset-rotate, offset-anchor, offset-position, and offset-path (path(),
# ray(), and basic shapes), including shorthand, Element.animate, zoom,
# revert-layer, !important, shared-style isolation, and restoration, the
# centers added rays write, and the values at the ends of an interval.
# Last line: browser-offset-keyframes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-offset-keyframes-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-offset-keyframes-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-offset-keyframes.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style id=st></style>
<style>
.k{position:absolute;left:0;top:0;width:20px;height:10px;font-size:10px}
.shared{position:absolute;left:0;top:0;width:20px;height:10px;offset-path:path("M 0 0 L 100 0");offset-distance:20%;offset-rotate:auto 10deg}
#root{position:relative;width:200px;height:100px}
</style>
<div id=root></div>
<script>
var n=0,P1='path("M 0 0 L 100 0")',P2='path("M 0 40 L 200 80")';
function L(k,v){console.log('CASE '+k+' = '+v)}
function V(e,p){return getComputedStyle(e).getPropertyValue(p)}
function KF(name,prop,kf,own,ex,times){
  (times||[.25,.75]).forEach(function(t){
    n++;st.textContent='@keyframes o'+n+'{'+kf+'}';
    var e=document.createElement('div');e.className='k';
    e.style.cssText='offset-path:'+P1+';offset-distance:50%;'+(own||'')+';animation:o'+n+' 1s linear -'+t+'s paused both;'+(ex||'');
    root.append(e);
    L(name+' '+t,V(e,prop));
    e.remove();
  });
}
onload=function(){
  KF('dist_pct','offset-distance','from{offset-distance:0%}to{offset-distance:100%}');
  KF('dist_neg','offset-distance','from{offset-distance:-10px}to{offset-distance:30px}');
  KF('dist_mix','offset-distance','from{offset-distance:10px}to{offset-distance:50%}');
  KF('rot_fixed','offset-rotate','from{offset-rotate:0deg}to{offset-rotate:90deg}');
  KF('rot_auto_rev','offset-rotate','from{offset-rotate:auto}to{offset-rotate:reverse}');
  KF('rot_mismatch','offset-rotate','from{offset-rotate:auto}to{offset-rotate:90deg}');
  KF('anchor_pos','offset-anchor','from{offset-anchor:0px 0px}to{offset-anchor:40px 20px}');
  KF('anchor_auto','offset-anchor','from{offset-anchor:auto}to{offset-anchor:40px 20px}');
  KF('pos_mix','offset-position','from{offset-position:0px 0px}to{offset-position:40px 20px}');
  KF('pos_normal','offset-position','from{offset-position:normal}to{offset-position:40px 20px}');
  KF('path_abs','offset-path','from{offset-path:'+P1+'}to{offset-path:'+P2+'}');
  KF('path_rel','offset-path','from{offset-path:path("m 0 0 l 100 0 l 10 20")}to{offset-path:path("M 20 20 L 100 40 L 200 40")}');
  KF('path_repeat','offset-path','from{offset-path:path("M 0 0 L 100 0 200 0")}to{offset-path:path("M 0 0 L 100 40 L 200 80")}');
  KF('path_arc_flags','offset-path','from{offset-path:path("M 0 0 A 50 50 0 0 1 100 0")}to{offset-path:path("M 0 0 A 50 50 0 1 0 100 0")}',null,null,[.25,.5,.75]);
  KF('path_hv_mismatch','offset-path','from{offset-path:'+P1+'}to{offset-path:path("M 0 0 H 100")}');
  KF('path_single_cmd','offset-path','from{offset-path:path("M 0 0")}to{offset-path:path("M 40 20")}');
  KF('path_empty','offset-path','from{offset-path:path("")}to{offset-path:'+P2+'}');
  KF('ray_angle','offset-path','from{offset-path:ray(0deg)}to{offset-path:ray(1turn)}');
  KF('ray_at_half','offset-path','from{offset-path:ray(0deg at 0px 0px)}to{offset-path:ray(90deg)}');
  KF('ray_mismatch','offset-path','from{offset-path:ray(0deg)}to{offset-path:ray(90deg contain)}');
  KF('shape_circle','offset-path','from{offset-path:circle(10px)}to{offset-path:circle(50px)}');
  KF('to_only','offset-path','to{offset-path:'+P2+'}');
  KF('shorthand','offset','from{offset:'+P1+' 0px 0deg}to{offset:'+P2+' 100px 90deg}');
  KF('zoom_path','offset-path','from{offset-path:'+P1+'}to{offset-path:'+P2+'}','zoom:2');
  KF('zoom_dist','offset-distance','from{offset-distance:0px}to{offset-distance:80px}','zoom:2');
  KF('revert_layer','offset-distance','from{offset-distance:0%}to{offset-distance:revert-layer}');
  KF('important','offset-distance','from{offset-distance:0%}to{offset-distance:100%}','offset-distance:30% !important');
  KF('add_dist','offset-distance','from{offset-distance:20px}to{offset-distance:40px}','offset-distance:10px','animation-composition:add');
  KF('add_rot','offset-rotate','from{offset-rotate:auto 10deg}to{offset-rotate:auto 50deg}','offset-rotate:auto 30deg','animation-composition:add');
  KF('add_ray','offset-path','from{offset-path:ray(20deg)}to{offset-path:ray(40deg)}','offset-path:ray(10deg)','animation-composition:add');
  KF('add_path_replace','offset-path','from{offset-path:'+P1+'}to{offset-path:'+P2+'}','offset-path:'+P1,'animation-composition:add');

  KF('add_ray_under_at','offset-path','from{offset-path:ray(20deg)}to{offset-path:ray(40deg)}','offset-path:ray(10deg at 10px 20px)','animation-composition:add');
  KF('add_ray_value_at','offset-path','from{offset-path:ray(20deg at 10% 20px)}to{offset-path:ray(40deg at 30px 40%)}','offset-path:ray(10deg)','animation-composition:add');
  KF('ray_at_from_ends','offset-path','from{offset-path:ray(20deg at 10px 20px)}to{offset-path:ray(40deg)}',null,null,[0,.5,1]);
  KF('ray_at_to_start','offset-path','from{offset-path:ray(20deg)}to{offset-path:ray(40deg at 10px 20px)}',null,null,[0]);
  KF('shape_at_end','offset-path','from{offset-path:circle(43px)}to{offset-path:circle(5px at 10px 76%)}',null,'animation-timing-function:steps(2)',[.25,.75]);
  KF('ease_start','offset-distance','from{offset-distance:30%}to{offset-distance:40px}',null,'animation-timing-function:ease',[0]);
  KF('two_at_end','offset-distance','from{offset-distance:0px}100%{offset-distance:194px;animation-composition:add}100%{offset-distance:0.5em}','offset-distance:calc(7% - 1px)',null,[1]);
  KF('two_at_end_ray','offset-path','from{offset-path:ray(10deg)}100%{offset-path:ray(30deg at 17% 58px);animation-timing-function:step-end}100%{offset-path:ray(50deg at 87px 70%)}',null,null,[1]);

  // Element.animate
  var ea=document.createElement('div');ea.className='k';root.append(ea);
  var a=ea.animate([{offsetPath:P1,offsetDistance:'0%',offsetRotate:'0deg'},{offsetPath:P2,offsetDistance:'100%',offsetRotate:'90deg'}],{duration:1000,fill:'both'});
  a.pause();a.currentTime=250;
  L('animate_250',V(ea,'offset-path')+' / '+V(ea,'offset-distance')+' / '+V(ea,'offset-rotate'));
  a.cancel();ea.remove();

  // Shared style isolation & restoration on animation removal
  st.textContent='@keyframes sh{from{offset-path:'+P1+'}to{offset-path:'+P2+'}}';
  var s1=document.createElement('div');s1.className='shared';root.append(s1);
  var s2=document.createElement('div');s2.className='shared';s2.style.animation='sh 1s linear -0.5s paused both';root.append(s2);
  L('shared_anim',V(s2,'offset-path'));
  L('shared_plain',V(s1,'offset-path'));
  s2.style.animation='none';
  L('restored',V(s2,'offset-path'));
  s1.remove();s2.remove();
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE dist_pct 0.25 = 25%
CASE dist_pct 0.75 = 75%
CASE dist_neg 0.25 = 0px
CASE dist_neg 0.75 = 20px
CASE dist_mix 0.25 = calc(12.5% + 7.5px)
CASE dist_mix 0.75 = calc(37.5% + 2.5px)
CASE rot_fixed 0.25 = 22.5deg
CASE rot_fixed 0.75 = 67.5deg
CASE rot_auto_rev 0.25 = auto 45deg
CASE rot_auto_rev 0.75 = auto 135deg
CASE rot_mismatch 0.25 = auto 0deg
CASE rot_mismatch 0.75 = 90deg
CASE anchor_pos 0.25 = 10px 5px
CASE anchor_pos 0.75 = 30px 15px
CASE anchor_auto 0.25 = auto
CASE anchor_auto 0.75 = 40px 20px
CASE pos_mix 0.25 = 10px 5px
CASE pos_mix 0.75 = 30px 15px
CASE pos_normal 0.25 = normal
CASE pos_normal 0.75 = 40px 20px
CASE path_abs 0.25 = path("M 0 10 L 125 20")
CASE path_abs 0.75 = path("M 0 30 L 175 60")
CASE path_rel 0.25 = path("M 5 5 L 100 10 L 132.5 25")
CASE path_rel 0.75 = path("M 15 15 L 100 30 L 177.5 35")
CASE path_repeat 0.25 = path("M 0 0 L 100 10 L 200 20")
CASE path_repeat 0.75 = path("M 0 0 L 100 30 L 200 60")
CASE path_arc_flags 0.25 = path("M 0 0 A 50 50 0 1 1 100 0")
CASE path_arc_flags 0.5 = path("M 0 0 A 50 50 0 1 1 100 0")
CASE path_arc_flags 0.75 = path("M 0 0 A 50 50 0 1 1 100 0")
CASE path_hv_mismatch 0.25 = path("M 0 0 L 100 0")
CASE path_hv_mismatch 0.75 = path("M 0 0 H 100")
CASE path_single_cmd 0.25 = path("M 10 5")
CASE path_single_cmd 0.75 = path("M 30 15")
CASE path_empty 0.25 = path("M 0 10 L 125 20")
CASE path_empty 0.75 = path("M 0 30 L 175 60")
CASE ray_angle 0.25 = ray(90deg)
CASE ray_angle 0.75 = ray(270deg)
CASE ray_at_half 0.25 = ray(22.5deg at 12.5% 12.5%)
CASE ray_at_half 0.75 = ray(67.5deg at 37.5% 37.5%)
CASE ray_mismatch 0.25 = ray(0deg)
CASE ray_mismatch 0.75 = ray(90deg contain)
CASE shape_circle 0.25 = circle(20px)
CASE shape_circle 0.75 = circle(40px)
CASE to_only 0.25 = path("M 0 10 L 125 20")
CASE to_only 0.75 = path("M 0 30 L 175 60")
CASE shorthand 0.25 = path("M 0 10 L 125 20") 25px 22.5deg
CASE shorthand 0.75 = path("M 0 30 L 175 60") 75px 67.5deg
CASE zoom_path 0.25 = path("M 0 10 L 125 20")
CASE zoom_path 0.75 = path("M 0 30 L 175 60")
CASE zoom_dist 0.25 = 20px
CASE zoom_dist 0.75 = 60px
CASE revert_layer 0.25 = 12.5%
CASE revert_layer 0.75 = 37.5%
CASE important 0.25 = 30%
CASE important 0.75 = 30%
CASE add_dist 0.25 = 35px
CASE add_dist 0.75 = 45px
CASE add_rot 0.25 = auto 50deg
CASE add_rot 0.75 = auto 70deg
CASE add_ray 0.25 = ray(35deg)
CASE add_ray 0.75 = ray(45deg)
CASE add_path_replace 0.25 = path("M 0 10 L 125 20")
CASE add_path_replace 0.75 = path("M 0 30 L 175 60")
CASE add_ray_under_at 0.25 = ray(35deg at calc(50% + 10px) calc(50% + 20px))
CASE add_ray_under_at 0.75 = ray(45deg at calc(50% + 10px) calc(50% + 20px))
CASE add_ray_value_at 0.25 = ray(35deg at calc(57.5% + 7.5px) calc(60% + 15px))
CASE add_ray_value_at 0.75 = ray(45deg at calc(52.5% + 22.5px) calc(80% + 5px))
CASE ray_at_from_ends 0 = ray(20deg at calc(0% + 10px) calc(0% + 20px))
CASE ray_at_from_ends 0.5 = ray(30deg at calc(25% + 5px) calc(25% + 10px))
CASE ray_at_from_ends 1 = ray(40deg)
CASE ray_at_to_start 0 = ray(20deg)
CASE shape_at_end 0.25 = circle(43px)
CASE shape_at_end 0.75 = circle(24px at calc(25% + 5px) 63%)
CASE ease_start 0 = 30%
CASE two_at_end 1 = 5px
CASE two_at_end_ray 1 = ray(50deg at calc(0% + 87px) 70%)
CASE animate_250 = path("M 0 10 L 125 20") / 25% / 22.5deg
CASE shared_anim = path("M 0 20 L 150 40")
CASE shared_plain = path("M 0 0 L 100 0")
CASE restored = path("M 0 0 L 100 0")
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
	echo "browser-offset-keyframes-host-test: PASS"
	exit 0
fi
echo "browser-offset-keyframes-host-test: FAIL"
exit 1
