#!/bin/sh
# Checks font-size: smaller and larger, and the small, sub and sup elements:
# each is one step of 1.2 from the size of the parent.
# Last line: browser-relative-font-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-relative-font-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-relative-font-size}
name=browser-relative-font-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<div style="font-size:16px"><small>a</small><sub>a</sub><sup>a</sup><b style="font-size:smaller">a</b><b style="font-size:larger">a</b></div>
<div style="font-size:14px"><small>a</small><small><small>a</small></small></div>
<script>
const got = [...document.querySelectorAll("div *")].map(e => parseFloat(getComputedStyle(e).fontSize).toFixed(2)).join(" ");
console.log("SIZES " + got);
</script>
HTML

# The sizes, to two places.
timeout 30 "$browser" --run --settle-ms=300 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
want="SIZES 13.33 13.33 13.33 13.33 19.20 11.67 11.67 9.72"
if grep -qF "$want" "$work/log"; then
	echo "$name: PASS"
	exit 0
fi
grep SIZES "$work/log"
echo "$name: FAIL"
exit 1
