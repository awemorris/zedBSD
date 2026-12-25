#!/bin/sh
# Checks SVGStyleElement.prototype.title (SVG 2), Document.prototype.rootElement
# (SVG 2 section 3.7), and SVG element interface prototypes across
# createHTMLDocument, DOMParser, createDocument, adoptNode, and importNode.
# Last line: browser-svg-dom-interfaces-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-dom-interfaces-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-dom-interfaces}
name=browser-svg-dom-interfaces-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG DOM interfaces</title>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}
function desc(o, k) {
	var d = Object.getOwnPropertyDescriptor(o, k);
	return d ? [typeof d.get, typeof d.set, d.enumerable, d.configurable].join() : '-';
}

check('svg-style-title-desc', desc(SVGStyleElement.prototype, 'title'), 'function,function,true,true');
var st = document.createElementNS('http://www.w3.org/2000/svg', 'style');
st.title = 'q';
check('svg-style-title-set', st.getAttribute('title') + '|' + st.title + '|' + st.outerHTML, 'q|q|<style title="q"></style>');

var x = new DOMParser().parseFromString('<svg xmlns="http://www.w3.org/2000/svg"/>', 'image/svg+xml');
var y = new DOMParser().parseFromString('<a/>', 'text/xml');
check('rootElement-svg', String(x.rootElement), '[object SVGSVGElement]');
check('rootElement-xml', String(y.rootElement), 'null');
check('rootElement-html', String(document.rootElement), 'null');
check('rootElement-desc', desc(Document.prototype, 'rootElement'), 'function,undefined,true,true');
check('rootElement-xmldoc', 'rootElement' in XMLDocument.prototype, true);
check('rootElement-same', x.rootElement === x.documentElement, true);
var brand = 'ok';
try { Object.getOwnPropertyDescriptor(Document.prototype, 'rootElement').get.call({}); } catch (e) { brand = e.name; }
check('rootElement-brand', brand, 'TypeError');
x.documentElement.remove();
check('rootElement-removed', String(x.rootElement), 'null');

var S = 'http://www.w3.org/2000/svg';
var tags = [
	['svg', 'SVGSVGElement'], ['g', 'SVGGElement'], ['circle', 'SVGCircleElement'],
	['ellipse', 'SVGEllipseElement'], ['path', 'SVGPathElement'], ['defs', 'SVGDefsElement'],
	['symbol', 'SVGSymbolElement'], ['linearGradient', 'SVGLinearGradientElement'],
	['radialGradient', 'SVGRadialGradientElement'], ['stop', 'SVGStopElement'],
	['mask', 'SVGMaskElement'], ['filter', 'SVGFilterElement'],
	['feGaussianBlur', 'SVGFEGaussianBlurElement'], ['marker', 'SVGMarkerElement'],
	['clipPath', 'SVGClipPathElement'], ['pattern', 'SVGPatternElement'],
	['line', 'SVGLineElement'], ['polygon', 'SVGPolygonElement'], ['polyline', 'SVGPolylineElement'],
	['foreignObject', 'SVGForeignObjectElement'], ['style', 'SVGStyleElement'],
	['rect', 'SVGRectElement'], ['unknown', 'SVGElement']
];
var docs = {
	html: document.implementation.createHTMLDocument(''),
	svg: new DOMParser().parseFromString('<svg xmlns="' + S + '"/>', 'image/svg+xml'),
	xml: document.implementation.createDocument(null, null)
};
for (var k in docs) {
	var ok = true, bad = '';
	for (var i = 0; i < tags.length; i++) {
		var got = Object.prototype.toString.call(docs[k].createElementNS(S, tags[i][0])).slice(8, -1);
		if (got !== tags[i][1]) { ok = false; bad += tags[i][0] + ':' + got + ' '; }
	}
	check('factory-' + k, ok, true);
}
var q = new DOMParser().parseFromString('<svg><g/><circle/><path/></svg>', 'text/html');
var parsed = Array.prototype.map.call(q.querySelectorAll('svg *'), function (e) {
	return e.constructor.name + (e instanceof SVGElement);
}).join(' ');
check('parsed-html', parsed, 'SVGGElementtrue SVGCircleElementtrue SVGPathElementtrue');

var c = docs.html.createElementNS(S, 'circle');
check('adopt', document.adoptNode(c).constructor.name, 'SVGCircleElement');
check('import', document.importNode(docs.svg.createElementNS(S, 'g')).constructor.name, 'SVGGElement');
check('shared-svg-proto', Object.getPrototypeOf(docs.html.createElementNS(S, 'svg')) === SVGSVGElement.prototype, true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
