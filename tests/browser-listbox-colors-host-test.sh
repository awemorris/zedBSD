#!/bin/sh
# Checks the colors of a list box without the focus (the values are those of
# Chromium 156): its chosen row's ground and text, and the text of a row that
# cannot be chosen.
# Last line: browser-listbox-colors-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-listbox-colors-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-listbox-colors-host-test
work=${1:-$root/build/tmp/browser-listbox-colors}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!doctype html><body style="margin:0"><select size=2 style="border:0;padding:0;font:40px sans-serif"><option selected>HHH<option disabled>HHH</select>
HTML
timeout 60 "$browser" --render --settle-ms=100 --width=200 --height=120 --output="$work/page.ppm" "$work/page.html" > "$work/page.log" 2>&1

# The two commonest colors of each row: its ground and its text.
got=$(/usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import collections, sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
rows = []
for top in (5, 52):
    seen = collections.Counter(data[(y * 200 + x) * 3:][:3].hex() for y in range(top, top + 35) for x in range(70))
    rows += [color for color, count in seen.most_common(2)]
print(' '.join(rows))
PY
)
want='cecece 101010 ffffff 808080'
if [ "$got" = "$want" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "got $got, not $want"
echo "$name: FAIL"
exit 1
