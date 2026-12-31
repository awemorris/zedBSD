#!/bin/sh
# Host test of the x86_64 early console's output ownership.
#
#   sh tests/pcat-cons-ownership-host-test.sh [WORKDIR]
#   sh tests/pcat-cons-ownership-host-test.sh --mutations [WORKDIR]
#   CONS_C=/path/to/cons.c sh tests/pcat-cons-ownership-host-test.sh [WORKDIR]
#
# Builds tests/pcat-cons-ownership-host-test.c with the real
# src/hal/x86_64/bsp-pcat/cons.c (-DKERN_CONSOLE_OUTPUT_TEST) and runs the
# cases T1..T26 one process each under timeout, then checks that the stopping
# paths call pcat_cons_output_abandon() and the fatal reports call
# pcat_cons_output_fatal() (S1), and that the corner the console paints over
# the progress marks is as large as the one the loader draws them in (S2).
# The last line is "pcat-cons-ownership: PASS"
# or "pcat-cons-ownership: FAIL (n)"; the exit status is 1 on any failure.
#
# CONS_C names another cons.c to build instead (for example the one from a
# commit before the fix: `git show <sha>:src/hal/x86_64/bsp-pcat/cons.c`);
# the static checks are skipped for it.  T1 and T2 must FAIL on the unfixed
# one.
#
# --mutations runs the mutation check: each mutation changes one thing in a
# copy of cons.c, and the cases must FAIL for it.  Prints "Mn: KILLED" or
# "Mn: SURVIVED"; the last line counts them; exit status 1 if one survived or
# did not apply or did not build.
#
# Nothing is deleted: every build goes to a fresh or overwritten file under
# WORKDIR (default build/tmp/pcat-cons-ownership, or $TMPDIR when set).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
MUT=0
if [ "${1:-}" = "--mutations" ]; then
	MUT=1
	shift
fi
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/pcat-cons-ownership}
CASE_TIMEOUT=${CASE_TIMEOUT:-20}
mkdir -p "$WORK"
CONS=${CONS_C:-$ROOT/src/hal/x86_64/bsp-pcat/cons.c}
CASES="T1 T2 T3 T4 T5 T6 T7 T8 T9 T10 T11 T12 T13 T14 T15 T16 T17 T18 T19 T20 T21 T22 T23 T24 T25 T26"

# build_cons CONS_C OUT: compiles the test against that cons.c.
build_cons() {
	cc -std=gnu11 -O1 -g -Wall -Wextra -DKERN_CONSOLE_OUTPUT_TEST \
	    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/src/hal/x86_64" \
	    -I"$ROOT/src/hal/x86_64/bsp-pcat" -I"$ROOT" \
	    "$ROOT/tests/pcat-cons-ownership-host-test.c" "$1" \
	    "$ROOT/src/hal/x86_64/bsp-pcat/early-log.c" \
	    "$ROOT/src/hal/x86_64/bsp-pcat/handoff-validation.c" \
	    "$ROOT/src/drivers/generic/text-draw.c" \
	    "$ROOT/bootloader/common/gallant-font.c" \
	    -lpthread -o "$2" >"$2.build.log" 2>&1
}

# run_cases BIN LOG: runs each case under timeout; prints the cases that failed.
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

