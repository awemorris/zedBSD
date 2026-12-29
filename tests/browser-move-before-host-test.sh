#!/bin/sh
# Checks moveBefore(): a node moves inside its tree and keeps its frame, focus,
# scroll, top layer, animation and option state; live ranges, iterators, records,
# slots and custom element callbacks follow (DOM Living Standard, "move").
# Last line: browser-move-before-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-move-before-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-move-before-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-move-before.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>@keyframes mv{from{left:0px}to{left:100px}} #an{position:relative;animation:mv 100s linear} .sc{height:40px;overflow:auto}</style>
<div id=A><b id=m1></b><iframe id=fr srcdoc="<input id=fi>"></iframe></div><div id=B><i id=m2></i></div><div id=F></div><pre id=o></pre>
<script>
var L=[];function P(n,v){v=n+' = '+v;L.push(v);console.log(v);o.textContent=L.join('\n')}
function T(n,f){try{P(n,f())}catch(e){P(n,'THROW '+e.name+': '+e.message)}}
function H(s){var t=document.createElement('template');t.innerHTML=s;return t.content}
function box(a,b){A.replaceChildren(H(a));B.replaceChildren(H(b||''))}
var $=function(i){return document.getElementById(i)};
var loads=0;fr.onload=function(){loads++;if(loads===1)go()};
function go(){
fr.contentWindow.mark=7;var w=fr.contentWindow;
T('frame',function(){fr.contentDocument.getElementById('fi').focus();var ev=[];fr.contentWindow.onunload=function(){ev.push('unload')};fr.contentWindow.onpagehide=function(){ev.push('pagehide')};B.moveBefore(fr,m2);return [fr.parentNode.id,fr.contentWindow===w,fr.contentWindow.mark,document.activeElement.id,fr.contentDocument.activeElement.id,ev.length,m2.previousSibling===fr]});F.moveBefore(fr,null);
T('bad ref',function(){B.moveBefore(m1,A)});
T('detached node',function(){B.moveBefore(document.createElement('u'),null)});
T('detached parent',function(){document.createElement('u').moveBefore(m1,null)});
T('self',function(){B.moveBefore(B,null)});
T('ancestor',function(){B.moveBefore(document.body,null)});
T('one arg',function(){B.moveBefore(m1)});
T('no arg',function(){B.moveBefore()});
T('ref undefined',function(){B.moveBefore(m1,undefined);return B.lastChild===m1});
T('ref number',function(){B.moveBefore(m1,3)});
T('node string',function(){B.moveBefore('x',null)});
T('document',function(){document.moveBefore(m1,null)});
T('document text',function(){var t=document.createTextNode('x');B.append(t);document.moveBefore(t,null)});
T('document comment',function(){var t=document.createComment('x');B.append(t);document.moveBefore(t,null);t.remove();return 'ok'});
T('document html',function(){document.moveBefore(document.documentElement,null);return document.documentElement.localName});
T('document before doctype',function(){document.moveBefore(document.documentElement,document.doctype)});
T('doctype',function(){document.moveBefore(document.doctype,document.documentElement)});
T('fragment node',function(){B.moveBefore(H('<u></u>'),null)});
T('fragment',function(){document.createDocumentFragment().moveBefore(m1,null)});
T('in fragment',function(){var f=H('<u></u><s></s>');f.moveBefore(f.lastChild,f.firstChild);return f.firstChild.localName});
T('in detached',function(){var d=document.createElement('div');d.innerHTML='<p><u></u></p><p></p>';d.lastChild.moveBefore(d.firstChild.firstChild,null);return d.innerHTML});
T('length',function(){return [Element.prototype.moveBefore.length,Document.prototype.moveBefore.length,DocumentFragment.prototype.moveBefore.length,typeof CharacterData.prototype.moveBefore,B.moveBefore(m1,null)]});
T('text call',function(){Element.prototype.moveBefore.call(document.createTextNode('a'),m1,null)});
T('before itself',function(){box('<b id=x></b><u></u>');A.moveBefore($('x'),$('x'));return A.innerHTML});
T('focus',function(){box('<input id=x value=abcdef>','<u></u>');var x=$('x'),ev=[];x.focus();x.value='hello';x.setSelectionRange(1,3);for(var k of ['blur','focus','focusin','focusout','change'])x.addEventListener(k,function(e){ev.push(e.type)});B.moveBefore(x,B.firstChild);return [document.activeElement===x,x.matches(':focus'),A.matches(':focus-within'),B.matches(':focus-within'),x.value,x.selectionStart,x.selectionEnd,ev.length]});
T('scroll',function(){box('<div id=x class=sc><div style="height:500px"></div></div>');var x=$('x');x.scrollTop=33;B.moveBefore(x,null);return x.scrollTop});
T('popover',function(){box('<div popover id=x>p</div>');var x=$('x'),ev=[];x.showPopover();x.ontoggle=x.onbeforetoggle=function(e){ev.push(e.newState)};B.moveBefore(x,null);return [x.matches(':popover-open'),ev.length]});$('x').hidePopover();
T('dialog',function(){box('<dialog id=x>p</dialog>');var x=$('x');x.showModal();B.moveBefore(x,null);return [x.open,x.matches(':modal')]});$('x').close();
T('select moved',function(){box('<select id=x><option>a<option selected>b<option>c</select>');var x=$('x');x.selectedIndex=2;B.moveBefore(x,null);return x.selectedIndex});
T('option in select',function(){box('<select id=x><option>a<option>b<option>c</select>');var x=$('x');x.selectedIndex=2;x.moveBefore(x.options[2],x.options[0]);return [x.selectedIndex,x.value]});
T('option out',function(){box('<select id=x><option>a<option>b<option>c</select>');var x=$('x'),p=x.options[2];x.selectedIndex=2;B.moveBefore(p,null);return [x.selectedIndex,x.options.length,p.selected,p.index]});
T('option other',function(){box('<select id=x><option>a<option>b</select>','<select id=y><option>c<option>d</select>');var x=$('x'),y=$('y');x.selectedIndex=1;y.moveBefore(x.options[1],y.options[0]);return [x.selectedIndex,y.selectedIndex,y.value]});
T('radio',function(){box('<form id=f><input type=radio name=r id=x checked></form>','<form id=g><input type=radio name=r id=y checked></form>');var x=$('x'),y=$('y');$('g').moveBefore(x,null);return [x.checked,x.form.id,$('f').elements.length,$('g').elements.length]});
T('details',function(){box('<details name=n open id=x></details><details name=n id=y></details>');A.moveBefore($('x'),null);return [$('x').open,$('y').open]});
T('ids',function(){box('<b id=z></b><u id=z></u>');A.moveBefore(A.lastChild,A.firstChild);return [document.getElementById('z').localName,A.querySelector('#z').localName,A.children.length]});
T('style',function(){box('<style id=x>#q{color:rgb(1,1,1)}</style><style id=y>#q{color:rgb(2,2,2)}</style><p id=q></p>');var x=$('x'),a=getComputedStyle($('q')).color,b;A.moveBefore(x,null);b=getComputedStyle($('q'));return [a,b.color].join('|')});
T('script',function(){box('');window.ran=0;var s=document.createElement('script');s.textContent='ran++';A.append(s);B.moveBefore(s,null);return ran});
T('range',function(){box('<b>1</b><u>2</u><i>3</i>');var r=document.createRange(),q=document.createRange();r.setStart(A.childNodes[1].firstChild,0);r.setEnd(A.childNodes[1].firstChild,1);q.setStart(A,1);q.setEnd(A,3);B.moveBefore(A.childNodes[1],null);return [r.startContainer.id,r.startOffset,r.endOffset,q.startOffset,q.endOffset]});
T('iterator',function(){box('<b></b><u></u><i></i>');var it=document.createNodeIterator(A,1);it.nextNode();it.nextNode();it.nextNode();B.moveBefore(A.childNodes[1],null);return [it.referenceNode.localName,it.pointerBeforeReferenceNode,it.nextNode().localName]});
T('selection',function(){box('<b>1</b><u id=x>234</u>');getSelection().setBaseAndExtent($('x').firstChild,0,$('x').firstChild,2);B.moveBefore($('x'),null);var s=getSelection();return [s.anchorNode&&(s.anchorNode.id||s.anchorNode.nodeName),s.anchorOffset,s.isCollapsed,s.toString()]});
var log=[];function C(n,move){var k=class extends HTMLElement{connectedCallback(){log.push(n+this.id+'c'+(this.parentNode?this.parentNode.id:''))}disconnectedCallback(){log.push(n+this.id+'d')}attributeChangedCallback(){}};if(move)k.prototype.connectedMoveCallback=function(){log.push(n+this.id+'m'+this.parentNode.id)};customElements.define('x-'+n,k)}
C('p');C('q',true);
T('custom',function(){box('<x-p id=1><x-q id=2><x-p id=3></x-p></x-q></x-p>');log=[];B.moveBefore(A.firstChild,null);return log});
T('custom shadow',function(){box('<div id=h></div>');var s=$('h').attachShadow({mode:'open'});s.innerHTML='<x-q id=5></x-q>';log=[];B.moveBefore($('h'),null);return log});
T('custom detached',function(){var d=document.createElement('div');d.innerHTML='<x-p></x-p><x-q></x-q><b></b>';log=[];d.lastChild.moveBefore(d.childNodes[0],null);d.lastChild.moveBefore(d.childNodes[0],null);return log.length});
T('shadow in',function(){box('<div id=h></div><u id=x></u>');var s=$('h').attachShadow({mode:'open'});s.moveBefore($('x'),null);return [s.firstChild.id,$('x')===null]});
T('slot',function(){box('<div id=h><u slot=a id=x></u></div><div id=k></div>');var s=$('h').attachShadow({mode:'open'}),t=$('k').attachShadow({mode:'open'});s.innerHTML=t.innerHTML='<slot name=a></slot>';$('k').moveBefore($('x'),null);return [s.firstChild.assignedNodes().length,t.firstChild.assignedNodes().length,$('x').assignedSlot===t.firstChild]});
box('<u id=x></u><b id=y></b>','<i id=z></i>');
var mo=new MutationObserver(function(r){});mo.observe(A,{childList:true,subtree:true});mo.observe(B,{childList:true});
var rec=function(){return mo.takeRecords().map(function(r){return r.target.id+':'+[].map.call(r.addedNodes,function(n){return n.id})+':'+[].map.call(r.removedNodes,function(n){return n.id})+':'+(r.previousSibling&&r.previousSibling.id)+':'+(r.nextSibling&&r.nextSibling.id)}).join(' ')};
T('records',function(){B.moveBefore($('x'),$('z'));return rec()});
T('records same',function(){A.append(H('<s id=w></s>'));rec();A.moveBefore($('w'),$('y'));return rec()});
T('records self',function(){A.moveBefore($('w'),$('w'));return rec()});
T('records subtree',function(){B.moveBefore($('w'),null);$('w').append(document.createElement('q'));return rec()});
mo.disconnect();
box('<div id=an>a</div>');var an=$('an'),ev=[],a0,t0;for(var k of ['animationstart','animationcancel'])an.addEventListener(k,function(e){ev.push(e.type)});
setTimeout(function(){a0=an.getAnimations()[0];t0=a0.currentTime;T('anim before',function(){return [t0>100,ev.join()]});B.moveBefore(an,null);an.offsetWidth;T('anim after',function(){var a=an.getAnimations()[0];return [a===a0,a0.currentTime>=t0,a0.playState]});
setTimeout(function(){T('anim later',function(){return [an.getAnimations()[0]===a0,a0.currentTime>t0+100,ev.join()]});P('loads',[loads,fr.contentWindow===w,fr.contentWindow.mark]);console.log('DONE')},400)},400);
}
</script>
HTML

