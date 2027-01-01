#!/bin/sh
# Checks that a frame whose glyphs need a larger atlas than there is memory for
# still draws the glyphs the smaller one holds.
# Last line: browser-atlas-memory-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-atlas-memory-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-atlas-memory-host-test
work=${1:-$root/build/tmp/browser-atlas-memory}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The library that refuses the larger atlas.
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -shared -fPIC -o "$work/refuse.so" tests/browser-atlas-memory-host-test.c -ldl || { echo "$name: FAIL (compile)"; exit 1; }

# The first line of text takes little room; the many large sizes after it fill the atlas.
/usr/bin/python3 -I - > "$work/page.html" <<'PY'
print('<!doctype html><body style="margin:0;background:#fff;color:#000"><div style="font:40px sans-serif">HHHHHHHHHH</div>')
for size in range(60, 180):
    print('<div style="position:absolute;left:0;top:100px;font:%dpx sans-serif">ABCDEFGHKLMN</div>' % size)
PY

# draw NAME [VARIABLE=VALUE]: draws the page with the GPU, and counts the dark pixels of its first line.
draw() {
	out=$1
	shift
	env "$@" timeout 120 "$browser" --render-gpu --settle-ms=200 --width=800 --height=400 --output="$work/$out.ppm" "$work/page.html" > "$work/$out.log" 2>&1
	/usr/bin/python3 -I - "$work/$out.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
print(sum(1 for i in range(0, 800 * 50 * 3, 3) if data[i] < 64))
PY
}
plain=$(draw plain A=1)
short=$(draw short LD_PRELOAD="$work/refuse.so")
echo "dark pixels of the first line: $plain with the memory, $short without"
grep -q '^refused ' "$work/short.log" || { echo "$name: FAIL (the larger atlas was not asked for)"; exit 1; }
if [ "${plain:-0}" -gt 500 ] && [ "$plain" = "$short" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
