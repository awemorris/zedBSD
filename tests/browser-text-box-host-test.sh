#!/bin/sh
# Verifies text-box (text-box-trim, text-box-edge and the shorthand,
# css-inline-3): what is taken and how it is serialized; the heights of boxes
# and the places of their text when the first and the last line are trimmed,
# across nested blocks, floats, containers, line clamps and line heights (a
# block takes its ancestor's trim only as the first or the last child in the
# flow, through overflow:hidden but not through flex, grid or table, and not
# through a border or padding); and the layout made again after the page
# changes.  The font is one of boxes with fractional metrics.  The expected
# values are what Chromium 156 gives.
# Last line: browser-text-box-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-box-host-test.sh
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-text-box-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-text-box.XXXXXX") || exit 1
mkdir -p "$work/home" || exit 1

# The font: em 1000, ascent 930, descent 240, cap height 710, x-height 530.
/usr/bin/python3 -I - "$work" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import base64, io, os, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
def box(h):
    p=TTGlyphPen(None); p.moveTo((50,0)); p.lineTo((50,h)); p.lineTo((450,h)); p.lineTo((450,0)); p.closePath(); return p.glyph()
order=['.notdef','space','x','H','a']
cmap={32:'space',0x78:'x',0x48:'H',0x61:'a'}
gl={'.notdef':TTGlyphPen(None).glyph(),'space':TTGlyphPen(None).glyph(),'x':box(530),'H':box(710),'a':box(530)}
mt={'.notdef':(500,0),'space':(250,0),'x':(500,50),'H':(500,50),'a':(500,50)}
b=FontBuilder(1000,isTTF=True); b.setupGlyphOrder(order); b.setupCharacterMap(cmap); b.setupGlyf(gl); b.setupHorizontalMetrics(mt)
b.setupHorizontalHeader(ascent=930,descent=-240); b.setupNameTable({'familyName':'tb','styleName':'Regular'})
b.setupOS2(version=4,sTypoAscender=930,sTypoDescender=-240,sTypoLineGap=0,usWinAscent=930,usWinDescent=240,sxHeight=530,sCapHeight=710); b.setupPost()
o=io.BytesIO(); b.save(o)
open(os.path.join(sys.argv[1],'font.js'),'w').write('document.write("<style>@font-face{font-family:tb;src:url(data:font/ttf;base64,%s)}</style>")\n'%base64.b64encode(o.getvalue()).decode())
PY

cat <<'HTML' > "$work/parse.html"
<!DOCTYPE html><meta charset=utf-8><div id=root></div>
<script>
var root=document.getElementById('root');
function T(prop,v){root.innerHTML='<p></p>';var p=root.firstChild;p.style.setProperty(prop,v);var c=getComputedStyle(p);
console.log('TT '+prop+' ['+v+'] = '+CSS.supports(prop,v)+' s='+p.style.getPropertyValue(prop)+' css='+p.style.cssText+' c='+c.getPropertyValue(prop)+' cb='+c.getPropertyValue('text-box')+' ct='+c.getPropertyValue('text-box-trim')+' ce='+c.getPropertyValue('text-box-edge'))}
['none','trim-start','trim-end','trim-both','normal','trim-start trim-end','auto','start'].forEach(function(v){T('text-box-trim',v)});
var edges=['auto','text','cap','ex','alphabetic','ideographic','ideographic-ink','text text','text alphabetic','cap text','cap alphabetic','ex text','ex alphabetic','cap cap','ex cap','alphabetic text','text cap','auto text','text auto','cap ideographic','ideographic text','leading','cap alphabetic text','CAP  ALPHABETIC'];
edges.forEach(function(v){T('text-box-edge',v)});
['normal','none','auto','trim-both','trim-start','trim-end','trim-both auto','none auto','none text','trim-both text','cap','text','ex','cap alphabetic','text alphabetic','trim-start cap alphabetic','cap alphabetic trim-start','trim-both cap','none cap alphabetic','trim-both normal','normal auto','alphabetic','cap trim-end alphabetic','trim-end ex','trim-both ex text','inherit','initial'].forEach(function(v){T('text-box',v)});
// inheritance
root.innerHTML='<div style="text-box:trim-both cap alphabetic"><p></p></div>';var c=getComputedStyle(root.firstChild.firstChild);
console.log('TT inherit = '+c.textBoxTrim+' / '+c.textBoxEdge+' / '+c.textBox);
var d=root.firstChild.style;console.log('TT long = '+d.textBoxTrim+' / '+d.textBoxEdge+' / '+d.textBox+' / '+d.cssText);
root.innerHTML='<p></p>';var p=root.firstChild;p.style.textBoxTrim='trim-end';console.log('TT partial = ['+p.style.textBox+']');p.style.textBoxEdge='cap alphabetic';console.log('TT pair = ['+p.style.textBox+'] '+p.style.cssText);
p.style.textBoxTrim='none';console.log('TT nonecap = ['+p.style.textBox+'] '+p.style.cssText);p.style.textBoxEdge='auto';console.log('TT noneauto = ['+p.style.textBox+'] '+p.style.cssText);
p.style.textBoxTrim='trim-both';console.log('TT bothauto = ['+p.style.textBox+'] '+p.style.cssText);
['text-box','text-box-trim','text-box-edge'].forEach(function(n){var x=getComputedStyle(p),l=[];for(var i=0;i<x.length;i++)if(x[i].indexOf('text-box')==0)l.push(x[i]);console.log('TT list '+n+' = '+l.join(','))});
</script>
HTML

