#!/bin/sh
# Checks small members of the platform on the Linux host: currentCSSZoom,
# where disabled and parentRule are, a MessageChannel's ports, the tag of
# PerformanceObserver, the lists that iterate, initMessageEvent, the XML
# declaration's properties, File.lastModifiedDate and NavigationTransition.to.
# The expected values are what a current Chromium prints.
# Last line: browser-surface-small-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-surface-small-host-test.sh [WORK_DIR]
# A browser that finds no font of its own lays no page out: BROWSER_FONT names one for it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-surface-small-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-surface-small.XXXXXX") || exit 1
fi

cat > "$work/small.html" <<'HTML'
<!DOCTYPE html><body><div style="zoom:2"><div id=z style="zoom:1.5"></div></div><div id=hz style="display:none;zoom:3"></div><style id=s>a{color:red}</style><p id=o></p>
<script>
function T(n,f){try{console.log(n+' = '+JSON.stringify(f()))}catch(e){console.log(n+' THROW '+e.name+': '+e.message)}}
T('zoom',()=>[z.currentCSSZoom,z.parentNode.currentCSSZoom,document.body.currentCSSZoom,hz.currentCSSZoom,document.createElement('div').currentCSSZoom]);
var sh=s.sheet;
T('disabled at',()=>[StyleSheet,CSSStyleSheet].map(c=>Object.getOwnPropertyNames(c.prototype).includes('disabled')));
T('parentRule at',()=>Object.getOwnPropertyNames(CSSStyleDeclaration.prototype).includes('parentRule'));
T('parentRule',()=>[o.style.parentRule,getComputedStyle(o).parentRule,sh.cssRules[0].style.parentRule===sh.cssRules[0]]);
T('disabled',()=>{sh.disabled=true;let r=[sh.disabled,getComputedStyle(o).color,s.disabled];sh.disabled=false;return r});
T('channel',()=>{let c=new MessageChannel();return [Object.getOwnPropertyNames(c),['port1','port2'].map(n=>Object.getOwnPropertyDescriptor(MessageChannel.prototype,n).get.name),c.port1===c.port1,c.port1!==c.port2]});
T('tag',()=>Object.getOwnPropertyDescriptor(PerformanceObserver.prototype,Symbol.toStringTag));
for (const n of ['SourceBufferList','DataTransferItemList','TextTrackList']) T('iterator '+n,()=>{let d=Object.getOwnPropertyDescriptor(window[n].prototype,Symbol.iterator);return [d.value===Array.prototype.values,d.writable,d.enumerable,d.configurable]});
T('items',()=>{let d=new DataTransfer();d.items.add('a','text/plain');return [...d.items].map(x=>x.type)});
T('init length',()=>MessageEvent.prototype.initMessageEvent.length);
T('init',()=>{let e=document.createEvent('MessageEvent');e.initMessageEvent('t',true,true,'d','o','l',window,[]);return [e.type,e.bubbles,e.cancelable,e.data,e.origin,e.lastEventId,e.source===window,e.ports.length,Object.isFrozen(e.ports)]});
T('init port',()=>{let e=document.createEvent('MessageEvent');let c=new MessageChannel();e.initMessageEvent('t',false,false,1,'o','i',null,[c.port1]);return [e.ports[0]===c.port1,e.ports.length,e.source]});
T('init defaults',()=>{let e=new MessageEvent('q');e.initMessageEvent('u');return [e.type,e.bubbles,e.data,e.origin,e.lastEventId,e.source,e.ports.length]});
T('init none',()=>new MessageEvent('q').initMessageEvent());
T('init bad port',()=>new MessageEvent('q').initMessageEvent('a',1,1,1,1,1,null,[1]));
T('init bad source',()=>new MessageEvent('q').initMessageEvent('a',0,0,0,'','',{}));
T('html',()=>[document.xmlEncoding,document.xmlStandalone,document.xmlVersion]);
T('made',()=>{let d=document.implementation.createDocument(null,'r');return [d.xmlEncoding,d.xmlStandalone,d.xmlVersion]});
T('parsed',()=>{let d=new DOMParser().parseFromString('<?xml version="1.0" encoding="UTF-8" standalone="yes"?><r/>','text/xml');return [d.xmlVersion,d.xmlStandalone,d.xmlEncoding]});
T('parsed bare',()=>{let d=new DOMParser().parseFromString('<r/>','application/xml');return [d.xmlVersion,d.xmlStandalone,d.xmlEncoding]});
T('set',()=>{document.xmlStandalone=true;document.xmlVersion='1.0';return [document.xmlStandalone,document.xmlVersion]});
T('set bad',()=>{document.xmlVersion='1.1'});
T('file',()=>{let f=new File(['a'],'n',{lastModified:1700000000123});return [f.lastModifiedDate.getTime(),f.lastModifiedDate===f.lastModifiedDate]});
T('transition',()=>Object.getOwnPropertyNames(NavigationTransition.prototype).includes('to'));
</script>
HTML

cat > "$work/small.want" <<'WANT'
zoom = [3,2,1,1,1]
disabled at = [true,false]
parentRule at = true
parentRule = [null,null,true]
disabled = [true,"rgb(0, 0, 0)",true]
channel = [[],["get port1","get port2"],true,true]
tag = {"value":"PerformanceObserver","writable":false,"enumerable":false,"configurable":true}
iterator SourceBufferList = [true,true,false,true]
iterator DataTransferItemList = [true,true,false,true]
iterator TextTrackList = [true,true,false,true]
items = ["text/plain"]
init length = 1
init = ["t",true,true,"d","o","l",true,0,true]
init port = [true,1,null]
init defaults = ["u",false,null,"","",null,0]
init none THROW TypeError: Failed to execute 'initMessageEvent' on 'MessageEvent': 1 argument required, but only 0 present.
init bad port THROW TypeError: Failed to execute 'initMessageEvent' on 'MessageEvent': Failed to convert value to 'MessagePort'.
init bad source THROW TypeError: Failed to execute 'initMessageEvent' on 'MessageEvent': parameter 7 is not of type 'EventTarget'.
html = [null,false,null]
made = [null,false,"1.0"]
parsed = ["1.0",true,"UTF-8"]
parsed bare = ["1.0",false,null]
set = [true,"1.0"]
set bad THROW NotSupportedError: Failed to set the 'xmlVersion' property on 'Document': This document does not support the XML version '1.1'.
file = [1700000000123,false]
transition = true
WANT

timeout 60 "$browser" --run --settle-ms=500 ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/small.html" > "$work/small.got" 2>&1
status=$?
if [ "$status" -eq 0 ] && cmp -s "$work/small.want" "$work/small.got"; then
	echo "browser-surface-small-host-test: PASS"
	exit 0
fi
diff "$work/small.want" "$work/small.got" | head -30
echo "FAIL: small (exit $status, $work/small.got)"
echo "browser-surface-small-host-test: FAIL"
exit 1
