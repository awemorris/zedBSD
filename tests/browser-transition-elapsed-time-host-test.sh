#!/bin/sh
# Verifies that transitionrun, transitionstart, and transitioncancel report
# spec-compliant elapsedTime for positive, zero, and negative delays,
# cancellation during delay, mid-transition cancellation via display: none,
# and mid-transition reversal, while transitionend remains unchanged
# (CSS Transitions 1 section 6.1).
# Last line: browser-transition-elapsed-time-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transition-elapsed-time-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-transition-elapsed-time-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-transition-elapsed-time.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
div { width: 100px; height: 20px; }
#pos { transition: width 0.2s linear 0.1s; }
#zero { transition: width 0.2s linear 0s; }
#neg { transition: width 0.5s linear -0.2s; }
#cdelay { transition: width 0.5s linear 0.4s; }
#cactive { transition: width 1s linear 0s; }
#cneg { transition: width 1s linear -0.2s; }
#rev { transition: width 0.6s linear 0s; }
.go { width: 300px; }
</style>
<body>
<div id="pos"></div>
<div id="zero"></div>
<div id="neg"></div>
<div id="cdelay"></div>
<div id="cactive"></div>
<div id="cneg"></div>
<div id="rev"></div>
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
function near(a, b, tol) { return typeof a === 'number' && Math.abs(a - b) <= tol; }

var ev = {};
['transitionrun', 'transitionstart', 'transitionend', 'transitioncancel'].forEach(function (t) {
	document.addEventListener(t, function (e) {
		var id = e.target.id;
		var key = id + ':' + t.replace('transition', '');
		if (!ev[key]) ev[key] = [];
		ev[key].push(e.elapsedTime);
	});
});
(function tick() { requestAnimationFrame(tick); })();

getComputedStyle(document.body).width;
['pos', 'zero', 'neg', 'cdelay', 'cactive', 'cneg', 'rev'].forEach(function (id) {
	document.getElementById(id).classList.add('go');
});

setTimeout(function () {
	document.getElementById('cdelay').style.display = 'none';
	document.getElementById('cactive').style.display = 'none';
	document.getElementById('cneg').style.display = 'none';
	document.getElementById('rev').classList.remove('go');
}, 150);

setTimeout(function () {
	function first(k) { return ev[k] && ev[k].length ? ev[k][0] : undefined; }
	check('pos-run', first('pos:run') === 0, 'got ' + first('pos:run'));
	check('pos-start', first('pos:start') === 0, 'got ' + first('pos:start'));
	check('pos-end', near(first('pos:end'), 0.2, 0.001), 'got ' + first('pos:end'));

	check('zero-run', first('zero:run') === 0, 'got ' + first('zero:run'));
	check('zero-start', first('zero:start') === 0, 'got ' + first('zero:start'));
	check('zero-end', near(first('zero:end'), 0.2, 0.001), 'got ' + first('zero:end'));

	check('neg-run', near(first('neg:run'), 0.2, 0.001), 'got ' + first('neg:run'));
	check('neg-start', near(first('neg:start'), 0.2, 0.001), 'got ' + first('neg:start'));
	check('neg-end', near(first('neg:end'), 0.5, 0.001), 'got ' + first('neg:end'));

	check('cancel-during-delay', first('cdelay:cancel') === 0, 'got ' + first('cdelay:cancel'));

	var ca = first('cactive:cancel');
	check('cancel-display-none', typeof ca === 'number' && ca > 0.05 && ca < 0.8, 'got ' + ca);

	var cn = first('cneg:cancel');
	check('cancel-neg-delay', typeof cn === 'number' && cn > 0.25 && cn < 0.9, 'got ' + cn);

	var rv = first('rev:cancel');
	check('cancel-reverse', typeof rv === 'number' && rv > 0.05 && rv < 0.55, 'got ' + rv);

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 700);
</script>
</body>
HTML

failed=0
for mode in single threads; do
	tflag=""
	[ "$mode" = "threads" ] && tflag="--threads"
	if [ -n "$tflag" ]; then
		timeout 60 "$browser" "$tflag" --run --settle-ms=1000 --width=400 --height=300 "$work/test.html" > "$work/${mode}.out" 2>&1
	else
		timeout 60 "$browser" --run --settle-ms=1000 --width=400 --height=300 "$work/test.html" > "$work/${mode}.out" 2>&1
	fi
	grep -E '^(PASS|FAIL|DONE) ' "$work/${mode}.out" | sed "s/^/[$mode] /"
	if ! grep -q '^DONE PASS$' "$work/${mode}.out"; then
		failed=1
	fi
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
