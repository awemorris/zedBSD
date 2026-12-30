#!/bin/sh
# Checks the Web Audio convolution (webaudio/convolve.c) against the direct
# sum worked out in double, linked alone with the engine's threads over
# POSIX, under ASan and UBSan with the leak check; then measures a response
# of 10 seconds in a second build with -O2.
# Last line: browser-webaudio-convolve-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-convolve-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-convolve-host-test}
name=browser-webaudio-convolve-host-test
mkdir -p "$work/asan" "$work/speed" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -g -Wall -Wextra -Werror"
sanitize="-fsanitize=address,undefined -fno-omit-frame-pointer"
support="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-convolve-host-test.c"

# The convolution's own allocations go through the test's, which counts and can refuse them.
cat >"$work/alloc-wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
#define malloc(size) webaudio_test_malloc(size)
#define calloc(count, size) webaudio_test_calloc((count), (size))
WRAP

# Builds the checked program.
objects=
for part in convolve fourier; do
	"$cc" $cflags -O1 $sanitize $includes -include "$work/alloc-wrap.h" \
	    -c "$library/webaudio/$part.c" -o "$work/asan/$part.o" || { echo "$name: FAIL (build $part)"; exit 1; }
	objects="$objects $work/asan/$part.o"
done
"$cc" $cflags -O1 $sanitize $includes $objects $support -lm -lpthread -o "$work/test" || { echo "$name: FAIL (build)"; exit 1; }

# Builds the measured program, with no sanitizer.
"$cc" $cflags -O2 $includes "$library/webaudio/convolve.c" "$library/webaudio/fourier.c" $support -lm -lpthread -o "$work/speed/test" ||
    { echo "$name: FAIL (build speed)"; exit 1; }

ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test" >"$work/test.out" 2>&1
rc=$?
cat "$work/test.out"
if [ "$rc" -ne 0 ]; then
	echo "$name: FAIL (exit $rc, see $work/test.out)"
	exit 1
fi

speed=$(timeout 600 "$work/speed/test" time) || { echo "$name: FAIL (speed)"; exit 1; }
echo "$name: PASS ($speed)"
exit 0
