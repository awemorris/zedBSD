#!/bin/sh
# Checks that a textarea wraps one very long line in a time that grows with its length alone (each wrapped line once
# looked for the end of the whole line again), and that its lines are those of the same text with its wraps written out.
# Last line: browser-textarea-long-line-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-long-line-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-textarea-long-line.XXXXXX")}
name=browser-textarea-long-line-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>a long line in a textarea</title>
<style>textarea { font: 16px monospace; width: 300px; height: 60px; padding: 0; border: 0; }</style>
<textarea id="t"></textarea>
<script>
function height(text) { t.value = text; return t.scrollHeight; }
function check(what, got, wanted) { console.log((got === wanted ? 'ok ' : 'NG ') + what + ' ' + got + ' ' + wanted); }
var one = height('x'), two = height('x\nx\nx\nx\nx\nx') - height('x\nx\nx\nx\nx'), room = 1;
var line = two;
while (height('x'.repeat(room + 1) + '\n'.repeat(9)) === 10 * line) room++;
check('lines of one long line', height('x'.repeat(room * 20)), 20 * line);
check('a line feed after it', height('x'.repeat(room * 20) + '\n'), 21 * line);
check('long lines and empty ones', height('x'.repeat(room * 8) + '\n\n' + 'x'.repeat(room * 7 + 1) + '\n' + 'x'), (8 + 1 + 8 + 1) * line);
check('a line feed first', height('\n' + 'x'.repeat(room * 9)), 10 * line);
check('words', height(('x'.repeat(room - 1) + ' ').repeat(12)), 12 * line);
check('a million units', height('x'.repeat(1000000)), Math.ceil(1000000 / room) * line);
console.log('END');
</script>
HTML

# The page takes well under a second; the limit leaves room for a busy machine.
begun=$(date +%s)
timeout 60 "$browser" --run --settle-ms=200 "$work/test.html" > "$work/out.txt" 2>&1
took=$(($(date +%s) - begun))
cat "$work/out.txt"
echo "took $took s"
right=$(grep -c 'ok ' "$work/out.txt")
if grep -q 'NG' "$work/out.txt" || ! grep -q 'END' "$work/out.txt" || [ "$right" -ne 6 ] || [ "$took" -gt 8 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
