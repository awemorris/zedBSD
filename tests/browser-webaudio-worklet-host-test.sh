#!/bin/sh
# Checks the worklet node of the Web Audio graph (webaudio/worklet.c) with
# webaudio/graph.c, webaudio/bus.c, webaudio/param.c, the delay and the sources, linked
# alone with the engine's threads over POSIX: under ASan and UBSan, and under
# TSan, each with the check of one thread computing while another changes the
# graph.
# Last line: browser-webaudio-worklet-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-worklet-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-worklet-host-test}
name=browser-webaudio-worklet-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
support="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-worklet-host-test.c"
failed=0

# The graph's own allocations go through the test's, which can refuse them.
cat >"$work/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);
#define malloc(size) webaudio_test_malloc(size)
#define calloc(count, size) webaudio_test_calloc((count), (size))
#define realloc(pointer, size) webaudio_test_realloc((pointer), (size))
WRAP

build() {
	sanitize=$1
	dir=$work/$2
	mkdir -p "$dir" || return 1
	for part in graph bus param source oscillator fourier delay worklet; do
		"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
		    -c "$library/webaudio/$part.c" -o "$dir/$part.o" || return 1
	done
	"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes \
	    "$dir/graph.o" "$dir/bus.o" "$dir/param.o" "$dir/source.o" "$dir/oscillator.o" "$dir/fourier.o" "$dir/delay.o" "$dir/worklet.o" \
	    $support -lm -lpthread -o "$work/test-$2"
}

run() {
	label=$1
	shift
	env "$@" >"$work/$label.out" 2>&1
	rc=$?
	cat "$work/$label.out"
	if [ "$rc" -ne 0 ]; then
		echo "FAIL $label (exit $rc, see $work/$label.out)"
		failed=1
	else
		echo "PASS $label"
	fi
}

build address,undefined asan || { echo "$name: FAIL (build asan)"; exit 1; }
run asan ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-asan"
run asan-threads ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-asan" threads

build thread tsan || { echo "$name: FAIL (build tsan)"; exit 1; }
run tsan TSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-tsan"
run tsan-threads TSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-tsan" threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
