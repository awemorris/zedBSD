#!/bin/sh
# Host test of the reader of the PC/AT early console's screen record.
#
#   sh tests/pcat-early-screen-host-test.sh [WORKDIR]
#   sh tests/pcat-early-screen-host-test.sh --mutations [WORKDIR]
#   EARLY_SCREEN_C=/path/to/early-screen.c sh tests/pcat-early-screen-host-test.sh [WORKDIR]
#
# Builds tests/pcat-early-screen-host-test.c with the real
# src/drivers/platform/pcat/graphics/early-screen.c under AddressSanitizer and
# UndefinedBehaviorSanitizer (-DPCAT_EARLY_SCREEN_TEST_HOOK), and runs the
# cases E1..E14 one process each under timeout.  The last line is
# "pcat-early-screen: PASS" or "pcat-early-screen: FAIL (n)"; the exit status
# is 1 on any failure.
#
# --mutations runs the mutation check: each mutation changes one thing in a
# copy of early-screen.c, and the cases must FAIL for it.  Prints "Mn: KILLED"
# or "Mn: SURVIVED"; the last line counts them; exit status 1 if one survived
# or did not apply or did not build.
#
# Nothing is deleted: every build goes to a fresh or overwritten file under
# WORKDIR (default build/tmp/pcat-early-screen, or $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MUT=0
if [ "${1:-}" = "--mutations" ]; then
	MUT=1
	shift
fi
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/pcat-early-screen}
CASE_TIMEOUT=${CASE_TIMEOUT:-20}
mkdir -p "$WORK"
SRC=src/drivers/platform/pcat/graphics/early-screen.c
READER=${EARLY_SCREEN_C:-$ROOT/$SRC}
CASES="E1 E2 E3 E4 E5 E6a E6b E7 E8 E9 E10 E11 E12 E13 E14"

# build_reader READER_C OUT: compiles the test against that early-screen.c.
# The reader is copied beside its header's directory only through -I, so the
# copy of a mutation still finds early-screen.h.
build_reader() {
	cc -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DPCAT_EARLY_SCREEN_TEST_HOOK \
	    -I"$ROOT/src/drivers/platform/pcat/graphics" -I"$ROOT/src" -I"$ROOT" \
	    "$ROOT/tests/pcat-early-screen-host-test.c" "$1" \
	    -o "$2" >"$2.build.log" 2>&1
}

# run_cases BIN LOG: runs each case under timeout; returns how many failed.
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

if [ "$MUT" = 0 ]; then
	if ! build_reader "$READER" "$WORK/test"; then
		cat "$WORK/test.build.log"
		echo "pcat-early-screen: FAIL (did not build)"
		exit 1
	fi
	run_cases "$WORK/test" "$WORK/run.log"
	nfail=$?
	cat "$WORK/run.log"
	if [ "$nfail" = 0 ]; then
		echo "pcat-early-screen: PASS"
		exit 0
	fi
	echo "pcat-early-screen: FAIL ($nfail)"
	exit 1
fi

# ---- mutations --------------------------------------------------------
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of early-screen.c and runs the cases.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/$SRC" "$WORK/$id/early-screen.c"
	perl -0pi -e "$expr" "$WORK/$id/early-screen.c"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/early-screen.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build_reader "$WORK/$id/early-screen.c" "$WORK/$id/test"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if run_cases "$WORK/$id/test" "$WORK/$id/run.log"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -o '^FAIL E[0-9a-z]*' "$WORK/$id/run.log" | sort -u | tr '\n' ' '))"
	fi
}

# M1: an odd sequence is not looked at (E8).
mutate M1 's/\tif \(\(before & 1U\) != 0U\)\n\t\treturn 0;\n//'
# M2: the sequence before and after the copy is not compared (E9).
mutate M2 's/\tif \(before != after\)\n\t\treturn 0;\n/\t(void)after;\n/'
# M3: the cursor is read once before the tries, not in each try (E12).
mutate M3 's/\tscratch->cursor_row = screen->cursor_row;\n\tscratch->cursor_column = screen->cursor_column;\n//; s/(\tcopied = 0;\n)/\tscratch->cursor_row = screen->cursor_row;\n\tscratch->cursor_column = screen->cursor_column;\n$1/'
# M4: the target is written before the copy is known good (E4, E8).
mutate M4 's/(\t\/\* Tries for one consistent copy)/\ttarget->cells[0] = 0U;\n\n$1/'
# M5: every row the record can hold is written to the target, not only its rows (E1).
mutate M5 's/row < rows;/row < PCAT_EARLY_SCREEN_ROWS;/'
# M6: the pixel format is not compared (E5).
mutate M6 's/if \(value != 1U\)/if (0)/; s/if \(value != 0U\)/if (0)/'
# M7: the size of a cell is not looked at (E13).
mutate M7 's/\tif \(value != target->cell_width\)\n\t\treturn PCAT_EARLY_SCREEN_OTHER;\n//; s/\tif \(value != target->cell_height\)\n\t\treturn PCAT_EARLY_SCREEN_OTHER;\n//'

echo "mutations: $n run, $survived survived"
[ "$survived" = 0 ]
