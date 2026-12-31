#!/bin/sh
# Tests storage/indexed-upgrade.c: the change of version of a database over the
# crash store behind the real queue (tests/browser-indexed-rig.[ch]) and in
# memory only:
#   1. Built with ASan + UBSan and zero warnings: shapes made, renamed and
#      removed, index builds, random changes against a table, checkpoints that
#      end while a change is open, failed writes and power cuts.
#   2. Optimized without sanitizer: the time of a step of an index build over a
#      store of 100000 records.
#   3. With a wrapped allocator (--wrap=malloc/calloc/realloc/free): every N-th
#      allocation of a change of version failing.
# Last line: browser-indexed-upgrade-host-test: PASS or FAIL.
#   sh tests/browser-indexed-upgrade-host-test.sh [OUT_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
out=${1:-${TMPDIR:-$root/build/tmp}/browser-indexed-upgrade}
cc=${CC:-gcc}
mkdir -p "$out" || exit 1
name=browser-indexed-upgrade-host-test

LB=userland/desktop/libbrowser
srcs="tests/browser-indexed-upgrade-host-test.c \
	tests/browser-indexed-rig.c \
	tests/browser-storage-crash.c \
	$LB/storage/indexed-database.c \
	$LB/storage/indexed-room.c \
	$LB/storage/indexed-repair.c \
	$LB/storage/indexed-catalogue.c \
	$LB/storage/indexed-transaction.c \
	$LB/storage/indexed-commit.c \
	$LB/storage/indexed-checkpoint.c \
	$LB/storage/indexed-upgrade.c \
	$LB/storage/indexed-back.c \
	$LB/storage/indexed-value.c \
	$LB/storage/indexed-log.c \
	$LB/storage/indexed-manifest.c \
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

echo "== Part 2: a store of 100000 records"
build large -DINDEXED_TEST_LARGE -Wno-unused-function
run large

echo "== Part 3: allocations of a change of version"
build alloc -DINDEXED_TEST_ALLOC_HOOK -Wno-unused-function \
	-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free
run alloc

echo "$name: PASS"
exit 0
