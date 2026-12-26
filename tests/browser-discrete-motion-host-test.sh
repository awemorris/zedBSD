#!/bin/sh
# Verifies discrete CSS transitions (allow-discrete) for visibility: collapse,
# content-visibility, object-fit, isolation, mix-blend-mode, box-sizing,
# flex-direction, flex-wrap (and flex-flow), text-overflow, table-layout, and
# transform-box, plus non-target guards, end-of-transition collapse retention,
# and mid-transition box-sizing layout.
# Last line: browser-discrete-motion-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-discrete-motion-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-discrete-motion-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-discrete-motion.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>.k{width:50px;height:50px}</style><div id=root style="width:200px"></div>
<script>
function L(k,v){console.log('CASE '+k+' = '+v)}
function E(css){var e=document.createElement('div');e.className='k';e.style.cssText=css;root.append(e);return e}
function X(prop,a,b,tp,ex){
  ['-0.25s','-0.75s'].forEach(function(d){
    var e=E(prop+':'+a+';transition:'+tp+' 1s linear '+d+' '+(ex||''));
    getComputedStyle(e).getPropertyValue(prop);
    e.style.setProperty(prop,b);
    L(prop+' '+a+' > '+b+' by '+tp+' '+(ex||'')+' '+d,getComputedStyle(e).getPropertyValue(prop));
  });
}
onload=function(){
  [['display','block','none'],['float','none','left'],['visibility','visible','collapse'],['visibility','visible','hidden'],
   ['object-fit','fill','cover'],['isolation','auto','isolate'],['mix-blend-mode','normal','multiply'],
   ['box-sizing','content-box','border-box'],['flex-direction','row','column'],['flex-wrap','nowrap','wrap'],
   ['text-overflow','clip','ellipsis'],['table-layout','auto','fixed'],['transform-box','border-box','content-box'],
   ['content-visibility','visible','hidden'],['will-change','auto','transform'],['position','static','relative'],
   ['width','auto','50px'],['height','40px','auto']].forEach(function(p){
    X(p[0],p[1],p[2],p[0],'allow-discrete');
  });
  X('flex-wrap','nowrap','wrap','flex-flow','allow-discrete');
  X('flex-direction','row','column','flex-flow','allow-discrete');
  X('visibility','collapse','visible','visibility');
  X('visibility','collapse','hidden','visibility','allow-discrete');
  X('visibility','hidden','collapse','visibility');
  X('visibility','visible','collapse','visibility');
  X('content-visibility','hidden','visible','content-visibility','allow-discrete');
  X('content-visibility','visible','auto','content-visibility','allow-discrete');
  X('content-visibility','visible','hidden','content-visibility');
  X('object-fit','fill','cover','object-fit');
  X('object-fit','fill','cover','all','allow-discrete');
  X('object-fit','fill','cover','all');
  X('object-fit','fill','cover','width','allow-discrete');

  /* Layout reflects the mid-transition box-sizing value. */
  ['-0.25s','-0.75s'].forEach(function(d){
    var b=E('width:100px;padding:10px;box-sizing:content-box;transition:box-sizing 1s linear '+d+' allow-discrete');
    getComputedStyle(b).boxSizing;
    b.style.boxSizing='border-box';
    L('box_layout_'+d, Math.round(b.getBoundingClientRect().width));
  });

  /* Collapse value persists after the transition ends. */
  var vc=E('visibility:visible;transition:visibility 0.15s linear');
  getComputedStyle(vc).visibility;
  vc.style.visibility='collapse';
  setTimeout(function(){
    L('collapse_after_end', getComputedStyle(vc).visibility);
  }, 500);
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE display block > none by display allow-discrete -0.25s = block
CASE display block > none by display allow-discrete -0.75s = block
CASE float none > left by float allow-discrete -0.25s = none
CASE float none > left by float allow-discrete -0.75s = left
CASE visibility visible > collapse by visibility allow-discrete -0.25s = visible
CASE visibility visible > collapse by visibility allow-discrete -0.75s = visible
CASE visibility visible > hidden by visibility allow-discrete -0.25s = visible
CASE visibility visible > hidden by visibility allow-discrete -0.75s = visible
CASE object-fit fill > cover by object-fit allow-discrete -0.25s = fill
CASE object-fit fill > cover by object-fit allow-discrete -0.75s = cover
CASE isolation auto > isolate by isolation allow-discrete -0.25s = auto
CASE isolation auto > isolate by isolation allow-discrete -0.75s = isolate
CASE mix-blend-mode normal > multiply by mix-blend-mode allow-discrete -0.25s = normal
CASE mix-blend-mode normal > multiply by mix-blend-mode allow-discrete -0.75s = multiply
CASE box-sizing content-box > border-box by box-sizing allow-discrete -0.25s = content-box
CASE box-sizing content-box > border-box by box-sizing allow-discrete -0.75s = border-box
CASE flex-direction row > column by flex-direction allow-discrete -0.25s = row
CASE flex-direction row > column by flex-direction allow-discrete -0.75s = column
CASE flex-wrap nowrap > wrap by flex-wrap allow-discrete -0.25s = nowrap
CASE flex-wrap nowrap > wrap by flex-wrap allow-discrete -0.75s = wrap
CASE text-overflow clip > ellipsis by text-overflow allow-discrete -0.25s = clip
CASE text-overflow clip > ellipsis by text-overflow allow-discrete -0.75s = ellipsis
CASE table-layout auto > fixed by table-layout allow-discrete -0.25s = auto
CASE table-layout auto > fixed by table-layout allow-discrete -0.75s = fixed
CASE transform-box border-box > content-box by transform-box allow-discrete -0.25s = border-box
CASE transform-box border-box > content-box by transform-box allow-discrete -0.75s = content-box
CASE content-visibility visible > hidden by content-visibility allow-discrete -0.25s = visible
CASE content-visibility visible > hidden by content-visibility allow-discrete -0.75s = visible
CASE will-change auto > transform by will-change allow-discrete -0.25s = transform
CASE will-change auto > transform by will-change allow-discrete -0.75s = transform
CASE position static > relative by position allow-discrete -0.25s = static
CASE position static > relative by position allow-discrete -0.75s = relative
CASE width auto > 50px by width allow-discrete -0.25s = 200px
CASE width auto > 50px by width allow-discrete -0.75s = 50px
CASE height 40px > auto by height allow-discrete -0.25s = 40px
CASE height 40px > auto by height allow-discrete -0.75s = 0px
CASE flex-wrap nowrap > wrap by flex-flow allow-discrete -0.25s = nowrap
CASE flex-wrap nowrap > wrap by flex-flow allow-discrete -0.75s = wrap
CASE flex-direction row > column by flex-flow allow-discrete -0.25s = row
CASE flex-direction row > column by flex-flow allow-discrete -0.75s = column
CASE visibility collapse > visible by visibility  -0.25s = visible
CASE visibility collapse > visible by visibility  -0.75s = visible
CASE visibility collapse > hidden by visibility allow-discrete -0.25s = collapse
CASE visibility collapse > hidden by visibility allow-discrete -0.75s = hidden
CASE visibility hidden > collapse by visibility  -0.25s = collapse
CASE visibility hidden > collapse by visibility  -0.75s = collapse
CASE visibility visible > collapse by visibility  -0.25s = visible
CASE visibility visible > collapse by visibility  -0.75s = visible
CASE content-visibility hidden > visible by content-visibility allow-discrete -0.25s = visible
CASE content-visibility hidden > visible by content-visibility allow-discrete -0.75s = visible
CASE content-visibility visible > auto by content-visibility allow-discrete -0.25s = visible
CASE content-visibility visible > auto by content-visibility allow-discrete -0.75s = auto
CASE content-visibility visible > hidden by content-visibility  -0.25s = hidden
CASE content-visibility visible > hidden by content-visibility  -0.75s = hidden
CASE object-fit fill > cover by object-fit  -0.25s = cover
CASE object-fit fill > cover by object-fit  -0.75s = cover
CASE object-fit fill > cover by all allow-discrete -0.25s = fill
CASE object-fit fill > cover by all allow-discrete -0.75s = cover
CASE object-fit fill > cover by all  -0.25s = cover
CASE object-fit fill > cover by all  -0.75s = cover
CASE object-fit fill > cover by width allow-discrete -0.25s = cover
CASE object-fit fill > cover by width allow-discrete -0.75s = cover
CASE box_layout_-0.25s = 120
CASE box_layout_-0.75s = 100
CASE collapse_after_end = collapse
EXP

for mode in "" "--threads"; do
	label=${mode:-single}
	timeout 60 "$browser" --run --settle-ms=900 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/test.html" 2>&1 | sed -n 's/.*\(CASE .*\)/\1/p' > "$work/got-$label.txt"
	if ! diff -u "$work/expected.txt" "$work/got-$label.txt"; then
		echo "FAIL: mode=$label"
		failures=$((failures + 1))
	fi
done

if [ "$failures" -eq 0 ]; then
	echo "browser-discrete-motion-host-test: PASS"
	exit 0
fi
echo "browser-discrete-motion-host-test: FAIL"
exit 1
