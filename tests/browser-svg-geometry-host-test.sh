#!/bin/sh
# Checks the SVG geometry of the DOM on the Linux host: getBBox, getCTM,
# getScreenCTM, the elements an element is in (ownerSVGElement,
# viewportElement, nearest and farthest viewports), the svg element's create*
# and getElementById, and SVGPoint, SVGMatrix, SVGTransform, SVGNumber and
# SVGAngle.  The expected lines are what Chromium prints for the same pages,
# except the text's box, which depends on the font and is compared with the
# element's client rectangle.  Each page is run at 100% and at a device scale
# of 2, which must give the same values.
# Last line: browser-svg-geometry-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-geometry-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-geometry.XXXXXX")}
name=browser-svg-geometry-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The values of the members, on one page.
cat > "$work/members.html" <<'HTML'
<!DOCTYPE html><body style="margin:0"><pre id=o></pre>
<div id=h style="position:absolute;left:20px;top:300px;transform:scale(2);transform-origin:0 0"><svg id=s width=200 height=100 viewBox="0 0 100 50" style="border:3px solid;padding:4px"><defs><rect id=dr x=1 y=2 width=3 height=4 /></defs>
<g id=g transform="translate(10,5) rotate(90)"><rect id=r x=1 y=2 width=10 height=20 stroke="red" stroke-width=4 /><circle id=c cx=5 cy=5 r=0 /></g>
<svg id=n x=10 y=10 width=20 height=20 viewBox="0 0 10 10"><path id=p d="M0 0L10 0L10 5" fill=none /></svg>
<g id=eg></g><rect id=hid width=5 height=6 style="display:none" /><text id=t x=5 y=20 font-size=10>abc</text><use id=u href="#dr" x=7 y=8 /><rect id=bad width=-5 height=6 /><foreignObject id=fo width=10 height=11><p id=para>x</foreignObject><marker id=mk><path id=mp d="M0 0H5"/></marker><rect id=vh width=5 height=6 visibility=hidden /></svg></div>
<script>
var L=[];function P(n,f){var v;try{v=f();v=fmt(v)}catch(e){v='THROW '+e.name+': '+(/ is not a function$/.test(e.message)?'not a function':e.message)}L.push(n+' = '+v)}
function k(o){return Object.prototype.toString.call(o)}
function fmt(v){if(v===null||typeof v!=='object')return String(v)+' ('+typeof v+')';if(v.nodeType)return '<'+v.localName+'#'+v.id+'>';var K=k(v);if('a'in v&&'f'in v)return K+[v.a,v.b,v.c,v.d,v.e,v.f];if('width'in v)return K+[v.x,v.y,v.width,v.height];if('x'in v)return K+[v.x,v.y];if('angle'in v)return K+' t'+v.type+' '+v.angle+' '+fmt(v.matrix);if('unitType' in v)return K+' u'+v.unitType+' '+v.value+' '+v.valueAsString;if('value'in v)return K+' '+v.value;return K}
var ids='s g r c n p eg hid t u bad fo mk mp vh dr'.split(' '),$=i=>document.getElementById(i);
for(const i of ids){for(const m of ['getBBox','getCTM','getScreenCTM'])if(i+m!=='tgetBBox')P(i+'.'+m,()=>$(i)[m]());for(const a of ['ownerSVGElement','viewportElement','nearestViewportElement','farthestViewportElement'])P(i+'.'+a,()=>$(i)[a])}
P('bbox opts',()=>r.getBBox({fill:false,stroke:true}));P('bbox len',()=>SVGGraphicsElement.prototype.getBBox.length);
P('bbox num',()=>r.getBBox(1));
P('bbox same',()=>r.getBBox()===r.getBBox());P('ctm same',()=>r.getCTM()===r.getCTM());
var b=r.getBBox();P('bbox write',()=>{b.x=9;return b});
var d=document.createElementNS('http://www.w3.org/2000/svg','rect');d.setAttribute('width',5);d.setAttribute('height',5);for(const m of ['getBBox','getCTM','getScreenCTM'])P('detached.'+m,()=>d[m]());
var ds=document.createElementNS('http://www.w3.org/2000/svg','svg');ds.appendChild(d);for(const m of ['getBBox','getCTM','getScreenCTM'])P('detached in svg.'+m,()=>d[m]());P('detached svg.getScreenCTM',()=>ds.getScreenCTM());
for(const m of ['createSVGPoint','createSVGMatrix','createSVGTransform','createSVGNumber','createSVGLength','createSVGAngle','createSVGRect'])P(m,()=>s[m]());
P('tfm',()=>s.createSVGTransformFromMatrix(r.getCTM()));P('tfm none',()=>s.createSVGTransformFromMatrix());P('tfm dict',()=>s.createSVGTransformFromMatrix({a:2,e:3}));P('tfm bad',()=>s.createSVGTransformFromMatrix(3));
var pt=s.createSVGPoint();pt.x=1.1;pt.y=3;P('pt',()=>pt);P('pt mt',()=>pt.matrixTransform(r.getScreenCTM()));P('pt mt0',()=>pt.matrixTransform());P('pt mt dict',()=>pt.matrixTransform({e:5}));P('pt mt num',()=>pt.matrixTransform(5));P('pt nan',()=>{pt.x=NaN});P('pt ctor',()=>{try{new SVGPoint()}catch(e){return e.name}});P('pt proto',()=>Object.getPrototypeOf(pt)===SVGPoint.prototype);
P('pt isDOMPoint',()=>pt instanceof DOMPoint);P('new SVGMatrix',()=>{try{new SVGMatrix()}catch(e){return e.name}});P('m===',()=>SVGMatrix===DOMMatrix);
var m=s.createSVGMatrix();P('m ops',()=>m.translate(3,4).scale(2).rotate(90));P('m nu',()=>m.scaleNonUniform(2,3));P('m flip',()=>m.translate(1,2).flipX());P('m flipY',()=>m.translate(1,2).flipY());P('m skew',()=>m.skewX(45));P('m skewY',()=>m.skewY(45));P('m rv',()=>m.rotateFromVector(1,1));P('m rv0',()=>m.rotateFromVector(0,1));P('m mul',()=>m.translate(1,2).multiply(m.scale(3)));P('m mul0',()=>m.multiply());P('m mul dom',()=>m.multiply(new DOMMatrix([2,0,0,2,0,0])));P('m inv',()=>m.translate(3,4).inverse());P('m inv sing',()=>m.scale(0).inverse());P('m tr1',()=>m.translate(3));P('m scale()',()=>m.scale());P('m inst',()=>m instanceof DOMMatrix);P('m a=NaN',()=>{m.a=NaN;return m.a});
m=s.createSVGMatrix();var t=s.createSVGTransform();P('t0',()=>t);P('t matrix same',()=>t.matrix===t.matrix);P('t tr',()=>{t.setTranslate(3,4);return t});P('t rot',()=>{t.setRotate(90,1,2);return t});P('t sc',()=>{t.setScale(2,3);return t});P('t skx',()=>{t.setSkewX(45);return t});P('t mat live',()=>{t.setTranslate(1,2);t.matrix.a=5;return t});P('t setMatrix',()=>{t.setMatrix(r.getCTM());return t});P('t setTranslate1',()=>t.setTranslate(1));P('t bad',()=>t.setTranslate(1,'x'));
var nu=s.createSVGNumber();P('num',()=>{nu.value=1.1;return nu});var an=s.createSVGAngle();P('ang',()=>{an.valueAsString='1turn';return an});P('ang2',()=>{an.valueAsString='2rad';return an});P('ang3',()=>{an.newValueSpecifiedUnits(4,100);return an});P('ang4',()=>{an.convertToSpecifiedUnits(2);return an});P('ang5',()=>{an.valueAsString='zz'});P('ang6',()=>an.newValueSpecifiedUnits(0,1));
P('gebi',()=>s.getElementById('r'));P('gebi html',()=>s.getElementById('o'));P('suspend',()=>s.suspendRedraw(100));P('unsus',()=>s.unsuspendRedraw(1));P('force',()=>s.forceRedraw());P('len obj',()=>s.createSVGLength());
P('t.bbox near',()=>{var e=$('t'),b=e.getBBox(),m=e.getScreenCTM(),r=e.getBoundingClientRect();return [m.a*b.x+m.e-r.left,m.d*b.y+m.f-r.top,m.a*b.width-r.width,m.d*b.height-r.height].every(d=>Math.abs(d)<=0.5)+' '+(b.x===5&&b.y<20&&b.y+b.height>20&&b.width>0)});
for(const l of L)console.log(l);console.log('DONE');</script>
HTML

