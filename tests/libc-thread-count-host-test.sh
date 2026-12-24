#!/bin/sh
# Builds tests/libc-thread-count-host-test.c over pthread_create(),
# pthread_exit(), pthread_detach() and what they call, cut out of
# src/libc/pthread.c, and fork() and _Fork() out of src/libc/posix.c, and runs
# it over the host's threads under AddressSanitizer.
#
#   CC=gcc sh tests/libc-thread-count-host-test.sh [WORKDIR]
#
# SRC_LIBC names another directory to cut from.  The last line is
# `libc-thread-count-host-test: PASS` or `FAIL` with the number of cases; exits
# 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-thread-count}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

# extract FILE FUNCTION: one public or static function whole, from its return
# type to the brace that ends it.
extract() {
	if ! grep -q "^$2[(]$" "$SRC/$1"; then
		echo "cannot find $2() in $SRC/$1" >&2
		exit 2
	fi
	awk -v head="$2(" 'take { print; if (/^}$/) exit; next }
	     $0 == head { take = 1; print before; print }
	     { before = $0 }' "$SRC/$1"
	echo
}

: >"$WORK/section.inc"
for function in leave_program registry_add_locked registry_find registry_remove \
    detached_enqueue ensure_detached_reaper detached_reaper pthread_create \
    pthread_exit pthread_detach; do
	extract pthread.c $function >>"$WORK/section.inc" || exit 2
done
for function in fork _Fork; do
	extract posix.c $function >>"$WORK/section.inc" || exit 2
done

"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-fno-omit-frame-pointer -Wall -Wextra -Werror -Wno-address -pthread -D_GNU_SOURCE \
	-DSECTION_INC="\"$WORK/section.inc\"" \
	"$ROOT/tests/libc-thread-count-host-test.c" -o "$WORK/test" || exit 2
ASAN_OPTIONS=detect_leaks=0 timeout 150 "$WORK/test"
