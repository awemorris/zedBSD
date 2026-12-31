#!/bin/sh
# Tests storage/indexed-catalogue.[ch] and storage/indexed-manifest.[ch], the
# catalogue and manifest records of IndexedDB:
#   1. Standalone binary (the two, indexed-disk.c, indexed-bytes.c,
#      indexed-key.c, records.c and base/) built with ASan + UBSan and zero
#      warnings: the frozen samples written and read back byte for byte, every
#      bit flip and truncation, the rules of both records on the reading and
#      writing side, the size limits, 2,000 random records of each kind and
#      100,000 random damages.
#   2. The same with a wrapped allocator (--wrap=malloc/calloc/realloc/free):
#      the memory a record with a lying count may take, and every N-th
#      allocation failing with ENOMEM and no leak.
# Last line: browser-indexed-manifest-host-test: PASS or FAIL.
#   sh tests/browser-indexed-manifest-host-test.sh [OUT_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
out=${1:-${TMPDIR:-$root/build/tmp}/browser-indexed-manifest}
cc=${CC:-gcc}
mkdir -p "$out" || exit 1
name=browser-indexed-manifest-host-test
golden=$root/tests/data/browser-indexed-record-1.hex

LB=userland/desktop/libbrowser
srcs="$LB/storage/indexed-catalogue.c \
	$LB/storage/indexed-manifest.c \
	$LB/storage/indexed-disk.c \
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
	tests/browser-indexed-manifest-host-test.c $srcs \
	-o "$out/standalone-asan" >"$out/standalone-asan-build.log" 2>&1 || {
	cat "$out/standalone-asan-build.log"
	echo "$name: FAIL (standalone ASan build)"
	exit 1
}

echo "== Part 1: standalone (ASan + UBSan)"
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	timeout 900 "$out/standalone-asan" "$golden" >"$out/standalone-asan.log" 2>&1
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
	tests/browser-indexed-manifest-host-test.c $srcs \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free \
	-o "$out/standalone-alloc" >"$out/standalone-alloc-build.log" 2>&1 || {
	cat "$out/standalone-alloc-build.log"
	echo "$name: FAIL (standalone alloc-hook build)"
	exit 1
}

echo "== Part 2: lying counts and allocation failures"
timeout 600 "$out/standalone-alloc" "$golden" >"$out/standalone-alloc.log" 2>&1
rc=$?
cat "$out/standalone-alloc.log"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/standalone-alloc.log")" != "PASS" ]; then
	echo "$name: FAIL (standalone alloc-hook run, rc=$rc)"
	exit 1
fi

echo "$name: PASS"
exit 0
