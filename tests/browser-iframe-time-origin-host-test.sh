#!/bin/sh
# Verifies that a same-agent child iframe gets its own performance.timeOrigin
# distinct from (and later than) its parent window's timeOrigin (HR-Time 3).
# Last line: browser-iframe-time-origin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-time-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-time-origin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-iframe-time-origin.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<iframe id="f" srcdoc="<p>child</p>"></iframe>
<script>
var done = false;
function check() {
	if (done) return;
	done = true;
	var p = performance.timeOrigin;
	var c = f.contentWindow.performance.timeOrigin;
	var ok = (typeof c === 'number' && c > p);
	console.log((ok ? 'PASS' : 'FAIL') + ' same=' + (p === c) + ' diff=' + (c - p).toFixed(2));
}
f.onload = check;
setTimeout(check, 200);
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --settle-ms=400 "$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
