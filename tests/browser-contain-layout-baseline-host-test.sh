#!/bin/sh
# Checks that boxes with layout containment (contain: layout, content, strict)
# suppress their baselines in inline formatting contexts, flex/grid items
# (first and last baseline), table cells, nested non-contained inline-blocks,
# and vertical writing modes (vertical-rl, vertical-lr)
# (CSS Containment Module Level 2 section 3.2).
# Last line: browser-contain-layout-baseline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-contain-layout-baseline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-contain-layout-baseline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-contain-layout-baseline.XXXXXX")} || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>contain layout baseline</title>
<style>
@font-face { font-family: D; src: url(/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf); }
body { margin: 0; font: 16px/20px D; }
.row { margin-bottom: 4px; }
.ref { display: inline-block; width: 10px; height: 10px; background: #000; }
.box { width: 40px; height: 60px; padding-top: 4px; background: #ccc; }
.vrow { writing-mode: vertical-rl; height: 120px; width: 120px; border: 1px solid #999; margin: 4px; display: inline-block; }
.vlr { writing-mode: vertical-lr; }
.vbox { width: 60px; height: 40px; background: #ccc; }
.vref { display: inline-block; width: 10px; height: 10px; background: #000; }
</style>
<body>
<div id="tests"></div>
<script>
var root = document.getElementById('tests');
var entries = [];

function addH(label, html) {
	var d = document.createElement('div');
	d.className = 'row';
	d.innerHTML = html;
	root.appendChild(d);
	entries.push({ label: label, node: d, vertical: false });
}

function addV(label, cls, html) {
	var d = document.createElement('div');
	d.className = 'vrow ' + cls;
	d.innerHTML = html;
	root.appendChild(d);
	entries.push({ label: label, node: d, vertical: true });
}

['inline-block', 'inline-flex', 'inline-grid', 'inline-table'].forEach(function (disp) {
	['none', 'paint', 'size', 'layout', 'content', 'strict'].forEach(function (c) {
		var inner = disp === 'inline-table'
			? '<div style="display:table-row"><div style="display:table-cell">A</div></div>'
			: '<div>A</div>';
		addH(disp + ':' + c,
			'<span class="ref"></span><div class="box target" style="display:' + disp + ';contain:' + c + '">' + inner + '</div>');
	});
});

['flex', 'grid'].forEach(function (disp) {
	['baseline', 'last baseline'].forEach(function (align) {
		['none', 'layout', 'content', 'strict'].forEach(function (c) {
			var style = disp === 'grid'
				? 'display:grid;grid-auto-flow:column;justify-content:start;align-items:' + align
				: 'display:flex;align-items:' + align;
			addH(disp + '-' + align + ':' + c,
				'<div style="' + style + '"><div class="ref" style="height:20px">x</div><div class="box target" style="contain:' + c + '"><div>A</div></div></div>');
		});
	});
});

['none', 'layout', 'content'].forEach(function (c) {
	addH('table-cell:' + c,
		'<div style="display:table"><div style="display:table-row">' +
		'<div style="display:table-cell;vertical-align:baseline"><span class="ref">x</span></div>' +
		'<div class="box target" style="display:table-cell;vertical-align:baseline;contain:' + c + '"><div>A</div></div>' +
		'</div></div>');
});

addH('nested-only-contained',
	'<span class="ref"></span><div class="box target" style="display:inline-block"><div style="contain:layout">A</div></div>');
addH('nested-contained-then-normal',
	'<span class="ref"></span><div class="box target" style="display:inline-block"><div style="contain:layout;height:20px">A</div><div>B</div></div>');
addH('nested-normal-then-contained',
	'<span class="ref"></span><div class="box target" style="display:inline-block"><div style="height:20px">A</div><div style="contain:layout">B</div></div>');
addH('nested-flex-only-contained',
	'<div style="display:flex;align-items:baseline"><div class="ref" style="height:20px">x</div><div class="box target"><div style="contain:layout">A</div></div></div>');

['vertical-rl', 'vertical-lr'].forEach(function (wm) {
	var cls = wm === 'vertical-lr' ? 'vlr' : '';
	['inline-block', 'inline-flex', 'inline-grid'].forEach(function (disp) {
		['none', 'layout'].forEach(function (c) {
			addV(wm + '-' + disp + ':' + c, cls,
				'<span class="vref">x</span><div class="vbox target" style="display:' + disp + ';contain:' + c + '"><div>A</div></div>');
		});
	});
	['flex', 'grid'].forEach(function (disp) {
		['none', 'layout'].forEach(function (c) {
			var style = disp === 'grid'
				? 'display:grid;grid-auto-flow:column;justify-content:start;align-items:baseline'
				: 'display:flex;align-items:baseline';
			addV(wm + '-item-' + disp + ':' + c, cls,
				'<div style="' + style + '"><div class="vref" style="width:20px;height:20px">x</div><div class="vbox target" style="contain:' + c + '"><div>A</div></div></div>');
		});
	});
});

document.fonts.load('16px D').then(function () {
	setTimeout(function () {
		var failed = 0;
		var values = {};
		for (var i = 0; i < entries.length; i++) {
			var e = entries[i];
			var ref = (e.node.querySelector('.ref') || e.node.querySelector('.vref')).getBoundingClientRect();
			var el = e.node.querySelector('.target').getBoundingClientRect();
			values[e.label] = e.vertical ? Math.round(ref.left - el.left) : Math.round(ref.top - el.top);
		}
		function check(label, ok, detail) {
			if (ok) {
				console.log('PASS ' + label);
			} else {
				console.log('FAIL ' + label + ': ' + detail);
				failed = 1;
			}
		}

		// Atomic inlines: none/paint/size keep baseline (~9), layout/content/strict suppress (~54).
		['inline-block', 'inline-flex', 'inline-grid', 'inline-table'].forEach(function (disp) {
			var base = values[disp + ':none'];
			check(disp + ':paint-keeps', values[disp + ':paint'] === base, 'got ' + values[disp + ':paint'] + ' vs ' + base);
			check(disp + ':size-keeps', values[disp + ':size'] === base, 'got ' + values[disp + ':size'] + ' vs ' + base);
			['layout', 'content', 'strict'].forEach(function (c) {
				check(disp + ':' + c + '-suppressed', values[disp + ':' + c] >= base + 40, 'got ' + values[disp + ':' + c] + ' vs base ' + base);
			});
		});

		// Flex and grid items (baseline & last baseline): none (~4), layout/content/strict (~49).
		['flex', 'grid'].forEach(function (disp) {
			['baseline', 'last baseline'].forEach(function (align) {
				var base = values[disp + '-' + align + ':none'];
				['layout', 'content', 'strict'].forEach(function (c) {
					var k = disp + '-' + align + ':' + c;
					check(k + '-suppressed', values[k] >= base + 40, 'got ' + values[k] + ' vs base ' + base);
				});
			});
		});

		// Table cell vertical-align: baseline (contained cell has no baseline so it does not push ref down by padding-top).
		check('table-cell:layout-differs', values['table-cell:layout'] !== values['table-cell:none'],
			'got layout=' + values['table-cell:layout'] + ' none=' + values['table-cell:none']);
		check('table-cell:content-differs', values['table-cell:content'] !== values['table-cell:none'],
			'got content=' + values['table-cell:content'] + ' none=' + values['table-cell:none']);

		// Nested containment inside non-contained inline-block and flex item.
		var ibBase = values['inline-block:none'];
		var ibSupp = values['inline-block:layout'];
		check('nested-only-contained', values['nested-only-contained'] >= ibBase + 40 && values['nested-only-contained'] === ibSupp,
			'got ' + values['nested-only-contained'] + ' base ' + ibBase + ' supp ' + ibSupp);
		check('nested-normal-then-contained', values['nested-normal-then-contained'] === ibBase,
			'got ' + values['nested-normal-then-contained'] + ' expected ' + ibBase);
		check('nested-contained-then-normal', values['nested-contained-then-normal'] === ibBase + 20,
			'got ' + values['nested-contained-then-normal'] + ' expected ' + (ibBase + 20));
		check('nested-flex-only-contained',
			values['nested-flex-only-contained'] >= values['flex-baseline:none'] + 40 &&
			values['nested-flex-only-contained'] === values['flex-baseline:layout'],
			'got ' + values['nested-flex-only-contained'] + ' base ' + values['flex-baseline:none'] + ' supp ' + values['flex-baseline:layout']);

		// Vertical writing modes: layout containment shifts baseline by 20px (negative in vertical-rl, positive in vertical-lr).
		['inline-block', 'inline-flex', 'inline-grid'].forEach(function (disp) {
			var rlN = values['vertical-rl-' + disp + ':none'];
			var rlL = values['vertical-rl-' + disp + ':layout'];
			check('vertical-rl-' + disp, rlN - rlL === 20, 'none=' + rlN + ' layout=' + rlL);
			var lrN = values['vertical-lr-' + disp + ':none'];
			var lrL = values['vertical-lr-' + disp + ':layout'];
			check('vertical-lr-' + disp, lrL - lrN === 20, 'none=' + lrN + ' layout=' + lrL);
		});
		['flex', 'grid'].forEach(function (disp) {
			var rlN = values['vertical-rl-item-' + disp + ':none'];
			var rlL = values['vertical-rl-item-' + disp + ':layout'];
			check('vertical-rl-item-' + disp, rlN - rlL === 20, 'none=' + rlN + ' layout=' + rlL);
			var lrN = values['vertical-lr-item-' + disp + ':none'];
			var lrL = values['vertical-lr-item-' + disp + ':layout'];
			check('vertical-lr-item-' + disp, lrL - lrN === 20, 'none=' + lrN + ' layout=' + lrL);
		});

		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	}, 100);
});
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=600 --height=1200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
