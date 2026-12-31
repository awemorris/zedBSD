#!/bin/sh
# The string attributes of SVG elements as script reads and writes them:
# links, scripts, images and references.  The expected lines are what a
# current Chromium prints.
# Last line: browser-svg-string-reflection-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-string-reflection-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-string-reflection-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-svg-string-reflection.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><title>t</title><body>
<svg id=r width=200 height=100 xmlns:xlink="http://www.w3.org/1999/xlink"><defs>
<linearGradient id=g1><stop offset=0 stop-color=red /></linearGradient><linearGradient id=g2 href="#g1"/><radialGradient id=g3 xlink:href="#g1"/>
<pattern id=p1 width=4 height=4 href="#x"/><filter id=f1><feImage id=fi href="i.png"/><feFlood id=ff /></filter><path id=pa d="M0 0h10"/></defs>
<a id=a href="/x" target=_blank rel="noopener nofollow" hreflang=en type=text/html download=n ping="/p" referrerpolicy=no-referrer><polygon id=pg points="0,0 10,0 10 10"/></a>
<polyline id=pl /><image id=im href="i.png" width=1 height=1 /><g id=g requiredExtensions="a b" systemLanguage="en, ja"></g>
<circle><animateMotion><mpath id=mp href="#pa"/></animateMotion></circle><text id=t>x</text><mask id=mk /></svg>
<script id=s0>
'use strict';
function T(n,f){let r;try{r=f();r=JSON.stringify(r)}catch(e){r='THROW '+e.name+': '+e.message}console.log('R '+n+' = '+r)}
const $=i=>document.getElementById(i),N='http://www.w3.org/2000/svg';
const des=(o,k)=>{const x=Object.getOwnPropertyDescriptor(o,k);return x?[typeof x.get,typeof x.set,typeof x.value,x.enumerable,x.configurable].join():null};
T('a get',()=>[a.target.baseVal,a.target.animVal,a.download,a.ping,a.rel,a.relList.length,a.relList[1],a.hreflang,a.type,a.referrerPolicy]);
T('a kinds',()=>[Object.prototype.toString.call(a.target),Object.prototype.toString.call(a.relList),a.target===a.target,a.relList===a.relList]);
T('a set',()=>{a.target.baseVal='_self';a.download='d';a.rel='x';a.relList.add('y');a.hreflang='ja';a.type='q';a.referrerPolicy='origin';a.ping='/q';return [...a.attributes].map(x=>x.name+'='+x.value)});
T('a policy bad',()=>{a.referrerPolicy='bad';return [a.referrerPolicy,a.getAttribute('referrerpolicy')]});
T('a relList assign',()=>{a.relList='m n';return a.getAttribute('rel')});
T('a target readonly',()=>{a.target='z';return a.target.baseVal});
T('a missing',()=>{const e=document.createElementNS(N,'a');return [e.target.baseVal,e.download,e.ping,e.rel,e.relList.length,e.hreflang,e.type,e.referrerPolicy,e.href.baseVal]});
T('a members',()=>['target','download','ping','rel','relList','hreflang','type','referrerPolicy'].map(k=>des(SVGAElement.prototype,k)));
T('a illegal',()=>Object.getOwnPropertyDescriptor(SVGAElement.prototype,'rel').get.call(document.body));
const H=['g2','g3','p1','fi','mp','im'];
T('href get',()=>H.map(i=>$(i).href.baseVal));
T('href set',()=>H.map(i=>{const e=$(i);e.href.baseVal='#n';return [e.getAttribute('href'),e.getAttributeNS('http://www.w3.org/1999/xlink','href')]}));
T('href members',()=>['SVGGradientElement','SVGPatternElement','SVGFEImageElement','SVGMPathElement','SVGFilterElement','SVGScriptElement','SVGTextPathElement'].map(k=>des(globalThis[k].prototype,'href')));
T('script',()=>{const e=document.createElementNS(N,'script');const r=[e.type,e.href.baseVal,e.async];e.type='text/x';e.async=false;r.push(e.type,e.async,e.getAttribute('async'));e.async=true;r.push(e.async,e.getAttribute('async'));e.setAttribute('href','q.js');r.push(e.href.baseVal);return r});
T('script members',()=>['type','href','async'].map(k=>des(SVGScriptElement.prototype,k)));
T('image',()=>[Object.prototype.toString.call(im.preserveAspectRatio),im.preserveAspectRatio.baseVal.align,im.preserveAspectRatio.baseVal.meetOrSlice,im.decoding,im.crossOrigin]);
T('image set',()=>{im.setAttribute('preserveAspectRatio','xMinYMax slice');im.decoding='async';im.crossOrigin='anonymous';const r=[im.preserveAspectRatio.baseVal.align,im.preserveAspectRatio.baseVal.meetOrSlice,im.decoding,im.crossOrigin,im.getAttribute('crossorigin')];im.crossOrigin='x';r.push(im.crossOrigin);im.crossOrigin=null;r.push(im.crossOrigin,im.hasAttribute('crossorigin'));im.decoding='x';r.push(im.decoding);return r});
T('image members',()=>['preserveAspectRatio','decoding','crossOrigin'].map(k=>des(SVGImageElement.prototype,k)));
console.log('R END');
</script>
HTML

cat > "$work/expected" <<'TEXT'
R a get = ["_blank","_blank","n","/p","noopener nofollow",2,"nofollow","en","text/html","no-referrer"]
R a kinds = ["[object SVGAnimatedString]","[object DOMTokenList]",true,true]
R a set = ["id=a","href=/x","target=_self","rel=x y","hreflang=ja","type=q","download=d","ping=/q","referrerpolicy=origin"]
R a policy bad = ["","bad"]
R a relList assign = "m n"
R a target readonly = THROW TypeError: Cannot set property target of #<SVGAElement> which has only a getter
R a missing = ["","","","",0,"","","",""]
R a members = ["function,undefined,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true"]
R a illegal = THROW TypeError: Illegal invocation
R href get = ["#g1","#g1","#x","i.png","#pa","i.png"]
R href set = [["#n",null],[null,"#n"],["#n",null],["#n",null],["#n",null],["#n",null]]
R href members = ["function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true"]
R script = ["","",false,"text/x",false,null,true,"","q.js"]
R script members = ["function,function,undefined,true,true","function,undefined,undefined,true,true","function,function,undefined,true,true"]
R image = ["[object SVGAnimatedPreserveAspectRatio]",6,1,"auto",null]
R image set = [8,2,"async","anonymous","anonymous","anonymous",null,false,"auto"]
R image members = ["function,undefined,undefined,true,true","function,function,undefined,true,true","function,function,undefined,true,true"]
R END
TEXT

timeout 60 "$browser" --render --settle-ms=800 --output="$work/page.ppm" --width=400 --height=300 "$work/page.html" 2>&1 |
	sed -n 's/^console: \(R .*\)$/\1/p' > "$work/got"
if diff "$work/expected" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
