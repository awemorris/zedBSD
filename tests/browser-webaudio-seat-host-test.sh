#!/bin/sh
# Checks the handing of a Web Audio context's computing to another thread
# (webaudio/live.c, webaudio/offline.c and webaudio/seat.c), linked with the
# graph, the engine's mixer (base/audio.c) and the engine's threads over
# POSIX: under ASan and UBSan, then under TSan, each with the checks and with
# the races.
# Last line: browser-webaudio-seat-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-seat-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-seat-host-test}
name=browser-webaudio-seat-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
parts="$library/webaudio/context.c $library/webaudio/graph.c $library/webaudio/bus.c $library/webaudio/param.c
    $library/webaudio/source.c $library/webaudio/oscillator.c $library/webaudio/fourier.c $library/webaudio/worklet.c
    $library/webaudio/live.c $library/webaudio/resample.c $library/webaudio/offline.c $library/webaudio/seat.c
    $library/base/audio.c $library/base/os-time-posix.c $library/base/os-zones.c $library/base/thread.c $library/base/once.c
    userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-seat-host-test.c"
failed=0

build() {
	"$cc" $cflags -fsanitize="$1" -fno-omit-frame-pointer $includes $parts -lm -lpthread -o "$work/test-$2"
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
run asan-races ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 900 "$work/test-asan" races

build thread tsan || { echo "$name: FAIL (build tsan)"; exit 1; }
# The engine joins an ended offline thread only when it starts the next one.
run tsan TSAN_OPTIONS=halt_on_error=1:report_thread_leaks=0 timeout 600 "$work/test-tsan"
run tsan-races TSAN_OPTIONS=halt_on_error=1:report_thread_leaks=0 timeout 900 "$work/test-tsan" races

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
