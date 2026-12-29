#!/bin/sh
# Checks that a video keeps its picture's shape in a box of another one
# (object-fit is contain by default), and that a page's object-fit wins.
# Last line: browser-video-fit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-video-fit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-video-fit}
name=browser-video-fit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><style>.f{object-fit:fill}</style><video id="a"></video><video id="b" class="f"></video><img id="c">
<script>
for (var e of [a, b, c]) console.log('RES ' + e.id + ' ' + getComputedStyle(e).objectFit);
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" > "$work/out.txt" 2>&1
printf 'RES a contain\nRES b fill\nRES c fill\n' > "$work/want.txt"
if grep '^RES ' "$work/out.txt" | diff - "$work/want.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