cat <<'EXP' > "$work/parse.expected"
TT text-box-trim [none] = true s=none css=text-box-trim: none; c=none cb=normal ct=none ce=auto
TT text-box-trim [trim-start] = true s=trim-start css=text-box-trim: trim-start; c=trim-start cb=trim-start ct=trim-start ce=auto
TT text-box-trim [trim-end] = true s=trim-end css=text-box-trim: trim-end; c=trim-end cb=trim-end ct=trim-end ce=auto
TT text-box-trim [trim-both] = true s=trim-both css=text-box-trim: trim-both; c=trim-both cb=trim-both ct=trim-both ce=auto
TT text-box-trim [normal] = false s= css= c=none cb=normal ct=none ce=auto
TT text-box-trim [trim-start trim-end] = false s= css= c=none cb=normal ct=none ce=auto
TT text-box-trim [auto] = false s= css= c=none cb=normal ct=none ce=auto
TT text-box-trim [start] = false s= css= c=none cb=normal ct=none ce=auto
TT text-box-edge [auto] = true s=auto css=text-box-edge: auto; c=auto cb=normal ct=none ce=auto
TT text-box-edge [text] = true s=text css=text-box-edge: text; c=text cb=none text ct=none ce=text
TT text-box-edge [cap] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [ex] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [alphabetic] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [ideographic] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [ideographic-ink] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [text text] = true s=text css=text-box-edge: text; c=text cb=none text ct=none ce=text
TT text-box-edge [text alphabetic] = true s=text alphabetic css=text-box-edge: text alphabetic; c=text alphabetic cb=none text alphabetic ct=none ce=text alphabetic
TT text-box-edge [cap text] = true s=cap text css=text-box-edge: cap text; c=cap text cb=none cap text ct=none ce=cap text
TT text-box-edge [cap alphabetic] = true s=cap alphabetic css=text-box-edge: cap alphabetic; c=cap alphabetic cb=none cap alphabetic ct=none ce=cap alphabetic
TT text-box-edge [ex text] = true s=ex text css=text-box-edge: ex text; c=ex text cb=none ex text ct=none ce=ex text
TT text-box-edge [ex alphabetic] = true s=ex alphabetic css=text-box-edge: ex alphabetic; c=ex alphabetic cb=none ex alphabetic ct=none ce=ex alphabetic
TT text-box-edge [cap cap] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [ex cap] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [alphabetic text] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [text cap] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [auto text] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [text auto] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [cap ideographic] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [ideographic text] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [leading] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [cap alphabetic text] = false s= css= c=auto cb=normal ct=none ce=auto
TT text-box-edge [CAP  ALPHABETIC] = true s=cap alphabetic css=text-box-edge: cap alphabetic; c=cap alphabetic cb=none cap alphabetic ct=none ce=cap alphabetic
TT text-box [normal] = true s=normal css=text-box: normal; c=normal cb=normal ct=none ce=auto
TT text-box [none] = true s=normal css=text-box: normal; c=normal cb=normal ct=none ce=auto
TT text-box [auto] = true s=trim-both css=text-box: trim-both; c=trim-both cb=trim-both ct=trim-both ce=auto
TT text-box [trim-both] = true s=trim-both css=text-box: trim-both; c=trim-both cb=trim-both ct=trim-both ce=auto
TT text-box [trim-start] = true s=trim-start css=text-box: trim-start; c=trim-start cb=trim-start ct=trim-start ce=auto
TT text-box [trim-end] = true s=trim-end css=text-box: trim-end; c=trim-end cb=trim-end ct=trim-end ce=auto
TT text-box [trim-both auto] = true s=trim-both css=text-box: trim-both; c=trim-both cb=trim-both ct=trim-both ce=auto
TT text-box [none auto] = true s=normal css=text-box: normal; c=normal cb=normal ct=none ce=auto
TT text-box [none text] = true s=none text css=text-box: none text; c=none text cb=none text ct=none ce=text
TT text-box [trim-both text] = true s=text css=text-box: text; c=text cb=text ct=trim-both ce=text
TT text-box [cap] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [text] = true s=text css=text-box: text; c=text cb=text ct=trim-both ce=text
TT text-box [ex] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [cap alphabetic] = true s=cap alphabetic css=text-box: cap alphabetic; c=cap alphabetic cb=cap alphabetic ct=trim-both ce=cap alphabetic
TT text-box [text alphabetic] = true s=text alphabetic css=text-box: text alphabetic; c=text alphabetic cb=text alphabetic ct=trim-both ce=text alphabetic
TT text-box [trim-start cap alphabetic] = true s=trim-start cap alphabetic css=text-box: trim-start cap alphabetic; c=trim-start cap alphabetic cb=trim-start cap alphabetic ct=trim-start ce=cap alphabetic
TT text-box [cap alphabetic trim-start] = true s=trim-start cap alphabetic css=text-box: trim-start cap alphabetic; c=trim-start cap alphabetic cb=trim-start cap alphabetic ct=trim-start ce=cap alphabetic
TT text-box [trim-both cap] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [none cap alphabetic] = true s=none cap alphabetic css=text-box: none cap alphabetic; c=none cap alphabetic cb=none cap alphabetic ct=none ce=cap alphabetic
TT text-box [trim-both normal] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [normal auto] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [alphabetic] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [cap trim-end alphabetic] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [trim-end ex] = false s= css= c=normal cb=normal ct=none ce=auto
TT text-box [trim-both ex text] = true s=ex text css=text-box: ex text; c=ex text cb=ex text ct=trim-both ce=ex text
TT text-box [inherit] = true s=inherit css=text-box: inherit; c=normal cb=normal ct=none ce=auto
TT text-box [initial] = true s=initial css=text-box: initial; c=normal cb=normal ct=none ce=auto
TT inherit = none / cap alphabetic / none cap alphabetic
TT long = trim-both / cap alphabetic / cap alphabetic / text-box: cap alphabetic;
TT partial = []
TT pair = [trim-end cap alphabetic] text-box: trim-end cap alphabetic;
TT nonecap = [none cap alphabetic] text-box: none cap alphabetic;
TT noneauto = [normal] text-box: normal;
TT bothauto = [trim-both] text-box: trim-both;
TT list text-box = text-box-edge,text-box-trim
TT list text-box-trim = text-box-edge,text-box-trim
TT list text-box-edge = text-box-edge,text-box-trim
EXP

