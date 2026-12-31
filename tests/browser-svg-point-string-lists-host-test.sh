#!/bin/sh
# The lists of SVG elements as script reads and writes them: the points of
# polygons and the lists of strings.  The expected lines are what a current
# Chromium prints.
# Last line: browser-svg-point-string-lists-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-point-string-lists-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-point-string-lists-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-svg-point-string-lists.XXXXXX") || exit 1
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
T('string list',()=>{const l=g.requiredExtensions;return [Object.prototype.toString.call(l),l.length,l.numberOfItems,l[0],l.getItem(1),l===g.requiredExtensions,[...l]]});
T('language list',()=>{const l=g.systemLanguage;return [l.length,[...l]]});
T('string list edit',()=>{const l=g.requiredExtensions,r=[];r.push(l.appendItem('c'),g.getAttribute('requiredExtensions'));r.push(l.insertItemBefore('z',0),g.getAttribute('requiredExtensions'));r.push(l.insertItemBefore('q',99),g.getAttribute('requiredExtensions'));r.push(l.replaceItem('w',1),g.getAttribute('requiredExtensions'));r.push(l.removeItem(0),g.getAttribute('requiredExtensions'));l[0]='k';r.push(g.getAttribute('requiredExtensions'));r.push(l.initialize('o'),g.getAttribute('requiredExtensions'));l.clear();r.push(l.length,g.getAttribute('requiredExtensions'));return r});
T('language edit',()=>{const l=g.systemLanguage;l.appendItem('de');const r=[g.getAttribute('systemLanguage')];g.setAttribute('systemLanguage','fr');r.push(l.length,l[0]);return r});
T('string list errors',()=>{const l=g.systemLanguage;return [()=>l.getItem(5),()=>l.removeItem(5),()=>l.replaceItem('a',5),()=>l.getItem(),()=>l.appendItem()].map(f=>{try{return f()}catch(e){return e.name+': '+e.message}})});
T('string list where',()=>['SVGGraphicsElement','SVGMaskElement','SVGPatternElement','SVGAnimationElement','SVGElement'].map(k=>des(globalThis[k].prototype,'systemLanguage')));
T('string list members',()=>Object.getOwnPropertyNames(SVGStringList.prototype));
T('mask list',()=>[mk.requiredExtensions.length,mk.hasAttribute('requiredExtensions')]);
T('points',()=>{const p=pg.points;return [Object.prototype.toString.call(p),p.length,p.numberOfItems,[...p].map(q=>[q.x,q.y]),Object.prototype.toString.call(p[0]),p===pg.points,p[0]===p[0],p[0]===p.getItem(0),p[9]===undefined]});
T('points animated',()=>{const p=pg.animatedPoints;return [p===pg.points,p.length,p===pg.animatedPoints]});
T('points write',()=>{pg.points[1].x=20;return [pg.getAttribute('points'),pg.getBBox().width]});
T('points append',()=>{const q=r.createSVGPoint();q.x=3;q.y=4;const b=pg.points.appendItem(q);const o=[b===q,pg.points.length,pg.getAttribute('points')];q.x=7;o.push(pg.getAttribute('points'));b.y=9;o.push(pg.getAttribute('points'));return o});
T('points move',()=>{const l=pg.points,f=l[0],o=[];const x=l.removeItem(0);o.push(x===f,pg.getAttribute('points'));l.insertItemBefore(x,1);o.push(pg.getAttribute('points'));l.replaceItem(x,0);o.push(pg.getAttribute('points'),l.length);l.initialize(x);o.push(pg.getAttribute('points'),l.length);l.clear();o.push(pg.getAttribute('points'),l.length);return o});
T('points index set',()=>{const q=r.createSVGPoint();q.x=1;pl.points.appendItem(q);const w=r.createSVGPoint();w.y=5;pl.points[0]=w;return [pl.getAttribute('points'),pl.points.length]});
T('points attr',()=>{const l=pl.points,o=l[0];pl.setAttribute('points','1 2 3 4 5');const a=[l.length,l[0]===o,l[0].x];o.x=50;a.push(pl.getAttribute('points'));pl.setAttribute('points','1 2 x');a.push(l.length);pl.setAttribute('points','1,2,3,4,');a.push(l.length);pl.setAttribute('points','1e1-2.5.5');a.push([...l].map(q=>[q.x,q.y]));pl.removeAttribute('points');a.push(l.length);return a});
T('points errors',()=>{const l=pg.points;return [()=>l.getItem(0),()=>l.removeItem(0),()=>l.replaceItem(r.createSVGPoint(),0),()=>l.appendItem({x:1,y:2}),()=>l.appendItem(),()=>{pg.animatedPoints.appendItem(r.createSVGPoint())},()=>{pg.animatedPoints.clear()}].map(f=>{try{return String(f())}catch(e){return e.name+': '+e.message}})});
T('points dompoint',()=>{pg.points.appendItem(new DOMPoint(1,2));return pg.getAttribute('points')});
T('points members',()=>[Object.getOwnPropertyNames(SVGPointList.prototype),des(SVGPolygonElement.prototype,'points'),des(SVGPolylineElement.prototype,'animatedPoints')]);
console.log('R END');
</script>
HTML