cat > "$work/members.txt" <<'TXT'
s.getBBox = [object SVGRect]-12,0,42,22
s.getCTM = [object SVGMatrix]2,0,0,2,0,0
s.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
s.ownerSVGElement = null (object)
s.viewportElement = null (object)
s.nearestViewportElement = null (object)
s.farthestViewportElement = null (object)
g.getBBox = [object SVGRect]1,2,10,20
g.getCTM = [object SVGMatrix]0,2,-2,0,20,10
g.getScreenCTM = [object SVGMatrix]0,4,-4,0,74,334
g.ownerSVGElement = <svg#s>
g.viewportElement = <svg#s>
g.nearestViewportElement = <svg#s>
g.farthestViewportElement = <svg#s>
r.getBBox = [object SVGRect]1,2,10,20
r.getCTM = [object SVGMatrix]0,2,-2,0,20,10
r.getScreenCTM = [object SVGMatrix]0,4,-4,0,74,334
r.ownerSVGElement = <svg#s>
r.viewportElement = <svg#s>
r.nearestViewportElement = <svg#s>
r.farthestViewportElement = <svg#s>
c.getBBox = [object SVGRect]5,5,0,0
c.getCTM = [object SVGMatrix]0,2,-2,0,20,10
c.getScreenCTM = [object SVGMatrix]0,4,-4,0,74,334
c.ownerSVGElement = <svg#s>
c.viewportElement = <svg#s>
c.nearestViewportElement = <svg#s>
c.farthestViewportElement = <svg#s>
n.getBBox = [object SVGRect]0,0,10,5
n.getCTM = [object SVGMatrix]4,0,0,4,20,20
n.getScreenCTM = [object SVGMatrix]8,0,0,8,74,354
n.ownerSVGElement = <svg#s>
n.viewportElement = <svg#s>
n.nearestViewportElement = <svg#s>
n.farthestViewportElement = <svg#s>
p.getBBox = [object SVGRect]0,0,10,5
p.getCTM = [object SVGMatrix]2,0,0,2,10,10
p.getScreenCTM = [object SVGMatrix]8,0,0,8,74,354
p.ownerSVGElement = <svg#n>
p.viewportElement = <svg#n>
p.nearestViewportElement = <svg#n>
p.farthestViewportElement = <svg#s>
eg.getBBox = [object SVGRect]0,0,0,0
eg.getCTM = [object SVGMatrix]2,0,0,2,0,0
eg.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
eg.ownerSVGElement = <svg#s>
eg.viewportElement = <svg#s>
eg.nearestViewportElement = <svg#s>
eg.farthestViewportElement = <svg#s>
hid.getBBox = [object SVGRect]0,0,0,0
hid.getCTM = [object SVGMatrix]2,0,0,2,0,0
hid.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
hid.ownerSVGElement = <svg#s>
hid.viewportElement = <svg#s>
hid.nearestViewportElement = <svg#s>
hid.farthestViewportElement = <svg#s>
t.getCTM = [object SVGMatrix]2,0,0,2,0,0
t.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
t.ownerSVGElement = <svg#s>
t.viewportElement = <svg#s>
t.nearestViewportElement = <svg#s>
t.farthestViewportElement = <svg#s>
u.getBBox = [object SVGRect]8,10,3,4
u.getCTM = [object SVGMatrix]2,0,0,2,0,0
u.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
u.ownerSVGElement = <svg#s>
u.viewportElement = <svg#s>
u.nearestViewportElement = <svg#s>
u.farthestViewportElement = <svg#s>
bad.getBBox = [object SVGRect]0,0,0,6
bad.getCTM = [object SVGMatrix]2,0,0,2,0,0
bad.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
bad.ownerSVGElement = <svg#s>
bad.viewportElement = <svg#s>
bad.nearestViewportElement = <svg#s>
bad.farthestViewportElement = <svg#s>
fo.getBBox = [object SVGRect]0,0,10,11
fo.getCTM = [object SVGMatrix]2,0,0,2,0,0
fo.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
fo.ownerSVGElement = <svg#s>
fo.viewportElement = <svg#s>
fo.nearestViewportElement = <svg#s>
fo.farthestViewportElement = <svg#s>
mk.getBBox = THROW TypeError: not a function
mk.getCTM = THROW TypeError: not a function
mk.getScreenCTM = THROW TypeError: not a function
mk.ownerSVGElement = undefined (undefined)
mk.viewportElement = undefined (undefined)
mk.nearestViewportElement = undefined (undefined)
mk.farthestViewportElement = undefined (undefined)
mp.getBBox = THROW TypeError: not a function
mp.getCTM = THROW TypeError: not a function
mp.getScreenCTM = THROW TypeError: not a function
mp.ownerSVGElement = undefined (undefined)
mp.viewportElement = undefined (undefined)
mp.nearestViewportElement = undefined (undefined)
mp.farthestViewportElement = undefined (undefined)
vh.getBBox = THROW TypeError: not a function
vh.getCTM = THROW TypeError: not a function
vh.getScreenCTM = THROW TypeError: not a function
vh.ownerSVGElement = undefined (undefined)
vh.viewportElement = undefined (undefined)
vh.nearestViewportElement = undefined (undefined)
vh.farthestViewportElement = undefined (undefined)
dr.getBBox = [object SVGRect]1,2,3,4
dr.getCTM = [object SVGMatrix]2,0,0,2,0,0
dr.getScreenCTM = [object SVGMatrix]4,0,0,4,34,314
dr.ownerSVGElement = <svg#s>
dr.viewportElement = <svg#s>
dr.nearestViewportElement = <svg#s>
dr.farthestViewportElement = <svg#s>
bbox opts = [object SVGRect]1,2,10,20
bbox len = 0 (number)
bbox num = [object SVGRect]1,2,10,20
bbox same = false (boolean)
ctm same = false (boolean)
bbox write = [object SVGRect]9,2,10,20
detached.getBBox = [object SVGRect]0,0,0,0
detached.getCTM = [object SVGMatrix]1,0,0,1,0,0
detached.getScreenCTM = [object SVGMatrix]1,0,0,1,0,0
detached in svg.getBBox = [object SVGRect]0,0,0,0
detached in svg.getCTM = [object SVGMatrix]1,0,0,1,0,0
detached in svg.getScreenCTM = [object SVGMatrix]1,0,0,1,0,0
detached svg.getScreenCTM = [object SVGMatrix]1,0,0,1,0,0
createSVGPoint = [object SVGPoint]0,0
createSVGMatrix = [object SVGMatrix]1,0,0,1,0,0
createSVGTransform = [object SVGTransform] t1 0 [object SVGMatrix]1,0,0,1,0,0
createSVGNumber = [object SVGNumber] 0
createSVGLength = [object SVGLength] u1 0 0
createSVGAngle = [object SVGAngle] u1 0 0
createSVGRect = [object SVGRect]0,0,0,0
tfm = [object SVGTransform] t1 0 [object SVGMatrix]0,2,-2,0,20,10
tfm none = THROW TypeError: Failed to execute 'createSVGTransformFromMatrix' on 'SVGSVGElement': 1 argument required, but only 0 present.
tfm dict = THROW TypeError: Failed to execute 'createSVGTransformFromMatrix' on 'SVGSVGElement': parameter 1 is not of type 'SVGMatrix'.
tfm bad = THROW TypeError: Failed to execute 'createSVGTransformFromMatrix' on 'SVGSVGElement': parameter 1 is not of type 'SVGMatrix'.
pt = [object SVGPoint]1.100000023841858,3
pt mt = [object SVGPoint]62,338.3999938964844
pt mt0 = THROW TypeError: Failed to execute 'matrixTransform' on 'SVGPoint': 1 argument required, but only 0 present.
pt mt dict = THROW TypeError: Failed to execute 'matrixTransform' on 'SVGPoint': parameter 1 is not of type 'SVGMatrix'.
pt mt num = THROW TypeError: Failed to execute 'matrixTransform' on 'SVGPoint': parameter 1 is not of type 'SVGMatrix'.
pt nan = THROW TypeError: Failed to set the 'x' property on 'SVGPoint': The provided float value is non-finite.
pt ctor = TypeError (string)
pt proto = true (boolean)
pt isDOMPoint = false (boolean)
new SVGMatrix = TypeError (string)
m=== = false (boolean)
m ops = [object SVGMatrix]1.2246467991473532e-16,2,-2,1.2246467991473532e-16,3,4
m nu = [object SVGMatrix]2,0,0,3,0,0
m flip = [object SVGMatrix]-1,0,0,1,1,2
m flipY = [object SVGMatrix]1,0,0,-1,1,2
m skew = [object SVGMatrix]1,0,0.9999999999999999,1,0,0
m skewY = [object SVGMatrix]1,0.9999999999999999,0,1,0,0
m rv = [object SVGMatrix]0.7071067811865476,0.7071067811865475,-0.7071067811865475,0.7071067811865476,0,0
m rv0 = THROW InvalidAccessError: Failed to execute 'rotateFromVector' on 'SVGMatrix': Arguments cannot be zero.
m mul = [object SVGMatrix]3,0,0,3,1,2
m mul0 = THROW TypeError: Failed to execute 'multiply' on 'SVGMatrix': 1 argument required, but only 0 present.
m mul dom = THROW TypeError: Failed to execute 'multiply' on 'SVGMatrix': parameter 1 is not of type 'SVGMatrix'.
m inv = [object SVGMatrix]1,0,0,1,-3,-4
m inv sing = THROW InvalidStateError: Failed to execute 'inverse' on 'SVGMatrix': The matrix is not invertible.
m tr1 = THROW TypeError: Failed to execute 'translate' on 'SVGMatrix': 2 arguments required, but only 1 present.
m scale() = THROW TypeError: Failed to execute 'scale' on 'SVGMatrix': 1 argument required, but only 0 present.
m inst = false (boolean)
m a=NaN = THROW TypeError: Failed to set the 'a' property on 'SVGMatrix': The provided double value is non-finite.
t0 = [object SVGTransform] t1 0 [object SVGMatrix]1,0,0,1,0,0
t matrix same = true (boolean)
t tr = [object SVGTransform] t2 0 [object SVGMatrix]1,0,0,1,3,4
t rot = [object SVGTransform] t4 90 [object SVGMatrix]6.123233995736766e-17,1,-1,6.123233995736766e-17,3,0.9999999999999998
t sc = [object SVGTransform] t3 0 [object SVGMatrix]2,0,0,3,0,0
t skx = [object SVGTransform] t5 45 [object SVGMatrix]1,0,0.9999999999999999,1,0,0
t mat live = [object SVGTransform] t1 0 [object SVGMatrix]5,0,0,1,1,2
t setMatrix = [object SVGTransform] t1 0 [object SVGMatrix]0,2,-2,0,20,10
t setTranslate1 = THROW TypeError: Failed to execute 'setTranslate' on 'SVGTransform': 2 arguments required, but only 1 present.
t bad = THROW TypeError: Failed to execute 'setTranslate' on 'SVGTransform': The provided float value is non-finite.
num = [object SVGNumber] 1.100000023841858
ang = THROW SyntaxError: Failed to set the 'valueAsString' property on 'SVGAngle': The value provided ('1turn') is invalid.
ang2 = [object SVGAngle] u3 114.591552734375 2rad
ang3 = [object SVGAngle] u4 90 100grad
ang4 = [object SVGAngle] u2 90 90deg
ang5 = THROW SyntaxError: Failed to set the 'valueAsString' property on 'SVGAngle': The value provided ('zz') is invalid.
ang6 = THROW NotSupportedError: Failed to execute 'newValueSpecifiedUnits' on 'SVGAngle': Cannot set value with unknown or invalid units (0).
gebi = <rect#r>
gebi html = null (object)
suspend = 1 (number)
unsus = undefined (undefined)
force = undefined (undefined)
len obj = [object SVGLength] u1 0 0
t.bbox near = true true (string)
DONE
TXT

