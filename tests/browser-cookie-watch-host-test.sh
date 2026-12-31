#!/bin/sh
# Checks the watches of a cookie jar (net/cookie.c) linked alone against the
# URL parser, the public suffix list and the base's buffers and locks: two
# watches, the changes read after a number, a removed watch, a full ring and a
# second thread.
# Last line: browser-cookie-watch-host-test: PASS or FAIL.
#   sh tests/browser-cookie-watch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-cookie-watch}
name=browser-cookie-watch-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

lib=userland/desktop/libbrowser
sources="$lib/net/cookie.c $lib/net/url.c $lib/net/host.c $lib/storage/records.c $lib/base/buffer.c $lib/base/vector.c $lib/base/utf.c \
	$lib/base/thread.c $lib/base/once.c $lib/base/os-time-posix.c $lib/base/os-system-posix.c $lib/base/os-file-posix.c \
	$lib/base/os-error.c $lib/base/unicode.c $lib/base/unicode-case-table.c userland/desktop/website/psl.c userland/desktop/website/psl-table.c userland/tests/browser-threads/threads-posix.c"
includes="-I. -Iapps/keiland/include -I$lib"
cflags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror"

"${CC:-cc}" $cflags $includes tests/browser-cookie-watch-host-test.c $sources -lpthread -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}
timeout 180 "$work/test"
