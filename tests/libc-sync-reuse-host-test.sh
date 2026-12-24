#!/bin/sh
# Builds tests/libc-sync-reuse-host-test.c over the functions that wait on a
# condition, a semaphore or a barrier, cut out of src/libc, and runs it.
#
#   CC=gcc sh tests/libc-sync-reuse-host-test.sh [WORKDIR]
#
# SRC_LIBC names another directory to cut from.  The last line is
# `libc-sync-reuse-host-test: PASS` or `FAIL` with the number of cases; exits
# 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-sync-reuse}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

# extract FILE FUNCTION: one function whole, from its return type to the brace
# that ends it.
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
DEFINES=""

# The ticket counter of the private conditions, when the library has one.
if grep -q "^cond_ticket[(]$" "$SRC/pthread.c"; then
	sed -n '/^struct cond_tickets {$/,/^};$/p' "$SRC/pthread.c" >>"$WORK/section.inc"
	grep '^static struct cond_tickets cond_tickets;$' "$SRC/pthread.c" >>"$WORK/section.inc" || exit 2
	extract pthread.c cond_ticket >>"$WORK/section.inc" || exit 2
	DEFINES="$DEFINES -DHAVE_TICKETS"
fi

for function in call usync_wake_word_flags usync_wait_word_flags_cancelable \
    usync_wait_word_flags usync_wait_word_absolute cond_wait pthread_cond_init pthread_cond_destroy \
    pthread_cond_signal pthread_cond_broadcast; do
	extract pthread.c $function >>"$WORK/section.inc" || exit 2
done
for function in barrier_guard_lock barrier_guard_unlock; do
	extract pthread.c $function >>"$WORK/section.inc" || exit 2
done
if grep -q "^barrier_leave[(]$" "$SRC/pthread.c"; then
	extract pthread.c barrier_leave >>"$WORK/section.inc" || exit 2
	DEFINES="$DEFINES -DHAVE_BARRIER_LEAVE"
fi
for function in pthread_barrier_init pthread_barrier_destroy pthread_barrier_wait; do
	extract pthread.c $function >>"$WORK/section.inc" || exit 2
done
for function in cancel_point cancelable_flag sem_usync_wake sem_usync_wait \
    sem_lock sem_unlock sem_trywait sem_wait_common; do
	extract semaphore.c $function >>"$WORK/section.inc" || exit 2
done

"$CC" -std=gnu11 -O0 -g -Wall -Wextra -Werror -Wno-address -D_GNU_SOURCE $DEFINES \
	-I"$ROOT" -idirafter "$ROOT/include" -DSECTION_INC="\"$WORK/section.inc\"" \
	-pthread "$ROOT/tests/libc-sync-reuse-host-test.c" -o "$WORK/test" || exit 2
timeout 60 "$WORK/test"
