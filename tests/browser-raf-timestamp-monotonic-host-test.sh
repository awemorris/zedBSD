#!/bin/sh
# Verifies that requestAnimationFrame callback timestamps are monotonic with
# respect to performance.now() observed earlier (e.g. during DOMContentLoaded)
# in both --async and synchronous --run modes, and that callbacks in the same
# frame share a timestamp.
# Last line: browser-raf-timestamp-monotonic-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-raf-timestamp-monotonic-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-raf-timestamp-monotonic-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-raf-timestamp-monotonic.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<script>
var dcl = 0;
var t1 = -1;
document.addEventListener('DOMContentLoaded', function() {
  dcl = performance.now();
});
requestAnimationFrame(function(ts) {
  t1 = ts;
});
requestAnimationFrame(function(ts) {
  var ok = (dcl > 0 && ts >= dcl && ts === t1);
  console.log((ok ? 'PASS' : 'FAIL') + ' dcl=' + dcl.toFixed(2) + ' t1=' + t1.toFixed(2) + ' t2=' + ts.toFixed(2));
});
</script></body>
HTML

for mode in async sync; do
	out="$work/$mode.out"
	if [ "$mode" = async ]; then
		timeout 60 "$browser" --run --async --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	else
		timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	fi
	line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
	echo "$mode: $line"
	case "$line" in
		PASS\ *) ;;
		*) echo "$name: FAIL ($mode)"; exit 1 ;;
	esac
done
echo "$name: PASS"
exit 0
