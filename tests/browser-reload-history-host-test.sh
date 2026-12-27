#!/bin/sh
# Checks what a document loaded again keeps of its session history: history.state, the Navigation API's state and key of
# each entry, the number of entries, and a step among them that loads nothing.  The values expected are what HTML says
# and Chromium does.  Last line: browser-reload-history-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-reload-history-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-reload-history}
name=browser-reload-history-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A page that says, as it is read and at each popstate, which load of it this is, its state, its entries and whether the
# current one keeps the key it had when a letter last changed it.  A navigation entry not reached by a reload or a step
# of the history is said as "new".
cat > "$work/page.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>history</title>
<script>
var n = Number(sessionStorage.getItem('n') || '0') + 1;
sessionStorage.setItem('n', n);
function show(v) {
	if (v === null || v === undefined) return String(v);
	if (v.d === undefined) return String(v.p);
	return v.a + ' ' + (v.d instanceof Date) + ' ' + v.d.getTime() + ' ' + (v.m instanceof Map) + ' ' + v.m.get('k');
}
function remember() {
	sessionStorage.setItem('key' + navigation.currentEntry.index, navigation.currentEntry.key);
}
function say(what) {
	var c = navigation.currentEntry, type = navigation.activation.navigationType;
	var kept = sessionStorage.getItem('key' + c.index);
	if (type === 'push' || type === 'replace') type = 'new';
	console.log(n + ' ' + what + ' ' + show(history.state) + ' length ' + history.length + ' index ' + c.index +
	    ' nav ' + show(c.getState()) + ' ' + type + ' key ' + (kept === null ? 'none' : String(kept === c.key)));
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	if (e.key === 'a') {
		history.replaceState({ a: 1, d: new Date(1000), m: new Map([['k', 'v']]) }, '');
		navigation.updateCurrentEntry({ state: { p: 'nav' } });
		remember();
	}
	if (e.key === 'r') location.reload();
	if (e.key === 'p') { remember(); history.pushState({ p: 'one' }, '', '?one'); remember(); }
	if (e.key === 'q') { history.pushState({ p: 'two' }, '', '?two'); remember(); }
	if (e.key === 'b') history.back();
	if (e.key === 'f') history.forward();
	if (e.key === 'h') { sessionStorage.removeItem('key0'); location.href = location.href; }
});
</script>
EOF_PAGE

# Gives a page keys, one after the other, and compares what it says with the lines expected.
failed=0
check() {
	for threads in '' --threads; do
		timeout 60 "$browser" --run $threads --follow=9 --settle-ms=400 --width=480 --height=360 --key="$2" "$work/page.html" > "$work/$1$threads.out" 2>&1 ||
			{ echo "FAIL $1 $threads (exit)"; failed=1; }
		printf '%s\n' "$3" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$threads.out"; then echo "PASS $1 $threads"; else echo "FAIL $1 $threads"; failed=1; fi
	done
}
first='1 script null length 1 index 0 nav undefined new key none'
kept='1 true 1000 true v length 1 index 0 nav nav reload key true'
check reload a,r,z "$first,2 script $kept"
check key a,ctrl+r,z "$first,2 script $kept"
check entries p,q,r,z,b,z,b,z,f,z "$first,2 script two length 3 index 2 nav undefined reload key true,2 popstate one length 3 index 1 nav undefined reload key true,2 popstate null length 3 index 0 nav undefined reload key true,2 popstate one length 3 index 1 nav undefined reload key true"
check back_reload p,q,b,z,r,z,f,z "$first,1 popstate one length 3 index 1 nav undefined new key true,2 script one length 3 index 1 nav undefined reload key true,2 popstate two length 3 index 2 nav undefined reload key true"
check stateless r,z "$first,2 script null length 1 index 0 nav undefined reload key none"
check same_url a,h,z "$first,2 script null length 1 index 0 nav undefined new key none"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
