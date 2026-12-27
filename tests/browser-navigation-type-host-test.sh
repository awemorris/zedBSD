#!/bin/sh
# Checks the type of a document's navigation entry (performance.getEntriesByType('navigation')): a reload by the user
# or by a script, one the document asks for before it is shown, and a refresh of the location itself are "reload"; a
# script's assignment of the same URL is "navigate"; a step in the history that loads its document again is
# "back_forward".  A frame's document says the same.  The types expected are what Chromium gives.
# Last line: browser-navigation-type-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-navigation-type-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-navigation-type}
name=browser-navigation-type-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A page that says how it was reached and loads itself again as the letters ask.
cat > "$work/page.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>type</title>
<script>
console.log(performance.getEntriesByType('navigation')[0].type + ' ' + performance.navigation.type);
if (location.search === '?self' && !sessionStorage.getItem('once')) {
	sessionStorage.setItem('once', '1');
	location.reload();
}
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	if (e.key === 'r') location.reload();
	if (e.key === 'g') history.go(0);
	if (e.key === 'h') location.href = location.href;
	if (e.key === 'm') {
		var meta = document.createElement('meta');
		meta.httpEquiv = 'refresh';
		meta.content = '0';
		document.head.appendChild(meta);
	}
});
</script>
EOF_PAGE

# A page whose frame says the same, and is loaded again, sent to another document and back by the letters.
cat > "$work/frames.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>type</title>
<script>
addEventListener('message', function (e) { console.log(e.data); });
addEventListener('keydown', function (e) {
	if (e.key === 'r') frames[0].postMessage('reload', '*');
	if (e.key === 'n') frames[0].postMessage('next', '*');
	if (e.key === 'b') history.back();
});
</script>
<iframe src="frame.html"></iframe>
EOF_PAGE
cat > "$work/frame.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>frame</title>
<script>
parent.postMessage((location.search + ' ' + performance.getEntriesByType('navigation')[0].type).trim(), '*');
addEventListener('message', function (e) {
	if (e.data === 'reload') location.reload();
	if (e.data === 'next') location.href = '?next';
});
</script>
EOF_PAGE

# Gives a page keys, one after the other, and compares what it says with the lines expected.
failed=0
check() {
	timeout 60 "$browser" --run --threads --follow=9 --settle-ms=400 --width=480 --height=360 --key="$3" "$work/$2" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$4" | tr ',' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
check script page.html r,z 'navigate 0,reload 1'
check go page.html g,z 'navigate 0,reload 1'
check key page.html ctrl+r,z 'navigate 0,reload 1'
check refresh page.html m,z 'navigate 0,reload 1'
check self 'page.html?self' z,z 'navigate 0,reload 1'
check same_url page.html r,h,z 'navigate 0,reload 1,navigate 0'
check frame frames.html z,r,z,n,z,b,z,z 'navigate,reload,?next navigate,back_forward'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
