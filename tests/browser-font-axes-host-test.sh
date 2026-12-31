#!/bin/sh
# Checks the axes of variable fonts: the width, the optical size and the settings
# a style and an @font-face rule give them, the choice of a face by its width,
# and the feature variations of a font.  tests/browser-font-axes/page.html has
# its own font (in its data: URLs), whose advances tell the instance, and prints
# a line a case, which are compared with page.want (the answers of a desktop
# browser), with the styles computed on the main thread and on others.
# A line of page.known is one of the page.want lines that the browser is known
# not to give yet: it is only reported, and fails once it matches.
# Last line: browser-font-axes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-axes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-axes}
name=browser-font-axes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/compare.py" <<'PY'
import os, sys

want_path, known_path, got_path = sys.argv[1:4]

with open(want_path, encoding='utf-8') as f:
    want = f.read().splitlines()
with open(got_path, encoding='utf-8', errors='replace') as f:
    got = f.read().splitlines()
known = []
if os.path.exists(known_path):
    with open(known_path, encoding='utf-8') as f:
        known = f.read().splitlines()

wrong = []
noted = []
for i in range(max(len(got), len(want))):
    have = got[i] if i < len(got) else None
    need = want[i] if i < len(want) else None
    if have != need and need in known:
        noted.append('line %d: known: got %r' % (i + 1, have))
    elif have != need:
        wrong.append('line %d: got %r want %r' % (i + 1, have, need))
    elif need in known:
        wrong.append('line %d: a known line matches now; take it out of page.known' % (i + 1))
print(''.join('    ' + line + '\n' for line in noted + wrong[:20]), end='')
print('%d wrong of %d' % (len(wrong), len(want)))
sys.exit(1 if wrong else 0)
PY

failed=0
for mode in sync threads; do
	extra=
	[ "$mode" = threads ] && extra=--threads
	timeout 90 "$browser" --run --settle-ms=4000 $extra "file://$root/tests/browser-font-axes/page.html" > "$work/$mode.out" 2>/dev/null
	if /usr/bin/python3 -I "$work/compare.py" "$root/tests/browser-font-axes/page.want" "$root/tests/browser-font-axes/page.known" "$work/$mode.out" > "$work/$mode.diff"; then
		echo "ok: $mode"
	else
		failed=1
		echo "FAIL: $mode"
	fi
	cat "$work/$mode.diff"
done

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
