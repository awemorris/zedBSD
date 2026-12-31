#!/bin/sh
# Checks the Web Audio nodes that filter and measure what goes through them
# (webaudio/biquad.c, webaudio/shaper.c and webaudio/analyser.c, over webaudio/graph.c), linked alone with the engine's
# threads over POSIX, under ASan and UBSan with the leak check, and prints the
# time of many filters built with -O2.
# Last line: browser-webaudio-filter-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-filter-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-filter-host-test}
name=browser-webaudio-filter-host-test
mkdir -p "$work/asan" "$work/bench" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -g -Wall -Wextra -Werror"
sanitize="-fsanitize=address,undefined -fno-omit-frame-pointer"
support="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-filter-host-test.c"
parts="graph bus param source oscillator fourier biquad shaper analyser"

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

objects=
sources=
for part in $parts; do
	"$cc" $cflags -O1 $sanitize $includes -include "$work/alloc-wrap.h" \
	    -c "$library/webaudio/$part.c" -o "$work/asan/$part.o" || { echo "$name: FAIL (build $part)"; exit 1; }
	objects="$objects $work/asan/$part.o"
	sources="$sources $library/webaudio/$part.c"
done
"$cc" $cflags -O1 $sanitize $includes $objects $support -lm -lpthread -o "$work/test" || { echo "$name: FAIL (build)"; exit 1; }

ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test" >"$work/test.out" 2>&1
rc=$?
cat "$work/test.out"
if [ "$rc" -ne 0 ]; then
	echo "$name: FAIL (exit $rc, see $work/test.out)"
	exit 1
fi

# The timing, built with -O2 and no sanitizer.
"$cc" $cflags -O2 $includes $sources $support -lm -lpthread -o "$work/bench/test" || { echo "$name: FAIL (build bench)"; exit 1; }
timeout 600 "$work/bench/test" bench || { echo "$name: FAIL (bench)"; exit 1; }

echo "$name: PASS"
exit 0
