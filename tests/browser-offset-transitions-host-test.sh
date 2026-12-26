#!/bin/sh
# Verifies CSS transitions of offset-distance, offset-rotate, offset-anchor,
# offset-position, and offset-path (path() and ray()), including shorthand
# offset, allow-discrete, reversal, zoom, non-matching transition-property,
# and mid-transition stylesheet/DOM mutations.
# Last line: browser-offset-transitions-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-offset-transitions-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-offset-transitions-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-offset-transitions.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>.k{position:absolute;left:0;top:0;width:20px;height:10px;font-size:10px}#root{position:relative;width:200px;height:100px}</style>
<div id=root></div>
<script>
var P1='path("M 0 0 L 100 0")',P2='path("M 0 40 L 200 80")';
function L(k,v){console.log('CASE '+k+' = '+v)}
function V(e,p){return getComputedStyle(e).getPropertyValue(p)}
function TR(name,prop,a,b,tp,ex,own){
  [.25,.75].forEach(function(t){
    var e=document.createElement('div');e.className='k';
    e.style.cssText='offset-path:'+P1+';offset-distance:50%;'+(own||'')+';'+prop+':'+a+';transition:'+tp+' 1s linear -'+t+'s '+(ex||'');
    root.append(e);
    V(e,prop);
    e.style.setProperty(prop,b);
    L(name+' '+t,V(e,prop));
    e.remove();
  });
}
onload=function(){
  TR('dist_pct','offset-distance','0%','100%','offset-distance');
  TR('dist_neg','offset-distance','-10px','30px','offset-distance');
  TR('dist_shorthand','offset-distance','0%','100%','offset');
  TR('dist_all','offset-distance','0%','100%','all');
  TR('dist_wrong_prop','offset-distance','0%','100%','opacity');
  TR('dist_same','offset-distance','10px','10px','all');
  TR('rot_fixed','offset-rotate','0deg','90deg','offset');
  TR('rot_auto_rev','offset-rotate','auto','reverse','offset-rotate');
  TR('rot_mismatch','offset-rotate','auto','90deg','offset-rotate');
  TR('rot_discrete','offset-rotate','auto','90deg','offset-rotate','allow-discrete');
  TR('anchor_pos','offset-anchor','0px 0px','40px 20px','offset');
  TR('anchor_auto','offset-anchor','auto','40px 20px','offset-anchor');
  TR('anchor_discrete','offset-anchor','auto','40px 20px','offset-anchor','allow-discrete');
  TR('pos_mix','offset-position','0px 0px','40px 20px','offset');
  TR('pos_normal','offset-position','normal','40px 20px','offset-position');
  TR('pos_discrete','offset-position','normal','40px 20px','offset-position','allow-discrete');
  TR('path_abs','offset-path',P1,P2,'offset-path');
  TR('path_rel','offset-path','path("m 0 0 l 100 0")','path("M 20 20 L 200 40")','offset');
  TR('path_same','offset-path',P1,P1,'offset-path');
  TR('path_rel_eq','offset-path','path("M 0 0 L 9 9")','path("m0,0 l9,9")','offset-path');
  TR('path_none_discrete','offset-path','none',P1,'offset-path','allow-discrete');
  TR('path_mismatch_discrete','offset-path',P1,'path("M 0 0 L 9 9 L 5 5")','offset-path','allow-discrete');
  TR('ray_angle','offset-path','ray(0deg)','ray(90deg)','offset-path');
  TR('ray_at','offset-path','ray(0deg at 0px 0px)','ray(90deg)','offset-path');
  TR('ray_mismatch','offset-path','ray(0deg)','ray(90deg contain)','offset-path');
  TR('zoom_dist','offset-distance','0px','80px','offset-distance','','zoom:2;');
  TR('zoom_path','offset-path',P1,P2,'offset-path','','zoom:2;');

  // At the start of a transition a ray's "at" is written as the start wrote it
  [['ray_start_from','ray(20deg at 10px 20px)','ray(40deg)'],['ray_start_to','ray(20deg)','ray(40deg at 10px 20px)']].forEach(function(c){
    var e=document.createElement('div');e.className='k';
    e.style.cssText='offset-path:'+c[1]+';transition:offset-path 1s linear';
    root.append(e);
    V(e,'offset-path');
    e.style.offsetPath=c[2];
    L(c[0],V(e,'offset-path'));
    e.remove();
  });

  // Reversal starts from the current intermediate value
  var rev=document.createElement('div');rev.className='k';
  rev.style.cssText='offset-path:'+P1+';transition:offset-path 1s linear -0.25s';
  root.append(rev);V(rev,'offset-path');
  rev.style.offsetPath=P2;var mid=V(rev,'offset-path');
  rev.style.offsetPath=P1;var back=V(rev,'offset-path');
  L('way_back',mid+' then '+back);
  rev.remove();

  // Mid-transition stylesheet add/remove, detach, adoptedStyleSheets stability
  var st=document.createElement('style');document.head.append(st);
  var mut=document.createElement('div');mut.className='k';
  mut.style.cssText='offset-path:'+P1+';transition:offset-path 1s linear -0.25s';
  root.append(mut);V(mut,'offset-path');
  mut.style.offsetPath=P2;var m1=V(mut,'offset-path');
  st.textContent='.unused{color:red}';
  var m2=V(mut,'offset-path');
  st.remove();
  if (typeof CSSStyleSheet==='function' && 'adoptedStyleSheets' in document) {
    var sh=new CSSStyleSheet();sh.replaceSync('.unused2{color:blue}');
    document.adoptedStyleSheets=[sh];
    V(mut,'offset-path');
    document.adoptedStyleSheets=[];
  }
  mut.remove();
  L('mut_stable',(m1===P1 || m1.indexOf('M 0 10 L 125 20')>=0) && m2.indexOf('M 0 10 L 125 20')>=0 ? 'ok' : m1+'|'+m2);

  // Simultaneous font-size + offset-path transition exercises css_motions_keep_moved
  [['path',P1,P2],['ray','ray(0deg at 0px 0px)','ray(90deg at 40px 20px)']].forEach(function(p){
    var e=document.createElement('div');e.className='k';
    e.style.cssText='font-size:10px;width:2em;offset-path:'+p[1]+';transition:font-size 1s linear -0.25s, offset-path 1s linear -0.25s';
    root.append(e);
    V(e,'offset-path');
    e.style.fontSize='30px';
    e.style.offsetPath=p[2];
    L('keep_moved_'+p[0],V(e,'font-size')+' / '+V(e,'offset-path'));
    e.remove();
  });
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE dist_pct 0.25 = 25%
CASE dist_pct 0.75 = 75%
CASE dist_neg 0.25 = 0px
CASE dist_neg 0.75 = 20px
CASE dist_shorthand 0.25 = 25%
CASE dist_shorthand 0.75 = 75%
CASE dist_all 0.25 = 25%
CASE dist_all 0.75 = 75%
CASE dist_wrong_prop 0.25 = 100%
CASE dist_wrong_prop 0.75 = 100%
CASE dist_same 0.25 = 10px
CASE dist_same 0.75 = 10px
CASE rot_fixed 0.25 = 22.5deg
CASE rot_fixed 0.75 = 67.5deg
CASE rot_auto_rev 0.25 = auto 45deg
CASE rot_auto_rev 0.75 = auto 135deg
CASE rot_mismatch 0.25 = 90deg
CASE rot_mismatch 0.75 = 90deg
CASE rot_discrete 0.25 = auto 0deg
CASE rot_discrete 0.75 = 90deg
CASE anchor_pos 0.25 = 10px 5px
CASE anchor_pos 0.75 = 30px 15px
CASE anchor_auto 0.25 = 40px 20px
CASE anchor_auto 0.75 = 40px 20px
CASE anchor_discrete 0.25 = auto
CASE anchor_discrete 0.75 = 40px 20px
CASE pos_mix 0.25 = 10px 5px
CASE pos_mix 0.75 = 30px 15px
CASE pos_normal 0.25 = 40px 20px
CASE pos_normal 0.75 = 40px 20px
CASE pos_discrete 0.25 = normal
CASE pos_discrete 0.75 = 40px 20px
CASE path_abs 0.25 = path("M 0 10 L 125 20")
CASE path_abs 0.75 = path("M 0 30 L 175 60")
CASE path_rel 0.25 = path("M 5 5 L 125 10")
CASE path_rel 0.75 = path("M 15 15 L 175 30")
CASE path_same 0.25 = path("M 0 0 L 100 0")
CASE path_same 0.75 = path("M 0 0 L 100 0")
CASE path_rel_eq 0.25 = path("M 0 0 L 9 9")
CASE path_rel_eq 0.75 = path("M 0 0 L 9 9")
CASE path_none_discrete 0.25 = none
CASE path_none_discrete 0.75 = path("M 0 0 L 100 0")
CASE path_mismatch_discrete 0.25 = path("M 0 0 L 100 0")
CASE path_mismatch_discrete 0.75 = path("M 0 0 L 9 9 L 5 5")
CASE ray_angle 0.25 = ray(22.5deg)
CASE ray_angle 0.75 = ray(67.5deg)
CASE ray_at 0.25 = ray(22.5deg at 12.5% 12.5%)
CASE ray_at 0.75 = ray(67.5deg at 37.5% 37.5%)
CASE ray_mismatch 0.25 = ray(90deg contain)
CASE ray_mismatch 0.75 = ray(90deg contain)
CASE zoom_dist 0.25 = 20px
CASE zoom_dist 0.75 = 60px
CASE zoom_path 0.25 = path("M 0 10 L 125 20")
CASE zoom_path 0.75 = path("M 0 30 L 175 60")
CASE ray_start_from = ray(20deg at calc(0% + 10px) calc(0% + 20px))
CASE ray_start_to = ray(20deg)
CASE way_back = path("M 0 10 L 125 20") then path("M 0 7.5 L 118.75 15")
CASE mut_stable = ok
CASE keep_moved_path = 15px / path("M 0 10 L 125 20")
CASE keep_moved_ray = 15px / ray(22.5deg at 10px 5px)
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
	echo "browser-offset-transitions-host-test: PASS"
	exit 0
fi
echo "browser-offset-transitions-host-test: FAIL"
exit 1
