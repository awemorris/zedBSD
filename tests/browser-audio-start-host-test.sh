#!/bin/sh
# Checks that a media's sound is played from its first frame though the sound
# output takes a while to open and start (base/audio.c).
# Last line: browser-audio-start-host-test: PASS or FAIL.
#   sh tests/browser-audio-start-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-audio-start-host-test}
name=browser-audio-start-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

library=userland/desktop/libbrowser
if ! "${CC:-gcc}" -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -Iapps/keiland/include -I$library \
    $library/base/audio.c $library/base/os-time-posix.c $library/base/os-zones.c $library/base/thread.c $library/base/once.c \
    userland/tests/browser-threads/threads-posix.c tests/browser-audio-start-host-test.c -lm -lpthread -o "$work/test"; then
	echo "$name: FAIL (build)"
	exit 1
fi
if timeout 120 "$work/test"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