# A rotated box, a scrolled document, a frame and elements under <use>.
cat > "$work/places.html" <<'HTML'
<!DOCTYPE html><body style="margin:0;height:3000px">
<div style="position:absolute;left:100px;top:100px;width:200px;height:100px;transform:rotate(30deg);transform-origin:0 0"><svg id=rs width=200 height=100 style="display:block"><rect id=rr x=10 y=20 width=30 height=40 /></svg></div>
<svg id=ps width=100 height=100 style="position:absolute;left:400px;top:600px"><g transform="translate(3,4)"><rect id=pr x=1 y=1 width=2 height=2 /></g></svg>
<iframe id=f style="position:absolute;left:10px;top:400px;border:0" width=200 height=100 srcdoc="<body style='margin:5px'><svg id=is width=100 height=50 style='display:block'><rect id=ir x=2 y=3 width=4 height=5 /></svg>"></iframe>
<svg id=us width=100 height=100 style="position:absolute;left:600px;top:10px"><defs><g id=dg><rect id=ur x=1 y=2 width=3 height=4 /></g></defs><use href="#dg" id=u1 x=10 y=10 /></svg>
<script>
onload=function(){
var L=[],$=i=>document.getElementById(i);function f(m){return [m.a,m.b,m.c,m.d,m.e,m.f].map(v=>Math.round(v*1000)/1000).join()}
function bx(b){return [b.x,b.y,b.width,b.height].join()}
L.push('rot rr.sctm = '+f($('rr').getScreenCTM()));
L.push('rot rs.sctm = '+f($('rs').getScreenCTM()));
L.push('rot rr.ctm = '+f($('rr').getCTM()));
window.scrollTo(0,200);
L.push('scroll pr.sctm = '+f($('pr').getScreenCTM()));
L.push('scroll pr.bbox = '+bx($('pr').getBBox()));
window.scrollTo(0,0);
var d=$('f').contentDocument;
L.push('frame ir.sctm = '+f(d.getElementById('ir').getScreenCTM()));
L.push('frame ir.ctm = '+f(d.getElementById('ir').getCTM()));
L.push('frame ir.bbox = '+bx(d.getElementById('ir').getBBox()));
L.push('use ur.bbox = '+bx($('ur').getBBox()));
L.push('use ur.sctm = '+f($('ur').getScreenCTM()));
L.push('use u1.bbox = '+bx($('u1').getBBox()));
L.push('use u1.sctm = '+f($('u1').getScreenCTM()));
for(const l of L)console.log(l);console.log('DONE')};
</script>
HTML

