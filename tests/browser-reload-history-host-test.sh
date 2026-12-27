#!/bin/sh
# Checks what a document loaded again keeps of its session history: history.state, the Navigation API's state and key of
# each entry, the number of entries, and a step among them that loads nothing; and what a step gone back to keeps when no
# page of it was kept.  The values expected are what HTML says and Chromium does.  Last line: browser-reload-history-host-test: PASS or FAIL.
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

# A page 6000px high that goes to the next of its kind.  The first of them says how it was reached, its state, and where
# it is at its load and a while after it.  Five pages on, it is no longer kept for Back.
cat > "$work/far.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>far</title>
<style>body { margin: 0; height: 6000px }</style>
<script>
var here = Number(location.search.slice(1) || '0');
if (here === 0) {
	var type = navigation.activation.navigationType;
	if (type === 'push' || type === 'replace') type = 'new';
	console.log('read ' + performance.getEntriesByType('navigation')[0].type + ' ' + type + ' ' + (history.state === null ? 'null' : history.state.p));
	addEventListener('load', function () {
		console.log('load ' + scrollY);
		setTimeout(function () { console.log('later ' + scrollY); }, 50);
	});
}
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	if (e.key === 'a') history.replaceState({ p: 'first' }, '');
	if (e.key === 's') scrollTo(0, 700);
	if (e.key === 'n') location.href = '?' + (here + 1);
	if (e.key === 'b') history.back();
});
</script>
EOF_PAGE

# Gives a page keys, one after the other, and compares what it says with the lines expected.
failed=0
check() {
	for threads in '' --threads; do
		timeout 60 "$browser" --run $threads --follow=9 --settle-ms=400 --width=480 --height=360 --key="$3" "$work/$2" > "$work/$1$threads.out" 2>&1 ||
			{ echo "FAIL $1 $threads (exit)"; failed=1; }
		printf '%s\n' "$4" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$threads.out"; then echo "PASS $1 $threads"; else echo "FAIL $1 $threads"; failed=1; fi
	done
}
first='1 script null length 1 index 0 nav undefined new key none'
kept='1 true 1000 true v length 1 index 0 nav nav reload key true'
check reload page.html a,r,z "$first,2 script $kept"
check key page.html a,ctrl+r,z "$first,2 script $kept"
check entries page.html p,q,r,z,b,z,b,z,f,z "$first,2 script two length 3 index 2 nav undefined reload key true,2 popstate one length 3 index 1 nav undefined reload key true,2 popstate null length 3 index 0 nav undefined reload key true,2 popstate one length 3 index 1 nav undefined reload key true"
check back_reload page.html p,q,b,z,r,z,f,z "$first,1 popstate one length 3 index 1 nav undefined new key true,2 script one length 3 index 1 nav undefined reload key true,2 popstate two length 3 index 2 nav undefined reload key true"
check stateless page.html r,z "$first,2 script null length 1 index 0 nav undefined reload key none"
check same_url page.html a,h,z "$first,2 script null length 1 index 0 nav undefined new key none"
visit='read navigate new null,load 0,later 0'
check far far.html a,n,n,n,n,n,b,b,b,b,b,z "$visit,read back_forward traverse first,load 0,later 0"
check far_scroll far.html a,s,n,n,n,n,n,b,b,b,b,b,z "$visit,read back_forward traverse first,load 700,later 700"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
