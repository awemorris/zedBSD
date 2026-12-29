#!/bin/sh
# Builds and runs tests/browser-storage-queue-host-test.c linked directly with
# storage/queue.c and tests/browser-storage-crash.c on the host.
# Supports SANITIZE=address,undefined or SANITIZE=thread via environment.
# Last line: browser-storage-queue-host-test: PASS or FAIL.
#   sh tests/browser-storage-queue-host-test.sh [WORK_DIR] [ONLY_TEST]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	OUT=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	OUT=$(mktemp -d "$ROOT/build/tmp/browser-storage-queue.XXXXXX") || exit 1
fi
ONLY=${2:-}

LB=userland/desktop/libbrowser
SOURCES="tests/browser-storage-queue-host-test.c
	tests/browser-storage-crash.c
	$LB/storage/queue.c
	$LB/storage/records.c
	$LB/base/os-system-posix.c
	$LB/base/os-time-posix.c
	$LB/base/thread.c
	$LB/base/once.c
	$LB/base/arena.c
	$LB/base/buffer.c
	$LB/base/vector.c
	$LB/base/utf.c
	$LB/base/hash.c
	$LB/base/unicode.c
	$LB/base/unicode-case-table.c
	userland/tests/browser-threads/threads-posix.c"

SAN_FLAGS=
if [ -n "${SANITIZE:-}" ]; then
	SAN_FLAGS="-fsanitize=$SANITIZE -fno-omit-frame-pointer"
fi

# shellcheck disable=SC2086
${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror $SAN_FLAGS \
	-I. -Iapps/keiland/include -I"$LB" \
	$SOURCES -lpthread -ldl -lm -o "$OUT/test" > "$OUT/build.log" 2>&1
if [ $? -ne 0 ] || [ -s "$OUT/build.log" ]; then
	cat "$OUT/build.log"
	echo "browser-storage-queue-host-test: FAIL (build)"
	exit 1
fi

export TMPDIR="$OUT"
if [ -n "$ONLY" ]; then
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
		timeout 180 "$OUT/test" "$ONLY"
else
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
		timeout 180 "$OUT/test"
fi
