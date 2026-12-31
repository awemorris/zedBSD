#!/bin/sh
# Checks that a page whose listeners start a navigation every time one is aborted or cancelled comes to an end, and goes
# on working: navigate() returns, rejecting with AbortError and throwing nothing, the navigation the page asked for is
# carried out, and a later one works as before (also when the listener throws).  A listener that navigates from inside
# the navigate event, or one that cancels what it started, ends at the stack's limit.
# Last line: browser-navigation-abort-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-navigation-abort-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-navigation-abort}
name=browser-navigation-abort-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The query says what the listeners do: "error" navigates from navigateerror, "throw" does that and throws, "signal" does
# it from the abort of the event's signal too, "cancel" also cancels every navigate event, "nested" navigates from the
# navigate event itself.
cat > "$work/page.html" <<'EOF_PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>abort</title>
<script>
var mode = location.search.slice(1), count = 0, thrown = 0, names = {}, stop = false;
function again() {
	var r;
	if (stop) return;
	count++;
	try {
		r = navigation.navigate('#again' + count);
		r.committed.catch(function (e) { names[e.name] = true; });
		r.finished.catch(function () {});
	} catch (e) { thrown++; names['threw ' + e.name] = true; }
	if (mode === 'throw') throw new Error('from the listener');
}
function say(what, r) {
	r.committed.then(function () { console.log(what + ' committed'); }, function (e) { console.log(what + ' committed ' + e.name); });
	r.finished.then(function () { console.log(what + ' finished'); }, function (e) { console.log(what + ' finished ' + e.name); });
}
function bounded() { return count > 1 && count <= 64 ? 'bounded' : String(count); }
// Two navigations, the second of which aborts the first.
function pair(first, second) {
	var r;
	count = 0;
	navigation.navigate(first).finished.catch(function () {});
	r = navigation.navigate(second);
	console.log('returned ' + bounded());
	say(second, r);
}
if (mode === 'nested') {
	navigation.addEventListener('navigate', again);
} else {
	navigation.addEventListener('navigateerror', again);
	if (mode === 'signal') navigation.addEventListener('navigate', function (e) { e.signal.addEventListener('abort', again); });
	if (mode === 'cancel') navigation.addEventListener('navigate', function (e) { if (!stop) e.preventDefault(); });
}
setTimeout(function () {
	if (mode === 'nested' || mode === 'cancel') {
		try { navigation.navigate('#a').finished.catch(function () {}); } catch (e) { console.log('threw ' + e.name); }
		console.log('returned ' + (names['threw RangeError'] ? 'at the stack limit' : String(count)));
		setTimeout(function () {
			stop = true;
			say('#c', navigation.navigate('#c'));
		}, 50);
		return;
	}
	pair('#a', '#b');
	setTimeout(function () {
		pair('#c', '#d');
		setTimeout(function () {
			console.log('thrown ' + thrown + ' ' + Object.keys(names).join());
			say('#e', navigation.navigate('#e'));
		}, 50);
	}, 50);
}, 0);
</script>
EOF_PAGE

# Runs the page with a query and compares the lines it writes (but the reports of errors its listeners throw) with those
# expected.
failed=0
check() {
	for mode in --async --threads; do
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=600 --width=480 --height=360 "file://$work/page.html?$1" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		grep -E '^(returned|thrown|threw|#)' "$work/$1$mode.out" > "$work/$1$mode.lines"
		printf '%s\n' "$2" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.lines"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
pairs='returned bounded,#b committed,#b finished,returned bounded,#d committed,#d finished,thrown 0 AbortError,#e committed,#e finished'
check error "$pairs"
check throw "$pairs"
check signal "$pairs"
recursion='returned at the stack limit,#c committed,#c finished'
check cancel "$recursion"
check nested "$recursion"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
