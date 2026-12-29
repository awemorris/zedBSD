#!/bin/sh
# Builds and runs tests/cache-memory-share-host-test.c (against real
# src/kern/block/cache.c) and tests/cache-memory-share-buf-host-test.c
# (against real src/kern/block/cache.c, buf.c, disk.c, and io.c) under
# AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/cache-memory-share-host-test.sh [WORKDIR]
#
# Override kernel source paths with CACHE_C or BUF_C (or TREE for both)
# when running mutation checks.  Nothing is removed: without a WORKDIR a
# fresh directory is created under build/tmp and printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CACHE_C=${CACHE_C:-$TREE/src/kern/block/cache.c}
BUF_C=${BUF_C:-$TREE/src/kern/block/buf.c}
CCS=${CCS:-clang}

mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/cache-memory-share.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

build_and_run_cache()
{
	cc=$1
	dir="$WORK/cache-$cc"
	mkdir -p "$dir" || return 1

	if [ "$cc" = "clang" ]; then
		inc=$("$cc" -print-resource-dir 2>/dev/null)/include
	else
		inc=$("$cc" -print-file-name=include 2>/dev/null)
	fi

	if ! timeout 180 "$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -ffreestanding -nostdinc -isystem "$inc" -DKERN_UAPI_NATIVE \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    "$CACHE_C" "$ROOT/tests/cache-memory-share-host-test.c" \
	    -o "$dir/cache-share-test" >"$dir/build.log" 2>&1; then
		echo "cache-$cc: BUILD FAILED (see $dir/build.log)"
		return 1
	fi

	if timeout 120 "$dir/cache-share-test" >"$dir/run.log" 2>&1; then
		echo "cache-$cc: $(tail -n 1 "$dir/run.log") ($(sed -n 's/^checks: //p' "$dir/run.log" | tail -n 1) checks)"
		return 0
	fi

	echo "cache-$cc: FAIL (see $dir/run.log)"
	grep -m 5 -E '^FAIL|ERROR|runtime error' "$dir/run.log" || true
	return 1
}

build_and_run_buf()
{
	cc=$1
	dir="$WORK/buf-$cc"
	mkdir -p "$dir" || return 1

	if [ "$cc" = "clang" ]; then
		inc=$("$cc" -print-resource-dir 2>/dev/null)/include
	else
		inc=$("$cc" -print-file-name=include 2>/dev/null)
	fi

	if ! timeout 180 "$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -ffreestanding -nostdinc -isystem "$inc" -DKERN_UAPI_NATIVE \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    "$CACHE_C" "$BUF_C" "$TREE/src/kern/block/disk.c" \
	    "$TREE/src/kern/block/io.c" \
	    "$ROOT/tests/cache-memory-share-buf-host-test.c" -pthread \
	    -o "$dir/buf-share-test" >"$dir/build.log" 2>&1; then
		echo "buf-$cc: BUILD FAILED (see $dir/build.log)"
		return 1
	fi

	if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$dir/buf-share-test" >"$dir/run.log" 2>&1; then
		echo "buf-$cc: $(tail -n 1 "$dir/run.log") ($(sed -n 's/^checks: //p' "$dir/run.log" | tail -n 1) checks)"
		return 0
	fi

	echo "buf-$cc: FAIL (see $dir/run.log)"
	grep -m 5 -E '^FAIL|ERROR|runtime error' "$dir/run.log" || true
	return 1
}

status=0
ran=0
for cc in $CCS; do
	command -v "$cc" >/dev/null 2>&1 || { echo "$cc: not found, skipped"; continue; }
	ran=$((ran + 1))
	if ! build_and_run_cache "$cc"; then
		status=1
	fi
	if ! build_and_run_buf "$cc"; then
		status=1
	fi
done

if [ "$ran" -eq 0 ] || [ "$status" -ne 0 ]; then
	echo "cache-memory-share-host-test: FAIL"
	exit 1
fi

echo "cache-memory-share-host-test: PASS"
exit 0
