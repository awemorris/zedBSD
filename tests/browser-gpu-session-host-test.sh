#!/bin/sh
# Checks the process's table of GPU sessions (libbrowser/gpu/session.c) with the
# engine's lock over the POSIX threads, once under ASan and UBSan and once
# under the sanitizer of threads.
# Last line: browser-gpu-session-host-test: PASS or FAIL.
#   sh tests/browser-gpu-session-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-gpu-session-host-test}
name=browser-gpu-session-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory -Iapps/keiland/include"
cflags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-omit-frame-pointer"

# The sources under test and what they link.
sources="tests/browser-gpu-session-host-test.c
$directory/gpu/session.c
$directory/base/thread.c
$directory/base/once.c
userland/tests/browser-threads/threads-posix.c"

status=0
for sanitizer in address,undefined thread; do
	# The list of sources is split into words on purpose.
	# shellcheck disable=SC2086
	"$cc" $cflags -fsanitize=$sanitizer -fno-sanitize-recover=all $includes $sources -lpthread -o "$work/test-$sanitizer" || {
		echo "$name: FAIL (build $sanitizer)"
		exit 1
	}
	timeout 600 "$work/test-$sanitizer" > "$work/$sanitizer.log" 2>&1 || status=1
	cat "$work/$sanitizer.log"
	if grep -qE 'ERROR: AddressSanitizer|ERROR: LeakSanitizer|WARNING: ThreadSanitizer|runtime error:' "$work/$sanitizer.log"; then
		status=1
	fi
done

if [ "$status" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
exit 0
