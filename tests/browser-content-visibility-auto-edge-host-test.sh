#!/bin/sh
# Verifies that an element with content-visibility: auto whose box merely
# touches the viewport proximity margin edge (zero overlap) is skipped, while
# one overlapping the margin by 1px is shown.
# Last line: browser-content-visibility-auto-edge-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-visibility-auto-edge-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-content-visibility-auto-edge-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cv-auto-edge.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; }
.cv { position: absolute; left: 0; width: 100px; content-visibility: auto; contain-intrinsic-size: 100px 50px; }
</style><body>
<div id="inside" class="cv" style="top: 1499px"><div style="height: 200px">a</div></div>
<div id="edge" class="cv" style="top: 1500px"><div style="height: 200px">b</div></div>
<script>
setTimeout(function() {
  var hIn = Math.round(inside.getBoundingClientRect().height);
  var hEdge = Math.round(edge.getBoundingClientRect().height);
  var ok = (hIn === 200 && hEdge === 50);
  console.log((ok ? 'PASS' : 'FAIL') + ' inside=' + hIn + ' edge=' + hEdge);
}, 100);
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --width=800 --height=600 --settle-ms=300 "$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -E '^(PASS|FAIL) ' "$out" | head -n 1)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
