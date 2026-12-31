#!/bin/sh
# Checks the calls of FinalizationRegistry in pages, frames and workers
# (bind/timer.c, view/front.c, view/worker.c) on the Linux host: a call comes
# as a task of its own with its microtasks, what one throws is reported and
# the others still come, a page or a worker without a timer or an event gets
# them too, and a frame that is gone gets none.  The pages run in the
# program's calls and on the view's own threads, and again with the collector
# moving every cell and freeing at once.
# Last line: browser-weakref-page-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-weakref-page-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-weakref-page}
name=browser-weakref-page-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Runs one page, with the options given after it: it must say no FAIL and end with "done".
run() {
	what=$1
	page=$2
	shift 2
	output=$(timeout 60 "$browser" --run --settle-ms=25000 "$@" "$work/$page.html" 2>&1)
	code=$?
	if ! printf '%s\n' "$output" | grep -q 'FAIL' &&
	    printf '%s\n' "$output" | grep -q 'done$'; then
		echo "PASS $what"
	else
		printf '%s\n' "$output" | head -n 30
		echo "FAIL $what (exit $code)"
		status=1
	fi
}

# What every page and worker starts with: objects that die, and enough of them for the heap to collect.
cat > "$work/common.js" <<'JS'
function churn(n) { var list = [], k; for (k = 0; k < n; k++) { list.push({ number: k, more: [k, k] }); if (list.length > 100) list = []; } return list.length; }
function targets(registry, from, n) { var k; for (k = 0; k < n; k++) registry.register({ number: k }, from + k); }
JS

# A page whose timers go on making objects.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><title>page</title><body><script src="common.js"></script><script>
var depth = 0, seen = {}, total = 0, thrown = 0, reported = 0, order = [], finished = false;
function bad(text) { console.log('FAIL ' + text); }
onerror = function (message) { if (/by the cleanup/.test(message)) { reported++; return true; } bad('an error: ' + message); };
var registry = new FinalizationRegistry(function (value) {
	if (depth) bad('called inside a script');
	if (seen[value]) bad('called twice for ' + value);
	seen[value] = true;
	total++;
	order.push('call');
	if (total === 1) {
		// The microtask of a task runs before the next timer.
		setTimeout(function () { order.push('timer'); }, 0);
		Promise.resolve().then(function () { order.push('microtask'); });
	}
	if (total === 5 || total === 9) { thrown++; throw new Error('thrown by the cleanup function'); }
});
var kept = {}, weakKept = new WeakRef(kept), weakBody = new WeakRef(document.body);
var weakGone = (function () { return new WeakRef({}); })();
registry.register(kept, 'kept');
targets(registry, 0, 50);
function step() {
	depth++;
	churn(CHURN);
	depth--;
	if (total >= 50 && order.indexOf('timer') >= 0 && !weakGone.deref()) {
		if (finished) return;
		finished = true;
		if (total !== 50 || seen.kept) bad('the calls: ' + total);
		if (order.indexOf('microtask') < 0 || order.indexOf('microtask') > order.indexOf('timer')) bad('the order: ' + order.join());
		if (reported !== thrown || thrown !== 2) bad('reported ' + reported + ' of ' + thrown);
		if (weakKept.deref() !== kept) bad('a target the page holds');
		if (weakBody.deref() !== document.body) bad('the body of the page');
		console.log('done');
		return;
	}
	setTimeout(step, 1);
}
step();
</script>
HTML

# A page that does nothing more: only a timer far away is left, which is not what brings the call.
cat > "$work/idle.html" <<'HTML'
<!DOCTYPE html><title>idle</title><body><script src="common.js"></script><script>
var began = performance.now(), last = 20000, called = false;
var registry = new FinalizationRegistry(function () {
	if (called) return;
	called = true;
	var took = performance.now() - began;
	console.log(took < last / 2 ? 'done' : 'FAIL the call waited for the timer, ' + Math.round(took) + ' ms');
});
setTimeout(function () { if (!called) console.log('FAIL no call before the timer'); }, last);
setTimeout(function () { targets(registry, 0, 50); churn(CHURN); }, 50);
</script>
HTML

# Frames whose function is the cleanup function: one that stays has its calls, one that is taken away has none.
cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><title>frame</title><body><script src="common.js"></script>
<iframe id=stays srcdoc="<script>var got = 0; function cleanup() { got++; if (this !== undefined && this !== window) got = -1000; }</script>"></iframe>
<iframe id=goes srcdoc="<script>function cleanup() { parent.late++; }</script>"></iframe><script>
var late = 0, rounds = 0, away = false;
onload = function () {
	var stays = document.getElementById('stays').contentWindow, goes = document.getElementById('goes'), inner = goes.contentWindow;
	// Registries of this page with the frames' functions, and of the frame that goes itself.
	window.registries = [new FinalizationRegistry(stays.cleanup), new FinalizationRegistry(inner.cleanup), new inner.FinalizationRegistry(inner.cleanup),
		new inner.FinalizationRegistry(function () { own++; })];
	window.own = 0;
	registries.forEach(function (registry) { targets(registry, 0, 20); });
	// The targets die with the frame, or after it.
	goes.remove();
	registries.forEach(function (registry) { targets(registry, 100, 20); });
	step();
	function step() {
		churn(CHURN);
		rounds++;
		if (stays.got >= 40 && own >= 40) {
			if (rounds < 200 && !away) { away = rounds; }
			if (rounds > away + 20) {
				console.log(late === 0 && stays.got === 40 && own === 40 ? 'done' : 'FAIL calls of the frame that went ' + late + ', of the other ' + stays.got + ', of this page ' + own);
				return;
			}
		}
		setTimeout(step, 1);
	}
};
</script>
HTML

# A worker that gets no message and has no timer after its objects died.
cat > "$work/worker.html" <<'HTML'
<!DOCTYPE html><title>worker</title><body><script>
var worker = new Worker('worker.js'), got = 0;
worker.onmessage = function (event) { got++; if (got === 1) console.log(event.data); };
worker.onerror = function (event) { console.log('FAIL ' + event.message); };
setTimeout(function () { if (!got) console.log('FAIL no call in the worker'); }, 20000);
</script>
HTML
cat > "$work/worker-body.js" <<'JS'
var registry = new FinalizationRegistry(function (value) { postMessage(typeof value === 'number' ? 'done' : 'FAIL held ' + value); });
setTimeout(function () { targets(registry, 0, 50); churn(CHURN); }, 50);
JS

# The pages in a form: its name, how many objects are made in a step of those that go on, and the program's options.
form() {
	label=$1
	churn=$2
	shift 2
	for page in page frame; do
		sed "s/CHURN/$churn/" "$work/$page.html" > "$work/$page-now.html"
		run "$page-$label" "$page-now" "$@"
	done
}

# The ones that make nothing more, which only the view's own threads wait for in real time (workers need those as
# well): the name of the form, and how many objects are made before that.
quiet() {
	sed "s/CHURN/$2/" "$work/idle.html" > "$work/idle-now.html"
	{ cat "$work/common.js"; sed "s/CHURN/$2/" "$work/worker-body.js"; } > "$work/worker.js"
	run "worker-$1" worker --threads
	run "idle-$1" idle-now --threads
}

form calls 20000 --async
form threads 20000 --threads
quiet threads 60000
VM_GC_MOVE=64 VM_GC_BODIES=1
export VM_GC_MOVE VM_GC_BODIES
form calls-moving 500 --async
form threads-moving 500 --threads
quiet threads-moving 5000

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