# static_checks: the stopping paths abandon and the fatal reports mark (S1).
static_checks() {
	fails=0
	check() {
		# check FILE PATTERN MIN
		got=$(grep -c "$2" "$ROOT/$1")
		if [ "$got" -lt "$3" ]; then
			echo "FAIL S1: $1 has $got of '$2', want at least $3"
			fails=$((fails + 1))
		fi
	}
	check src/hal/x86_64/smp.c 'pcat_cons_output_abandon()' 2
	# The stops that lose the guard halt through one helper that abandons.
	check src/hal/x86_64/lib.c 'pcat_cons_output_abandon()' 1
	check src/hal/x86_64/lib.c 'fatal_halt_abandoned()' 4
	check src/hal/x86_64/lib.c 'pcat_cons_output_fatal()' 2
	check src/hal/x86_64/int.c 'pcat_cons_output_fatal()' 2
	check src/hal/x86_64/nmi.c 'pcat_cons_output_fatal()' 1
	# hal_cpu_park abandons before it halts.
	if ! awk '/^hal_cpu_park\(/ { on = 1 } on && /pcat_cons_output_abandon\(\)/ { ok = 1 } on && /asm_hlt\(\)/ { exit !ok }' \
	    "$ROOT/src/hal/x86_64/smp.c"; then
		echo "FAIL S1: hal_cpu_park does not abandon before it halts"
		fails=$((fails + 1))
	fi
	# define FILE NAME: the number a source file defines NAME as.
	define() {
		awk -v name="$2" '$1 == "#define" && $2 == name { sub(/U$/, "", $3); print $3 }' "$ROOT/$1"
	}
	width=$(define bootloader/include/amd64-handoff.h ZBL6_PROGRESS_MARKS_WIDTH)
	height=$(define bootloader/include/amd64-handoff.h ZBL6_PROGRESS_MARKS_HEIGHT)
	panel_width=$(define bootloader/uefi/bootx64.c DIAGNOSTIC_PANEL_WIDTH)
	panel_height=$(define bootloader/uefi/bootx64.c DIAGNOSTIC_PANEL_HEIGHT)
	mark_row=$(define bootloader/uefi/bootx64.c SMALL_MARK_STATUS_ROW)
	mark_height=$(define bootloader/uefi/bootx64.c SMALL_MARK_HEIGHT)
	if [ -z "$width" ] || [ -z "$height" ] || [ -z "$panel_width" ] || [ -z "$panel_height" ] ||
	    [ -z "$mark_row" ] || [ -z "$mark_height" ] || [ "$width" != "$panel_width" ] ||
	    [ "$height" != "$((mark_row + mark_height))" ] || [ "$panel_height" -gt "$height" ]; then
		echo "FAIL S2: the marks' corner is ${width}x$height, the loader's panel ${panel_width}x$panel_height and marks to $mark_row+$mark_height"
		fails=$((fails + 1))
	fi
	return $fails
}

if [ "$MUT" = 0 ]; then
	if ! build_cons "$CONS" "$WORK/test"; then
		cat "$WORK/test.build.log"
		echo "pcat-cons-ownership: FAIL (did not build)"
		exit 1
	fi
	run_cases "$WORK/test" "$WORK/run.log"
	nfail=$?
	cat "$WORK/run.log"
	if [ -z "${CONS_C:-}" ]; then
		static_checks
		nfail=$((nfail + $?))
	fi
	if [ "$nfail" = 0 ]; then
		echo "pcat-cons-ownership: PASS"
		exit 0
	fi
	echo "pcat-cons-ownership: FAIL ($nfail)"
	exit 1
fi

# ---- mutations --------------------------------------------------------
SRC=src/hal/x86_64/bsp-pcat/cons.c
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of cons.c and runs the cases.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/$SRC" "$WORK/$id/cons.c"
	perl -0pi -e "$expr" "$WORK/$id/cons.c"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/cons.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build_cons "$WORK/$id/cons.c" "$WORK/$id/test"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if run_cases "$WORK/$id/test" "$WORK/$id/run.log"; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") failures: $(grep -o '^FAIL T[0-9]*' "$WORK/$id/run.log" | sort -u | tr '\n' ' '))"
	fi
}

# M1: abandon (what hal_cpu_park calls) gives up nothing.
mutate M1 's/while \(\(uint32_t\)observed != 0 && \(uint32_t\)\(observed >> 32\) == cpu\) \{/while (0) {/'
# M2: the lockless mark is not sticky (a later wait waits for the bound again).
mutate M2 's/\tif \(__atomic_load_n\(&console_output_lockless, __ATOMIC_ACQUIRE\) != 0\)\n\t\treturn 1;\n//'
# M3: the bound is never reached.
mutate M3 's/if \(\*spins >= CONSOLE_FATAL_WAIT_SPINS\)\n\t\treturn 1;//; s/return now - \*start >= CONSOLE_FATAL_WAIT_TSC;/return 0;/'
# M4: the wait is bounded without a fatal mark.
mutate M4 's/__atomic_load_n\(&console_output_fatal,\n\t\t\t    __ATOMIC_ACQUIRE\) != 0 &&\n\t\t\t    //'
# M5: an unowned token's end still releases (takes) the ownership word.
mutate M5 's/if \(token\.unowned\) \{/if (0) {/'
# M6: abandon clears the console whoever holds it.
mutate M6 's/while \(\(uint32_t\)observed != 0 && \(uint32_t\)\(observed >> 32\) == cpu\) \{/while ((uint32_t)observed != 0) {/'

