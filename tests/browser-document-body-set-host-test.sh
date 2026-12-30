#!/bin/sh
# Checks on the Linux host that document.body can be set (a body or a frameset
# takes the old one's place, another value is refused) and that assigning to the
# fullscreen attributes does nothing, also in strict code.  The expected lines
# are what a current Chromium prints.
# Last line: browser-document-body-set-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-document-body-set-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-document-body-set-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-document-body-set.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><title>t</title><body id=one><p>x</p><script>
'use strict';
function T(n,f){var r;try{r=f();r=JSON.stringify(r)}catch(e){r='THROW '+e.name+': '+e.message}console.log('BODY '+n+' = '+r)}
T('same',()=>{let b=document.body;document.body=b;return document.body===b&&b.id});
T('replace',()=>{let b=document.createElement('body');b.id='two';let old=document.body;document.body=b;return [document.body===b,old.isConnected,document.documentElement.lastChild===b]});
T('null',()=>{document.body=null;return document.body.id});
T('div',()=>{document.body=document.createElement('div');return document.body.id});
T('text',()=>{document.body=document.createTextNode('a');return document.body.id});
T('string',()=>{document.body='<p>';return document.body.id});
T('undefined',()=>{document.body=undefined;return document.body.id});
T('svg',()=>{document.body=document.createElementNS('http://www.w3.org/2000/svg','body');return 1});
T('frameset',()=>{document.body=document.createElement('frameset');return document.body.tagName});
T('back',()=>{let b=document.createElement('body');document.body=b;return document.body.tagName});
T('no body',()=>{let d=document.implementation.createHTMLDocument('');d.body.remove();let b=d.createElement('body');d.body=b;return [d.body===b,d.documentElement.lastChild===b]});
T('no root',()=>{let d=document.implementation.createHTMLDocument('');d.documentElement.remove();d.body=d.createElement('body');return 1});
T('other doc',()=>{let d=document.implementation.createHTMLDocument('');let b=d.createElement('body');document.body=b;return [document.body===b,b.ownerDocument===document]});
T('xml',()=>{let d=document.implementation.createDocument(null,'r');d.body=d.createElementNS('http://www.w3.org/1999/xhtml','body');return [d.documentElement.childNodes.length,d.body]});
T('desc',()=>{let d=Object.getOwnPropertyDescriptor(Document.prototype,'body');return [d.get.name,d.set&&d.set.name,d.set&&d.set.length,d.enumerable,d.configurable]});
for(const k of ['fullscreenElement','fullscreenEnabled','fullscreen'])T('lenient '+k,()=>{document[k]=1;let d=Object.getOwnPropertyDescriptor(Document.prototype,k);return [document[k],d.get.name,d.set.name,d.set.length]});
T('lenient shadow',()=>{let s=document.createElement('p').attachShadow({mode:'open'});s.fullscreenElement=1;let d=Object.getOwnPropertyDescriptor(ShadowRoot.prototype,'fullscreenElement');return [s.fullscreenElement,d.set.name]});
T('receiver',()=>{Object.getOwnPropertyDescriptor(Document.prototype,'body').set.call({},null)});
T('frame',()=>{let f=document.createElement('iframe');document.body.append(f);let b=f.contentDocument.createElement('body');b.id='f';document.body=b;return document.body===b});
T('mutation',()=>{let m=new MutationObserver(()=>{});m.observe(document,{childList:true,subtree:true});document.body=document.createElement('body');return m.takeRecords().map(r=>[r.target.nodeName,r.addedNodes.length,r.removedNodes.length])});
console.log('BODY DONE');
</script>
HTML

cat > "$work/expected" <<'TEXT'
BODY same = "one"
BODY replace = [true,false,true]
BODY null = THROW HierarchyRequestError: Failed to set the 'body' property on 'Document': The 1st argument provided is either null, or an invalid HTMLElement object.
BODY div = THROW HierarchyRequestError: Failed to set the 'body' property on 'Document': The new body element is of type 'DIV'. It must be either a 'BODY' or 'FRAMESET' element.
BODY text = THROW TypeError: Failed to set the 'body' property on 'Document': Failed to convert value to 'HTMLElement'.
BODY string = THROW TypeError: Failed to set the 'body' property on 'Document': Failed to convert value to 'HTMLElement'.
BODY undefined = THROW HierarchyRequestError: Failed to set the 'body' property on 'Document': The 1st argument provided is either null, or an invalid HTMLElement object.
BODY svg = THROW TypeError: Failed to set the 'body' property on 'Document': Failed to convert value to 'HTMLElement'.
BODY frameset = "FRAMESET"
BODY back = "BODY"
BODY no body = [true,true]
BODY no root = THROW HierarchyRequestError: Failed to set the 'body' property on 'Document': No document element exists.
BODY other doc = [true,true]
BODY xml = [1,null]
BODY desc = ["get body","set body",1,true,true]
BODY lenient fullscreenElement = [null,"get fullscreenElement","set fullscreenElement",1]
BODY lenient fullscreenEnabled = [true,"get fullscreenEnabled","set fullscreenEnabled",1]
BODY lenient fullscreen = [false,"get fullscreen","set fullscreen",1]
BODY lenient shadow = [null,"set fullscreenElement"]
BODY receiver = THROW TypeError: Illegal invocation
BODY frame = true
BODY mutation = [["HTML",1,1]]
BODY DONE
TEXT

timeout 60 "$browser" --render --settle-ms=300 --output="$work/page.ppm" --width=200 --height=200 "$work/page.html" 2>&1 |
	sed -n 's/^console: \(BODY .*\)$/\1/p' > "$work/got"
if diff "$work/expected" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
