#!/bin/sh
# Checks, on the Linux host, that the callbacks and the arguments of timers
# that wait through many collections are the ones the timers were given.  The
# collections of the young cells leave out a queue that refers to no young
# cell, so the page puts young cells in a queue that was left out in each way
# there is: a new timer, an interval that runs again, a function that a full
# collection finds replaced by a larger one, an animation frame, and the
# timers of a frame of the document.  It cancels some of them meanwhile.
# The page runs as it is, and with the collector's checks: VM_GC_VERIFY=1 ends
# the browser at a slot with an address that is no cell's, VM_GC_BODIES=1 has
# a full collection at the end of every callback, and VM_GC_MOVE moves the
# young cells every so many allocations.
# Last line: browser-timer-young-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-timer-young-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-timer-young-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-timer-young.XXXXXX")}
mkdir -p "$work" || exit 1

# The timers of a window: the same for the page and for its frame.
cat > "$work/timers.js" <<'JS'
var COUNT = 60, LAST = 50, log = [], functions = [], ids = [], sum = 0, ran = 0, repeats = 0;

// A function of its own for each timer, with its number in a closure and in its argument.
function make(n) {
	return function own(given) {
		ran++;
		sum += n;
		if (given.n !== n || given.text !== 'timer ' + n || own.last !== undefined && own.last !== n)
			log.push('timer ' + n + ' has the values of another: ' + given.n + ' ' + own.last);
	};
}
for (var i = 0; i < COUNT; i++) {
	functions.push(make(i));
	ids.push(setTimeout(functions[i], 600 + i % 7, { n: i, text: 'timer ' + i }));
}
var every = setInterval(function (given) { repeats += given.one; }, 20, { one: 1 });

// The callbacks before them: each ends with a collection of the young cells.  An interval joins the queue once, so nothing but the steps below does.
var step = 0, steps = setInterval(tick, 5);
function tick() {
	step++;
	var waste = [];
	for (var k = 0; k < 50; k++)
		waste.push({ k: k });

	// Every function gets so many properties that a larger object takes its place.
	if (step === 20)
		functions.forEach(function (f, n) { for (var p = 0; p < 40; p++) f['p' + p] = { p: p }; f.last = n; });

	// Half of them are the queue's alone from here on.
	if (step === 25)
		functions.length = COUNT / 2;

	// One in ten is cancelled, and a new one with young values joins.
	if (step === 30)
		ids.forEach(function (id, n) { if (n % 10 === 3) clearTimeout(id); });
	if (step > 30 && step < 40)
		setTimeout(make(1000 + step), 600, { n: 1000 + step, text: 'timer ' + (1000 + step) });
	if (step === 45)
		requestAnimationFrame(function (now) { if (typeof now !== 'number') log.push('a frame without its time'); ran++; });
	if (step === LAST)
		clearInterval(steps);
}

function finish() {
	clearInterval(every);
	var wanted = 0, number = 1;
	for (var i = 0; i < COUNT; i++)
		if (i % 10 !== 3) { wanted += i; number++; }
	for (i = 31; i < 40; i++) { wanted += 1000 + i; number++; }
	if (sum !== wanted || ran !== number)
		log.push('ran ' + ran + ' of ' + number + ', sum ' + sum + ' of ' + wanted);
	if (repeats < 40)
		log.push('the interval ran ' + repeats + ' times');
	console.log((log.length ? 'BAD ' : 'GOOD ') + (window === top ? 'page' : 'frame') + ' ' + log.slice(0, 4).join('; '));
}
setTimeout(finish, 1000);
JS
printf '<!DOCTYPE html><meta charset="utf-8"><script src="timers.js"></script>\n' > "$work/frame.html"
printf '<!DOCTYPE html><meta charset="utf-8"><iframe src="frame.html"></iframe><script src="timers.js"></script>\n' > "$work/page.html"

# Runs the page with the given variables of the collector, and looks for the word of each of the two windows.
failed=0
run() {
	label=$1
	shift
	env "$@" HOME="$work" XDG_DATA_HOME="$work" XDG_CONFIG_HOME="$work" XDG_CACHE_HOME="$work" \
	    timeout 300 "$browser" --run "$work/page.html" > "$work/$label.out" 2> "$work/$label.err"
	status=$?
	if [ "$status" = 0 ] && grep -q '^GOOD page' "$work/$label.out" && grep -q '^GOOD frame' "$work/$label.out" &&
	    ! grep -q '^BAD\|browser: gc' "$work/$label.out" "$work/$label.err"; then
		echo "PASS $label"
		return
	fi
	echo "FAIL $label (status $status): $(grep -h 'BAD\|GOOD\|gc:' "$work/$label.out" "$work/$label.err" | head -4 | tr '\n' ' ')"
	failed=1
}
run plain VM_GC_VERIFY=1
run full VM_GC_BODIES=1 VM_GC_VERIFY=1
run old VM_GC_BODIES=1 VM_GC_AGE=1
run move VM_GC_MOVE=1024 VM_GC_VERIFY=1
run both VM_GC_MOVE=1024 VM_GC_BODIES=1

# The verdict.
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