cat > "$work/want.txt" <<'WANT'
frame = B,true,7,fr,fi,0,true
bad ref = THROW NotFoundError: Failed to execute 'moveBefore' on 'Element': The node before which the new node is to be inserted is not a child of this node.
detached node = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Element': State-preserving atomic move cannot be performed on nodes participating in an invalid hierarchy.
detached parent = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Element': State-preserving atomic move cannot be performed on nodes participating in an invalid hierarchy.
self = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Element': The new child element contains the parent.
ancestor = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Element': The new child element contains the parent.
one arg = THROW TypeError: Failed to execute 'moveBefore' on 'Element': 2 arguments required, but only 1 present.
no arg = THROW TypeError: Failed to execute 'moveBefore' on 'Element': 2 arguments required, but only 0 present.
ref undefined = true
ref number = THROW TypeError: Failed to execute 'moveBefore' on 'Element': parameter 2 is not of type 'Node'.
node string = THROW TypeError: Failed to execute 'moveBefore' on 'Element': parameter 1 is not of type 'Node'.
document = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Document': Only one element on document allowed.
document text = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Document': Nodes of type '#text' may not be inserted inside nodes of type '#document'.
document comment = ok
document html = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Document': Only one element on document allowed.
document before doctype = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Document': Can't insert an element before a doctype.
doctype = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Document': State-preserving atomic move cannot be performed on nodes participating in an invalid hierarchy.
fragment node = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'Element': State-preserving atomic move cannot be performed on nodes participating in an invalid hierarchy.
fragment = THROW HierarchyRequestError: Failed to execute 'moveBefore' on 'DocumentFragment': State-preserving atomic move cannot be performed on nodes participating in an invalid hierarchy.
in fragment = s
in detached = <p></p><p><u></u></p>
length = 2,2,2,undefined,
text call = THROW TypeError: Illegal invocation
before itself = <b id="x"></b><u></u>
focus = true,true,false,true,hello,1,3,0
scroll = 33
popover = true,0
dialog = true,true
select moved = 2
option in select = 0,c
option out = 0,2,true,0
option other = 0,0,b
radio = true,g,0,2
details = true,false
ids = u,u,2
style = rgb(2, 2, 2)|rgb(1, 1, 1)
script = 1
range = A,1,1,1,2
iterator = b,false,i
selection = A,1,true,
custom = p1d,p1cB,q2m1,p3d,p3c2
custom shadow = q5mundefined
custom detached = 0
shadow in = x,true
slot = 0,1,true
records = A::x:null:y B:x::null:z
records same = A::w:y:null A:w::null:y
records self = A::w:null:y A:w::null:y
records subtree = A::w:null:y B:w::z:null w:::null:null
anim before = true,animationstart
anim after = true,true,running
anim later = true,true,animationstart
loads = 1,true,7
WANT

timeout 60 "$browser" --run --settle-ms=1500 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^[a-z][a-z ]* = ' "$work/test.out" > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt" > "$work/diff.txt"; then
	echo "$name: PASS"
	exit 0
fi
cat "$work/diff.txt"
echo "$name: FAIL"
exit 1
