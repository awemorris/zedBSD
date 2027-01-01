#!/bin/sh
# Checks that a script, a microtask, a listener, a timer or a module that runs
# out of the page's memory ends alone: the console says so, and the rest of
# the page runs.  Takes about 2 GB of memory and up to a minute.
# Last line: browser-script-memory-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-script-memory-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-script-memory}
name=browser-script-memory-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Out of memory</title>
<body>
<script>
var keep = [];
function fill() {
	for (;;)
		keep.push('x'.repeat(268435456));
}
console.log('script');
fill();
console.log('unreachable');
</script>
<script>
console.log('next script');
Promise.resolve().then(function () { console.log('job'); fill(); });
Promise.resolve().then(function () { console.log('next job'); });
</script>
<script>
document.addEventListener('test', function () { console.log('listener'); fill(); });
document.addEventListener('test', function () { console.log('next listener'); });
document.dispatchEvent(new Event('test'));
console.log('after the event');
setTimeout(function () { console.log('timer'); fill(); }, 0);
setTimeout(function () { console.log('next timer'); keep = null; }, 1);
</script>
<script type="module">console.log('module'); fill();</script>
<script type="module">console.log('next module');</script>
HTML
cat > "$work/expected" <<'TEXT'
after the event
job
listener
module
next job
next listener
next module
next script
next timer
script
timer
TEXT

# The memory is bounded, so that a fault of the program does not take the host's.
failed=0
for mode in "" --threads; do
	( ulimit -v 12000000; timeout 180 "$browser" --run $mode --settle-ms=30000 "$work/test.html" ) > "$work/out" 2> "$work/err"
	status=$?
	said=$(cat "$work/out" "$work/err" | grep -c 'Uncaught InternalError')
	grep -v 'Uncaught InternalError' "$work/out" | LC_ALL=C sort > "$work/lines"
	echo "run $mode: rc=$status, $said told of"
	if [ "$status" -ne 0 ] || [ "$said" -ne 5 ] || ! cmp -s "$work/expected" "$work/lines"; then
		diff "$work/expected" "$work/lines"
		head -n 3 "$work/err"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
