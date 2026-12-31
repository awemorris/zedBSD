#!/bin/sh
# Checks the custom properties that registrations which do not inherit give an
# element: the value from the parent, from the element itself, from an invalid
# value and from the CSS-wide keywords, as the registrations change with sheets,
# the CSSOM, registerProperty, adopted sheets, shadow trees and the width of the
# viewport.  Also checks that a frame made wider and narrower takes the initial
# value of the @media that holds.  Checks the keywords and currentcolor in the
# keyframes of animations of registered properties.
# Last line: browser-registered-property-inherit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-registered-property-inherit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-registered-property-inherit}
name=browser-registered-property-inherit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# Runs a page at a width and compares its CHK lines with the wanted ones.
check() {
	label=$1
	page=$2
	want=$3
	width=$4
	timeout 60 "$browser" --run --settle-ms=300 --width="$width" --height=600 "$page" > "$work/$label.out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	grep '^CHK ' "$work/$label.out" > "$work/$label.got"
	if cmp -s "$want" "$work/$label.got"; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		diff "$want" "$work/$label.got" | head -n 4 | cut -c 1-400
		failed=1
	fi
}

cat > "$work/case.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --a{syntax:"<length>";inherits:false;initial-value:3px}
@property --b{syntax:"<color>";inherits:false;initial-value:red}
@property --u{syntax:"*";inherits:false}
@property --i{syntax:"<length>";inherits:true;initial-value:5px}
@layer x{@supports (display:block){@property --s{syntax:"<number>";inherits:false;initial-value:4}}}
@media (min-width:700px){@property --a{syntax:"<length>";inherits:false;initial-value:9px}}
@media (min-width:9000px){@property --a{syntax:"<length>";inherits:false;initial-value:99px}}
:root{--n:1;--m:2}
#p1{--a:20px;--u:hello;--i:8px;--s:7}
#p2{--n:4}
#p3{--a:var(--nope)}
#p4{--a:oops}
#p5{--a:9px}
#p6{--a:20px}#p6>i{--a:inherit}#p6>b{--a:unset}#p6>u{--a:2em;font-size:10px}
#p7{--a:initial}
#p1::before{content:"x"}
#p8{--b:blue}#p8 i{--n:var(--b)}
</style>
<div id=p1><i><b></b></i></div><div id=p2><i><b></b></i></div><div id=p3><i></i></div><div id=p4><i></i></div><div id=p5><i></i></div>
<div id=p6><i><u></u></i><b></b><u><i></i></u></div><div id=p7><i></i></div><div id=p8><i><b></b></i></div>
<script>
var N=['--a','--b','--u','--i','--s','--n'];
function V(e,p){var c=getComputedStyle(e,p);return N.map(n=>c.getPropertyValue(n)).join(',')}
function all(t){var o=[];document.querySelectorAll('div,div *').forEach(e=>o.push((e.id||e.localName)+'='+V(e)));console.log('CHK',t,o.join(' '),'before='+V(p1,'::before'))}
all('first');
p1.firstChild.style.setProperty('--a','33px');all('inline');
p1.firstChild.style.removeProperty('--a');all('removed');
CSS.registerProperty({name:'--n',syntax:'<number>',inherits:false,initialValue:'6'});all('registered');
var s=document.createElement('style');s.textContent='@property --b{syntax:"<color>";inherits:true;initial-value:lime}';document.head.append(s);all('style-added');
s.remove();all('style-removed');
var c=new CSSStyleSheet();c.replaceSync('@property --s{syntax:"<number>";inherits:false;initial-value:44}');document.adoptedStyleSheets=[c];all('adopted');
document.adoptedStyleSheets=[];all('unadopted');
s=document.createElement('style');s.textContent='@property --a{syntax:"<length>";inherits:false;initial-value:77px}';document.head.append(s);all('sheet');s.sheet.disabled=true;all('disabled');s.sheet.disabled=false;s.sheet.deleteRule(0);all('deleted');
var h=document.createElement('div');h.id='h';document.body.append(h);var r=h.attachShadow({mode:'open'});r.innerHTML='<style>@property --a{syntax:"<length>";inherits:false;initial-value:55px} :host{--a:1px}</style><i id=q></i>';all('shadow');console.log('CHK q',V(r.getElementById('q')));
r.innerHTML='<i id=q></i>';all('shadow-gone');console.log('CHK q',V(r.getElementById('q')));
</script>
HTML

