#!/bin/sh
# Verifies interpolation and composition of the transform property between
# lists that do not have the same functions: pairs by kind from the start and
# one matrix from the first pair of two kinds, rotations about two axes and in
# depth, perspective() by the reciprocals of its distances, matrices with no
# inverse, accumulation, and element.animate.  Then the same of the rotate
# property: rotations about two axes, none, the ends (angles past a half turn
# kept at them) and addition.
# Last line: browser-transform-list-mix-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transform-list-mix-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-transform-list-mix-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-transform-list-mix.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style id=st></style>
<style>
.k{position:absolute;left:0;top:0;width:200px;height:100px}
#root{position:relative;width:400px;height:200px}
</style>
<div id=root></div>
<script>
var n=0;
function L(k,v){console.log('CASE '+k+' = '+v)}
function KF(name,from,to,times,own,composite){
  times.forEach(function(t){
    n++;st.textContent='@keyframes k'+n+'{from{transform:'+from+'}to{transform:'+to+'}}';
    var e=document.createElement('div');e.className='k';
    e.style.cssText=(own?'transform:'+own+';':'')+'animation:k'+n+' 1s linear -'+t+'s paused both;'+(composite?'animation-composition:'+composite:'');
    root.append(e);
    L(name+' '+t,getComputedStyle(e).transform);
    e.remove();
  });
}
function KR(name,keys,times,own){
  times.forEach(function(t){
    n++;st.textContent='@keyframes k'+n+'{'+keys+'}';
    var e=document.createElement('div');e.className='k';
    e.style.cssText=(own?'rotate:'+own+';':'')+'animation:k'+n+' 1s linear -'+t+'s paused both';
    root.append(e);
    L(name+' '+t,getComputedStyle(e).rotate);
    e.remove();
  });
}
onload=function(){
  KF('pad_rotate','translate(100px)','translate(200px) rotate(720deg)',[.25]);
  KF('two_axes','rotateX(0deg)','rotateY(900deg)',[.25]);
  KF('perspective','scaleZ(2)','scaleZ(2) perspective(500px)',[.25]);
  KF('matrix3d','matrix3d(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1)','matrix3d(2,0,0,0, 0,2,0,0, 0,0,3,0, 10,20,30,1)',[.5]);
  KF('accumulate_skew','skewY(45deg)','skewY(45deg)',[.5],'skewX(45deg)','accumulate');
  KF('singular','matrix(1, 1, 0, 0, 0, 0) translate(100px)','matrix(1, 0, 0, 1, 0, 0) translate(200px)',[.25,.75]);
  KF('matrix_pair','matrix(1, 0, 0, 1, 0, 0) rotate(0deg)','matrix(2, 0, 0, 2, 0, 0) rotate(360deg)',[.5]);
  KF('percent','none','translate(50%)',[.5]);
  KR('rotate_before','from{rotate:45deg;animation-timing-function:linear(-1,-1)}to{rotate:-1 1 0 60deg}',[.5]);
  KR('rotate_none_start','from{rotate:none}to{rotate:7 -8 9 400grad}',[0]);
  KR('rotate_two_axes','from{rotate:1 0 0 90deg}to{rotate:0 0 1 90deg}',[.5]);
  KR('rotate_add_one_axis','from{rotate:2 4 6 270deg;animation-composition:add}to{rotate:2 4 6 270deg;animation-composition:add}',[.5],'1 2 3 90deg');
  KR('rotate_add_no_turn','from{rotate:1 1 0 90deg;animation-composition:add}to{rotate:1 1 0 90deg;animation-composition:add}',[.5],'1 0 0 0deg');
  KR('rotate_ends','from{rotate:1 1 0 200deg}to{rotate:0 1 1 270deg}',[0,1]);
  KR('rotate_whole_turn','from{rotate:0deg}to{rotate:360deg}',[0,1]);
  var ea=document.createElement('div');ea.className='k';root.append(ea);
  var a=ea.animate([{transform:'translate(100px)'},{transform:'translate(200px) rotate(720deg)'}],{duration:1000,fill:'both'});
  a.pause();a.currentTime=250;
  L('animate',getComputedStyle(ea).transform);
  a.cancel();ea.remove();
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE pad_rotate 0.25 = matrix(-1, 0, 0, -1, 125, 0)
CASE two_axes 0.25 = matrix3d(-0.707107, 0, 0.707107, 0, 0, 1, 0, 0, -0.707107, 0, -0.707107, 0, 0, 0, 0, 1)
CASE perspective 0.25 = matrix3d(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2, -0.0005, 0, 0, 0, 1)
CASE matrix3d 0.5 = matrix3d(1.5, 0, 0, 0, 0, 1.5, 0, 0, 0, 0, 2, 0, 5, 10, 15, 1)
CASE accumulate_skew 0.5 = matrix(1, 1, 0.5, 1.5, 0, 0)
CASE singular 0.25 = matrix(1, 1, 0, 0, 100, 100)
CASE singular 0.75 = matrix(1, 0, 0, 1, 200, 0)
CASE matrix_pair 0.5 = matrix(-1.5, 0, 0, -1.5, 0, 0)
CASE percent 0.5 = matrix(1, 0, 0, 1, 50, 0)
CASE rotate_before 0.5 = 0.447214 -0.447214 0.774597 104.478deg
CASE rotate_none_start 0 = 0.502571 -0.574367 0.646162 0deg
CASE rotate_two_axes 0.5 = 0.707107 0 0.707107 70.5288deg
CASE rotate_add_one_axis 0.5 = 0.267261 0.534522 0.801784 360deg
CASE rotate_add_no_turn 0.5 = 0.707107 0.707107 0 90deg
CASE rotate_ends 0 = 0.707107 0.707107 0 200deg
CASE rotate_ends 1 = 0 0.707107 0.707107 270deg
CASE rotate_whole_turn 0 = 0deg
CASE rotate_whole_turn 1 = 360deg
CASE animate = matrix(-1, 0, 0, -1, 125, 0)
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
	echo "browser-transform-list-mix-host-test: PASS"
	exit 0
fi
echo "browser-transform-list-mix-host-test: FAIL"
exit 1
