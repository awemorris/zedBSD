#!/bin/sh
# audiod's monitor streams and recording counts, on the host.  Builds audiod
# for the host (-DAUDIOD_HOST_TEST: its socket and the seat's and Bluetooth
# daemon's uids from the environment) and the test program, in a new folder
# of build/tmp.  Then: the mix in the test's own process with a fake device; the
# scenarios against an audiod whose seat is this user; the refusals against
# one whose seat is another.  Ends with PASS or FAIL.
# usage: sh tests/audiod-monitor-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$repo/build/tmp"
work=$(mktemp -d "$repo/build/tmp/audiod-monitor.XXXXXX")
cd "$repo"
flags="-std=gnu11 -D_GNU_SOURCE -DAUDIOD_HOST_TEST -Wall -Wextra -Werror -Wno-clobbered -O1 -g -fsanitize=address,undefined -I. -Iinclude"
parts="userland/base/audiod/mix.c userland/base/audiod/device.c userland/base/audiod/route.c userland/base/audiod/asrc.c"
cc $flags userland/base/audiod/main.c $parts -lm -o "$work/audiod"
cc $flags -Dmain=audiod_main -c userland/base/audiod/main.c -o "$work/main.o"
cc $flags -Wl,--wrap=open,--wrap=ioctl,--wrap=mmap,--wrap=munmap tests/audiod-monitor-host-test.c "$work/main.o" $parts -lm -o "$work/test"

status=0
me=$(id -u)
other=$((me + 12345))

# The mix in the test's own process.
ASAN_OPTIONS=detect_leaks=0 AUDIOD_TEST_BLUETOOTH_UID=$me AUDIOD_TEST_SEAT_UID=$me timeout 60 "$work/test" mix 2>"$work/mix.log" || status=1

# The scenarios.
AUDIOD_TEST_SOCKET="$work/a.sock" AUDIOD_TEST_BLUETOOTH_UID=$me AUDIOD_TEST_SEAT_UID=$me "$work/audiod" 2>"$work/a.log" &
pid=$!
sleep 0.5
timeout 120 "$work/test" "$work/a.sock" || status=1
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true

# The refusals.
AUDIOD_TEST_SOCKET="$work/b.sock" AUDIOD_TEST_BLUETOOTH_UID=$other AUDIOD_TEST_SEAT_UID=$other "$work/audiod" 2>"$work/b.log" &
pid=$!
sleep 0.5
timeout 30 "$work/test" "$work/b.sock" denied || status=1
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true

# What audiod or the sanitizers reported.
if grep -E 'ERROR: AddressSanitizer|runtime error' "$work/a.log" "$work/b.log" "$work/mix.log"; then
	status=1
fi
if [ "$status" = 0 ]; then
	echo "audiod-monitor-host-test: PASS"
else
	echo "audiod-monitor-host-test: FAIL (logs in $work)"
fi
exit "$status"