cat <<'HTML' > "$work/layout.html"
<!DOCTYPE html><meta charset=utf-8><script src=font.js></script>
<script>
// C(name, html) records a case; go() prints, for each, the boxes (.m) relative to the case and the text rects.
var cs=[];function C(n,h){cs.push([n,h])}
var CSS='body{margin:0;font:16px/1.5 tb;width:1000px}.c{position:relative;width:300px;float:left;clear:left}';
document.write('<style>'+CSS+'</style><div id=r></div>');
function R(v){return Math.round(v*100)/100}
function show(){
 [].forEach.call(document.querySelectorAll('.c'),function(c,i){var q=c.getBoundingClientRect(),o=[];
  o.push('H'+R(q.height));
  [].forEach.call(c.querySelectorAll('.m'),function(e){var b=e.getBoundingClientRect();o.push('m'+R(b.top-q.top)+','+R(b.height))});
  var w=document.createTreeWalker(c,NodeFilter.SHOW_TEXT),t;while(!c.querySelector('[data-notext]')&&(t=w.nextNode())){if(!t.data.trim()||t.parentNode.tagName=='STYLE')continue;var g=document.createRange();g.selectNodeContents(t);
   [].forEach.call(g.getClientRects(),function(b){o.push('t'+R(b.top-q.top)+','+R(b.height))})}
  [].forEach.call(c.querySelectorAll('.s'),function(e){o.push('s'+e.scrollHeight+','+e.clientHeight)});
  console.log('TT '+cs[i][0]+' = '+o.join(' '))})}
function go(){r.innerHTML=cs.map(function(c){return '<div class=c>'+c[1]+'</div>'}).join('');
 document.fonts.ready.then(function(){setTimeout(show,300)})}
var trims=['none','trim-start','trim-end','trim-both'],edges=['auto','text','cap alphabetic','ex alphabetic','cap text'];
['1.5','0.8'].forEach(function(lh){trims.forEach(function(t){edges.forEach(function(e){
 C(lh+' '+t+' '+e,'<div class=m style="line-height:'+lh+';text-box-trim:'+t+';text-box-edge:'+e+'">Hx</div>')})})});
