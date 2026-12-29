#!/bin/sh
# Checks that extreme letter-spacing, word-spacing, font-size, width and long
# unbreakable runs in div, button and inline-block elements lay out and render
# without signed integer overflow or sanitizer runtime errors.
# Skips if no sanitizer-instrumented browser binary is available.
# Last line: browser-layout-huge-spacing-host-test: PASS, skip, or FAIL.
#   ASAN_BROWSER=path/to/asan-browser sh tests/browser-layout-huge-spacing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-layout-huge-spacing}
name=browser-layout-huge-spacing-host-test

browser=""
if [ -n "${ASAN_BROWSER:-}" ] && [ -x "$ASAN_BROWSER" ]; then
	browser=$ASAN_BROWSER
elif [ -n "${BROWSER:-}" ] && [ -x "$BROWSER" ] && ldd "$BROWSER" 2>/dev/null | grep -Eq 'lib(a|ub)san'; then
	browser=$BROWSER
elif [ -x "$root/build/browser-linux-asan/bin/browser" ]; then
	browser=$root/build/browser-linux-asan/bin/browser
elif [ -x "$root/build/browser-linux-asan-gcc/bin/browser" ]; then
	browser=$root/build/browser-linux-asan-gcc/bin/browser
fi

if [ -z "$browser" ]; then
	echo "$name: skip"
	exit 0
fi

mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; font: 16px/20px monospace; }
.ls-pos { letter-spacing: 1e9px; }
.ls-neg { letter-spacing: -1e9px; }
.ws-pos { word-spacing: 1e9px; }
.ws-neg { word-spacing: -1e9px; }
.both { letter-spacing: 1e9px; word-spacing: -1e9px; }
.both-neg { letter-spacing: -1e9px; word-spacing: -1e9px; }
.big-font { font-size: 1e6px; }
.big-width { width: 1e9px; }
.ib { display: inline-block; }
</style>
<div class="ls-pos">abcdef ghijkl</div>
<div class="ls-neg">abcdef ghijkl</div>
<div class="ws-pos">a b c d e</div>
<div class="ws-neg">a b c d e</div>
<div class="both">a b c d e</div>
<div class="both-neg">a b c d e</div>
<div class="both" style="white-space:pre">a	b c	d</div>
<div class="big-font">ab cd</div>
<div class="ls-pos" style="text-decoration:underline">abc&shy;def</div>
<div class="ls-pos" dir="rtl">אבג דהו abc</div>
<div class="ls-pos" style="writing-mode:vertical-rl">abc def</div>
<button class="ls-pos">btn text</button>
<button class="ws-neg">btn two words</button>
<button class="big-font">big</button>
<button class="big-width ls-pos">wide button</button>
<div><span class="ib ls-pos">inline block</span><span class="ib ws-neg">two words</span><span class="ib big-font">xy</span></div>
<div id="long-div" style="white-space:nowrap;letter-spacing:1e6px"></div>
<button id="long-btn" style="letter-spacing:1e6px"></button>
<script>
const s = 'x'.repeat(10000);
document.getElementById('long-div').textContent = s;
document.getElementById('long-btn').textContent = s;
let ok = true;
for (const el of document.querySelectorAll('div, button, span')) {
	const r = el.getBoundingClientRect();
	if (!Number.isFinite(r.width) || !Number.isFinite(r.height))
		ok = false;
}
console.log('HUGE ' + (ok ? 'ok' : 'bad'));
</script>
HTML

failed=0
for mode in run render; do
	if [ "$mode" = "run" ]; then
		UBSAN_OPTIONS=print_stacktrace=1 ASAN_OPTIONS=detect_leaks=0 timeout 120 "$browser" --run --settle-ms=500 "$work/page.html" > "$work/out-$mode" 2>&1
		rc=$?
	else
		UBSAN_OPTIONS=print_stacktrace=1 ASAN_OPTIONS=detect_leaks=0 timeout 120 "$browser" --render --settle-ms=500 --width=400 --height=300 --output="$work/out.ppm" "$work/page.html" > "$work/out-$mode" 2>&1
		rc=$?
	fi
	if [ "$rc" -ne 0 ]; then
		echo "mode=$mode exited with $rc"
		failed=1
	fi
	if grep -Eq 'runtime error:|AddressSanitizer|UndefinedBehaviorSanitizer' "$work/out-$mode"; then
		echo "sanitizer error in mode=$mode:"
		grep -E 'runtime error:|AddressSanitizer|UndefinedBehaviorSanitizer' "$work/out-$mode" | head -n 20
		failed=1
	fi
	if [ "$mode" = "run" ] && ! grep -q '^HUGE ok$' "$work/out-$mode"; then
		echo "missing HUGE ok in mode=$mode"
		failed=1
	fi
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
