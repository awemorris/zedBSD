#!/bin/sh
# Checks the compiling of a module on a parse thread (libbrowser/wasm/
# compile-job.c, tests/browser-wasm-compile-job-host-test.c) on the Linux host,
# twice: under ASan and UBSan, and under TSan.  The sources of wasm/ and of
# base/job.c are compiled with the sanitizer; the rest of libbrowser comes from
# the objects of the Linux build (MIKUSCAPE_LINUX_BUILD), whose link command
# names them.
# Last line: browser-wasm-compile-job-host-test: PASS or FAIL.
#   sh tests/browser-wasm-compile-job-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-compile-job}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
directory=userland/desktop/libbrowser
name=browser-wasm-compile-job-host-test
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n \
    -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
    grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*/libbrowser/wasm/*.o|*/libbrowser/base/job.o) ;;
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

cc=${CC:-cc}
includes="-I. -Iapps/keiland/include -I$build/include -I$directory"

# One build and run with a sanitizer.
run() {
	kind=$1
	sanitize=$2
	work=$out/$kind
	mkdir -p "$work" || return 1
	flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags $sanitize -fno-omit-frame-pointer"
	built=
	for source in "$directory"/wasm/*.c "$directory"/base/job.c; do
		object=$work/$(basename "$source" .c).o
		# shellcheck disable=SC2086
		"$cc" $flags $includes -c "$source" -o "$object" || return 1
		built="$built $object"
	done
	# shellcheck disable=SC2086
	"$cc" $flags $includes -Wl,--wrap=wb_job_queue tests/browser-wasm-compile-job-host-test.c \
	    userland/tests/browser-threads/threads-posix.c $built $objects $libraries -lpthread -o "$work/test" || return 1
	ASAN_OPTIONS=detect_leaks=1 TSAN_OPTIONS=halt_on_error=1 timeout 900 "$work/test" >"$work/test.log" 2>&1
	status=$?
	grep -v '^$' "$work/test.log" | tail -20
	return $status
}

failures=0
run address "-fsanitize=address,undefined -fno-sanitize-recover=all" || { echo "FAIL: ASan and UBSan"; failures=1; }
run thread -fsanitize=thread || { echo "FAIL: TSan"; failures=1; }

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
