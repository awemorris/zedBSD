#!/bin/sh
# Tests storage/indexed-tree.[ch], the layers over the leaves of an IndexedDB
# tree, over tests/browser-indexed-rig.[ch] (the crash store and the real
# queue):
#   1. Built with ASan + UBSan and zero warnings: the reads compared with
#      plain arrays, the small cache and the failures of leaves and values.
#   2. With a wrapped allocator (--wrap=malloc/calloc/realloc/free): a merge
#      takes no memory, and every N-th allocation of the engine's thread
#      failing gives only NO_MEMORY and no leak.
#   3. Built plain: 100,000 items walked each way, each within a second.
# Last line: browser-indexed-tree-host-test: PASS or FAIL.
#   sh tests/browser-indexed-tree-host-test.sh [OUT_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
out=${1:-${TMPDIR:-$root/build/tmp}/browser-indexed-tree}
cc=${CC:-gcc}
mkdir -p "$out" || exit 1
name=browser-indexed-tree-host-test

LB=userland/desktop/libbrowser
srcs="tests/browser-indexed-tree-host-test.c \
	tests/browser-indexed-rig.c \
	tests/browser-storage-crash.c \
	$LB/storage/indexed-tree.c \
	$LB/storage/indexed-io.c \
	$LB/storage/indexed-table.c \
	$LB/storage/indexed-name.c \
	$LB/storage/indexed-disk.c \
	$LB/storage/indexed-bytes.c \
	$LB/storage/indexed-key.c \
	$LB/storage/queue.c \
	$LB/storage/records.c \
	$LB/base/os-system-posix.c \
	$LB/base/os-time-posix.c \
	$LB/base/thread.c \
	$LB/base/once.c \
	$LB/base/arena.c \
	$LB/base/buffer.c \
	$LB/base/vector.c \
	$LB/base/utf.c \
	$LB/base/hash.c \
	$LB/base/unicode.c \
	$LB/base/unicode-case-table.c \
	userland/tests/browser-threads/threads-posix.c"
flags="-std=gnu11 -O2 -g -Wall -Wextra -Werror -I. -Iapps/keiland/include -I$LB"

build() {
	# $1: output name, the rest: extra flags.
	kind=$1
	shift
	# shellcheck disable=SC2086
	"$cc" $flags "$@" $srcs -lpthread -ldl -lm -o "$out/$kind" >"$out/$kind-build.log" 2>&1 || {
		cat "$out/$kind-build.log"
		echo "$name: FAIL ($kind build)"
		exit 1
	}
}

run() {
	# $1: output name.
	timeout 900 "$out/$1" >"$out/$1.log" 2>&1
	rc=$?
	cat "$out/$1.log"
	if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/$1.log")" != "PASS" ]; then
		echo "$name: FAIL ($1 run, rc=$rc)"
		exit 1
	fi
}

echo "== Part 1: ASan + UBSan"
build asan -fsanitize=address,undefined -fno-omit-frame-pointer
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
run asan

echo "== Part 2: merges take no memory; every N-th allocation fails"
build alloc -DINDEXED_TEST_ALLOC_HOOK -Wno-unused-function \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free
run alloc

echo "== Part 3: the walk of 100,000 items"
build plain -DINDEXED_TEST_TIMING -Wno-unused-function
run plain

echo "$name: PASS"
exit 0
