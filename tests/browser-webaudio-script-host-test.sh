#!/bin/sh
# Checks the computing thread's side of the Web Audio script processor
# (webaudio/script.c) with its graph (webaudio/context.c, webaudio/graph.c,
# webaudio/bus.c, webaudio/param.c, webaudio/source.c,
# webaudio/oscillator.c, webaudio/fourier.c), the playing in real time
# (webaudio/live.c) and the offline computing (webaudio/offline.c), linked
# with the engine's mixer and threads over POSIX, under ASan and UBSan, then
# under TSan.
# Last line: browser-webaudio-script-host-test: PASS or FAIL.
#   sh tests/browser-webaudio-script-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webaudio-script-host-test}
name=browser-webaudio-script-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-gcc}
library=userland/desktop/libbrowser
includes="-I. -Iapps/keiland/include -I$library"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"
sources="$library/base/thread.c $library/base/once.c userland/tests/browser-threads/threads-posix.c tests/browser-webaudio-script-host-test.c
    $library/webaudio/script.c $library/webaudio/context.c $library/webaudio/graph.c $library/webaudio/bus.c
    $library/webaudio/param.c $library/webaudio/source.c $library/webaudio/oscillator.c $library/webaudio/fourier.c
    $library/webaudio/live.c $library/webaudio/resample.c $library/webaudio/offline.c $library/base/audio.c $library/base/os-time-posix.c
    $library/base/os-zones.c"
failed=0

build() {
	"$cc" $cflags -fsanitize="$1" -fno-omit-frame-pointer $includes $sources -lm -lpthread -o "$work/test-$2"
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
run asan ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 900 "$work/test-asan"

# A computing thread that ended is joined when the next one starts, so one may
# wait for that; TSan's report of them is off, its report of races stays.
build thread tsan || { echo "$name: FAIL (build tsan)"; exit 1; }
run tsan TSAN_OPTIONS=halt_on_error=1:report_thread_leaks=0 timeout 900 "$work/test-tsan"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