C('3lines','<div class=m style="text-box:trim-both cap alphabetic">Hx<br>Hx<br>Hx</div>');
C('own padding','<div class=m style="text-box:trim-both cap alphabetic;padding:5px 0">Hx</div>');
C('own border','<div class=m style="text-box:trim-both cap alphabetic;border:3px solid;border-width:3px 0">Hx</div>');
C('child padding top','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="padding-top:5px">Hx</div></div>');
C('child padding bottom','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="padding-bottom:5px">Hx</div></div>');
C('child border','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="border:2px solid">Hx</div></div>');
C('child margin','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="margin:5px 0">Hx</div></div>');
C('nested two','<div class=m style="text-box:trim-both cap alphabetic"><div class=m>Hx</div><div class=m>Hx<br>Hx</div></div>');
C('nested deep','<div class=m style="text-box:trim-both cap alphabetic"><div class=m><div class=m>Hx</div></div><div class=m><div class=m>Hx</div></div></div>');
C('anon','<div class=m style="text-box:trim-both cap alphabetic">Hx<div class=m>Hx</div>Hx</div>');
C('empty before','<div class=m style="text-box:trim-both cap alphabetic"><div class=m></div><div class=m>Hx</div></div>');
C('empty after','<div class=m style="text-box:trim-both cap alphabetic"><div class=m>Hx</div><div class=m></div></div>');
C('high before','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="height:10px"></div><div class=m>Hx</div></div>');
C('high after','<div class=m style="text-box:trim-both cap alphabetic"><div class=m>Hx</div><div class=m style="height:10px"></div></div>');
C('img block after','<div class=m style="text-box:trim-both cap alphabetic"><div class=m>Hx</div><canvas width=10 height=10 style="display:block"></canvas></div>');
C('empty span line','<div class=m style="text-box:trim-both cap alphabetic"><div class=m><span></span></div><div class=m>Hx</div></div>');
C('list','<ul class=m style="text-box:trim-both cap alphabetic;margin:0"><li class=m>Hx</li><li class=m>Hx</li></ul>');
C('li own','<div class=m style="list-style:inside"><li class=m style="text-box:trim-both cap alphabetic">Hx</li></div>');
C('float after','<div class=m style="text-box:trim-both cap alphabetic"><div class=m>Hx</div><div class=m style="float:left;width:20px;height:20px"></div></div>');
C('float with text','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="float:left">Hx</div><div class=m>Hx</div></div>');
C('abs after','<div class=m style="text-box:trim-both cap alphabetic"><div class=m>Hx</div><div style="position:absolute;height:10px"></div></div>');
C('abs before','<div class=m style="text-box:trim-both cap alphabetic"><div style="position:absolute;height:10px"></div><div class=m>Hx</div></div>');
C('overflow child','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="overflow:hidden">Hx</div></div>');
C('flow-root child','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="display:flow-root">Hx</div></div>');
C('flex child','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="display:flex"><div class=m>Hx</div></div></div>');
C('flex self','<div class=m style="text-box:trim-both cap alphabetic;display:flex">Hx</div>');
C('grid child','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="display:grid">Hx</div></div>');
C('table child','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="display:table">Hx</div></div>');
C('cell self','<div style="display:table"><div class=m style="display:table-cell;text-box:trim-both cap alphabetic">Hx</div></div>');
C('inline-block self','<div class=m>a <span class=m style="display:inline-block;text-box:trim-both cap alphabetic">Hx</span></div>');
C('inline-block child','<div class=m style="text-box:trim-both cap alphabetic">a <span class=m style="display:inline-block">Hx</span></div>');
C('float self','<div class=m style="float:left;text-box:trim-both cap alphabetic">Hx</div>');
C('hidden 16','<div class=m style="text-box:trim-both cap alphabetic;overflow:hidden">Hx</div>');
C('hidden height','<div class=m style="text-box:trim-both cap alphabetic;overflow:hidden;height:13px">Hx</div>');
C('height 40','<div class=m style="text-box:trim-both cap alphabetic;height:40px">Hx</div>');
C('min-height 40','<div class=m style="text-box:trim-both cap alphabetic;min-height:40px">Hx</div>');
C('child height','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="height:30px">Hx</div></div>');
C('child height2','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="height:10px">Hx</div></div>');
C('tall inline','<div class=m style="text-box:trim-both cap alphabetic">Hx<span style="font-size:32px">H</span></div>');
C('va top','<div class=m style="text-box:trim-both cap alphabetic">Hx<span style="vertical-align:super">H</span></div>');
C('first-line lh','<style>.fl2::first-line{line-height:3}</style><div class="m fl2" style="text-box:trim-both cap alphabetic">Hx<br>Hx</div>');
C('inner edge','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="text-box-edge:ex alphabetic">Hx</div></div>');
C('inner font','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="font-size:32px">Hx</div></div>');
C('inner auto','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="text-box-edge:auto">Hx</div></div>');
C('inner trim','<div class=m style="text-box:trim-start cap alphabetic"><div class=m style="text-box:trim-end text">Hx</div></div>');
C('inner trim2','<div class=m style="text-box:trim-end cap alphabetic"><div class=m style="text-box:trim-end ex text">Hx</div></div>');
C('inner no end sib','<div class=m style="text-box:trim-both cap alphabetic"><div class=m style="text-box:trim-end">Hx</div><div class=m>Hx</div></div>');
C('no line','<div class=m style="text-box:trim-both cap alphabetic;height:10px"></div>');
C('br only','<div class=m style="text-box:trim-both cap alphabetic"><br></div>');
C('br end','<div class=m style="text-box:trim-both cap alphabetic">Hx<br><br></div>');
C('clamp','<div class=m data-notext style="text-box:trim-both cap alphabetic;display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;overflow:hidden">Hx<br>Hx<br>Hx</div>');
C('fieldset','<fieldset class=m style="text-box:trim-both cap alphabetic;margin:0;border:0;padding:0"><div class=m>Hx</div></fieldset>');
C('button','<button class=m style="text-box:trim-both cap alphabetic;font:inherit;padding:0;border:0">Hx</button>');
C('ruby','<div class=m style="text-box:trim-both cap alphabetic"><ruby>H<rt>x</rt></ruby></div>');
C('vertical','<div class=m style="text-box:trim-both cap alphabetic;writing-mode:vertical-rl;height:100px">Hx</div>');
var T='text-box:trim-both cap alphabetic';
function D(n,h){C(n,'<div class=m style="'+T+'">'+h+'</div>')}
D('flex first','<div class=m style="display:flex"><div class=m>Hx</div></div><div class=m>Hx</div>');
D('table first','<div class=m style="display:table">Hx</div><div class=m>Hx</div>');
D('empty span then block','<span></span><div class=m>Hx</div>');
D('block then empty span','<div class=m>Hx</div><span></span>');
D('ws around','\n  <div class=m>Hx</div>\n  ');
D('contents','<div style="display:contents"><div class=m>Hx</div></div>');
D('none first','<div style="display:none">x</div><div class=m>Hx</div><div style="display:none">x</div>');
D('rel child','<div class=m style="position:relative;top:3px">Hx</div>');
D('fieldset child','<fieldset class=m style="margin:0;border:0;padding:0"><div class=m>Hx</div></fieldset>');
D('float then block','<div style="float:left;width:10px;height:10px"></div><div class=m>Hx</div>');
D('canvas first','<canvas width=10 height=10 style="display:block"></canvas><div class=m>Hx</div>');
D('block inside span','<span><div class=m>Hx</div></span>');
D('inline then block','Hx<div class=m></div>');
D('block then inline','<div class=m></div>Hx');
D('float only child','<div style="float:left;width:10px;height:10px"></div>Hx');
D('float only after text','Hx<div style="float:left;width:10px;height:10px"></div>');
D('overflow pad','<div class=m style="overflow:hidden;padding-top:1px">Hx</div>');
D('inline-block line','<span style="display:inline-block;height:40px;width:10px"></span>Hx');
D('img line','<canvas width=10 height=40></canvas>Hx');
D('lh normal','<div class=m style="line-height:normal">Hx</div>');
D('lh 13px','<div class=m style="line-height:13px">Hx<br>Hx</div>');
D('li marker block','<ul style="margin:0"><li><div class=m>Hx</div></li></ul>');
D('scroll','<div class=m style="overflow:auto;height:20px">Hx<br>Hx</div>');
C('hidden end','<div class="m s" style="text-box:trim-end cap alphabetic;overflow:hidden">Hx</div>');
C('hidden none','<div class="m s" style="overflow:hidden">Hx</div>');
C('hidden parent','<div class="m s" style="overflow:hidden"><div class=m style="text-box:trim-both cap alphabetic">Hx</div></div>');
C('abs self','<div style="position:relative;height:50px"><div class=m style="position:absolute;text-box:trim-both cap alphabetic">Hx</div></div>');
C('fit-content','<div class=m style="width:max-content;text-box:trim-both cap alphabetic">Hx Hx</div>');
C('aspect','<div class=m style="aspect-ratio:10/1;text-box:trim-both cap alphabetic">Hx</div>');
C('margin collapse','<div class=m style="margin-bottom:10px;text-box:trim-both cap alphabetic">Hx</div><div class=m style="margin-top:4px">Hx</div>');
C('flex item own','<div style="display:flex;align-items:baseline"><div class=m style="text-box:trim-both cap alphabetic">Hx</div><div class=m>Hx</div></div>');
C('ib baseline','<div class=m>Hx <span class=m style="display:inline-block;text-box:trim-both cap alphabetic">Hx<br>Hx</span></div>');
C('ib baseline start','<div class=m>Hx <span class=m style="display:inline-block;text-box:trim-start cap alphabetic">Hx</span></div>');
C('table cell baseline','<div style="display:table"><div style="display:table-row"><div class=m style="display:table-cell;vertical-align:baseline;text-box:trim-both cap alphabetic">Hx</div><div class=m style="display:table-cell;vertical-align:baseline">Hx</div></div></div>');
go();
</script>
HTML

