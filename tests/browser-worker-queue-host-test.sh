#!/bin/sh
# Checks what the messages of dedicated workers wait in, and what the console
# says of workers that end: tens of thousands of messages sent at once arrive
# all and in order both ways while the other end is busy, and terminate says
# nothing in the console, whatever the worker was doing.
# Last line: browser-worker-queue-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-queue-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-worker-queue}
name=browser-worker-queue-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/queue.html" <<'HTML'
<!doctype html><script>
function make(text) { return new Worker(URL.createObjectURL(new Blob([text]))); }
var count = 20000, left = 2, next = 0, start = Date.now();
function end() { if (--left === 0) console.log('done'); }

// Up: the worker sends all of them while the page is busy.
var up = make('for (var i = 0; i < ' + count + '; i++) postMessage(i); postMessage("end")');
up.onerror = function () { console.log('up failed after ' + next); end(); };
up.onmessage = function (e) {
	if (e.data === 'end') { console.log('up ' + next); end(); return; }
	if (e.data === next) next++;
};

// Down: the page sends all of them before the worker looks at one.
var down = make('var n = 0; onmessage = function (e) { if (e.data === n) n++; if (e.data === ' + (count - 1) + ') postMessage(n); }; var t = Date.now(); while (Date.now() - t < 300);');
down.onerror = function () { console.log('down failed'); end(); };
down.onmessage = function (e) { console.log('down ' + e.data); end(); };
for (var i = 0; i < count; i++) down.postMessage(i);
while (Date.now() - start < 400);
</script>
HTML

cat > "$work/quiet.html" <<'HTML'
<!doctype html><script>
var left = 3;
['postMessage(1); for (;;);', 'postMessage(1); onmessage = function () {};', 'postMessage(1); setInterval(function () { postMessage(2); }, 1);'].forEach(function (text) {
	var worker = new Worker(URL.createObjectURL(new Blob([text])));
	worker.onmessage = function () { worker.onmessage = null; worker.terminate(); if (--left === 0) setTimeout(function () { console.log('done'); }, 300); };
});
</script>
HTML

# Runs one page: its console is exactly the lines given.
run() {
	got=$(BROWSER_WORKER=1 timeout 120 "$browser" --run --async --threads --settle-ms=20000 "$work/$1.html" 2>&1 | sort)
	if [ "$got" = "$2" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1"
		printf '%s\n' "$got" | head -20
		status=1
	fi
}
run queue 'done
down 20000
up 20000'
run quiet 'done'

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
