#!/bin/sh
# Builds tests/libc-exit-threads-host-test.c over __libc_exit_enter() of
# src/libc/stdlib-extra.c and runs it on the host.  It also checks that exit()
# enters before it runs any destructor, and that the child of a fork forgets the
# thread its parent let through.
#
#   sh tests/libc-exit-threads-host-test.sh
#
# The last line is `libc-exit-threads-host-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=$ROOT/build/tmp/libc-exit-threads
NAME=libc-exit-threads-host-test
mkdir -p "$WORK" || exit 2
fail() { echo "$1"; echo "$NAME: FAIL"; exit 1; }

# Takes the function and its variable as they are.
{
	grep '^static volatile uintptr_t exit_owner;$' "$ROOT/src/libc/stdlib-extra.c"
	awk '/^__libc_exit_enter[(]$/ { print "static void"; on = 1 } on { print } on && /^}$/ { exit }' \
		"$ROOT/src/libc/stdlib-extra.c"
} > "$WORK/functions.inc"
grep -q '__libc_exit_enter' "$WORK/functions.inc" || fail "no __libc_exit_enter()"

# exit() enters first of all.
awk '/^exit[(]$/ { on = 1 } on && /__libc_exit_enter[(][)];/ { print "enter" } on && /__pthread_run_thread_objects[(][)];/ { print "objects" } on && /^}$/ { exit }' \
	"$ROOT/src/libc/posix.c" > "$WORK/order"
[ "$(tr '\n' ' ' < "$WORK/order")" = "enter objects " ] || fail "exit() does not enter first"

# The child of a fork starts with nobody in exit().
awk '/^__stdlib_fork_child[(]$/ { on = 1 } on { print } on && /^}$/ { exit }' "$ROOT/src/libc/stdlib-extra.c" |
	grep -q 'exit_owner, 0U' || fail "the child of a fork keeps the owner"

cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -pthread -D_GNU_SOURCE -DFUNCTIONS_INC="\"$WORK/functions.inc\"" \
	"$ROOT/tests/$NAME.c" -o "$WORK/test" || exit 2
timeout 30 "$WORK/test" || fail "the test failed"
echo "$NAME: PASS"
