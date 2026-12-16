#!/bin/sh
# Host test of the i386 early consoles' output lock.
#
#   sh tests/i386-cons-lock-host-test.sh [WORKDIR]
#   sh tests/i386-cons-lock-host-test.sh --mutations [WORKDIR]
#
# Builds tests/i386-cons-lock-host-test.c against src/hal/i386/cons-lock.h
# and runs the cases T1..T6 one process each under timeout, then checks the
# call sites (S1).  The last line is "i386-cons-lock: PASS" or
# "i386-cons-lock: FAIL (n)"; the exit status is 1 on any failure.
#
# --mutations runs the mutation check: each mutation changes one thing in a
# copy of cons-lock.h, and the cases must FAIL for it.  Prints "Mn: KILLED"
# or "Mn: SURVIVED"; the last line counts them; exit status 1 if one
# survived, did not apply or did not build.
#
# Nothing is deleted: every build goes to a fresh or overwritten file under
# WORKDIR (default build/tmp/i386-cons-lock, or $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MUT=0
if [ "${1:-}" = "--mutations" ]; then
	MUT=1
	shift
fi
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/i386-cons-lock}
CASE_TIMEOUT=${CASE_TIMEOUT:-20}
mkdir -p "$WORK"
HDR_DIR=$ROOT/src/hal/i386
CASES="T1 T2 T3 T4 T5 T6"

# build_test HEADER_DIR OUT: compiles the test against the cons-lock.h in that directory.
build_test() {
	cc -std=gnu11 -O1 -g -Wall -Wextra -I"$1" \
	    "$ROOT/tests/i386-cons-lock-host-test.c" \
	    -lpthread -o "$2" >"$2.build.log" 2>&1
}

# run_cases BIN LOG: runs each case under timeout; returns the number of cases that failed.
run_cases() {
	bad=0
	: >"$2"
	for c in $CASES; do
		if timeout "$CASE_TIMEOUT" "$1" "$c" >>"$2" 2>&1; then
			:
		else
			rc=$?
			if [ "$rc" = 124 ]; then
				echo "FAIL $c: timeout" >>"$2"
			else
				echo "FAIL $c: exit $rc" >>"$2"
			fi
			bad=$((bad + 1))
		fi
	done
	return $bad
}

# static_checks: the fatal reports mark, the stopping paths abandon, the consoles use no atomic builtin (S1).
static_checks() {
	fails=0
	# check FILE PATTERN MIN
	check() {
		got=$(grep -c "$2" "$ROOT/$1")
		if [ "$got" -lt "$3" ]; then
			echo "FAIL S1: $1 has $got of '$2', want at least $3"
			fails=$((fails + 1))
		fi
	}
	check src/hal/i386/nmi.c 'i386_bsp_cons_fatal()' 1
	check src/hal/i386/lib.c 'i386_bsp_cons_fatal()' 1
	check src/hal/i386/int.c 'i386_bsp_cons_fatal()' 2
	check src/hal/i386/mce.c 'i386_bsp_cons_fatal()' 1
	check src/hal/i386/lib.c 'i386_bsp_cons_abandon()' 1
	check src/hal/i386/smp.c 'i386_bsp_cons_abandon()' 2
	for f in src/hal/i386/bsp-pcat/cons.c src/hal/i386/bsp-pc98/cons.c src/hal/i386/cons-lock.h; do
		if grep -n '__atomic_' "$ROOT/$f" | grep -v '^[0-9]*:[[:space:]]*\*' \
		    | grep -v '__atomic_exchange_n((word_)' | grep -v '^[0-9]*:/\*' >/dev/null; then
			echo "FAIL S1: $f uses an __atomic builtin"
			fails=$((fails + 1))
		fi
		check "$f" 'i386_cons_lock_take' 1
	done
	# hal_cpu_park abandons before it halts.
	if ! awk '/^hal_cpu_park\(/ { on = 1 } on && /i386_bsp_cons_abandon\(\)/ { ok = 1 } on && /asm_hlt\(\)/ { exit !ok }' \
	    "$ROOT/src/hal/i386/smp.c"; then
		echo "FAIL S1: hal_cpu_park does not abandon before it halts"
		fails=$((fails + 1))
	fi
	return $fails
}

if [ "$MUT" = 0 ]; then
	if ! build_test "$HDR_DIR" "$WORK/test"; then
		cat "$WORK/test.build.log"
		echo "i386-cons-lock: FAIL (did not build)"
		exit 1
	fi
	run_cases "$WORK/test" "$WORK/run.log"
	nfail=$?
	cat "$WORK/run.log"
	static_checks
	nfail=$((nfail + $?))
	if [ "$nfail" = 0 ]; then
		echo "i386-cons-lock: PASS"
		exit 0
	fi
	echo "i386-cons-lock: FAIL ($nfail)"
	exit 1
fi

# ---- mutations --------------------------------------------------------
SRC=src/hal/i386/cons-lock.h
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of cons-lock.h and runs the cases.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/$SRC" "$WORK/$id/cons-lock.h"
	perl -0pi -e "$expr" "$WORK/$id/cons-lock.h"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/cons-lock.h"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build_test "$WORK/$id" "$WORK/$id/test"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if run_cases "$WORK/$id/test" "$WORK/$id/run.log"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") failures: $(grep -o '^FAIL T[0-9]' "$WORK/$id/run.log" | sort -u | tr '\n' ' '))"
	fi
}

# M1: the holder is not recognised (T2).
mutate M1 's/\t\tif \(self != I386_CONS_OWNER_UNKNOWN && lock->owner == self\)\n\t\t\treturn 0;\n//'
# M2: the lockless mark is not sticky (T4).
mutate M2 's/\t\t\tif \(lock->lockless != 0\)\n\t\t\t\treturn 0;\n//'
# M3: the wait is bounded without a fatal report (T3).
mutate M3 's/if \(lock->fatal != 0\) \{/if (1) {/'
# M4: the bound is never reached (T4, T6).
mutate M4 's/if \(\+\+spins >= I386_CONS_FATAL_WAIT_SPINS\)/if (++spins < 0)/'
# M5: abandon frees the lock whoever holds it, and a stranger's too (T5).
mutate M5 's/if \(self == I386_CONS_OWNER_UNKNOWN \|\| lock->owner != self\)\n\t\treturn;/if (0)\n\t\treturn;/'
# M6: abandon frees nothing (T5).
mutate M6 's/if \(self == I386_CONS_OWNER_UNKNOWN \|\| lock->owner != self\)\n\t\treturn;/return;/'
# M7: give leaves the holder named (T1, T2).
mutate M7 's/\tlock->owner = 0;/\t(void)0;/'
# M8: an unnamed CPU is taken for the holder (T6).
mutate M8 's/self != I386_CONS_OWNER_UNKNOWN && lock->owner == self/lock->owner == self/'

echo "mutations: $n run, $survived survived"
[ "$survived" = 0 ]
