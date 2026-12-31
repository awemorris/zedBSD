#!/bin/sh
# Checks the navigation history of a frame navigated to about:blank: it has entries, which the frame's initial blank document has not.
# Last line: browser-frame-blank-navigated-entries-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-blank-navigated-entries-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-frame-blank-navigated-entries-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-frame-blank-navigated-entries}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><iframe id="none"></iframe><iframe id="i" srcdoc="one"></iframe>
<script>
onload = () => {
	const say = (name, frame) => {
		const n = frame.contentWindow.navigation;
		console.log('CHK', name, n.entries().length > 0, n.currentEntry ? n.currentEntry.url : null, n.activation ? n.activation.navigationType : null);
	};
	say('initial', none);
	i.onload = () => say('navigated', i);
	i.contentWindow.location = 'about:blank';
};
</script>
HTML
cat > "$work/want" <<'WANT'
CHK initial false null null
CHK navigated true about:blank push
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
