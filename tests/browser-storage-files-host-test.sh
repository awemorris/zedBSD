#!/bin/sh
# Builds and runs tests/browser-storage-files-host-test.c linked with
# storage/queue.c, storage/files.c and base/os-file-posix.c on the host.
# Supports SANITIZE=address,undefined or SANITIZE=thread via environment.
# Last line: browser-storage-files-host-test: PASS or FAIL.
#   sh tests/browser-storage-files-host-test.sh [WORK_DIR]
# WORK_DIR must be new or empty of the directories the test makes.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	BASE=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	BASE="$ROOT/build/tmp"
fi
OUT=$(mktemp -d "$BASE/browser-storage-files.XXXXXX") || exit 1

LB=userland/desktop/libbrowser
SOURCES="tests/browser-storage-files-host-test.c
	$LB/storage/queue.c
	$LB/storage/files.c
	$LB/storage/records.c
	$LB/base/os-file-posix.c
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
	-I. -Iapps/keiland/include -I"$LB" -Wl,--wrap=fsync \
	$SOURCES -lpthread -ldl -lm -o "$OUT/test" > "$OUT/build.log" 2>&1
if [ $? -ne 0 ] || [ -s "$OUT/build.log" ]; then
	cat "$OUT/build.log"
	echo "browser-storage-files-host-test: FAIL (build)"
	exit 1
fi

export TMPDIR="$OUT"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	timeout 120 "$OUT/test" "$OUT"
