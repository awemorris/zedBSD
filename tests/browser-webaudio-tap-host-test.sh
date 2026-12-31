#!/bin/sh
# Checks a media element's sound played into a Web Audio graph (the diverted
# source of base/audio.c, webaudio/tap.c and the graph's lead time), linked
# with the graph, the live playing of a context and the engine's threads over
# POSIX, under ASan and UBSan, then under TSan.
# Last line: browser-webaudio-tap-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-tap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-tap-host-test}
name=browser-webaudio-tap-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
parts="$library/webaudio/context.c $library/webaudio/graph.c $library/webaudio/bus.c $library/webaudio/param.c
    $library/webaudio/source.c $library/webaudio/oscillator.c $library/webaudio/fourier.c $library/webaudio/live.c $library/webaudio/resample.c
    $library/webaudio/tap.c
    $library/base/audio.c $library/base/os-time-posix.c $library/base/os-zones.c $library/base/thread.c $library/base/once.c
    userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-tap-host-test.c"
failed=0

build() {
	sanitize=$1
	"$cc" $cflags -fsanitize="$sanitize" -fno-omit-frame-pointer $includes $parts -lm -lpthread -o "$work/test-$2"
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
run tsan TSAN_OPTIONS=halt_on_error=1 timeout 600 "$work/test-tsan"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
