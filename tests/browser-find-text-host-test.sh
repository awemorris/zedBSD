#!/bin/sh
# Checks the folding and matching of find in a page (page/find-text.c)
# linked alone against its table and base/vector.c, under ASan and UBSan:
# the cases of browser-find-text-cases.tsv, the cap on the places, a long
# run of one letter, empty texts and words, and the table's order.
# Last line: browser-find-text-host-test: PASS or FAIL.
#   sh tests/browser-find-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-find-text-host-test}
name=browser-find-text-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

cc=${SAN_CC:-gcc}
sources="userland/desktop/libbrowser/page/find-text.c userland/desktop/libbrowser/page/find-fold-table.c userland/desktop/libbrowser/base/vector.c"
includes="-I. -Iapps/keiland/include -Iuserland/desktop/libbrowser"
cflags="-std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer"

"$cc" $cflags $includes tests/browser-find-text-host-test.c $sources -o "$work/unit" || {
	echo "$name: FAIL (build)"
	exit 1
}

if ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 timeout 300 "$work/unit" tests/browser-find-text-cases.tsv; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
