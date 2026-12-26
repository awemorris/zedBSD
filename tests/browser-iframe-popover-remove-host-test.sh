#!/bin/sh
# Checks that removing an open popover (directly, via an ancestor, or inside a
# shadow root) clears :popover-open in both top and iframe documents without
# firing beforetoggle or toggle events, and stays closed when re-inserted.
# Last line: browser-iframe-popover-remove-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-popover-remove-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-iframe-popover-remove}
name=browser-iframe-popover-remove-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>iframe popover remove</title>
<div id="top-pop" popover>top</div>
<iframe id="f" srcdoc='<div id="p1" popover="manual">one</div><div id="wrap"><div id="p2" popover="manual">two</div></div><div id="host"></div>'></iframe>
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

window.addEventListener('load', function () {
	// 1. Top document regression.
	var topPop = document.getElementById('top-pop');
	topPop.showPopover();
	check('top-open', topPop.matches(':popover-open') === true, 'not open');

	// Wait a microtask so the open toggle event has already fired.
	Promise.resolve().then(function () {
		var topEv = [];
		topPop.addEventListener('beforetoggle', function () { topEv.push('beforetoggle'); });
		topPop.addEventListener('toggle', function () { topEv.push('toggle'); });
		topPop.remove();
		check('top-removed-closed', topPop.matches(':popover-open') === false, 'still open after remove');
		document.body.appendChild(topPop);
		check('top-readded-closed', topPop.matches(':popover-open') === false, 'reopened on append');

		// 2. Iframe direct removal.
		var doc = document.getElementById('f').contentDocument;
		var p1 = doc.getElementById('p1');
		p1.showPopover();
		check('iframe-direct-open', p1.matches(':popover-open') === true, 'not open');

		// 3. Iframe ancestor removal.
		var wrap = doc.getElementById('wrap');
		var p2 = doc.getElementById('p2');
		p2.showPopover();
		check('iframe-ancestor-open', p2.matches(':popover-open') === true, 'not open');

		// 4. Iframe shadow root removal.
		var host = doc.getElementById('host');
		var sr = host.attachShadow({ mode: 'open' });
		var p3 = doc.createElement('div');
		p3.setAttribute('popover', 'manual');
		sr.appendChild(p3);
		p3.showPopover();
		check('iframe-shadow-open', p3.matches(':popover-open') === true, 'not open');

		return Promise.resolve().then(function () {
			var iframeEv = [];
			p1.addEventListener('beforetoggle', function () { iframeEv.push('p1-beforetoggle'); });
			p1.addEventListener('toggle', function () { iframeEv.push('p1-toggle'); });
			p2.addEventListener('beforetoggle', function () { iframeEv.push('p2-beforetoggle'); });
			p2.addEventListener('toggle', function () { iframeEv.push('p2-toggle'); });

			p1.remove();
			check('iframe-direct-removed-closed', p1.matches(':popover-open') === false, 'still open after remove');
			doc.body.appendChild(p1);
			check('iframe-direct-readded-closed', p1.matches(':popover-open') === false, 'reopened on append');

			wrap.remove();
			check('iframe-ancestor-removed-closed', p2.matches(':popover-open') === false, 'still open after ancestor remove');
			doc.body.appendChild(wrap);
			check('iframe-ancestor-readded-closed', p2.matches(':popover-open') === false, 'reopened on ancestor append');

			host.remove();
			check('iframe-shadow-removed-closed', p3.matches(':popover-open') === false, 'still open after shadow host remove');

			return Promise.resolve().then(function () {
				check('top-no-remove-events', topEv.length === 0, 'got ' + topEv.join(','));
				check('iframe-no-remove-events', iframeEv.length === 0, 'got ' + iframeEv.join(','));
				console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
			});
		});
	});
});
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
