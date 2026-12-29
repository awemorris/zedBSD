#!/bin/sh
# Checks broken <img> and <input type="image"> layout, alternative text,
# fallback icon painting, dynamic attribute and source transitions, pending
# fetch state, iframe layout, hit testing, and layout cache reuse.
# Last line: browser-image-alt-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-alt-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-alt}
name=browser-image-alt-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# A small valid SVG image for broken -> loaded -> broken checks.
cat > "$work/good.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20"><rect width="40" height="20" fill="#00c"/></svg>
SVG

# 1. Standards mode layout table, quirks mode layout table, input type=image,
#    mutations, iframe, and hit testing.
cat > "$work/std.html" <<'HTML'
<!DOCTYPE html>
<style>
body { margin: 0; font: 16px/20px monospace; width: 400px; }
div { outline: 0; }
.b { border: 1px solid #000; }
</style>
<span id=ref_x>x</span><span id=ref_go>go</span><span id=ref_gh>go home</span><span id=ref_tt>tt</span>
<div id=h></div>
<div id=inp>
<input type=image id=i_alt src=no.png alt="go">
<input type=image id=i_empty src=no.png alt="">
<input type=image id=i_none src=no.png>
<input type=image id=i_w src=no.png alt="go" style="width:60px">
<input type=image id=i_wh src=no.png alt="go" width=60 height=30>
<input type=submit id=i_ref_go value="go" style="border:0;padding:0;background:transparent">
<input type=submit id=i_ref_sub value="Submit" style="border:0;padding:0;background:transparent">
</div>
<iframe id=fr srcdoc="<!DOCTYPE html><style>body{margin:0;font:16px/20px monospace}</style><span id=m>go</span><img id=fi src=no.png alt=go>"></iframe>
<div id=linkwrap><a id=lnk href="#hit"><img id=lnkimg src=no.png alt="go home"></a></div>
<script>
function approx(a, b) { return Math.abs(a - b) <= 1.0; }
var wx = document.getElementById('ref_x').getBoundingClientRect().width;
var wgo = document.getElementById('ref_go').getBoundingClientRect().width;
var wgh = document.getElementById('ref_gh').getBoundingClientRect().width;
var wtt = document.getElementById('ref_tt').getBoundingClientRect().width;
var cases = [
	['alt-text', '<img src=no.png alt="go home">'],
	['no-alt', '<img src=no.png>'],
	['empty-alt', '<img src=no.png alt="">'],
	['title-only', '<img src=no.png title=tt>'],
	['title-wh', '<img src=no.png title=tt width=60 height=30>'],
	['no-alt-wh', '<img src=no.png width=60 height=30>'],
	['empty-alt-wh', '<img src=no.png alt="" width=60 height=30>'],
	['alt-wh', '<img src=no.png alt="go" width=60 height=30>'],
	['alt-css-wh', '<img src=no.png alt="go" style="width:60px;height:30px">'],
	['alt-w-only', '<img src=no.png alt="go" width=60>'],
	['alt-h-only', '<img src=no.png alt="go" height=30>'],
	['alt-block', '<img src=no.png alt="go" style="display:block">'],
	['alt-block-wh', '<img src=no.png alt="go" style="display:block;width:60px;height:30px">'],
	['ib', '<img src=no.png alt="go" style="display:inline-block">'],
	['ib-wh', '<img src=no.png alt="go" style="display:inline-block;width:60px;height:30px">'],
	['float', '<img src=no.png alt="go" style="float:left">'],
	['float-wh', '<img src=no.png alt="go" style="float:left;width:60px;height:30px">'],
	['abs', '<img src=no.png alt="go" style="position:absolute">'],
	['abs-wh', '<img src=no.png alt="go" style="position:absolute;width:60px;height:30px">'],
	['flex', '<span style="display:flex"><img src=no.png alt="go"></span>'],
	['flex-wh', '<span style="display:flex"><img src=no.png alt="go" width=60 height=30></span>'],
	['long', '<img src=no.png alt="a long text of words that has to go on to a second line of the block here">'],
	['nosrc-alt', '<img alt="go">'],
	['nosrc-noalt', '<img>'],
	['emptysrc-alt', '<img src="" alt="go">'],
	['border', '<img class=b src=no.png alt="go">'],
	['maxw', '<img src=no.png alt="go home" style="max-width:20px">'],
	['small', '<img src=no.png width=10 height=10>'],
	['track1x1', '<img src=no.png width=1 height=1>'],
	['noalt-w-only', '<img src=no.png width=60>'],
	['noalt-h-only', '<img src=no.png height=40>'],
	['rtl-alt', '<img dir=rtl src=no.png alt="go">'],
	['content-url-bad', '<img style="content:url(no.png)" alt="go">']
];
document.getElementById('h').innerHTML = cases.map(function (c) {
	return '<div id="row-' + c[0] + '"><span>x</span>' + c[1] + '<span>y</span></div>';
}).join('');

function check(label, ok, detail) {
	console.log((ok ? 'OK ' : 'BAD ') + label + (ok ? '' : ' (' + detail + ')'));
}

onload = function () {
	setTimeout(function () {
		function row(name) {
			var d = document.getElementById('row-' + name);
			var e = d.querySelector('img');
			var r = e.getBoundingClientRect();
			var q = d.getBoundingClientRect();
			return { e: e, r: r, q: q, lx: r.left - q.left, ty: r.top - q.top };
		}
		var m;
		m = row('alt-text');
		check('alt-text', approx(m.lx, wx) && approx(m.ty, 0) && approx(m.r.width, 16 + wgh) && approx(m.r.height, 20) && approx(m.q.height, 20) && m.e.naturalWidth === 0 && m.e.complete === true,
			m.lx + ',' + m.ty + ' ' + m.r.width + 'x' + m.r.height + ' line=' + m.q.height + ' nw=' + m.e.naturalWidth + ' c=' + m.e.complete);

		m = row('no-alt');
		check('no-alt', approx(m.lx, wx) && approx(m.r.width, 16) && approx(m.r.height, 16) && approx(m.q.height, 21),
			m.lx + ' ' + m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('empty-alt');
		check('empty-alt', approx(m.r.width, 0) && approx(m.r.height, 0), m.r.width + 'x' + m.r.height);

		m = row('title-only');
		check('title-only', approx(m.r.width, 16 + wtt) && approx(m.r.height, 20) && approx(m.q.height, 20),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('title-wh');
		check('title-wh', approx(m.r.width, 60) && approx(m.r.height, 30) && approx(m.q.height, 35),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('no-alt-wh');
		check('no-alt-wh', approx(m.r.width, 60) && approx(m.r.height, 30) && approx(m.q.height, 35),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('empty-alt-wh');
		check('empty-alt-wh', approx(m.r.width, 60) && approx(m.r.height, 30) && approx(m.q.height, 35),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('alt-wh');
		check('alt-wh', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('alt-css-wh');
		check('alt-css-wh', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('alt-w-only');
		check('alt-w-only', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('alt-h-only');
		check('alt-h-only', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('alt-block');
		check('alt-block', approx(m.r.width, 400) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('alt-block-wh');
		check('alt-block-wh', approx(m.r.width, 60) && approx(m.r.height, 30), m.r.width + 'x' + m.r.height);

		m = row('ib');
		check('ib', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20) && approx(m.q.height, 20),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('ib-wh');
		check('ib-wh', approx(m.r.width, 60) && approx(m.r.height, 30) && approx(m.q.height, 30),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);

		m = row('float');
		check('float', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('float-wh');
		check('float-wh', approx(m.r.width, 60) && approx(m.r.height, 30), m.r.width + 'x' + m.r.height);

		m = row('abs');
		check('abs', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('abs-wh');
		check('abs-wh', approx(m.r.width, 60) && approx(m.r.height, 30), m.r.width + 'x' + m.r.height);

		m = row('flex');
		check('flex', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('flex-wh');
		check('flex-wh', approx(m.r.width, 60) && approx(m.r.height, 30), m.r.width + 'x' + m.r.height);

		m = row('long');
		check('long', approx(m.lx, 0) && approx(m.ty, 20) && approx(m.r.width, 400) && approx(m.r.height, 40),
			m.lx + ',' + m.ty + ' ' + m.r.width + 'x' + m.r.height);

		m = row('nosrc-alt');
		check('nosrc-alt', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('nosrc-noalt');
		check('nosrc-noalt', approx(m.r.width, 0) && approx(m.r.height, 0), m.r.width + 'x' + m.r.height);

		m = row('emptysrc-alt');
		check('emptysrc-alt', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('border');
		check('border', approx(m.r.width, 16 + wgo + 2) && approx(m.r.height, 22) &&
			approx(m.e.offsetWidth, Math.round(m.r.width)) && approx(m.e.width, Math.floor(16 + wgo)),
			m.r.width + 'x' + m.r.height + ' off=' + m.e.offsetWidth + ' w=' + m.e.width);

		m = row('maxw');
		check('maxw', approx(m.r.width, 20) && approx(m.r.height, 56), m.r.width + 'x' + m.r.height);

		m = row('small');
		check('small', approx(m.r.width, 10) && approx(m.r.height, 10), m.r.width + 'x' + m.r.height);

		m = row('track1x1');
		check('track1x1', approx(m.r.width, 1) && approx(m.r.height, 1), m.r.width + 'x' + m.r.height);

		m = row('noalt-w-only');
		check('noalt-w-only', approx(m.r.width, 16) && approx(m.r.height, 16), m.r.width + 'x' + m.r.height);

		m = row('noalt-h-only');
		check('noalt-h-only', approx(m.r.width, 16) && approx(m.r.height, 16), m.r.width + 'x' + m.r.height);

		m = row('rtl-alt');
		check('rtl-alt', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		m = row('content-url-bad');
		check('content-url-bad', approx(m.r.width, 16 + wgo) && approx(m.r.height, 20), m.r.width + 'x' + m.r.height);

		// input type=image
		var rgo = document.getElementById('i_ref_go').getBoundingClientRect();
		var rsub = document.getElementById('i_ref_sub').getBoundingClientRect();
		var ia = document.getElementById('i_alt').getBoundingClientRect();
		var ie = document.getElementById('i_empty').getBoundingClientRect();
		var inone = document.getElementById('i_none').getBoundingClientRect();
		var iw = document.getElementById('i_w').getBoundingClientRect();
		var iwh = document.getElementById('i_wh').getBoundingClientRect();
		check('input-alt', approx(ia.width, 16 + rgo.width) && approx(ia.height, Math.max(16, rgo.height)),
			ia.width + 'x' + ia.height + ' ref=' + rgo.width + 'x' + rgo.height);
		check('input-empty', approx(ie.width, 0) && approx(ie.height, 0), ie.width + 'x' + ie.height);
		check('input-none', approx(inone.width, 16 + rsub.width) && approx(inone.height, Math.max(16, rsub.height)),
			inone.width + 'x' + inone.height + ' ref=' + rsub.width + 'x' + rsub.height);
		check('input-w', approx(iw.width, 60) && approx(iw.height, Math.max(16, rgo.height)), iw.width + 'x' + iw.height);
		check('input-wh', approx(iwh.width, 60) && approx(iwh.height, 30), iwh.width + 'x' + iwh.height);

		// iframe broken image
		var fd = document.getElementById('fr').contentDocument;
		var fm = fd.getElementById('m').getBoundingClientRect().width;
		var fi = fd.getElementById('fi').getBoundingClientRect();
		check('iframe-img', approx(fi.width, 16 + fm) && approx(fi.height, 20), fi.width + 'x' + fi.height + ' m=' + fm);

		// hit test and focus on icon and text of <a><img alt="go home"></a>
		var li = document.getElementById('lnkimg');
		li.tabIndex = 0;
		li.focus();
		var focused = document.activeElement === li;
		var lr = li.getBoundingClientRect();
		var hitIcon = document.elementFromPoint(lr.left + 8, lr.top + 8);
		var hitText = document.elementFromPoint(lr.left + 30, lr.top + 10);
		var clicked = '';
		document.getElementById('lnk').addEventListener('click', function (ev) {
			clicked = ev.target.id;
			ev.preventDefault();
		});
		li.click();
		check('hit-link', hitIcon === li && hitText === li && clicked === 'lnkimg' && focused,
			'icon=' + (hitIcon && hitIcon.id) + ' text=' + (hitText && hitText.id) + ' click=' + clicked + ' focus=' + focused);

		// dynamic alt, title, and src transitions (broken -> good -> broken)
		var dyn = row('alt-text').e;
		dyn.alt = 'go';
		var r1 = dyn.getBoundingClientRect();
		dyn.alt = '';
		var r2 = dyn.getBoundingClientRect();
		dyn.removeAttribute('alt');
		var r3 = dyn.getBoundingClientRect();
		dyn.title = 'tt';
		var r4 = dyn.getBoundingClientRect();
		dyn.removeAttribute('title');
		var r5 = dyn.getBoundingClientRect();
		check('mutate-alt-title',
			approx(r1.width, 16 + wgo) && approx(r2.width, 0) && approx(r3.width, 16) && approx(r3.height, 16) &&
			approx(r4.width, 16 + wtt) && approx(r5.width, 16) && approx(r5.height, 16),
			r1.width + ',' + r2.width + ',' + r3.width + 'x' + r3.height + ',' + r4.width + ',' + r5.width + 'x' + r5.height);

		dyn.alt = 'go';
		dyn.src = 'good.svg';
		setTimeout(function () {
			var rg = dyn.getBoundingClientRect();
			dyn.src = 'still-missing.png';
			setTimeout(function () {
				var rb = dyn.getBoundingClientRect();
				check('mutate-src',
					approx(rg.width, 40) && approx(rg.height, 20) && approx(rb.width, 16 + wgo) && approx(rb.height, 20),
					'good=' + rg.width + 'x' + rg.height + ' bad=' + rb.width + 'x' + rb.height);
			}, 150);
		}, 150);
	}, 200);
};
</script>
HTML

# Run standard mode test both normal and with layout cache verification.
timeout 60 "$browser" --run --width=500 --height=1500 "$work/std.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/std.out"
if grep -q '^OK ' "$work/std.out" && ! grep -q '^BAD ' "$work/std.out" && [ "$(grep -c '^OK ' "$work/std.out")" -eq 42 ]; then
	echo "PASS std (42 checks)"
else
	echo "FAIL std"
	cat "$work/std.out"
	status=1
fi

BROWSER_LAYOUT_CACHE=verify timeout 60 "$browser" --run --width=500 --height=1500 "$work/std.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/std-verify.out"
if grep -q '^OK ' "$work/std-verify.out" && ! grep -q '^BAD ' "$work/std-verify.out" && [ "$(grep -c '^OK ' "$work/std-verify.out")" -eq 42 ]; then
	echo "PASS std cache verify"
else
	echo "FAIL std cache verify"
	cat "$work/std-verify.out"
	status=1
fi

# 2. Quirks mode layout table.
cat > "$work/quirks.html" <<'HTML'
<style>body { margin: 0; font: 16px/20px monospace; width: 400px; }</style>
<div id=h></div>
<script>
function approx(a, b) { return Math.abs(a - b) <= 1.0; }
var cases = [
	['q-alt-wh', '<img src=no.png alt="go" width=60 height=30>'],
	['q-alt-css-wh', '<img src=no.png alt="go" style="width:60px;height:30px">'],
	['q-alt-w', '<img src=no.png alt="go" width=60>'],
	['q-alt-h', '<img src=no.png alt="go" height=30>'],
	['q-noalt-w', '<img src=no.png width=60>'],
	['q-noalt-h', '<img src=no.png height=40>']
];
document.getElementById('h').innerHTML = cases.map(function (c) {
	return '<div id="row-' + c[0] + '"><span>x</span>' + c[1] + '<span>y</span></div>';
}).join('');
function check(label, ok, detail) {
	console.log((ok ? 'OK ' : 'BAD ') + label + (ok ? '' : ' (' + detail + ')'));
}
onload = function () {
	setTimeout(function () {
		function row(name) {
			var d = document.getElementById('row-' + name);
			var e = d.querySelector('img');
			return { r: e.getBoundingClientRect(), q: d.getBoundingClientRect() };
		}
		var m;
		check('compat', document.compatMode === 'BackCompat', document.compatMode);
		m = row('q-alt-wh');
		check('q-alt-wh', approx(m.r.width, 60) && approx(m.r.height, 30) && approx(m.q.height, 35),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);
		m = row('q-alt-css-wh');
		check('q-alt-css-wh', approx(m.r.width, 60) && approx(m.r.height, 30) && approx(m.q.height, 35),
			m.r.width + 'x' + m.r.height + ' line=' + m.q.height);
		m = row('q-alt-w');
		check('q-alt-w', approx(m.r.width, 60) && approx(m.r.height, 60), m.r.width + 'x' + m.r.height);
		m = row('q-alt-h');
		check('q-alt-h', approx(m.r.width, 30) && approx(m.r.height, 30), m.r.width + 'x' + m.r.height);
		m = row('q-noalt-w');
		check('q-noalt-w', approx(m.r.width, 60) && approx(m.r.height, 60), m.r.width + 'x' + m.r.height);
		m = row('q-noalt-h');
		check('q-noalt-h', approx(m.r.width, 40) && approx(m.r.height, 40), m.r.width + 'x' + m.r.height);
	}, 200);
};
</script>
HTML
timeout 60 "$browser" --run --width=500 --height=600 "$work/quirks.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/quirks.out"
if grep -q '^OK ' "$work/quirks.out" && ! grep -q '^BAD ' "$work/quirks.out" && [ "$(grep -c '^OK ' "$work/quirks.out")" -eq 7 ]; then
	echo "PASS quirks (7 checks)"
else
	echo "FAIL quirks"
	cat "$work/quirks.out"
	status=1
fi

# 3. Slow loopback HTTP server: 0x0 while fetch is pending, broken icon/alt after 404,
#    lazy image stays 0x0 until scrolled into view, and <picture> source switch.
cat > "$work/slow.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 0; font: 16px/20px monospace; width: 400px; }</style>
<span id=ref_go>go</span>
<div><img id=slow_alt src="/slow-fail.png" alt="go"><img id=slow_noalt src="/slow-fail2.png"></div>
<picture><source id=psrc srcset="/good.svg"><img id=pimg src="/good.svg" alt="go"></picture>
<div style="height:2600px"></div>
<div><img id=lazy_img loading="lazy" src="/lazy-fail.png" alt="go"></div>
<script>
function approx(a, b) { return Math.abs(a - b) <= 1.0; }
function check(label, ok, detail) {
	console.log((ok ? 'OK ' : 'BAD ') + label + (ok ? '' : ' (' + detail + ')'));
}
var wgo = document.getElementById('ref_go').getBoundingClientRect().width;
var sa = document.getElementById('slow_alt');
var sn = document.getElementById('slow_noalt');
var lz = document.getElementById('lazy_img');
var psrc = document.getElementById('psrc');
var pimg = document.getElementById('pimg');

// Immediately after parsing, slow fetches are still pending -> 0x0.
var r_pend_a = sa.getBoundingClientRect();
var r_pend_n = sn.getBoundingClientRect();
var r_lazy_0 = lz.getBoundingClientRect();
check('pending-alt', approx(r_pend_a.width, 0) && approx(r_pend_a.height, 0), r_pend_a.width + 'x' + r_pend_a.height);
check('pending-noalt', approx(r_pend_n.width, 0) && approx(r_pend_n.height, 0), r_pend_n.width + 'x' + r_pend_n.height);
check('lazy-offscreen', approx(r_lazy_0.width, 0) && approx(r_lazy_0.height, 0), r_lazy_0.width + 'x' + r_lazy_0.height);

var fails = 0;
function afterFail() {
	fails++;
	if (fails < 2) return;
	setTimeout(function () {
		var ra = sa.getBoundingClientRect();
		var rn = sn.getBoundingClientRect();
		check('failed-alt', approx(ra.width, 16 + wgo) && approx(ra.height, 20), ra.width + 'x' + ra.height);
		check('failed-noalt', approx(rn.width, 16) && approx(rn.height, 16), rn.width + 'x' + rn.height);

		// Switch <picture> <source> to a failing image.
		var rg = pimg.getBoundingClientRect();
		psrc.setAttribute('srcset', '/pic-fail.png');
		pimg.addEventListener('error', function () {
			setTimeout(function () {
				var rp = pimg.getBoundingClientRect();
				check('picture-switch', approx(rg.width, 40) && approx(rg.height, 20) && approx(rp.width, 16 + wgo) && approx(rp.height, 20),
					'before=' + rg.width + 'x' + rg.height + ' after=' + rp.width + 'x' + rp.height);

				// Scroll lazy image into view and verify it fails and shows alt text.
				lz.addEventListener('error', function () {
					setTimeout(function () {
						var rl = lz.getBoundingClientRect();
						check('lazy-failed', approx(rl.width, 16 + wgo) && approx(rl.height, 20), rl.width + 'x' + rl.height);
					}, 100);
				});
				window.scrollTo(0, 2600);
			}, 100);
		});
	}, 100);
}
sa.addEventListener('error', afterFail);
sn.addEventListener('error', afterFail);
</script>
HTML

cat > "$work/server.py" <<'PY'
import http.server, socketserver, sys, time

HTML = open(sys.argv[2], 'rb').read()
SVG = open(sys.argv[3], 'rb').read()

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        pass
    def do_GET(self):
        if self.path == '/slow.html':
            body, kind, code = HTML, 'text/html', 200
        elif self.path == '/good.svg':
            body, kind, code = SVG, 'image/svg+xml', 200
        elif self.path.startswith('/slow-fail'):
            time.sleep(0.4)
            body, kind, code = b'', 'text/plain', 404
        else:
            body, kind, code = b'', 'text/plain', 404
        self.send_response(code)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

with socketserver.ThreadingTCPServer(('127.0.0.1', 0), Handler) as httpd:
    with open(sys.argv[1], 'w') as file:
        file.write(str(httpd.server_address[1]))
    httpd.serve_forever()
PY
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" "$work/slow.html" "$work/good.svg" &
server=$!
trap 'kill "$server" 2>/dev/null || true' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
if [ -n "$port" ]; then
	timeout 60 "$browser" --run --threads --settle-ms=5000 --width=500 --height=400 "http://127.0.0.1:$port/slow.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/slow.out"
	if grep -q '^OK ' "$work/slow.out" && ! grep -q '^BAD ' "$work/slow.out" && [ "$(grep -c '^OK ' "$work/slow.out")" -eq 7 ]; then
		echo "PASS slow/lazy/picture (7 checks)"
	else
		echo "FAIL slow/lazy/picture"
		cat "$work/slow.out"
		status=1
	fi
else
	echo "FAIL server"
	status=1
fi

# 4. Rendering pixel verification: broken icon pixels, inner frame on sized box,
#    no icon on small box, invisible 1x1 tracking pixel, and <input type=image> icon.
cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html>
<style>
body { margin: 0; background: #fff; font: 16px/20px monospace; }
.p { position: absolute; left: 0; }
</style>
<img class=p style="top:0" src=no.png alt="go">
<img class=p style="top:30px" src=no.png>
<img class=p style="top:60px" src=no.png width=60 height=30>
<img class=p style="top:100px" src=no.png width=10 height=10>
<img class=p style="top:120px" src=no.png width=1 height=1>
<input class=p style="top:140px" type=image src=no.png alt="go">
<div class=p style="top:170px"><img style="zoom:2" src=no.png></div>
<img class=p style="top:0;left:60px" dir=rtl src=no.png alt="go">
<input class=p style="top:140px;left:60px" dir=rtl type=image src=no.png alt="go">
HTML
timeout 60 "$browser" --render --output="$work/paint.ppm" --width=120 --height=220 "$work/paint.html" > /dev/null 2>&1 || status=1
if /usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
w, h = 120, 220
pixels = data[len(data) - w * h * 3:]
def at(x, y):
    o = (y * w + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])
def count_nonwhite(x0, y0, x1, y1):
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            if at(x, y) != (255, 255, 255):
                n += 1
    return n
def has_green(x0, y0, x1, y1):
    for y in range(y0, y1):
        for x in range(x0, x1):
            r, g, b = at(x, y)
            if g > r + 20 and g > b + 10:
                return True
    return False

errs = []
# Broken alt img at (0,0): icon in 0..16, text to right of 16.
if not has_green(0, 0, 16, 16):
    errs.append('alt-icon-missing')
if count_nonwhite(16, 0, 50, 20) == 0:
    errs.append('alt-text-missing')
# Broken no-alt img at (0,30): 16x16 icon.
if not has_green(0, 30, 16, 46):
    errs.append('noalt-icon-missing')
# Sized 60x30 no-alt img at (0,60): #c0c0c0 inner frame on top edge and icon inside.
if at(30, 60) != (192, 192, 192):
    errs.append('sized-frame-missing:' + str(at(30, 60)))
if not has_green(1, 61, 25, 85):
    errs.append('sized-icon-missing')
# Small 10x10 at (0,100): no icon drawn inside.
if has_green(0, 100, 10, 110):
    errs.append('small-has-icon')
# 1x1 tracking pixel at (0,120): completely unchanged white.
if at(0, 120) != (255, 255, 255):
    errs.append('track1x1-visible:' + str(at(0, 120)))
# input type=image at (0,140): icon pixels present in left 16px.
if not has_green(0, 140, 20, 160):
    errs.append('input-icon-missing')
# zoom:2 no-alt img at (0,170): scaled icon spans past 16px (32x32).
if not has_green(16, 186, 32, 202):
    errs.append('zoom-icon-not-scaled')
# RTL alt img at (60,0): icon floats on right side (x > 75), not at left edge (60..72).
if has_green(60, 0, 72, 16) or not has_green(76, 0, 105, 16):
    errs.append('rtl-img-icon-position')
# RTL input type=image at (60,140): icon painted on right side (x > 70), not at left edge (60..68).
if has_green(60, 140, 68, 160) or not has_green(72, 140, 105, 160):
    errs.append('rtl-input-icon-position')

if errs:
    print('PAINT ERRORS:', errs)
    sys.exit(1)
sys.exit(0)
PY
then echo "PASS paint"; else echo "FAIL paint"; status=1; fi

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
