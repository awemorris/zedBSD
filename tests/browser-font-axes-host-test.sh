#!/bin/sh
# Checks the axes of variable fonts: the width, the optical size and the settings
# a style and an @font-face rule give them, the choice of a face by its width,
# and the feature variations of a font.  tests/browser-font-axes/page.html has
# its own font (in its data: URLs), whose advances tell the instance, and prints
# a line a case, which are compared with page.want (the answers of a desktop
# browser), with the styles computed on the main thread and on others.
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

failed=0
for mode in sync threads; do
	extra=
	[ "$mode" = threads ] && extra=--threads
	timeout 90 "$browser" --run --settle-ms=4000 $extra "file://$root/tests/browser-font-axes/page.html" > "$work/$mode.out" 2>/dev/null
	if diff "$work/$mode.out" "$root/tests/browser-font-axes/page.want" > "$work/$mode.diff"; then
		echo "ok: $mode"
	else
		failed=1
		echo "FAIL: $mode ($(grep -c '^>' "$work/$mode.diff") lines differ)"
		head -20 "$work/$mode.diff"
	fi
done

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
