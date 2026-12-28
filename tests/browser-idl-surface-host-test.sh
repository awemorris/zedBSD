#!/bin/sh
# Checks Web IDL interface surface details: non-enumerable replaceable
# NodeFilter global, descriptor rule prototype keys without internal helpers,
# SourceBufferList prototype without item(), paint/LCP entry prototypes
# inheriting common fields from PerformanceEntry.prototype, and popover
# attributes/methods on HTMLElement.prototype rather than Element.prototype.
# Last line: browser-idl-surface-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-idl-surface-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-idl-surface}
name=browser-idl-surface-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Web IDL surface</title>
<style id="st">
@font-face { font-family: testf; src: local("sans-serif"); }
@page { margin: 1in; }
</style>
<div id="pop" popover>hello</div>
<svg id="svg" width="10" height="10"></svg>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

// 1. NodeFilter is non-enumerable on window, but writable and configurable.
var nfDesc = Object.getOwnPropertyDescriptor(window, 'NodeFilter');
check('nodefilter-non-enum', nfDesc && nfDesc.enumerable === false && nfDesc.writable === true && nfDesc.configurable === true,
	JSON.stringify(nfDesc));
check('nodefilter-not-in-keys', Object.keys(window).indexOf('NodeFilter') < 0, 'found in Object.keys(window)');
var origNF = window.NodeFilter;
window.NodeFilter = 42;
check('nodefilter-replaceable', window.NodeFilter === 42, 'got ' + window.NodeFilter);
window.NodeFilter = origNF;

// 2. CSSFontFaceRule and CSSPageRule prototypes have no internal _descs helper.
var ffKeys = Object.getOwnPropertyNames(CSSFontFaceRule.prototype).join();
var pgKeys = Object.getOwnPropertyNames(CSSPageRule.prototype).join();
check('css-font-face-proto', ffKeys === 'style,constructor', 'got ' + ffKeys);
check('css-page-proto', pgKeys === 'selectorText,style,constructor', 'got ' + pgKeys);
check('css-font-face-style-works', st.sheet.cssRules[0].style.fontFamily === 'testf', 'got ' + st.sheet.cssRules[0].style.fontFamily);
check('css-page-style-works', st.sheet.cssRules[1].style.margin === '1in', 'got ' + st.sheet.cssRules[1].style.margin);

// 3. SourceBufferList.prototype has no item() method.
var sblKeys = Object.getOwnPropertyNames(SourceBufferList.prototype).join();
check('sbl-proto', sblKeys === 'length,onaddsourcebuffer,onremovesourcebuffer,constructor', 'got ' + sblKeys);

// 4. LargestContentfulPaint and PerformancePaintTiming prototypes inherit common fields from PerformanceEntry.prototype.
var lcpKeys = Object.getOwnPropertyNames(LargestContentfulPaint.prototype).sort().join();
var pptKeys = Object.getOwnPropertyNames(PerformancePaintTiming.prototype).sort().join();
check('lcp-proto', lcpKeys === 'constructor,element,id,loadTime,paintTime,presentationTime,renderTime,size,toJSON,url', 'got ' + lcpKeys);
check('ppt-proto', pptKeys === 'constructor,paintTime,presentationTime,toJSON', 'got ' + pptKeys);

// Unchanged control: native PerformanceMark still reads PerformanceEntry fields.
var mk = performance.mark('m1');
check('mark-control', mk.name === 'm1' && mk.entryType === 'mark' && typeof mk.startTime === 'number' && mk.duration === 0,
	[mk.name, mk.entryType, mk.startTime, mk.duration].join());

// 5. Popover attributes/methods live on HTMLElement.prototype, not Element.prototype.
var popMap = ['popover', 'showPopover', 'hidePopover', 'togglePopover'].map(function (k) {
	return HTMLElement.prototype.hasOwnProperty(k) + ':' + Element.prototype.hasOwnProperty(k);
}).join();
check('popover-proto', popMap === 'true:false,true:false,true:false,true:false', 'got ' + popMap);
var svg = document.getElementById('svg');
check('svg-popover-undef', svg.popover === undefined && svg.showPopover === undefined, 'svg.popover=' + svg.popover);

// Dynamic behavior: HTML popover still toggles and LCP/paint entries expose inherited PerformanceEntry fields.
var pop = document.getElementById('pop');
pop.showPopover();
var opened = pop.matches(':popover-open');
pop.hidePopover();
check('html-popover-dynamic', opened === true && pop.matches(':popover-open') === false, 'opened=' + opened);

// Tamper Array.prototype and String.prototype before observing LCP/paint.
var origMap = Array.prototype.map;
var origSlice = String.prototype.slice;
Array.prototype.map = function () { throw new Error('tampered map'); };
String.prototype.slice = function () { throw new Error('tampered slice'); };

var lcpEntry = null;
var paintEntry = null;
var po = new PerformanceObserver(function (list) {
	var entries = list.getEntries();
	for (var i = 0; i < entries.length; i++) {
		if (entries[i].entryType === 'largest-contentful-paint') lcpEntry = entries[i];
		if (entries[i].entryType === 'paint') paintEntry = entries[i];
	}
});
po.observe({ type: 'largest-contentful-paint', buffered: true });
var po2 = new PerformanceObserver(function (list) {
	var entries = list.getEntries();
	for (var i = 0; i < entries.length; i++) {
		if (entries[i].entryType === 'paint') paintEntry = entries[i];
	}
});
po2.observe({ type: 'paint', buffered: true });

var p = document.createElement('p');
p.style.fontSize = '36px';
p.textContent = 'Dynamic LCP text';
document.body.appendChild(p);

setTimeout(function () {
	Array.prototype.map = origMap;
	String.prototype.slice = origSlice;
	check('lcp-inherited-fields',
		lcpEntry !== null && lcpEntry.name === '' && lcpEntry.entryType === 'largest-contentful-paint' &&
		typeof lcpEntry.startTime === 'number' && lcpEntry.duration === 0 && lcpEntry.presentationTime === null,
		lcpEntry ? [lcpEntry.name, lcpEntry.entryType, lcpEntry.startTime, lcpEntry.duration, lcpEntry.presentationTime].join() : 'null');
	check('paint-inherited-fields',
		paintEntry !== null && (paintEntry.name === 'first-paint' || paintEntry.name === 'first-contentful-paint') &&
		paintEntry.entryType === 'paint' && typeof paintEntry.startTime === 'number' && paintEntry.duration === 0 &&
		typeof paintEntry.paintTime === 'number' && paintEntry.presentationTime === null,
		paintEntry ? [paintEntry.name, paintEntry.entryType, paintEntry.startTime, paintEntry.duration, paintEntry.presentationTime].join() : 'null');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 250);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