cat > "$work/places.txt" <<'TXT'
rot rr.sctm = 0.866,0.5,-0.5,0.866,100,100
rot rs.sctm = 0.866,0.5,-0.5,0.866,100,100
rot rr.ctm = 1,0,0,1,0,0
scroll pr.sctm = 1,0,0,1,403,404
scroll pr.bbox = 1,1,2,2
frame ir.sctm = 1,0,0,1,5,5
frame ir.ctm = 1,0,0,1,0,0
frame ir.bbox = 2,3,4,5
use ur.bbox = 1,2,3,4
use ur.sctm = 1,0,0,1,600,10
use u1.bbox = 11,12,3,4
use u1.sctm = 1,0,0,1,600,10
DONE
TXT

run() {
	page=$1
	scale=$2
	out="$work/$page-$scale"
	if ! timeout 60 "$browser" --render --settle-ms=1500 --output="$out.ppm" --width=$((1000 * scale)) \
	    --height=$((800 * scale)) --device-scale="$scale" "$work/$page.html" >/dev/null 2>"$out.log"; then
		echo "$name: $page at scale $scale: render failed"
		status=1
		return
	fi
	sed -n 's/^console: //p' "$out.log" > "$out.txt"
	if ! diff "$work/$page.txt" "$out.txt"; then
		echo "$name: $page at scale $scale: mismatch"
		status=1
	fi
}

for scale in 1 2; do
	run members "$scale"
	run places "$scale"
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
