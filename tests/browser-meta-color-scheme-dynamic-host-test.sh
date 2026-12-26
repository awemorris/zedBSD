#!/bin/sh
# Verifies that appending a <meta name="color-scheme" content="dark"> element
# in script immediately updates getComputedStyle() for light-dark() colors
# without requiring a full style-engine rebuild (CSS Color Adjustment 1).
# Last line: browser-meta-color-scheme-dynamic-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-meta-color-scheme-dynamic-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-meta-color-scheme-dynamic-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-meta-color-scheme-dynamic.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<div id="d" style="color: light-dark(rgb(1,1,1), rgb(2,2,2))"></div>
<script>
var c1 = getComputedStyle(d).color;
var m = document.createElement('meta');
m.name = 'color-scheme';
m.content = 'dark';
document.head.appendChild(m);
var c2 = getComputedStyle(d).color;
m.remove();
var c3 = getComputedStyle(d).color;
var ok = (c1 === 'rgb(1, 1, 1)' && c2 === 'rgb(2, 2, 2)' && c3 === 'rgb(1, 1, 1)');
console.log((ok ? 'PASS' : 'FAIL') + ' c1=' + c1 + ' c2=' + c2 + ' c3=' + c3);
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
