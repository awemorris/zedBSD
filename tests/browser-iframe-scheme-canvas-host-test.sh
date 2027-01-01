#!/bin/sh
# Checks the ground an iframe shows its document on (the values are those of
# Chromium 156): the page shows through, but where the document is used in
# another color scheme than the iframe it has its own scheme's canvas under it,
# and under a background that is not opaque; the blank document an iframe
# begins with never has.
# Last line: browser-iframe-scheme-canvas-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-scheme-canvas-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-scheme-canvas-host-test
work=${1:-$root/build/tmp/browser-iframe-scheme-canvas}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
style='<style>iframe{border:0;width:100px;height:60px;display:block}</style>'

cat > "$work/light.html" <<HTML
<!doctype html><meta name=color-scheme content=light><body style="margin:0;background:#8f8">$style
<iframe srcdoc="<!doctype html><meta name=color-scheme content=dark><p>dark"></iframe>
<iframe srcdoc="<!doctype html><p>light"></iframe>
<iframe style="color-scheme:dark" srcdoc="<!doctype html><p>none"></iframe>
<iframe src="data:text/html,<meta name=color-scheme content=dark><p>data"></iframe>
HTML
cat > "$work/dark.html" <<HTML
<!doctype html><html style="color-scheme:dark"><body style="margin:0;background:#484">$style
<iframe></iframe>
<iframe src="about:blank"></iframe>
<iframe srcdoc="<p>none"></iframe>
<iframe srcdoc="<body style='background:rgba(255,0,0,.5)'><p>half"></iframe>
<iframe srcdoc="<body style='background:linear-gradient(transparent,transparent)'><p>img"></iframe>
<iframe style="color-scheme:light" srcdoc="<body style='background:linear-gradient(transparent,transparent)'><p>img"></iframe>
<iframe style="color-scheme:light" srcdoc="<body style='background:rgba(255,0,0,.5)'><p>half"></iframe>
HTML
failed=0

# check NAME COUNT EXPECTED [OPTION...]: the colors at the right of each of the page's rows of 60 pixels.
check() {
	page=$1
	count=$2
	want=$3
	shift 3
	timeout 60 "$browser" --render "$@" --settle-ms=300 --width=300 --height=500 --output="$work/$page.ppm" "$work/$page.html" > "$work/$page.log" 2>&1
	got=$(/usr/bin/python3 -I - "$work/$page.ppm" "$count" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
print(' '.join(data[at:at + 3].hex() for at in (((60 * row + 50) * 300 + 80) * 3 for row in range(int(sys.argv[2])))))
PY
	)
	if [ "$got" = "$want" ]; then
		echo "PASS $page $*"
	else
		echo "FAIL $page $*: $got, not $want"
		failed=1
	fi
}
for threads in '' --threads; do
	check light 4 '121212 88ff88 ffffff 121212' $threads
	check dark 7 '448844 448844 ffffff ff7f7f ffffff 448844 a24422' $threads
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