# 1. The values at a width where the @media (min-width: 700px) holds.
cat > "$work/case-1000.want" <<'WANT'
CHK first p1=20px,rgb(255, 0, 0),hello,8px,7,1 i=9px,rgb(255, 0, 0),,8px,4,1 b=9px,rgb(255, 0, 0),,8px,4,1 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,4 b=9px,rgb(255, 0, 0),,5px,4,4 p3=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p4=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p5=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p6=20px,rgb(255, 0, 0),,5px,4,1 i=20px,rgb(255, 0, 0),,5px,4,1 u=9px,rgb(255, 0, 0),,5px,4,1 b=9px,rgb(255, 0, 0),,5px,4,1 u=20px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p7=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p8=9px,rgb(0, 0, 255),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) b=9px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) before=9px,rgb(255, 0, 0),,8px,4,1
CHK inline p1=20px,rgb(255, 0, 0),hello,8px,7,1 i=33px,rgb(255, 0, 0),,8px,4,1 b=9px,rgb(255, 0, 0),,8px,4,1 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,4 b=9px,rgb(255, 0, 0),,5px,4,4 p3=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p4=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p5=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p6=20px,rgb(255, 0, 0),,5px,4,1 i=20px,rgb(255, 0, 0),,5px,4,1 u=9px,rgb(255, 0, 0),,5px,4,1 b=9px,rgb(255, 0, 0),,5px,4,1 u=20px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p7=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p8=9px,rgb(0, 0, 255),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) b=9px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) before=9px,rgb(255, 0, 0),,8px,4,1
CHK removed p1=20px,rgb(255, 0, 0),hello,8px,7,1 i=9px,rgb(255, 0, 0),,8px,4,1 b=9px,rgb(255, 0, 0),,8px,4,1 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,4 b=9px,rgb(255, 0, 0),,5px,4,4 p3=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p4=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p5=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p6=20px,rgb(255, 0, 0),,5px,4,1 i=20px,rgb(255, 0, 0),,5px,4,1 u=9px,rgb(255, 0, 0),,5px,4,1 b=9px,rgb(255, 0, 0),,5px,4,1 u=20px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p7=9px,rgb(255, 0, 0),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,1 p8=9px,rgb(0, 0, 255),,5px,4,1 i=9px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) b=9px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) before=9px,rgb(255, 0, 0),,8px,4,1
CHK registered p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK style-added p1=20px,rgb(0, 255, 0),hello,8px,7,6 i=9px,rgb(0, 255, 0),,8px,4,6 b=9px,rgb(0, 255, 0),,8px,4,6 p2=9px,rgb(0, 255, 0),,5px,4,4 i=9px,rgb(0, 255, 0),,5px,4,6 b=9px,rgb(0, 255, 0),,5px,4,6 p3=9px,rgb(0, 255, 0),,5px,4,6 i=9px,rgb(0, 255, 0),,5px,4,6 p4=9px,rgb(0, 255, 0),,5px,4,6 i=9px,rgb(0, 255, 0),,5px,4,6 p5=9px,rgb(0, 255, 0),,5px,4,6 i=9px,rgb(0, 255, 0),,5px,4,6 p6=20px,rgb(0, 255, 0),,5px,4,6 i=20px,rgb(0, 255, 0),,5px,4,6 u=9px,rgb(0, 255, 0),,5px,4,6 b=9px,rgb(0, 255, 0),,5px,4,6 u=20px,rgb(0, 255, 0),,5px,4,6 i=9px,rgb(0, 255, 0),,5px,4,6 p7=9px,rgb(0, 255, 0),,5px,4,6 i=9px,rgb(0, 255, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(0, 0, 255),,5px,4,6 b=9px,rgb(0, 0, 255),,5px,4,6 before=9px,rgb(0, 255, 0),,8px,4,6
CHK style-removed p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK adopted p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,44,6 b=9px,rgb(255, 0, 0),,8px,44,6 p2=9px,rgb(255, 0, 0),,5px,44,4 i=9px,rgb(255, 0, 0),,5px,44,6 b=9px,rgb(255, 0, 0),,5px,44,6 p3=9px,rgb(255, 0, 0),,5px,44,6 i=9px,rgb(255, 0, 0),,5px,44,6 p4=9px,rgb(255, 0, 0),,5px,44,6 i=9px,rgb(255, 0, 0),,5px,44,6 p5=9px,rgb(255, 0, 0),,5px,44,6 i=9px,rgb(255, 0, 0),,5px,44,6 p6=20px,rgb(255, 0, 0),,5px,44,6 i=20px,rgb(255, 0, 0),,5px,44,6 u=9px,rgb(255, 0, 0),,5px,44,6 b=9px,rgb(255, 0, 0),,5px,44,6 u=20px,rgb(255, 0, 0),,5px,44,6 i=9px,rgb(255, 0, 0),,5px,44,6 p7=9px,rgb(255, 0, 0),,5px,44,6 i=9px,rgb(255, 0, 0),,5px,44,6 p8=9px,rgb(0, 0, 255),,5px,44,6 i=9px,rgb(255, 0, 0),,5px,44,6 b=9px,rgb(255, 0, 0),,5px,44,6 before=9px,rgb(255, 0, 0),,8px,44,6
CHK unadopted p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK sheet p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=77px,rgb(255, 0, 0),,8px,4,6 b=77px,rgb(255, 0, 0),,8px,4,6 p2=77px,rgb(255, 0, 0),,5px,4,4 i=77px,rgb(255, 0, 0),,5px,4,6 b=77px,rgb(255, 0, 0),,5px,4,6 p3=77px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p4=77px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=77px,rgb(255, 0, 0),,5px,4,6 b=77px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p7=77px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p8=77px,rgb(0, 0, 255),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 b=77px,rgb(255, 0, 0),,5px,4,6 before=77px,rgb(255, 0, 0),,8px,4,6
CHK disabled p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK deleted p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK shadow p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 h=1px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK q 9px,rgb(255, 0, 0),,5px,4,6
CHK shadow-gone p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=9px,rgb(255, 0, 0),,8px,4,6 b=9px,rgb(255, 0, 0),,8px,4,6 p2=9px,rgb(255, 0, 0),,5px,4,4 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 p3=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p4=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p7=9px,rgb(255, 0, 0),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 p8=9px,rgb(0, 0, 255),,5px,4,6 i=9px,rgb(255, 0, 0),,5px,4,6 b=9px,rgb(255, 0, 0),,5px,4,6 h=9px,rgb(255, 0, 0),,5px,4,6 before=9px,rgb(255, 0, 0),,8px,4,6
CHK q 9px,rgb(255, 0, 0),,5px,4,6
WANT
check case-1000 "$work/case.html" "$work/case-1000.want" 1000

# 2. The values at a width where it does not.
cat > "$work/case-600.want" <<'WANT'
CHK first p1=20px,rgb(255, 0, 0),hello,8px,7,1 i=3px,rgb(255, 0, 0),,8px,4,1 b=3px,rgb(255, 0, 0),,8px,4,1 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,4 b=3px,rgb(255, 0, 0),,5px,4,4 p3=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p4=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p5=9px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p6=20px,rgb(255, 0, 0),,5px,4,1 i=20px,rgb(255, 0, 0),,5px,4,1 u=3px,rgb(255, 0, 0),,5px,4,1 b=3px,rgb(255, 0, 0),,5px,4,1 u=20px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p7=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p8=3px,rgb(0, 0, 255),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) b=3px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) before=3px,rgb(255, 0, 0),,8px,4,1
CHK inline p1=20px,rgb(255, 0, 0),hello,8px,7,1 i=33px,rgb(255, 0, 0),,8px,4,1 b=3px,rgb(255, 0, 0),,8px,4,1 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,4 b=3px,rgb(255, 0, 0),,5px,4,4 p3=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p4=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p5=9px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p6=20px,rgb(255, 0, 0),,5px,4,1 i=20px,rgb(255, 0, 0),,5px,4,1 u=3px,rgb(255, 0, 0),,5px,4,1 b=3px,rgb(255, 0, 0),,5px,4,1 u=20px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p7=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p8=3px,rgb(0, 0, 255),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) b=3px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) before=3px,rgb(255, 0, 0),,8px,4,1
CHK removed p1=20px,rgb(255, 0, 0),hello,8px,7,1 i=3px,rgb(255, 0, 0),,8px,4,1 b=3px,rgb(255, 0, 0),,8px,4,1 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,4 b=3px,rgb(255, 0, 0),,5px,4,4 p3=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p4=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p5=9px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p6=20px,rgb(255, 0, 0),,5px,4,1 i=20px,rgb(255, 0, 0),,5px,4,1 u=3px,rgb(255, 0, 0),,5px,4,1 b=3px,rgb(255, 0, 0),,5px,4,1 u=20px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p7=3px,rgb(255, 0, 0),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,1 p8=3px,rgb(0, 0, 255),,5px,4,1 i=3px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) b=3px,rgb(255, 0, 0),,5px,4,rgb(255, 0, 0) before=3px,rgb(255, 0, 0),,8px,4,1
CHK registered p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK style-added p1=20px,rgb(0, 255, 0),hello,8px,7,6 i=3px,rgb(0, 255, 0),,8px,4,6 b=3px,rgb(0, 255, 0),,8px,4,6 p2=3px,rgb(0, 255, 0),,5px,4,4 i=3px,rgb(0, 255, 0),,5px,4,6 b=3px,rgb(0, 255, 0),,5px,4,6 p3=3px,rgb(0, 255, 0),,5px,4,6 i=3px,rgb(0, 255, 0),,5px,4,6 p4=3px,rgb(0, 255, 0),,5px,4,6 i=3px,rgb(0, 255, 0),,5px,4,6 p5=9px,rgb(0, 255, 0),,5px,4,6 i=3px,rgb(0, 255, 0),,5px,4,6 p6=20px,rgb(0, 255, 0),,5px,4,6 i=20px,rgb(0, 255, 0),,5px,4,6 u=3px,rgb(0, 255, 0),,5px,4,6 b=3px,rgb(0, 255, 0),,5px,4,6 u=20px,rgb(0, 255, 0),,5px,4,6 i=3px,rgb(0, 255, 0),,5px,4,6 p7=3px,rgb(0, 255, 0),,5px,4,6 i=3px,rgb(0, 255, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(0, 0, 255),,5px,4,6 b=3px,rgb(0, 0, 255),,5px,4,6 before=3px,rgb(0, 255, 0),,8px,4,6
CHK style-removed p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK adopted p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,44,6 b=3px,rgb(255, 0, 0),,8px,44,6 p2=3px,rgb(255, 0, 0),,5px,44,4 i=3px,rgb(255, 0, 0),,5px,44,6 b=3px,rgb(255, 0, 0),,5px,44,6 p3=3px,rgb(255, 0, 0),,5px,44,6 i=3px,rgb(255, 0, 0),,5px,44,6 p4=3px,rgb(255, 0, 0),,5px,44,6 i=3px,rgb(255, 0, 0),,5px,44,6 p5=9px,rgb(255, 0, 0),,5px,44,6 i=3px,rgb(255, 0, 0),,5px,44,6 p6=20px,rgb(255, 0, 0),,5px,44,6 i=20px,rgb(255, 0, 0),,5px,44,6 u=3px,rgb(255, 0, 0),,5px,44,6 b=3px,rgb(255, 0, 0),,5px,44,6 u=20px,rgb(255, 0, 0),,5px,44,6 i=3px,rgb(255, 0, 0),,5px,44,6 p7=3px,rgb(255, 0, 0),,5px,44,6 i=3px,rgb(255, 0, 0),,5px,44,6 p8=3px,rgb(0, 0, 255),,5px,44,6 i=3px,rgb(255, 0, 0),,5px,44,6 b=3px,rgb(255, 0, 0),,5px,44,6 before=3px,rgb(255, 0, 0),,8px,44,6
CHK unadopted p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK sheet p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=77px,rgb(255, 0, 0),,8px,4,6 b=77px,rgb(255, 0, 0),,8px,4,6 p2=77px,rgb(255, 0, 0),,5px,4,4 i=77px,rgb(255, 0, 0),,5px,4,6 b=77px,rgb(255, 0, 0),,5px,4,6 p3=77px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p4=77px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=77px,rgb(255, 0, 0),,5px,4,6 b=77px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p7=77px,rgb(255, 0, 0),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 p8=77px,rgb(0, 0, 255),,5px,4,6 i=77px,rgb(255, 0, 0),,5px,4,6 b=77px,rgb(255, 0, 0),,5px,4,6 before=77px,rgb(255, 0, 0),,8px,4,6
CHK disabled p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK deleted p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK shadow p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 h=1px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK q 3px,rgb(255, 0, 0),,5px,4,6
CHK shadow-gone p1=20px,rgb(255, 0, 0),hello,8px,7,6 i=3px,rgb(255, 0, 0),,8px,4,6 b=3px,rgb(255, 0, 0),,8px,4,6 p2=3px,rgb(255, 0, 0),,5px,4,4 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 p3=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p4=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p5=9px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p6=20px,rgb(255, 0, 0),,5px,4,6 i=20px,rgb(255, 0, 0),,5px,4,6 u=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 u=20px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p7=3px,rgb(255, 0, 0),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 p8=3px,rgb(0, 0, 255),,5px,4,6 i=3px,rgb(255, 0, 0),,5px,4,6 b=3px,rgb(255, 0, 0),,5px,4,6 h=3px,rgb(255, 0, 0),,5px,4,6 before=3px,rgb(255, 0, 0),,8px,4,6
CHK q 3px,rgb(255, 0, 0),,5px,4,6
WANT
check case-600 "$work/case.html" "$work/case-600.want" 600

# 3. A frame whose width crosses the @media of a registration while it stays open.
cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html>
<body><iframe id=f style="width:800px;height:200px;border:0" srcdoc='<!DOCTYPE html><style>@property --w{syntax:"<length>";inherits:false;initial-value:3px}@media (min-width:700px){@property --w{syntax:"<length>";inherits:false;initial-value:9px}}#a{--w:20px}</style><div id=a><i id=c></i></div>'></iframe><script>
function V() {
  var d = f.contentDocument, w = f.contentWindow;
  return ['a', 'c'].map(n => n + '=' + w.getComputedStyle(d.getElementById(n)).getPropertyValue('--w')).join(' ');
}
f.onload = () => {
  var out = ['wide ' + V()];
  f.style.width = '500px';
  setTimeout(() => {
    out.push('narrow ' + V());
    f.style.width = '900px';
    setTimeout(() => {
      out.push('wide ' + V());
      console.log('CHK', out.join('|'));
    }, 50);
  }, 50);
};
</script></body>
HTML
cat > "$work/frame.want" <<'WANT'
CHK wide a=20px c=9px|narrow a=20px c=3px|wide a=20px c=9px
WANT
check frame "$work/frame.html" "$work/frame.want" 1000

# 4. The CSS-wide keywords and currentcolor in the keyframes of @keyframes and of element.animate, halfway, as the parent's value,
# the parent's color and the registration change.  On the root, which has no parent, inherit is the initial value.
cat > "$work/keyframes.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
@property --k{syntax:"<length>";inherits:false;initial-value:10px}
@property --h{syntax:"<length>";inherits:true;initial-value:10px}
@property --c{syntax:"<color>";inherits:false;initial-value:black}
@keyframes ki{from{--k:inherit}to{--k:300px}}
@keyframes kn{from{--k:initial}to{--k:300px}}
@keyframes ku{from{--k:unset}to{--k:300px}}
@keyframes hu{from{--h:unset}to{--h:300px}}
@keyframes cc{from{--c:currentcolor}to{--c:rgb(200,200,200)}}
@keyframes col{from{color:rgb(0,0,0)}to{color:rgb(40,40,40)}}
:root{animation:ki 100s -50s linear paused}
#o{--k:100px;--h:100px;color:rgb(100,100,100)}
#i{animation:ki 100s -50s linear paused}
#n{animation:kn 100s -50s linear paused}
#u{animation:ku 100s -50s linear paused}
#h{animation:hu 100s -50s linear paused}
#c{animation:cc 100s -50s linear paused}
#a{animation:col 100s -50s linear paused,cc 100s -50s linear paused}
</style>
<div id=o><div id=i><b id=s></b></div><div id=n></div><div id=u></div><div id=h></div><div id=c></div><div id=a></div><div id=j></div></div>
<script>
var m=j.animate([{'--k':'inherit','--c':'currentColor'},{'--k':'300px','--c':'rgb(200, 200, 200)'}],{duration:1000});
m.currentTime=500;m.pause();
function V(e,n){return getComputedStyle(e).getPropertyValue(n)}
function all(t){console.log('CHK',t,'root='+V(document.documentElement,'--k'),'i='+V(i,'--k'),'s='+V(s,'--k'),'n='+V(n,'--k'),'u='+V(u,'--k'),'h='+V(h,'--h'),
'c='+V(c,'--c'),'a='+V(a,'--c'),'j='+V(j,'--k')+','+V(j,'--c'))}
all('first');
o.style.setProperty('--k','200px');o.style.setProperty('--h','200px');all('parent');
o.style.color='rgb(50,50,50)';all('color');
var t=document.createElement('style');t.textContent='@property --k{syntax:"<length>";inherits:false;initial-value:20px}';document.head.append(t);all('initial');
t.textContent='@property --k{syntax:"<length>";inherits:true;initial-value:20px}';all('inherits');
</script>
HTML
cat > "$work/keyframes.want" <<'WANT'
CHK first root=155px i=200px s=10px n=155px u=155px h=200px c=rgb(150, 150, 150) a=rgb(110, 110, 110) j=200px,rgb(150, 150, 150)
CHK parent root=155px i=250px s=10px n=155px u=155px h=250px c=rgb(150, 150, 150) a=rgb(110, 110, 110) j=250px,rgb(150, 150, 150)
CHK color root=155px i=250px s=10px n=155px u=155px h=250px c=rgb(125, 125, 125) a=rgb(110, 110, 110) j=250px,rgb(125, 125, 125)
CHK initial root=160px i=250px s=20px n=160px u=160px h=250px c=rgb(125, 125, 125) a=rgb(110, 110, 110) j=250px,rgb(125, 125, 125)
CHK inherits root=160px i=250px s=250px n=160px u=250px h=250px c=rgb(125, 125, 125) a=rgb(110, 110, 110) j=250px,rgb(125, 125, 125)
WANT
check keyframes "$work/keyframes.html" "$work/keyframes.want" 1000

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