cat <<'EXP' > "$work/layout.expected"
TT 1.5 none auto = H24 m0,24 t2,19
TT 1.5 none text = H24 m0,24 t2,19
TT 1.5 none cap alphabetic = H24 m0,24 t2,19
TT 1.5 none ex alphabetic = H24 m0,24 t2,19
TT 1.5 none cap text = H24 m0,24 t2,19
TT 1.5 trim-start auto = H22 m0,22 t0,19
TT 1.5 trim-start text = H22 m0,22 t0,19
TT 1.5 trim-start cap alphabetic = H18.36 m0,18.36 t-3.64,19
TT 1.5 trim-start ex alphabetic = H15.48 m0,15.48 t-6.52,19
TT 1.5 trim-start cap text = H18.36 m0,18.36 t-3.64,19
TT 1.5 trim-end auto = H21 m0,21 t2,19
TT 1.5 trim-end text = H21 m0,21 t2,19
TT 1.5 trim-end cap alphabetic = H17 m0,17 t2,19
TT 1.5 trim-end ex alphabetic = H17 m0,17 t2,19
TT 1.5 trim-end cap text = H21 m0,21 t2,19
TT 1.5 trim-both auto = H19 m0,19 t0,19
TT 1.5 trim-both text = H19 m0,19 t0,19
TT 1.5 trim-both cap alphabetic = H11.36 m0,11.36 t-3.64,19
TT 1.5 trim-both ex alphabetic = H8.48 m0,8.48 t-6.52,19
TT 1.5 trim-both cap text = H15.36 m0,15.36 t-3.64,19
TT 0.8 none auto = H12.8 m0,12.8 t-4,19
TT 0.8 none text = H12.8 m0,12.8 t-4,19
TT 0.8 none cap alphabetic = H12.8 m0,12.8 t-4,19
TT 0.8 none ex alphabetic = H12.8 m0,12.8 t-4,19
TT 0.8 none cap text = H12.8 m0,12.8 t-4,19
TT 0.8 trim-start auto = H16.8 m0,16.8 t0,19
TT 0.8 trim-start text = H16.8 m0,16.8 t0,19
TT 0.8 trim-start cap alphabetic = H13.16 m0,13.16 t-3.64,19
TT 0.8 trim-start ex alphabetic = H10.28 m0,10.28 t-6.52,19
TT 0.8 trim-start cap text = H13.16 m0,13.16 t-3.64,19
TT 0.8 trim-end auto = H15 m0,15 t-4,19
TT 0.8 trim-end text = H15 m0,15 t-4,19
TT 0.8 trim-end cap alphabetic = H11 m0,11 t-4,19
TT 0.8 trim-end ex alphabetic = H11 m0,11 t-4,19
TT 0.8 trim-end cap text = H15 m0,15 t-4,19
TT 0.8 trim-both auto = H19 m0,19 t0,19
TT 0.8 trim-both text = H19 m0,19 t0,19
TT 0.8 trim-both cap alphabetic = H11.36 m0,11.36 t-3.64,19
TT 0.8 trim-both ex alphabetic = H8.48 m0,8.48 t-6.52,19
TT 0.8 trim-both cap text = H15.36 m0,15.36 t-3.64,19
TT 3lines = H59.36 m0,59.36 t-3.64,19 t20.36,19 t44.36,19
TT own padding = H21.36 m0,21.36 t1.36,19
TT own border = H17.36 m0,17.36 t-0.64,19
TT child padding top = H22 m0,22 m0,22 t7,19
TT child padding bottom = H23.36 m0,23.36 m0,23.36 t-3.64,19
TT child border = H28 m0,28 m0,28 t4,19
TT child margin = H21.36 m5,11.36 m5,11.36 t1.36,19
TT nested two = H59.36 m0,59.36 m0,18.36 m18.36,41 t-3.64,19 t20.36,19 t44.36,19
TT nested deep = H35.36 m0,35.36 m0,18.36 m0,18.36 m18.36,17 m18.36,17 t-3.64,19 t20.36,19
TT anon = H59.36 m0,59.36 m18.36,24 t-3.64,19 t20.36,19 t44.36,19
TT empty before = H17 m0,17 m0,0 m0,17 t2,19
TT empty after = H18.36 m0,18.36 m0,18.36 m18.36,0 t-3.64,19
TT high before = H27 m0,27 m0,10 m10,17 t12,19
TT high after = H28.36 m0,28.36 m0,18.36 m18.36,10 t-3.64,19
TT img block after = H28.36 m0,28.36 m0,18.36 t-3.64,19
TT empty span line = H17 m0,17 m0,0 m0,17 t2,19
TT list = H35.36 m0,35.36 m0,18.36 m18.36,17 t-3.64,19 t20.36,19
TT li own = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT float after = H31.36 m0,11.36 m0,11.36 m11.36,20 t-3.64,19
TT float with text = H24 m0,11.36 m0,24 m0,11.36 t2,19 t-3.64,19
TT abs after = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT abs before = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT overflow child = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT flow-root child = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT flex child = H24 m0,24 m0,24 m0,24 t2,19
TT flex self = H24 m0,24 t2,19
TT grid child = H24 m0,24 m0,24 t2,19
TT table child = H24 m0,24 m0,24 t2,19
TT cell self = H11.36 m0,11.36 t-3.64,19
TT inline-block self = H24 m0,24 m5.64,11.36 t2,19 t2,19
TT inline-block child = H11.36 m0,11.36 m-5.64,24 t-3.64,19 t-3.64,19
TT float self = H11.36 m0,11.36 t-3.64,19
TT hidden 16 = H11.36 m0,11.36 t-3.64,19
TT hidden height = H13 m0,13 t-3.64,19
TT height 40 = H40 m0,40 t-3.64,19
TT min-height 40 = H40 m0,40 t-3.64,19
TT child height = H30 m0,30 m0,30 t-3.64,19
TT child height2 = H10 m0,10 m0,10 t-3.64,19
TT tall inline = H11.36 m0,11.36 t-3.64,19 t-18.64,38
TT va top = H11.36 m0,11.36 t-3.64,19 t-9.97,19
TT first-line lh = H47.36 m0,47.36 t-3.64,19 t32.36,19
TT inner edge = H8.48 m0,8.48 m0,8.48 t-6.52,19
TT inner font = H22.72 m0,22.72 m0,22.72 t-7.28,38
TT inner auto = H19 m0,19 m0,19 t0,19
TT inner trim = H19 m0,19 m0,19 t0,19
TT inner trim2 = H21 m0,21 m0,21 t2,19
TT inner no end sib = H36 m0,36 m0,19 m19,17 t0,19 t21,19
TT no line = H10 m0,10
TT br only = H11.36 m0,11.36
TT br end = H35.36 m0,35.36 t-3.64,19
TT clamp = H35.36 m0,35.36
TT fieldset = H24 m0,24 m0,24 t2,19
TT button = H24 m5.64,11.36 t2,19
TT ruby = H11.36 m0,11.36 t-3.64,19 t-10.64,9
TT vertical = H100 m0,100 t0,16
TT flex first = H41 m0,41 m0,24 m0,24 m24,17 t2,19 t26,19
TT table first = H41 m0,41 m0,24 m24,17 t2,19 t26,19
TT empty span then block = H17 m0,17 m0,17 t2,19
TT block then empty span = H18.36 m0,18.36 m0,18.36 t-3.64,19
TT ws around = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT contents = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT none first = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT rel child = H11.36 m0,11.36 m3,11.36 t-0.64,19
TT fieldset child = H24 m0,24 m0,24 m0,24 t2,19
TT float then block = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT canvas first = H27 m0,27 m10,17 t12,19
TT block inside span = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT inline then block = H18.36 m0,18.36 m18.36,0 t-3.64,19
TT block then inline = H17 m0,17 m0,0 t2,19
TT float only child = H11.36 m0,11.36 t-3.64,19
TT float only after text = H11.36 m0,11.36 t-3.64,19
TT overflow pad = H18 m0,18 m0,18 t3,19
TT inline-block line = H11.36 m0,11.36 t-3.64,19
TT img line = H11.36 m0,11.36 t-3.64,19
TT lh normal = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT lh 13px = H24.36 m0,24.36 m0,24.36 t-3.64,19 t9.36,19
TT li marker block = H11.36 m0,11.36 m0,11.36 t-3.64,19
TT scroll = H20 m0,20 m0,20 t-3.64,19 t20.36,19
TT hidden end = H17 m0,17 t2,19 s24,17
TT hidden none = H24 m0,24 t2,19 s24,24
TT hidden parent = H11.36 m0,11.36 m0,11.36 t-3.64,19 s18,11
TT abs self = H50 m0,11.36 t-3.64,19
TT fit-content = H11.36 m0,11.36 t-3.64,19
TT aspect = H30 m0,30 t-3.64,19
TT margin collapse = H45.36 m0,11.36 m21.36,24 t-3.64,19 t23.36,19
TT flex item own = H24 m5.64,11.36 m0,24 t2,19 t2,19
TT ib baseline = H42.36 m0,42.36 m0,35.36 t20.36,19 t-3.64,19 t20.36,19
TT ib baseline start = H24 m0,24 m5.64,18.36 t2,19 t2,19
TT table cell baseline = H24 m0,24 m0,24 t2,19 t2,19
EXP

