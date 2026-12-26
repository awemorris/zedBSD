#!/bin/sh
# Checks named access on the Window object (HTML): one match is the element,
# several are a live HTMLCollection that stays the same object, a frame's name
# comes first, the name attribute counts for embed, form, img and object, and a
# property of a prototype of the window is never hidden.  Runs a page from a
# file with the interpreter and with the just-in-time compiler.
# Last line: browser-window-named-access-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-window-named-access-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-window-named-access}
name=browser-window-named-access-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<div id="dup"></div><span id="dup"></span>
<form name="oneform"></form><embed name="oneembed"><object name="oneobject"></object>
<img name="oneimg"><img id="onlyid">
<img name="two"><img name="two">
<form name="mix"></form><div id="mix"></div>
<a name="anchor"></a><input name="inp"><div name="divname"></div>
<svg><g id="sg"></g><g id="sg2"></g><g id="sg2"></g><g id="sgp"></g><g name="svgname"></g></svg><p id="sgp"></p>
<iframe name="fr"></iframe><div id="fr"></div>
<iframe name="fr2"></iframe><iframe name="fr2"></iframe>
<iframe id="frid"></iframe>
<img name="both" id="both">
<div id="toString"></div><div id="addEventListener"></div><div id="status"></div><div id="setTimeout"></div>
<div name="x"></div><img name="hasOwnProperty">
<div id="名前"></div><div id="名前"></div>
<template><div id="intpl"></div></template>
<div id="host"></div>
<div id="zz"></div><div id="zz"></div>
<div id="hot"></div>
<img name="im"><img name="im">
<div id="kept"></div><div id="kept"></div><img name="keptdoc"><img name="keptdoc">
<img name="5"><img name="5"><div id="7"></div><div id="8"></div><div id="8"></div>
<script>
var L = (...a) => console.log('CHK', ...a);
function d(v) {
  if (v === undefined) return 'undefined';
  if (v instanceof HTMLCollection) return 'HTMLCollection ' + v.length + ' ' + Array.from(v, e => e.localName).join(',');
  if (v && v.window === v) return 'Window';
  if (v instanceof Element) return 'Element ' + v.localName;
  return typeof v;
}
function bare(f) { try { return d(f()); } catch (e) { return e.name; } }
function val(f) { try { return f(); } catch (e) { return e.name; } }

host.attachShadow({mode: 'open'}).innerHTML = '<div id="inshadow"></div>';

L('dup', d(window.dup), bare(() => dup));
L('dup same', val(() => dup === dup), val(() => window.dup === dup), typeof window.dup);
L('form', d(window.oneform), bare(() => oneform));
L('embed', d(window.oneembed), bare(() => oneembed));
L('object', d(window.oneobject), bare(() => oneobject));
L('img', d(window.oneimg), d(window.onlyid));
L('two img', d(window.two), bare(() => two));
L('mix', d(window.mix), bare(() => mix));
L('a input div', d(window.anchor), d(window.inp), d(window.divname));
L('svg one', d(window.sg), bare(() => sg));
L('svg two', d(window.sg2));
L('svg and p', d(window.sgp));
L('svg name', d(window.svgname));
L('frame and id', d(window.fr), window.fr === document.querySelector('iframe[name=fr]').contentWindow);
L('two frames', d(window.fr2), window.fr2 === document.querySelector('iframe[name=fr2]').contentWindow);
L('frame id', d(window.frid));
L('img name and id', d(window.both), bare(() => both));
L('toString', window.toString === Object.prototype.toString, val(() => toString === Object.prototype.toString));
L('addEventListener', window.addEventListener === EventTarget.prototype.addEventListener);
L('hasOwnProperty', window.hasOwnProperty === Object.prototype.hasOwnProperty);
L('status setTimeout', typeof window.status, typeof window.setTimeout);
L('japanese', d(window['名前']), bare(() => 名前));
L('template shadow', d(window.intpl), d(window.inshadow), bare(() => intpl));
L('no name', d(window.nosuch), bare(() => nosuch), typeof nosuch);

