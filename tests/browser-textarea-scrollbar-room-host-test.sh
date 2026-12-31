#!/bin/sh
# Checks the room a textarea keeps for its scroll bar beside its columns: none without a bar, less for a thin one.
# Last line: browser-textarea-scrollbar-room-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-scrollbar-room-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-textarea-scrollbar-room-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-textarea-scrollbar-room}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><textarea></textarea><textarea style="scrollbar-width: none"></textarea><textarea style="scrollbar-width: thin"></textarea><textarea style="overflow: hidden"></textarea>
<script>const t = document.querySelectorAll('textarea'); console.log('CHK', ...Array.from(t, e => e.offsetWidth - t[3].offsetWidth));</script>
HTML
cat > "$work/want" <<'WANT'
CHK 15 0 10 0
WANT
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep -o 'CHK .*' "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
