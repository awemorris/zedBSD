#!/bin/sh
# Checks the Web Audio sources (webaudio/source.c, webaudio/oscillator.c)
# inside a graph, linked alone with the engine's threads over POSIX, under
# ASan and UBSan; then times one second of 32 sources built with -O2.
# Last line: browser-webaudio-source-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-source-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-source-host-test}
name=browser-webaudio-source-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
support="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-source-host-test.c"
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
	for part in graph bus param source oscillator fourier; do
		"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
		    -c "$library/webaudio/$part.c" -o "$dir/$part.o" || return 1
	done
	"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes \
	    "$dir/graph.o" "$dir/bus.o" "$dir/param.o" "$dir/source.o" "$dir/oscillator.o" "$dir/fourier.o" $support -lm -lpthread -o "$work/test-$2"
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

# The timing, built with -O2 and no sanitizer.
mkdir -p "$work/bench"
if "$cc" -std=c11 -D_GNU_SOURCE -O2 $includes \
    "$library/webaudio/graph.c" "$library/webaudio/bus.c" "$library/webaudio/param.c" \
    "$library/webaudio/source.c" "$library/webaudio/oscillator.c" "$library/webaudio/fourier.c" \
    $support -lm -lpthread -o "$work/bench/test"; then
	timeout 600 "$work/bench/test" bench
else
	echo "FAIL build-bench"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
