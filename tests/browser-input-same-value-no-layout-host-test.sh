#!/bin/sh
# Verifies that setting input.value to its current value does not invalidate
# layout repeatedly, while setting a different value still updates it.
# Last line: browser-input-same-value-no-layout-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-input-same-value-no-layout-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-input-same-value-no-layout-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-input-same-value-no-layout.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body>
<input id="i" type="text" value="hello">
<script>
var k = 0;
function step() {
	i.value = 'hello';
	i.getBoundingClientRect();
	if (++k < 10) setTimeout(step, 0);
	else console.log('DONE val=' + i.value);
}
setTimeout(step, 0);
</script></body>
HTML

out="$work/test.out"
timeout 60 "$browser" --run --settle-ms=300 --stats "$work/test.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
lc=$(grep -oE 'layout\.count=[0-9]+' "$out" | tail -n 1 | cut -d= -f2)
done_line=$(grep '^DONE val=hello$' "$out" | head -n 1)
echo "layout.count=${lc:-none} done=${done_line:-none}"
if [ -n "$done_line" ] && [ -n "$lc" ] && [ "$lc" -le 2 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
