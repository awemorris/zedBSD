#!/bin/sh
# Links tests/browser-js-registry-room-host-test.c, which has the source of
# FinalizationRegistry (js/builtin_weakref.c) in it, against the other objects
# of the Linux host libbrowser and runs a script with it: the room of a
# registry becomes smaller once most of its records were taken away or called,
# and the records that are left, and those added after that, are found by their
# tokens and called once each.  The script runs again with the collector
# moving every cell and freeing at once, and without the just-in-time
# compilers.
# Last line: browser-js-registry-room-host-test: PASS or FAIL.
#   sh tests/browser-js-registry-room-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
work=${1:-${TMPDIR:-build/tmp}/browser-js-registry-room}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
sanitize=${MIKUSCAPE_LINUX_SANITIZE:+-fsanitize=$MIKUSCAPE_LINUX_SANITIZE}
name=browser-js-registry-room-host-test
mkdir -p "$work"
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

# The objects and libraries of the library's own link, but for the object whose source the test has.
link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n \
    -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
    grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*/js/builtin_weakref.o) ;;
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $sanitize $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    tests/browser-js-registry-room-host-test.c $objects $libraries -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

cat > "$work/room.js" <<'JS'
var PLACES = 0, MEMORY = 1, TOLD = 2, MANY = 4096, FIRST = 8, registries = [], bytes;
function check(what, ok, detail) { if (!ok) print('FAIL ' + what + (detail === undefined ? '' : ': ' + detail)); }
function same(what, got, want) { check(what, got === want, 'got ' + String(got) + ', want ' + String(want)); }
function settle() { gcclearkept(); gc(); }

// Calls f once in a job of its own, after the calls that wait now.
function later(f) {
	var registry = new FinalizationRegistry(function () { f(); });
	registries.push(registry);
	(function () { registry.register({}, 0); })();
	settle();
}

// The room fits the number of records, and is what the allocator and the heap know of; the allocator may round each of
// the three arrays up to a page.
function fits(what, registry, records) {
	var places = registryroom(registry, PLACES), memory = registryroom(registry, MEMORY);
	check(what + ': there is a place for each', places >= records, places);
	check(what + ': there are not many more', places <= Math.max(FIRST, records * 4), places + ' for ' + records);
	check(what + ': the memory', memory >= places * bytes && memory < places * bytes + 3 * 4096, memory + ' for ' + places);
	same(what + ': what the heap was told', registryroom(registry, TOLD), places * bytes);
}

// Registers n new targets with a token of their own each, held as name and a number; gives the targets and the tokens.
function fill(registry, name, n) {
	var list = [], k;
	for (k = 0; k < n; k++) { list.push({ target: { k: k }, token: { k: k } }); registry.register(list[k].target, name + k, list[k].token); }
	return list;
}

// The calls that came, in any order, are these.
function called(what, calls, want) {
	same(what, calls.slice().sort().join(), want.slice().sort().join());
}

// Most of the records are taken away.
function taken() {
	var calls = [], want = [], registry = new FinalizationRegistry(function (value) { calls.push(value); });
	var list = fill(registry, 'a', MANY), more, k, wrong = 0;
	registries = [registry];
	same('the places of many', registryroom(registry, PLACES), MANY);
	bytes = registryroom(registry, TOLD) / MANY;
	fits('many', registry, MANY);
	for (k = 0; k < MANY; k++) if (k % 64 && !registry.unregister(list[k].token)) wrong++;
	same('every one was there', wrong, 0);
	fits('taken away', registry, MANY / 64);

	// Those that went are gone, and the others are where they are looked for.
	for (k = 0; k < MANY; k++) if (k % 64 && registry.unregister(list[k].token)) wrong++;
	same('and is there no more', wrong, 0);
	for (k = 0; k < MANY; k += 128) if (!registry.unregister(list[k].token)) wrong++;
	same('those that were left', wrong, 0);
	for (k = 64; k < MANY; k += 128) want.push('a' + k);

	// The registry grows again, and becomes smaller again.
	more = fill(registry, 'b', 1000);
	fits('grown again', registry, want.length + 1000);
	for (k = 0; k < 1000; k++) if (k % 100) { if (!registry.unregister(more[k].token)) wrong++; } else want.push('b' + k);
	same('those that were added', wrong, 0);
	fits('taken away again', registry, want.length);

	// Those left are called when they die, and nothing else is.
	list = more = null;
	settle();
	later(function () {
		called('the calls of those left', calls, want);
		fits('nothing left', registry, 0);
		same('the places of none', registryroom(registry, PLACES), FIRST);
		later(calledMost);
	});
}

// Most of the records are called.
function calledMost() {
	var calls = [], want = [], registry = new FinalizationRegistry(function (value) { calls.push(value); });
	var kept = fill(registry, 'kept', 50), k;
	registries = [registry];
	fill(registry, 'gone', MANY - 50);
	for (k = 0; k < MANY - 50; k++) want.push('gone' + k);
	same('the places before the calls', registryroom(registry, PLACES), MANY);
	settle();
	later(function () {
		var more, wrong = 0;
		called('the calls of most', calls, want);
		fits('called', registry, 50);

		// The records that are left are found, and so are new ones.
		more = fill(registry, 'new', 100);
		for (k = 0; k < 50; k += 2) if (!registry.unregister(kept[k].token) || registry.unregister(kept[k].token)) wrong++;
		for (k = 0; k < 100; k += 2) if (!registry.unregister(more[k].token) || registry.unregister(more[k].token)) wrong++;
		same('the tokens after the calls', wrong, 0);
		calls = []; want = [];
		for (k = 1; k < 50; k += 2) want.push('kept' + k);
		for (k = 1; k < 100; k += 2) want.push('new' + k);
		kept = more = null;
		settle();
		later(function () {
			called('the calls of the rest', calls, want);
			fits('all called', registry, 0);
			print('done');
		});
	});
}

taken();
JS

# Runs the script in a form, with the environment given: it must print no FAIL, end with "done" and exit 0.
status=0
run() {
	what=$1
	shift
	output=$(env "$@" timeout 300 "$work/test" "$work/room.js" 2>&1)
	code=$?
	if [ "$code" -eq 0 ] && ! printf '%s\n' "$output" | grep -q 'FAIL' && printf '%s\n' "$output" | grep -qx 'done'; then
		echo "PASS $what"
	else
		printf '%s\n' "$output" | cut -c1-300 | head -n 30
		echo "FAIL $what (exit $code)"
		status=1
	fi
}
run plain BROWSER_JIT=1
run moving VM_GC_MOVE=64 VM_GC_BODIES=1
run interpreter BROWSER_JIT=0

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit $status
