#!/bin/sh
# Checks that an OffscreenCanvas no context was asked of survives garbage
# collections: it keeps its size, and gives a context afterwards.
# Last line: browser-offscreen-no-context-collect-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-offscreen-no-context-collect-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-offscreen-no-context-collect}
name=browser-offscreen-no-context-collect-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The canvases are made first; the objects made after them make the heap collect many times.
cat > "$work/page.html" <<'EOF'
<!DOCTYPE html>
<script>
var kept = [], round, index, junk, context, good = 0;
for (index = 0; index < 50; index++)
	kept.push(new OffscreenCanvas(20 + index, 30));
for (round = 0; round < 60; round++) {
	junk = [];
	for (index = 0; index < 20000; index++)
		junk.push({ a: index, b: [index] });
}
for (index = 0; index < 50; index++) {
	context = kept[index].getContext('2d');
	context.fillStyle = '#00ff00';
	context.fillRect(0, 0, 5, 5);
	if (kept[index].width === 20 + index && context.getImageData(1, 1, 1, 1).data[1] === 255)
		good++;
}
console.log('RES ' + good);
</script>
EOF
timeout 120 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/page.html" > "$work/page.out" 2>&1
status=$?
got=$(grep '^RES ' "$work/page.out" | head -n 1)
if [ "$status" -eq 0 ] && [ "$got" = "RES 50" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "expected 'RES 50' and exit 0, got '$got' and exit $status"
echo "$name: FAIL"
exit 1