# M7: the fatal report does not look at the kernel's console (T7).
mutate M7 's/\tif \(__atomic_load_n\(&kernel_putc, __ATOMIC_ACQUIRE\) != NULL\)\n\t\treturn;\n//'
# M8: a log that lost characters is drawn too (T8).
mutate M8 's/\tif \(early_log\.lost != 0\)\n\t\treturn;\n//'
# M9: the redraw is recorded in the log again (T6).
mutate M9 's/while \(start < early_log\.used\)\n\t\tputc_locked\(\(unsigned char\)early_log\.text\[start\+\+\]\);/{ uint32_t e = early_log.used; while (start < e) { int c = early_log.text[start++]; pcat_early_log_put(&early_log, c); putc_locked(c); } }/'
# M10: the splash is not stopped (T6, T8).
mutate M10 's/\tdrv_pcat_splash_stop\(\);\n//'
# M11: the console stays suspended after the reveal (T6, T8).
mutate M11 's/__atomic_store_n\(&console_suspended, 0, __ATOMIC_RELEASE\);/(void)0;/'


# M12: a recursion does not make the sequence odd (T13).
mutate M12 's/\t\t\tearly_screen_enter_locked\(\);\n\t\t\treturn token;/\t\t\tif (depth == 0)\n\t\t\t\tearly_screen_enter_locked();\n\t\t\treturn token;/'
# M13: the release does not publish the cursor (T12, T16).
mutate M13 's/\t__atomic_store_n\(&early_screen\.cursor_row, cursor_row, __ATOMIC_RELAXED\);\n\t__atomic_store_n\(&early_screen\.cursor_column, cursor_column, __ATOMIC_RELAXED\);\n//'
# M14: the release makes the sequence the next value, not the next even one (T13).
mutate M14 's/\(sequence \| 1U\) \+ 1U,/sequence + 1U,/'
# M15: the entry always adds one, also to an odd sequence (T13).
mutate M15 's/if \(\(sequence & 1U\) == 0U\) \{\n\t\t__atomic_store_n\(&early_screen\.sequence,/if (1) {\n\t\t__atomic_store_n(&early_screen.sequence,/'
# M16: the height of the framebuffer is not compared (T17).
mutate M16 's/\tif \(candidate->height < PCAT_CONS_LEAST_HEIGHT\)\n\t\treturn 0;\n//'
# M17: the reset does not paint the screen (T6, T11, T19).
mutate M17 's/\t\tdrv_text_fill\(&console_surface, 0U, 0U, console_surface\.width, console_surface\.height, paper\);\n\t\tblank/\t\tblank/'
# M18: the cursor's old cell is not drawn again when it moves (T21).
mutate M18 's/\t\tif \(framebuffer_cursor_drawn\)\n\t\t\tcell_draw_locked\(drawn_cursor_row, drawn_cursor_column, 0\);\n//'
# M19: a suspended console scrolls (T19).
mutate M19 's/\tif \(console_suspended\)\n\t\treturn 1U;\n\n\t\/\* Moves/\t\/* Moves/'
# M20: a scroll moves the cells and draws nothing (T18).
mutate M20 's/drv_text_scroll\(&console_surface,/drv_text_scroll(NULL,/'
# M21: a fatal report on a console that drew paints nothing (T20).
mutate M21 's/\t\tconsole_fatal_painted = 1;\n\t\trepaint_locked\(\);\n/\t\tconsole_fatal_painted = 1;\n/'
# M22: every fatal report paints again (T20).
mutate M22 's/\tif \(!console_fatal_painted &&\n\t    !console_suspended &&/\tif (!console_suspended &&/'

# M23: a fatal report after a stop inside a scroll does not finish the line change (T23).
mutate M23 's/\tif \(!console_suspended && cursor_row >= console_rows\)\n\t\tnewline_locked\(\);\n//'

# M24: a full framebuffer console moves up one row at a time (T16).
mutate M24 's/#define PCAT_CONS_SCROLL_ROWS\t8U/#define PCAT_CONS_SCROLL_ROWS\t1U/'

echo "mutations: $n run, $survived survived"
[ "$survived" = 0 ]
