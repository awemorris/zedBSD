#!/bin/sh
# Checks that align-self start, end, self-start and self-end follow the writing mode in a wrap-reverse flex container, and flex-start and flex-end its lines.
# Last line: browser-flex-wrap-reverse-start-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-wrap-reverse-start-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-flex-wrap-reverse-start-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-flex-wrap-reverse-start}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; font: 14px/20px monospace; } .c { display: flex; width: 100px; height: 100px; } .c > div { width: 10px; height: 10px; }</style>
<script>
const words = ['start', 'end', 'flex-start', 'flex-end', 'self-start', 'self-end', 'center'];
for (const mode of ['horizontal-tb', 'vertical-rl', 'sideways-lr']) for (const flow of ['row wrap', 'row wrap-reverse', 'column wrap-reverse'])
	document.write(`<div class="c" style="writing-mode: ${mode}; flex-flow: ${flow}">` + words.map(a => `<div style="align-self: ${a}"></div>`).join('') + '</div>');
for (const c of document.querySelectorAll('.c')) {
	const o = c.getBoundingClientRect(), row = c.style.flexDirection === 'row', across = (c.style.writingMode === 'horizontal-tb') === row;
	console.log('CHK', c.style.writingMode, c.style.flexFlow, [...c.children].map(e => e.getBoundingClientRect()).map(e => across ? e.top - o.top : e.left - o.left).join(' '));
}
</script>
HTML
cat > "$work/want" <<'WANT'
CHK horizontal-tb wrap 0 90 0 90 0 90 45
CHK horizontal-tb wrap-reverse 0 90 90 0 0 90 45
CHK horizontal-tb column wrap-reverse 0 90 90 0 0 90 45
CHK vertical-rl wrap 90 0 90 0 90 0 45
CHK vertical-rl wrap-reverse 90 0 0 90 90 0 45
CHK vertical-rl column wrap-reverse 0 90 90 0 0 90 45
CHK sideways-lr wrap 0 90 0 90 0 90 45
CHK sideways-lr wrap-reverse 0 90 90 0 0 90 45
CHK sideways-lr column wrap-reverse 90 0 0 90 90 0 45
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
