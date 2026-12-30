#!/bin/sh
# Checks the rest of the Fullscreen API through browser --run: a fullscreen
# element taken out of the document (itself, its parent, around an iframe,
# one of a nested two, and removed then put back) ends its full screen with
# one change event at the document; (display-mode: fullscreen) holds while
# the window is fullscreen, in frames too, with one change; SVG and MathML
# elements fill the screen as HTML ones do; and the root of the document does
# not scroll while an element below it is fullscreen.  A second page reads its
# sizes and styles from its resize, change and fullscreenchange listeners: they
# are those of the window as it is then, also when the document is the same as
# when it was laid out last.
# Last line: browser-fullscreen-rest-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fullscreen-rest-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fullscreen-rest}
name=browser-fullscreen-rest-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><html id="H"><meta charset="utf-8"><title>Fullscreen rest</title>
<style>
body { height: 3000px; }
@media (display-mode: fullscreen) { body { color: rgb(1, 2, 3); } }
</style>
<body>
<div id="A">a</div>
<div id="W"><div id="C">c</div></div>
<div id="FW"><iframe id="F" srcdoc="<style>@media (display-mode: fullscreen) { body { color: rgb(1, 2, 3); } }</style>f"></iframe></div>
<div id="O"><div id="I">i</div></div>
<svg id="S" width="10" height="10"></svg>
<math id="M"><mi>x</mi></math>
<script>
var query = matchMedia('(display-mode: fullscreen)');
var changes = 0;
var events = [];
var step = 'start';
query.addEventListener('change', function () { changes++; });
document.addEventListener('fullscreenchange', function (e) {
	events.push(e.target === document ? 'document' : e.target.id);
});
function get(id) { return document.getElementById(id); }
function color(doc) { return doc.defaultView.getComputedStyle(doc.body).color === 'rgb(1, 2, 3)'; }
function state() {
	var element = document.fullscreenElement;
	var line = 'STATE ' + step + ' el=' + (element ? element.id : 'null') + ' w=' + innerWidth +
	    ' fs=' + query.matches + ' css=' + color(document) + ' browser=' + matchMedia('(display-mode: browser)').matches +
	    ' mq=' + changes + ' ev=' + events.join(',') + ' root=' + getComputedStyle(document.documentElement).overflowY;
	if (element && (element.id === 'S' || element.id === 'M')) {
		var style = getComputedStyle(element);
		line += ' box=' + style.position + ',' + style.width + ',' + style.height;
	}
	if (element && element.id === 'F') {
		var view = element.contentWindow;
		line += ' frame=' + view.matchMedia('(display-mode: fullscreen)').matches + ',' + color(element.contentDocument);
	}
	console.log(line);
	events = [];
	changes = 0;
}
var steps = {
	a: function () { get('A').requestFullscreen(); },
	b: function () { get('A').remove(); },
	c: function () { get('C').requestFullscreen(); },
	d: function () { get('W').remove(); },
	e: function () { get('F').requestFullscreen(); },
	f: function () { get('FW').remove(); },
	g: function () { get('O').requestFullscreen(); },
	h: function () { get('I').requestFullscreen(); },
	i: function () { get('I').remove(); },
	j: function () { document.exitFullscreen(); },
	k: function () { get('O').requestFullscreen(); },
	l: function () { var o = get('O'); o.remove(); document.body.appendChild(o); },
	m: function () { get('S').requestFullscreen(); },
	n: function () { document.exitFullscreen(); },
	o: function () { get('M').requestFullscreen(); },
	p: function () { document.exitFullscreen(); },
	q: function () { document.documentElement.requestFullscreen(); },
	r: function () { document.exitFullscreen(); },
	s: function () {}
};
document.addEventListener('keydown', function (e) {
	if (!steps[e.key])
		return;
	state();
	step = e.key;
	steps[e.key]();
});
</script>
HTML

