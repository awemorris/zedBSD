#!/bin/sh
# Builds tests/libc-sync-release-host-test.c over the functions that release a
# mutex, a lock, a condition or a semaphore, cut out of src/libc, and runs it.
#
#   CC=gcc sh tests/libc-sync-release-host-test.sh [WORKDIR]
#
# SRC_LIBC names another directory to cut from.  The last line is
# `libc-sync-release-host-test: PASS` or `FAIL` with the number of cases; exits
# 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-sync-release}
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

# The ticket counter of the private conditions, which a wait takes from.
sed -n '/^struct cond_tickets {$/,/^};$/p' "$SRC/pthread.c" >>"$WORK/section.inc"
if grep -q '^static struct cond_tickets cond_tickets;$' "$SRC/pthread.c"; then
	echo 'static struct cond_tickets cond_tickets;' >>"$WORK/section.inc"
	extract pthread.c cond_ticket >>"$WORK/section.inc" || exit 2
fi

for function in call usync_wake_word_flags usync_wait_word_flags_cancelable \
    usync_wait_word_absolute mutex_is_robust pthread_mutex_unlock cond_wait \
    rwlock_guard_unlock pthread_rwlock_unlock __pthread_robust_wake; do
	extract pthread.c $function >>"$WORK/section.inc" || exit 2
done
for function in pending_set pending_clear __pthread_robust_unlock; do
	extract pthread-robust.c $function >>"$WORK/section.inc" || exit 2
done
for function in sem_usync_wake sem_unlock sem_post; do
	extract semaphore.c $function >>"$WORK/section.inc" || exit 2
done

# Not optimized: a compiler may read a member before the release and use it after.
"$CC" -std=gnu11 -O0 -g -Wall -Wextra -Werror -Wno-address -D_GNU_SOURCE \
	-I"$ROOT" -idirafter "$ROOT/include" -DSECTION_INC="\"$WORK/section.inc\"" \
	"$ROOT/tests/libc-sync-release-host-test.c" \
	"$ROOT/src/libc/pthread-robust-logic.c" -o "$WORK/test" || exit 2
timeout 60 "$WORK/test"