var held = window.dup;
var third = document.createElement('div');
third.id = 'dup';
document.body.append(third);
L('held after append', held && held.length, window.dup && window.dup.length, window.dup === held);
third.remove();
document.querySelector('span#dup').remove();
L('one left', d(window.dup), bare(() => dup), held && held.length);
document.querySelector('div#dup').remove();
L('none left', d(window.dup), bare(() => dup), held && held.length);

window.zz = 5;
L('set', window.zz, val(() => zz));
delete window.zz;
L('deleted', d(window.zz), bare(() => zz));
window.both = 7;
L('set one', window.both);
delete window.both;
L('deleted one', d(window.both));

var hotNode = document.getElementById('hot');
function readHot() { return hot; }
function loop() {
  var last;
  for (var i = 0; i < 20000; i++) last = readHot();
  return last;
}
L('hot one', val(() => loop() === hotNode));
var again = document.createElement('p');
again.id = 'hot';
document.body.append(again);
L('hot two', bare(loop));
again.remove();
L('hot back', val(() => loop() === hotNode));
hotNode.remove();
L('hot gone', bare(loop));

L('document same', document.im === document.im, d(document.im));

// The lists are kept while nothing but the window and the document hold them.
window.kept.mark = 1;
document.keptdoc.mark = 2;
for (var j = 0; j < 100000; j++) ({a: [j, 'x' + j]});
L('kept', window.kept.mark, document.keptdoc.mark);

// Names that are numbers: the frames keep the first indices.
L('number document', d(document[5]), document[5] === document[5], document['5'] === document[5]);
L('number window', d(window[7]), d(window['7']), d(window[8]), window[8] === window['8']);
L('number list', d(window[5]), window[5] === window[5], d(window[9]), d(window[1000000]));
L('number frame', d(window[0]), window.length);
L('end');
</script>
HTML

cat > "$work/want" <<'WANT'
dup HTMLCollection 2 div,span HTMLCollection 2 div,span
dup same true true object
form Element form Element form
embed Element embed Element embed
object Element object Element object
img Element img Element img
two img HTMLCollection 2 img,img HTMLCollection 2 img,img
mix HTMLCollection 2 form,div HTMLCollection 2 form,div
a input div undefined undefined undefined
svg one Element g Element g
svg two HTMLCollection 2 g,g
svg and p HTMLCollection 2 g,p
svg name undefined
frame and id Window true
two frames Window true
frame id Element iframe
img name and id Element img Element img
toString true true
addEventListener true
hasOwnProperty true
status setTimeout string function
japanese HTMLCollection 2 div,div HTMLCollection 2 div,div
template shadow undefined undefined ReferenceError
no name undefined ReferenceError undefined
held after append 3 3 true
one left Element div Element div 1
none left undefined ReferenceError 0
set 5 5
deleted HTMLCollection 2 div,div HTMLCollection 2 div,div
set one 7
deleted one Element img
hot one true
hot two HTMLCollection 2 div,p
hot back true
hot gone ReferenceError
document same true HTMLCollection 2 img,img
kept 1 2
number document HTMLCollection 2 img,img true true
number window Element div Element div HTMLCollection 2 div,div true
number list HTMLCollection 2 img,img true undefined undefined
number frame Window 4
end
WANT

# Runs the page under one compiler mode; every line must be as wanted and the exit 0.
for jit in 0 1 2; do
	BROWSER_JIT=$jit timeout 120 "$browser" --run "$work/page.html" > "$work/out.$jit" 2>&1
	code=$?
	sed -n 's/^.*CHK //p' "$work/out.$jit" > "$work/got.$jit"
	if [ "$code" -eq 0 ] && diff "$work/want" "$work/got.$jit"; then
		echo "PASS jit=$jit"
	else
		echo "FAIL jit=$jit (exit $code)"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