cat <<'HTML' > "$work/change.html"
<!DOCTYPE html><meta charset=utf-8><script src=font.js></script>
<style>body{margin:0;font:16px/1.5 tb;width:1000px}.c{position:relative;width:300px;float:left;clear:left}.on{text-box:trim-both cap alphabetic}.ex{text-box-edge:ex alphabetic}.pad{padding-top:3px;padding-bottom:3px}</style>
<div id=r></div>
<script>
function R(v){return Math.round(v*100)/100}
var base='<div class="m"><div class="m k1">Hx</div><div class="m k2">Hx<br>Hx</div><div class="m k3"><div class=m>Hx</div></div></div>';
var ids=['toggle on','toggle off','append','prepend','remove first','remove last','text','edge','pad','float','inline add','nested'];
r.innerHTML=ids.map(function(){return '<div class=c>'+base+'</div>'}).join('');
var cs=[].slice.call(r.children);
function el(i){return cs[i].firstChild}
function show(tag){cs.forEach(function(c,i){var q=c.getBoundingClientRect(),o=['H'+R(q.height)];[].forEach.call(c.querySelectorAll('.m'),function(e){var b=e.getBoundingClientRect();o.push('m'+R(b.top-q.top)+','+R(b.height))});
 var w=document.createTreeWalker(c,NodeFilter.SHOW_TEXT),t;while(t=w.nextNode()){var g=document.createRange();g.selectNodeContents(t);[].forEach.call(g.getClientRects(),function(b){o.push('t'+R(b.top-q.top)+','+R(b.height))})}
 console.log('TT '+tag+' '+ids[i]+' = '+o.join(' '))})}
