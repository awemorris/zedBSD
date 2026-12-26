#!/bin/sh
# Verifies that disconnected DOM subtree assembly preserves <select>/<option>
# selection state (selectedIndex, value, selected) and <img> loading/load-event
# behavior both before and after connection, including inside shadow trees,
# <template> contents, cross-document adoptNode, and detach/re-insert.
# Last line: browser-disconnected-append-state-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-disconnected-append-state-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-disconnected-append-state-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-disconnected-append-state.XXXXXX") || exit 1
fi

cat > "$work/state.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<script>
var PNG = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
var GIF2 = 'data:image/gif;base64,R0lGODlhAgABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7';
var results = [];
function check(label, cond, detail) {
	results.push((cond ? 'PASS ' : 'FAIL ') + label + (detail ? ' ' + detail : ''));
}

// 1. Disconnected select/option bottom-up assembly, read before connect, connect, detach/re-insert.
(function () {
	var s = document.createElement('select');
	var o0 = document.createElement('option');
	o0.value = 'a';
	o0.textContent = 'A';
	var o1 = document.createElement('option');
	o1.value = 'b';
	o1.textContent = 'B';
	o1.setAttribute('selected', '');
	s.appendChild(o0);
	s.appendChild(o1);

	var wrap = s;
	for (var i = 0; i < 8; i++) {
		var d = document.createElement('div');
		d.appendChild(wrap);
		wrap = d;
	}
	var pre = (s.selectedIndex === 1 && s.value === 'b' && o1.selected && !o0.selected);
	document.body.appendChild(wrap);
	var post = (s.selectedIndex === 1 && s.value === 'b' && o1.selected && !o0.selected);
	wrap.remove();
	var det = (s.selectedIndex === 1 && s.value === 'b');
	document.body.appendChild(wrap);
	var reins = (s.selectedIndex === 1 && s.value === 'b' && o1.selected);
	check('select-basic', pre && post && det && reins,
		'pre=' + pre + ' post=' + post + ' det=' + det + ' reins=' + reins);

	// Append optgroup with selected option into an already-built select.
	var s2 = document.createElement('select');
	var a = document.createElement('option');
	a.value = 'first';
	s2.appendChild(a);
	var g = document.createElement('optgroup');
	var b = document.createElement('option');
	b.value = 'second';
	b.setAttribute('selected', '');
	g.appendChild(b);
	s2.appendChild(g);
	var ok2 = (s2.selectedIndex === 1 && s2.value === 'second');
	document.body.appendChild(s2);
	var ok2c = (s2.selectedIndex === 1 && s2.value === 'second');
	check('select-optgroup', ok2 && ok2c, 'idx=' + s2.selectedIndex + ' val=' + s2.value);
})();

// 2. Disconnected img bottom-up assembly, connect, detach/re-insert.
var img1Loads = 0;
var img1 = document.createElement('img');
img1.addEventListener('load', function () { img1Loads++; });
img1.src = PNG;
var img1Wrap = img1;
for (var i = 0; i < 8; i++) {
	var d = document.createElement('div');
	d.appendChild(img1Wrap);
	img1Wrap = d;
}
document.body.appendChild(img1Wrap);

// 3. Shadow tree built while host is disconnected, then connected.
var shLoads = 0;
var shHost = document.createElement('div');
var sr = shHost.attachShadow({ mode: 'open' });
var shSel = document.createElement('select');
var so0 = document.createElement('option'); so0.value = 's0';
var so1 = document.createElement('option'); so1.value = 's1'; so1.setAttribute('selected', '');
shSel.appendChild(so0);
shSel.appendChild(so1);
var shImg = document.createElement('img');
shImg.addEventListener('load', function () { shLoads++; });
shImg.src = PNG;
var shInner = document.createElement('div');
shInner.appendChild(shSel);
shInner.appendChild(shImg);
sr.appendChild(shInner);
var shPre = (shSel.selectedIndex === 1 && shSel.value === 's1');
document.body.appendChild(shHost);

// 4. <template> inertness and adoption into main document.
var tpl = document.createElement('template');
var tplWrap = tpl.content.ownerDocument.createElement('div');
var tplSel = tpl.content.ownerDocument.createElement('select');
var to0 = tpl.content.ownerDocument.createElement('option'); to0.value = 't0';
var to1 = tpl.content.ownerDocument.createElement('option'); to1.value = 't1'; to1.setAttribute('selected', '');
tplSel.appendChild(to0);
tplSel.appendChild(to1);
var tplImg = tpl.content.ownerDocument.createElement('img');
var tplLoads = 0;
tplImg.addEventListener('load', function () { tplLoads++; });
tplImg.src = PNG;
tplWrap.appendChild(tplSel);
tplWrap.appendChild(tplImg);
tpl.content.appendChild(tplWrap);
var tplInertLoads = tplLoads;

