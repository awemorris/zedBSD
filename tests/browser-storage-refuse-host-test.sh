#!/bin/sh
# Builds and runs tests/browser-storage-refuse-host-test.c, linked with
# net/cookie.c and page/storage.c and with the queue functions of the test
# in place of storage/queue.c.
# Supports SANITIZE=address,undefined via environment.
# Last line: browser-storage-refuse-host-test: PASS or FAIL.
#   sh tests/browser-storage-refuse-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)

if [ $# -ge 1 ] && [ -n "$1" ]; then
	mkdir -p "$1" || exit 1
	OUT=$(cd "$1" && pwd)
else
	mkdir -p "$ROOT/build/tmp" || exit 1
	OUT=$(mktemp -d "$ROOT/build/tmp/browser-storage-refuse.XXXXXX") || exit 1
fi

LB=userland/desktop/libbrowser
SOURCES="tests/browser-storage-refuse-host-test.c
	$LB/net/cookie.c
	$LB/net/url.c
	$LB/net/host.c
	$LB/page/storage.c
	$LB/storage/records.c
	userland/desktop/website/psl.c
	userland/desktop/website/psl-table.c
	$LB/base/os-system-posix.c
	$LB/base/os-time-posix.c
	$LB/base/os-file-posix.c
	$LB/base/os-error.c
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

# The functions the test never reaches are dropped at the link, with what they need.
# shellcheck disable=SC2086
${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror $SAN_FLAGS \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I. -Iapps/keiland/include -I"$LB" \
	$SOURCES -lpthread -ldl -lm -o "$OUT/test" > "$OUT/build.log" 2>&1
if [ $? -ne 0 ] || [ -s "$OUT/build.log" ]; then
	cat "$OUT/build.log"
	echo "browser-storage-refuse-host-test: FAIL (build)"
	exit 1
fi

export TMPDIR="$OUT"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	timeout 60 "$OUT/test"
