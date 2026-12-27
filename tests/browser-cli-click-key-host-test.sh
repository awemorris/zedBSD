#!/bin/sh
# Verifies that --run's --click is a press and a release only: no wheel turns
# after it, and a page taller than the view stays where it is until the --key
# that follows reaches it.  A --wheel after the click still turns the wheel.
# Last line: browser-cli-click-key-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cli-click-key-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-cli-click-key-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cli-click-key.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style><body>
<div style="height:3000px">text</div>
<script>
['mousedown', 'mouseup', 'click', 'wheel', 'keydown', 'keyup'].forEach(function (type) {
	document.addEventListener(type, function () { console.log('EV ' + type + ' ' + scrollY); });
});
</script></body>
HTML

# Runs the page with the arguments after the first two, and compares the events and the scroll positions with the second.
failed=0
check() {
	label=$1
	want=$2
	shift 2
	timeout 60 "$browser" --run --settle-ms=200 "$@" "$work/test.html" > "$work/$label.out" 2>&1 || failed=1
	got=$(sed -n 's/^EV //p' "$work/$label.out" | tr '\n' ',')
	if [ "$got" != "$want" ]; then
		echo "$label: got $got want $want"
		failed=1
	fi
}

check key "mousedown 0,mouseup 0,click 0,keydown 0,keyup 0," --click=20,20 --key=a
check wheel "mousedown 0,mouseup 0,click 0,wheel 0,keydown 40,keyup 40," --click=20,20 --wheel=20,20,40 --key=a

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
