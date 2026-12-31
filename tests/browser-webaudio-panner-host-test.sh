#!/bin/sh
# Checks the Web Audio panner and the graph's listener (webaudio/panner.c,
# webaudio/graph.c), linked with the engine's threads over POSIX, under ASan
# and UBSan with the leak check.  The panner's acos goes through the test's,
# which counts how often a direction is worked out.
# Last line: browser-webaudio-panner-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-panner-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-panner-host-test}
name=browser-webaudio-panner-host-test
mkdir -p "$work/asan" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
sanitize="-fsanitize=address,undefined -fno-omit-frame-pointer"
support="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-panner-host-test.c"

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

# The panner's arc cosine is counted.
cat >"$work/math-wrap.h" <<'WRAP'
#include <math.h>
double webaudio_test_acos(double value);
#define acos(value) webaudio_test_acos(value)
WRAP

objects=
for part in graph bus param source oscillator fourier panner; do
	extra=
	if [ "$part" = panner ]; then
		extra="-include $work/math-wrap.h"
	fi
	"$cc" $cflags $sanitize $includes -include "$work/alloc-wrap.h" $extra \
	    -c "$library/webaudio/$part.c" -o "$work/asan/$part.o" || { echo "$name: FAIL (build $part)"; exit 1; }
	objects="$objects $work/asan/$part.o"
done
"$cc" $cflags $sanitize $includes $objects $support -lm -lpthread -o "$work/test" || { echo "$name: FAIL (build)"; exit 1; }

ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test" >"$work/test.out" 2>&1
rc=$?
cat "$work/test.out"
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL (exit $rc, see $work/test.out)"
exit 1
