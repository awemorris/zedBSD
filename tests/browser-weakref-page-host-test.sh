#!/bin/sh
# Checks the calls of FinalizationRegistry in pages, frames and workers
# (bind/timer.c, view/front.c, view/worker.c) on the Linux host: a call comes
# as a task of its own with its microtasks, what one throws is reported and
# the others still come, a page or a worker without a timer or an event gets
# them too, and a frame that is gone gets none and keeps nothing that a call
# was to be given.  Calls that a collection of an idle view made due come
# without waiting for a timer.  The pages run in the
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
drops=0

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

# What does nothing more once its objects are dead: they are held until they are among the old cells, whose collection
# comes in the wait after that and not at the end of a callback.  Only a timer far away is left, which is not what
# brings the call.
cat > "$work/quiet.js" <<'JS'
var last = 20000, began = 0, called = false, list = [], steps = 0, k;
var registry = new FinalizationRegistry(function () {
	if (called) return;
	called = true;
	var took = performance.now() - began;
	if (list) report('FAIL a target the script holds');
	report(took < last / 2 ? 'done' : 'FAIL the call waited for the timer, ' + Math.round(took) + ' ms');
});
for (k = 0; k < 50; k++) { list.push({ number: k }); registry.register(list[k], k); }
function step() {
	churn(100);
	if (++steps < 6) { setTimeout(step, 20); return; }
	list = null;
	began = performance.now();
}
setTimeout(step, 20);
setTimeout(function () { if (!called) report('FAIL no call before the timer'); }, last);
JS
cat > "$work/idle.html" <<'HTML'
<!DOCTYPE html><title>idle</title><body><script src="common.js"></script><script>
function report(text) { console.log(text); }
</script><script src="quiet.js"></script>
HTML
cat > "$work/worker.html" <<'HTML'
<!DOCTYPE html><title>worker</title><body><script>
var worker = new Worker('worker.js');
worker.onmessage = function (event) { console.log(event.data); };
worker.onerror = function (event) { console.log('FAIL ' + event.message); };
</script>
HTML
{ cat "$work/common.js"; echo 'function report(text) { postMessage(text); }'; cat "$work/quiet.js"; } > "$work/worker.js"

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

# A frame that a call takes away while the calls of its own registries wait: what those were to be given dies.  One
# registry is older than the one whose call it is, the other younger, so that one of them waits whatever the order is.
cat > "$work/retired.html" <<'HTML'
<!DOCTYPE html><title>retired</title><body><script src="common.js"></script>
<iframe id=goes srcdoc="<script>function cleanup(value) { value.called = true; }</script>"></iframe><script>
onload = function () {
	var goes = document.getElementById('goes'), inner = goes.contentWindow, refs = [], away = false, rounds = 0;
	function fill(registry) {
		var k, held;
		for (k = 0; k < 20; k++) { held = { number: k }; refs.push(new WeakRef(held)); registry.register({}, held); }
	}
	window.registries = [new FinalizationRegistry(inner.cleanup), new FinalizationRegistry(function () {
		if (away) return;
		away = true;
		goes.remove();
	}), new FinalizationRegistry(inner.cleanup)];
	inner = null;
	fill(registries[0]); targets(registries[1], 0, 20); fill(registries[2]);
	step();
	function step() {
		var left;
		churn(CHURN);
		left = refs.filter(function (ref) { return ref.deref(); }).length;
		if (away && left === 0) { console.log('done'); return; }
		if (away && ++rounds > 400) { console.log('FAIL held for no call: ' + left); return; }
		setTimeout(step, 1);
	}
};
</script>
HTML

# A page that drops its targets in a timer and does nothing more: the collection of the idle view that finds them dead
# may be one that is reported as none, and the calls are due from then on all the same.  Which one it is depends on
# the collections before it, so on the number of steps.  The timer at the end has the round that would make the calls
# in any case, so they are late when they come with it; targets that no collection found dead have none.
cat > "$work/drop.html" <<'HTML'
<!DOCTYPE html><title>drop</title><body><script src="common.js"></script><script>
var last = 3500, began = 0, called = false, list = [], steps = 0, k, first;
var registry = new FinalizationRegistry(function () {
	var took = performance.now() - began;
	if (called) return;
	called = true;
	if (list) console.log('FAIL a target the script holds');
	console.log(took < last / 2 ? 'called' : 'FAIL the calls waited for the timer, ' + Math.round(took) + ' ms');
	console.log('done');
});
for (k = 0; k < 50; k++) { list.push({ number: k }); registry.register(list[k], k); }
first = new WeakRef(list[0]);
function step() {
	churn(100);
	if (++steps < STEPS) { setTimeout(step, 20); return; }
	setTimeout(function () { list = null; began = performance.now(); }, 300);
}
setTimeout(step, 20);
setTimeout(function () {
	if (called) return;
	called = true;
	console.log(first.deref() ? 'none died' : 'FAIL no call for the dead');
	console.log('done');
}, last);
</script>
HTML

# The pages in a form: its name, how many objects are made in a step of those that go on, and the program's options.
form() {
	label=$1
	churn=$2
	shift 2
	for page in $pages; do
		sed "s/CHURN/$churn/" "$work/$page.html" > "$work/$page-now.html"
		run "$page-$label" "$page-now" "$@"
	done
}

# The two that make nothing more, which only the view's own threads wait for in real time (workers need those as well).
quiet() {
	run "worker-$1" worker --threads
	run "idle-$1" idle --threads
}

pages='page frame'
form calls 20000 --async
form threads 20000 --threads
quiet threads
VM_GC_MOVE=64 VM_GC_BODIES=1
export VM_GC_MOVE VM_GC_BODIES
# What a retired registry held is old by then, and the old cells are collected often only in this form.
pages='page frame retired'
form calls-moving 500 --async
form threads-moving 500 --threads
quiet threads-moving

unset VM_GC_MOVE
VM_GC_BODIES=5
for steps in 7 8 9 10 11 12 13 14; do
	sed "s/STEPS/$steps/" "$work/drop.html" > "$work/drop-now.html"
	run "drop-$steps" drop-now --threads
	printf '%s\n' "$output" | grep -q '^called' && drops=$((drops + 1))
done
echo "drops that were called: $drops of 8"
[ "$drops" -gt 0 ] || { echo "FAIL no drop was called"; status=1; }

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
