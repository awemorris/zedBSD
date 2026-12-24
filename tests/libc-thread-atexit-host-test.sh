#!/bin/sh
# Builds tests/libc-thread-atexit-host-test.c over the registration of
# thread-local destructors, the thread-specific keys and pthread_exit() cut out
# of src/libc/pthread.c, exit() out of src/libc/posix.c and quick_exit() out of
# src/libc/stdlib-extra.c, once as the dynamic C library and once as the static
# one, and runs both over the host's C library under AddressSanitizer and
# UndefinedBehaviorSanitizer.
#
#   CC=gcc sh tests/libc-thread-atexit-host-test.sh [WORKDIR]
#
# SRC_LIBC names another directory to cut from.  The last line is
# `libc-thread-atexit-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-thread-atexit}
SRC=${SRC_LIBC:-$ROOT/src/libc}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2

# extract FILE FUNCTION: one public or static function whole, from its return
# type to the brace that ends it.
extract() {
	awk -v head="$2(" 'take { print; if (/^}$/) exit; next }
	     $0 == head { take = 1; print before; print }
	     { before = $0 }' "$SRC/$1"
	echo
}

# The functions, then the section of pthread.c from the list entry to the end of
# the last function that registers.  Uses of the loader's table go to the test's
# stand-in.
{
	for function in pthread_key_create pthread_key_delete pthread_setspecific \
	    pthread_getspecific run_destructors pthread_exit pthread_testcancel \
	    __pthread_leave_program; do
		extract pthread.c $function
	done
	awk '/^struct cxa_thread_entry [{]$/ { take = 1 }
	     take { print }
	     take && /^__cxa_thread_atexit[(]/ { last = 1 }
	     last && /^}$/ { exit }' "$SRC/pthread.c"
	extract posix.c exit
	extract stdlib-extra.c quick_exit
} | sed 's/__rtld_exports[.]/test_exports./g' >"$WORK/section.inc"
if ! grep -q '^__cxa_thread_atexit_impl[(]' "$WORK/section.inc"; then
	echo "cannot find the registration of thread-local destructors in $SRC"
	exit 2
fi
for function in run_destructors pthread_exit pthread_testcancel __pthread_leave_program exit quick_exit; do
	if ! grep -q "^$function[(]" "$WORK/section.inc"; then
		echo "cannot find $function() in $SRC"
		exit 2
	fi
done

# exit() asks whether the thread library is linked, which one file always answers.
status=0
for build in dynamic static; do
	define=
	[ $build = static ] || define=-DKERN_DYNAMIC_LIBC
	"$CC" -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
		-fno-omit-frame-pointer -Wall -Wextra -Werror -Wno-address -pthread -D_GNU_SOURCE $define \
		-I"$ROOT" -I"$ROOT/include" -DSECTION_INC="\"$WORK/section.inc\"" \
		"$ROOT/tests/libc-thread-atexit-host-test.c" -o "$WORK/test-$build" || exit 2
	timeout 60 "$WORK/test-$build" || status=1
done

if [ $status = 0 ]; then
	echo "libc-thread-atexit-host-test: PASS"
	exit 0
fi
echo "libc-thread-atexit-host-test: FAIL"
exit 1