// 5. Cross-document adoptNode from windowless HTMLDocument.
var otherDoc = document.implementation.createHTMLDocument('other');
var otherWrap = otherDoc.createElement('div');
var otherSel = otherDoc.createElement('select');
var oo0 = otherDoc.createElement('option'); oo0.value = 'o0';
var oo1 = otherDoc.createElement('option'); oo1.value = 'o1'; oo1.setAttribute('selected', '');
otherSel.appendChild(oo0);
otherSel.appendChild(oo1);
var otherImg = otherDoc.createElement('img');
var otherLoads = 0;
otherImg.addEventListener('load', function () { otherLoads++; });
otherImg.src = PNG;
otherWrap.appendChild(otherSel);
otherWrap.appendChild(otherImg);
var otherPre = (otherSel.selectedIndex === 1 && otherSel.value === 'o1');
document.adoptNode(otherWrap);
document.body.appendChild(otherWrap);

// 6. Far loading=lazy <img> detached before loading and re-inserted into viewport.
var lazySpacer = document.createElement('div');
lazySpacer.style.height = '8000px';
var lazyWrap = document.createElement('div');
var lazyImg = document.createElement('img');
var lazyLoads = 0;
lazyImg.loading = 'lazy';
lazyImg.addEventListener('load', function () { lazyLoads++; });
lazyImg.src = PNG;
lazyWrap.appendChild(lazyImg);
document.body.appendChild(lazySpacer);
document.body.appendChild(lazyWrap);

// 7. Image already scanned once, then detached, src updated (queued), and re-inserted.
var queuedWrap = document.createElement('div');
var queuedImg = document.createElement('img');
var queuedLoads = 0;
queuedImg.addEventListener('load', function () { queuedLoads++; });
queuedImg.src = PNG;
queuedWrap.appendChild(queuedImg);
document.body.appendChild(queuedWrap);

setTimeout(function () {
	// Detach and re-insert img1; should not fire load again.
	img1Wrap.remove();
	document.body.appendChild(img1Wrap);

	// Adopt template child into live document now (after verifying inert loads stayed 0).
	var tplStillInert = (tplLoads === 0);
	document.adoptNode(tplWrap);
	document.body.appendChild(tplWrap);

	// Verify lazyImg did not load while far away, then move into viewport.
	var lazyBefore = (lazyLoads === 0 && lazyImg.complete === false);
	lazyWrap.remove();
	lazySpacer.remove();
	document.body.insertBefore(lazyWrap, document.body.firstChild);

	// Detach queuedImg, change its src (queues update), and re-insert inside a wrapper.
	var queuedBefore = (queuedLoads === 1 && queuedImg.naturalWidth === 1);
	queuedWrap.remove();
	queuedImg.src = GIF2;
	var queuedOuter = document.createElement('div');
	queuedOuter.appendChild(queuedWrap);
	document.body.appendChild(queuedOuter);

	setTimeout(function () {
		check('img-basic', img1Loads === 1 && img1.complete === true,
			'loads=' + img1Loads + ' complete=' + img1.complete);
		check('shadow', shPre && shSel.selectedIndex === 1 && shSel.value === 's1' && shLoads === 1 && shImg.complete === true,
			'idx=' + shSel.selectedIndex + ' loads=' + shLoads + ' complete=' + shImg.complete);
		check('template', tplInertLoads === 0 && tplStillInert && tplSel.selectedIndex === 1 && tplSel.value === 't1' && tplLoads === 1 && tplImg.complete === true,
			'inert0=' + tplInertLoads + ' still=' + tplStillInert + ' idx=' + tplSel.selectedIndex + ' loads=' + tplLoads);
		check('adopt', otherPre && otherSel.selectedIndex === 1 && otherSel.value === 'o1' && otherLoads === 1 && otherImg.complete === true,
			'idx=' + otherSel.selectedIndex + ' loads=' + otherLoads + ' complete=' + otherImg.complete);
		check('img-lazy-reinsert', lazyBefore && lazyLoads === 1 && lazyImg.complete === true,
			'before=' + lazyBefore + ' loads=' + lazyLoads + ' complete=' + lazyImg.complete);
		check('img-queued-reinsert', queuedBefore && queuedLoads === 2 && queuedImg.complete === true && queuedImg.naturalWidth === 2,
			'before=' + queuedBefore + ' loads=' + queuedLoads + ' nw=' + queuedImg.naturalWidth);
		for (var i = 0; i < results.length; i++)
			console.log(results[i]);
		console.log('DONE');
	}, 250);
}, 200);
</script>
</body>
HTML

out="$work/state.out"
timeout 60 "$browser" --run --settle-ms=800 "$work/state.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
grep -E '^(PASS|FAIL) ' "$out"
if grep -q '^FAIL ' "$out" || ! grep -q '^DONE$' "$out"; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
