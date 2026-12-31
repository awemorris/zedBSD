#!/bin/sh
# Tests the pure parts under the IndexedDB engine: storage/indexed-table.[ch]
# (the ordered table), storage/indexed-name.[ch] (the names of the records),
# storage/indexed-back.[ch] (what a record put into its indexes) and the
# varints of storage/indexed-bytes.[ch]:
#   1. Standalone binary built with ASan + UBSan and zero warnings: 200,000
#      random operations on a table against a plain sorted array, names written
#      and read back and the ones refused, lists of index keys written, read,
#      refused and damaged, varints at their edges.
#   2. The same without sanitizers and with a wrapped allocator
#      (--wrap=malloc/calloc/realloc/free): the time of adding 200,000 entries,
#      moving entries between tables without allocating, and every N-th
#      allocation failing with ENOMEM and no leak.
# Last line: browser-indexed-table-host-test: PASS or FAIL.
#   sh tests/browser-indexed-table-host-test.sh [OUT_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
out=${1:-${TMPDIR:-$root/build/tmp}/browser-indexed-table}
cc=${CC:-gcc}
mkdir -p "$out" || exit 1
name=browser-indexed-table-host-test

LB=userland/desktop/libbrowser
srcs="$LB/storage/indexed-table.c \
	$LB/storage/indexed-name.c \
	$LB/storage/indexed-back.c \
	$LB/storage/indexed-bytes.c \
	$LB/storage/indexed-key.c \
	$LB/storage/records.c \
	$LB/base/buffer.c \
	$LB/base/vector.c \
	$LB/base/utf.c"

# 1. Standalone build with ASan + UBSan.
# shellcheck disable=SC2086
"$cc" -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
	-I. -Iapps/keiland/include -I$LB \
	tests/browser-indexed-table-host-test.c $srcs \
	-o "$out/standalone-asan" >"$out/standalone-asan-build.log" 2>&1 || {
	cat "$out/standalone-asan-build.log"
	echo "$name: FAIL (standalone ASan build)"
	exit 1
}

echo "== Part 1: standalone (ASan + UBSan)"
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	timeout 900 "$out/standalone-asan" >"$out/standalone-asan.log" 2>&1
rc=$?
cat "$out/standalone-asan.log"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/standalone-asan.log")" != "PASS" ]; then
	echo "$name: FAIL (standalone ASan run, rc=$rc)"
	exit 1
fi

# 2. Standalone build with the wrapped allocator.
# shellcheck disable=SC2086
"$cc" -std=c11 -O2 -g -Wall -Wextra -Werror -DINDEXED_TEST_ALLOC_HOOK \
	-I. -Iapps/keiland/include -I$LB \
	tests/browser-indexed-table-host-test.c $srcs \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free \
	-o "$out/standalone-alloc" >"$out/standalone-alloc-build.log" 2>&1 || {
	cat "$out/standalone-alloc-build.log"
	echo "$name: FAIL (standalone alloc-hook build)"
	exit 1
}

echo "== Part 2: time, moves and allocation failures"
timeout 900 "$out/standalone-alloc" >"$out/standalone-alloc.log" 2>&1
rc=$?
cat "$out/standalone-alloc.log"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/standalone-alloc.log")" != "PASS" ]; then
	echo "$name: FAIL (standalone alloc-hook run, rc=$rc)"
	exit 1
fi

echo "$name: PASS"
exit 0
