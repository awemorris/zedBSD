#!/bin/sh
# Checks the Web Audio convolver and IIR filter nodes (webaudio/convolver.c
# and webaudio/iir.c, over webaudio/graph.c), linked alone with the engine's
# threads over POSIX: under ASan and UBSan with the leak check, and the two
# thread check under TSan.
# Last line: browser-webaudio-reverb-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-reverb-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-reverb-host-test}
name=browser-webaudio-reverb-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
support="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-reverb-host-test.c"
parts="graph bus param source oscillator fourier convolve convolver iir biquad"
failed=0

# The graph's and the nodes' own allocations go through the test's, which can refuse them.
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
	objects=
	for part in $parts; do
		"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes -include "$work/alloc-wrap.h" \
		    -c "$library/webaudio/$part.c" -o "$dir/$part.o" || return 1
		objects="$objects $dir/$part.o"
	done
	"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes $objects $support -lm -lpthread -o "$work/test-$2"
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

build thread tsan || { echo "$name: FAIL (build tsan)"; exit 1; }
run tsan TSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-tsan" threads

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