cat > "$work/expected.txt" <<'EXPECTED'
STATE start el=null w=800 fs=false css=false browser=true mq=0 ev= root=visible
STATE a el=A w=1600 fs=true css=true browser=false mq=1 ev=A root=hidden
STATE b el=null w=800 fs=false css=false browser=true mq=1 ev=document root=visible
STATE c el=C w=1600 fs=true css=true browser=false mq=1 ev=C root=hidden
STATE d el=null w=800 fs=false css=false browser=true mq=1 ev=document root=visible
STATE e el=F w=1600 fs=true css=true browser=false mq=1 ev=F root=hidden frame=true,true
STATE f el=null w=800 fs=false css=false browser=true mq=1 ev=document root=visible
STATE g el=O w=1600 fs=true css=true browser=false mq=1 ev=O root=hidden
STATE h el=I w=1600 fs=true css=true browser=false mq=0 ev=I root=hidden
STATE i el=O w=1600 fs=true css=true browser=false mq=0 ev=document root=hidden
STATE j el=null w=800 fs=false css=false browser=true mq=1 ev=O root=visible
STATE k el=O w=1600 fs=true css=true browser=false mq=1 ev=O root=hidden
STATE l el=null w=800 fs=false css=false browser=true mq=1 ev=document root=visible
STATE m el=S w=1600 fs=true css=true browser=false mq=1 ev=S root=hidden box=fixed,1600px,900px
STATE n el=null w=800 fs=false css=false browser=true mq=1 ev=S root=visible
STATE o el=M w=1600 fs=true css=true browser=false mq=1 ev=M root=hidden box=fixed,1600px,900px
STATE p el=null w=800 fs=false css=false browser=true mq=1 ev=M root=visible
STATE q el=H w=1600 fs=true css=true browser=false mq=1 ev=H root=visible
STATE r el=null w=800 fs=false css=false browser=true mq=1 ev=H root=visible
EXPECTED

cat > "$work/sizes.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Sizes in the listeners</title>
<style>
body { margin: 0; height: 3000px; }
#P { width: 50%; height: 10px; }
#V { width: 10vw; height: 5px; }
@media (max-width: 1000px) { #M { color: rgb(1, 2, 3); } }
@media (display-mode: fullscreen) { #M { border-top-color: rgb(7, 8, 9); } }
</style>
<body><div id="A">a</div><div id="P"></div><div id="M">m</div><div id="V"></div>
<script>
function get(id) { return document.getElementById(id); }
function state(name) {
	var style = getComputedStyle(get('M'));
	console.log('SIZES ' + name + ' w=' + innerWidth + ' half=' + get('P').offsetWidth + ' tenth=' + get('V').offsetWidth +
	    ' narrow=' + (style.color === 'rgb(1, 2, 3)') + ' fs=' + (style.borderTopColor === 'rgb(7, 8, 9)'));
}
addEventListener('resize', function () { state('resize'); });
matchMedia('(display-mode: fullscreen)').addEventListener('change', function () { state('change'); });
document.addEventListener('fullscreenchange', function () { state('fullscreenchange'); });
document.addEventListener('keydown', function (e) {
	state(e.key);
	if (e.key === 'a')
		get('A').requestFullscreen();
	if (e.key === 'b')
		get('A').remove();
});
</script>
HTML

cat > "$work/sizes-expected.txt" <<'EXPECTED'
SIZES a w=800 half=400 tenth=80 narrow=true fs=false
SIZES resize w=1600 half=800 tenth=160 narrow=false fs=true
SIZES change w=1600 half=800 tenth=160 narrow=false fs=true
SIZES fullscreenchange w=1600 half=800 tenth=160 narrow=false fs=true
SIZES b w=1600 half=800 tenth=160 narrow=false fs=true
SIZES fullscreenchange w=1600 half=800 tenth=160 narrow=false fs=true
SIZES resize w=800 half=400 tenth=80 narrow=true fs=false
SIZES change w=800 half=400 tenth=80 narrow=true fs=false
SIZES c w=800 half=400 tenth=80 narrow=true fs=false
EXPECTED

timeout 120 "$browser" --run --width=800 --height=600 --screen=1600x900 \
    --key=a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p,q,r,s "$work/test.html" > "$work/test.out" 2>&1
grep '^STATE ' "$work/test.out" > "$work/state.txt"
timeout 60 "$browser" --run --width=800 --height=600 --screen=1600x900 \
    --key=a,b,c "$work/sizes.html" > "$work/sizes.out" 2>&1
grep '^SIZES ' "$work/sizes.out" > "$work/sizes.txt"
failed=0
diff "$work/expected.txt" "$work/state.txt" || failed=1
diff "$work/sizes-expected.txt" "$work/sizes.txt" || failed=1
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
