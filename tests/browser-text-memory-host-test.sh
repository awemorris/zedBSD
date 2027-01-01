#!/bin/sh
# Checks that the texts a page replaces are collected while it goes on
# replacing them: their characters, which are outside the heap, count.
# Last line: browser-text-memory-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-memory-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-text-memory-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><div id="a"></div><script>
const text = 'x'.repeat(20000);
let made = 0;
function step() {
  for (let i = 0; i < 20; i++, made++)
    a.textContent = text + made;
  if (made < 4000)
    setTimeout(step, 0);
  else
    console.log('CHK made ' + made);
}
step();
</script>
HTML

# 4000 texts of 40 KB are 160 MB: most of them are to be gone.
timeout 120 "$browser" --run --stats --settle-ms=10000 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
made=$(grep -c '^CHK made 4000' "$work/page.out")
heap=$(tr ' ' '\n' < "$work/page.out" | sed -n 's/^mem\.dom\.bytes=//p' | tail -n 1)
echo "$name: mem.dom.bytes=$heap"
if [ "$ran" -eq 0 ] && [ "$made" -eq 1 ] && [ "${heap:-999999999}" -lt 300000 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
