#!/bin/sh
# Tests the IndexedDB engine as a whole under failures and power cuts, over
# the crash store behind the real queue:
#   1. Built with ASan + UBSan and zero warnings: the named scripts of the
#      orders that are easy to get wrong, one record damaged, unreadable,
#      newer or absent once, and a few random scripts cut at every change.
#   2. Without sanitizers: random scripts cut at every change, the commit of
#      more than one log record, and a long random walk without cuts.
# The first argument (or IDB_POWER_SCRIPTS) is the number of random scripts of
# part 2, the second the first seed; IDB_POWER_ASAN_SCRIPTS is the number in
# part 1 and IDB_POWER_SPLIT_STRIDE how many changes apart the commit of more
# than one log record is cut (1 for every change).  A violation prints the
# operations, the records and the line that runs it again.
# Last line: browser-indexed-power-host-test: PASS or FAIL.
#   sh tests/browser-indexed-power-host-test.sh [SCRIPTS] [FIRST_SEED]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
out=${TMPDIR:-$root/build/tmp}/browser-indexed-power
cc=${CC:-gcc}
mkdir -p "$out" || exit 1
name=browser-indexed-power-host-test
scripts=${1:-${IDB_POWER_SCRIPTS:-8}}
first=${2:-1}
asan_scripts=${IDB_POWER_ASAN_SCRIPTS:-1}
stride=${IDB_POWER_SPLIT_STRIDE:-8}

LB=userland/desktop/libbrowser
srcs="tests/browser-indexed-power-host-test.c \
	tests/browser-storage-crash.c \
	$LB/storage/indexed-site.c \
	$LB/storage/indexed-repair.c \
	$LB/storage/indexed-catalogue.c \
	$LB/storage/indexed-database.c \
	$LB/storage/indexed-room.c \
	$LB/storage/indexed-ledger.c \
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
	# $1: output name, the rest: arguments.
	kind=$1
	shift
	timeout 7200 "$out/$kind" "$@" >"$out/$kind.log" 2>&1
	rc=$?
	tail -n 60 "$out/$kind.log"
	if [ "$rc" -ne 0 ] || [ "$(tail -n 1 "$out/$kind.log")" != "PASS" ]; then
		echo "$name: FAIL ($kind run, rc=$rc, log $out/$kind.log)"
		exit 1
	fi
}

echo "== Part 1: ASan + UBSan"
build asan -fsanitize=address,undefined -fno-omit-frame-pointer
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
run asan --named --faults 2 --scripts "$asan_scripts" --first "$first"

echo "== Part 2: without sanitizers"
build plain
run plain --split "$stride" --walk 100000 --scripts "$scripts" --first "$first"

echo "$name: PASS"
exit 0