function step1(){
 el(1).className='m on';
 [2,3,4,5,6,7,8,9,10,11].forEach(function(i){el(i).className='m on'});
 show('a');
 setTimeout(step2,300)}
function step2(){
 el(0).className='m on';
 el(1).className='m';
 el(2).insertAdjacentHTML('beforeend','<div class="m">Hx</div>');
 el(3).insertAdjacentHTML('afterbegin','<div class="m">Hx</div>');
 el(4).removeChild(el(4).firstChild);
 el(5).removeChild(el(5).lastChild);
 el(6).querySelector('.k1').firstChild.data='Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx Hx';
 el(7).className='m on ex';
 el(8).querySelector('.k1').className='m k1 pad';el(8).querySelector('.k3').className='m k3 pad';
 el(9).insertAdjacentHTML('afterbegin','<div style="float:left;width:10px;height:10px"></div>');el(9).insertAdjacentHTML('beforeend','<div style="position:absolute;height:10px"></div>');
 el(10).appendChild(document.createTextNode('Hx'));
 el(11).querySelector('.k3').insertAdjacentHTML('beforeend','<div class=m>Hx</div>');
 show('b');
 setTimeout(step3,300)}
function step3(){
 el(2).removeChild(el(2).lastChild);
 el(8).querySelector('.k1').className='m k1';el(8).querySelector('.k3').className='m k3';
 el(10).removeChild(el(10).lastChild);
 show('c')}
