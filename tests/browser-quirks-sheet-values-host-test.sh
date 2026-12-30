#!/bin/sh
# Checks the values of a page without a doctype: its style sheets, linked or
# not, and its style attributes take lengths without a unit and colors without
# a #, also through var(), @media, @keyframes and the CSSOM; CSS.supports(), a
# frame with a doctype and a page with one do not.
# Last line: browser-quirks-sheet-values-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-quirks-sheet-values-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-quirks-sheet-values-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-quirks-sheet-values.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/quirks.html" <<'HTML'
<script>function R(n,v){console.log("RES "+n+"="+v)}
function S(id){var c=getComputedStyle(document.getElementById(id));return [c.width,c.color,c.marginLeft,c.fontSize,c.letterSpacing,c.paddingTop,c.borderTopWidth,c.top].join()}</script>
<link rel=stylesheet href="data:text/css,%23l{width:70;height:12;color:abc}">
<style>#a{width:50;color:00ff00;margin:5;position:relative;top:7}#e{WIDTH:44;letter-spacing:3}
#v{--w:30;width:var(--w)}#n{line-height:20;flex-basis:20;outline-width:3;width:calc(5);border:4 solid;border-width:6;font:20 serif}
@media all{#m{width:60;padding:4}} @supports (width:5){#m{height:9}}
#c{clip:rect(1,2,3,4);position:absolute;background:00ff00;border-color:123;border-style:solid}
@keyframes k{from{width:80}to{width:80}}#k{animation:k 100s linear}</style>
<div id=a style="height:20;background:ff0000">x</div><p id=b style="margin-left:33;font-size:20">y</p><table id=t width=100><tr><td id=e>z</table>
<div id=l>l</div><div id=v>v</div><div id=n>n</div><div id=m>m</div><div id=c>c</div><div id=k>k</div>
<iframe id=f srcdoc="<!doctype html><style>#a{width:50}</style><div id=a>q</div>"></iframe>
<svg width=20 height=20><style>#r{width:5}</style><rect id=r width=9 height=9 /></svg>
<script>
"abelvmkr".split("").forEach(function(i){R(i,S(i))});
var c=getComputedStyle(document.getElementById("c"));R("c",[c.clip,c.backgroundColor,c.borderTopColor]);
a.style.width='91';R("set",a.style.width+","+getComputedStyle(a).width);
a.style.color='zz';a.style.lineHeight='3';R("css",a.style.cssText);
R("sup",CSS.supports("width","5")+","+CSS.supports("width:5"));
var st=document.querySelectorAll("style")[0].sheet;st.insertRule("#b{width:120}",0);R("ins",getComputedStyle(b).width);
R("rule",st.cssRules[1].style.width+"|"+st.cssRules[1].cssText);
onload=function(){R("frame",f.contentWindow.getComputedStyle(f.contentDocument.getElementById("a")).width!=="50px");R("done",document.compatMode)}
</script>
HTML
cat > "$work/standard.html" <<'HTML'
<!DOCTYPE html><style>#a{width:50;color:00ff00;margin:10px;padding-top:9px}</style><div id=a style="width:50">x</div>
<script>var c=getComputedStyle(document.getElementById("a"));console.log("RES standard="+[c.width,c.paddingTop,document.compatMode])</script>
HTML

# What another browser gives for the same pages.
cat > "$work/want.txt" <<'TEXT'
a=50px,rgb(0, 255, 0),5px,16px,normal,0px,0px,7px
b=751px,rgb(0, 0, 0),33px,20px,normal,0px,0px,auto
e=94px,rgb(0, 0, 0),0px,16px,3px,1px,0px,auto
l=70px,rgb(170, 187, 204),0px,16px,normal,0px,0px,auto
v=30px,rgb(0, 0, 0),0px,16px,normal,0px,0px,auto
m=60px,rgb(0, 0, 0),0px,16px,normal,4px,0px,auto
k=80px,rgb(0, 0, 0),0px,16px,normal,0px,0px,auto
r=5px,rgb(0, 0, 0),0px,16px,normal,0px,0px,auto
c=rect(1px, 2px, 3px, 4px),rgba(0, 0, 0, 0),rgb(0, 1, 35)
set=91px,91px
css=height: 20px; width: 91px; line-height: 3;
sup=false,false
ins=120px
rule=50px|#a { width: 50px; color: rgb(0, 255, 0); margin: 5px; position: relative; top: 7px; }
frame=true
done=BackCompat
standard=764px,9px,CSS1Compat
TEXT

# Both pages, and their lines against those.
for page in quirks standard; do
	"$browser" --run --settle-ms=2000 --width=800 --height=600 "$work/$page.html" > "$work/$page.log" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }
done
cat "$work/quirks.log" "$work/standard.log" | sed -n 's/^RES //p' > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
