#!/bin/sh
# Checks UIEvent.view: the events of the user's pointer, keys and focus (and
# element.click()) have the window of the target's document, in the page and
# in an iframe; a click in a template's contents, which have no window, and an
# event a script makes without one have null.
# Last line: browser-event-view-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-view-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-event-view-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-event-view.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>view</title>
<style>body { margin: 0; } input { position: absolute; left: 0; top: 0; width: 200px; height: 40px; }
iframe { position: absolute; left: 0; top: 100px; width: 200px; height: 100px; border: 0; }</style>
<body><input id="field"><iframe id="frame"></iframe>
<script>
var TYPES = ['pointerdown', 'mousedown', 'focus', 'pointerup', 'mouseup', 'click', 'mousemove', 'wheel', 'keydown', 'keyup'], seen = {};
function watch(name, view) {
	TYPES.forEach(function (type) {
		view.document.addEventListener(type, function (event) {
			var key = name + '-' + type;
			if (seen[key]) return;
			seen[key] = 1;
			console.log((event.view === view ? 'PASS ' : 'FAIL ') + key);
		}, true);
	});
}
function made(label, got, want) { console.log((got === want ? 'PASS ' : 'FAIL ') + label); }
var frame = document.getElementById('frame'), template = document.createElement('template'), button = document.createElement('button');
watch('page', window);
frame.contentDocument.body.innerHTML = '<p style="height:80px">text</p>';
watch('frame', frame.contentWindow);
made('script-mouse', new MouseEvent('click').view, null);
made('script-mouse-given', new MouseEvent('click', { view: window }).view, window);
made('script-key', new KeyboardEvent('keydown').view, null);
template.content.appendChild(button);
button.addEventListener('click', function (event) { made('template-click', event.view, null); });
button.click();
</script></body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 --click=20,20 --key=a "--steps=move:30,20;wheel:30,20,10;move:20,150;click:20,150;wheel:20,150,10" \
	"$work/test.html" > "$work/out.txt" 2>&1
grep '^FAIL' "$work/out.txt"
failed=$(grep -c '^FAIL' "$work/out.txt")
passed=$(grep -c '^PASS' "$work/out.txt")
echo "passed $passed"
if [ "$failed" -eq 0 ] && [ "$passed" -eq 21 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