document.fonts.ready.then(function(){setTimeout(function(){show('0');setTimeout(step1,300)},300)});
</script>
HTML

cat <<'EXP' > "$work/change.expected"
TT 0 toggle on = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 toggle off = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 append = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 prepend = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 remove first = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 remove last = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 text = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 edge = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 pad = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 float = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 inline add = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT 0 nested = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT a toggle on = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT a toggle off = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a append = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a prepend = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a remove first = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a remove last = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a text = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a edge = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a pad = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a float = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a inline add = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT a nested = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT b toggle on = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT b toggle off = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT b append = H107.36 m0,107.36 m0,18.36 m18.36,48 m66.36,24 m66.36,24 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT b prepend = H107.36 m0,107.36 m0,18.36 m18.36,24 m42.36,48 m90.36,17 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT b remove first = H59.36 m0,59.36 m0,42.36 m42.36,17 m42.36,17 t-3.64,19 t20.36,19 t44.36,19
TT b remove last = H59.36 m0,59.36 m0,18.36 m18.36,41 t-3.64,19 t20.36,19 t44.36,19
TT b text = H107.36 m0,107.36 m0,42.36 m42.36,48 m90.36,17 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT b edge = H80.48 m0,80.48 m0,15.48 m15.48,48 m63.48,17 m63.48,17 t-6.52,19 t17.48,19 t41.48,19 t65.48,19
TT b pad = H108 m0,108 m0,30 m30,48 m78,30 m81,24 t5,19 t32,19 t56,19 t83,19
TT b float = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT b inline add = H107.36 m0,107.36 m0,18.36 m18.36,48 m66.36,24 m66.36,24 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT b nested = H107.36 m0,107.36 m0,18.36 m18.36,48 m66.36,41 m66.36,24 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT c toggle on = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT c toggle off = H96 m0,96 m0,24 m24,48 m72,24 m72,24 t2,19 t26,19 t50,19 t74,19
TT c append = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT c prepend = H107.36 m0,107.36 m0,18.36 m18.36,24 m42.36,48 m90.36,17 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT c remove first = H59.36 m0,59.36 m0,42.36 m42.36,17 m42.36,17 t-3.64,19 t20.36,19 t44.36,19
TT c remove last = H59.36 m0,59.36 m0,18.36 m18.36,41 t-3.64,19 t20.36,19 t44.36,19
TT c text = H107.36 m0,107.36 m0,42.36 m42.36,48 m90.36,17 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
TT c edge = H80.48 m0,80.48 m0,15.48 m15.48,48 m63.48,17 m63.48,17 t-6.52,19 t17.48,19 t41.48,19 t65.48,19
TT c pad = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT c float = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT c inline add = H83.36 m0,83.36 m0,18.36 m18.36,48 m66.36,17 m66.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19
TT c nested = H107.36 m0,107.36 m0,18.36 m18.36,48 m66.36,41 m66.36,24 m90.36,17 t-3.64,19 t20.36,19 t44.36,19 t68.36,19 t92.36,19
EXP

failed=0
for page in parse layout change; do
	HOME=$work/home XDG_DATA_HOME=$work/home/data XDG_CONFIG_HOME=$work/home/config XDG_CACHE_HOME=$work/home/cache XDG_RUNTIME_DIR=$work/home TMPDIR=$work \
	    timeout 120 "$browser" --run --width=1280 --height=1500 --settle-ms=1500 "$work/$page.html" > "$work/$page.out" 2> "$work/$page.err"
	grep '^TT' "$work/$page.out" | sed 's/ *$//' > "$work/$page.got"
	if ! diff "$work/$page.expected" "$work/$page.got"; then
		echo "$name: $page differs"
		cat "$work/$page.err"
		failed=1
	fi
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