cat > "$work/expected" <<'TEXT'
R string list = ["[object SVGStringList]",2,2,"a","b",true,["a","b"]]
R language list = [2,["en","ja"]]
R string list edit = ["c","a b c","z","z a b c","q","z a b c q","w","z w b c q","z","w b c q","k b c q","o","o",0,null]
R language edit = ["en,ja,de",1,"fr"]
R string list errors = ["IndexSizeError: Failed to execute 'getItem' on 'SVGStringList': The index provided (5) is greater than the maximum bound (1).","IndexSizeError: Failed to execute 'removeItem' on 'SVGStringList': The index provided (5) is greater than the maximum bound (1).","IndexSizeError: Failed to execute 'replaceItem' on 'SVGStringList': The index provided (5) is greater than the maximum bound (1).","TypeError: Failed to execute 'getItem' on 'SVGStringList': 1 argument required, but only 0 present.","TypeError: Failed to execute 'appendItem' on 'SVGStringList': 1 argument required, but only 0 present."]
R string list where = ["function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true","function,undefined,undefined,true,true",null]
R string list members = ["length","numberOfItems","appendItem","clear","getItem","initialize","insertItemBefore","removeItem","replaceItem","constructor"]
R mask list = [0,false]
R points = ["[object SVGPointList]",3,3,[[0,0],[10,0],[10,10]],"[object SVGPoint]",true,false,false,true]
R points animated = [false,3,true]
R points write = ["0 0 20 0 10 10",20]
R points append = [false,4,"0 0 20 0 10 10 3 4","0 0 20 0 10 10 7 4","0 0 20 0 10 10 7 9"]
R points move = [false,"20 0 10 10 7 9","20 0 0 0 10 10 7 9","0 0 0 0 10 10 7 9",4,"0 0",1,null,0]
R points index set = ["0 5",1]
R points attr = [2,false,1,"1 2 3 4",0,2,[[10,-2.5]],0]
R points errors = ["IndexSizeError: Failed to execute 'getItem' on 'SVGPointList': The index provided (0) is greater than or equal to the maximum bound (0).","IndexSizeError: Failed to execute 'removeItem' on 'SVGPointList': The index provided (0) is greater than or equal to the maximum bound (0).","IndexSizeError: Failed to execute 'replaceItem' on 'SVGPointList': The index provided (0) is greater than or equal to the maximum bound (0).","TypeError: Failed to execute 'appendItem' on 'SVGPointList': parameter 1 is not of type 'SVGPoint'.","TypeError: Failed to execute 'appendItem' on 'SVGPointList': 1 argument required, but only 0 present.","NoModificationAllowedError: Failed to execute 'appendItem' on 'SVGPointList': This object is read-only.","NoModificationAllowedError: Failed to execute 'clear' on 'SVGPointList': This object is read-only."]
R points dompoint = THROW TypeError: Failed to execute 'appendItem' on 'SVGPointList': parameter 1 is not of type 'SVGPoint'.
R points members = [["length","numberOfItems","appendItem","clear","getItem","initialize","insertItemBefore","removeItem","replaceItem","constructor"],"function,undefined,undefined,true,true","function,undefined,undefined,true,true"]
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
