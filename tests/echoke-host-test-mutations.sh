#!/bin/sh
# Mutation check of tests/echoke-host-test.sh.
#
#   sh tests/echoke-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/tty/tty.c or
# include/uapi/termios.h; the host test, run on the copy, must FAIL.  Prints
# `Hn: KILLED` or `Hn: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The unmutated sources must pass
# first.  The tree's sources are not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/echoke-host-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# mutate VAR SOURCE ID OLD NEW: replaces the first OLD (an exact string) with
# NEW in a copy of SOURCE and runs the host test with VAR naming the copy.
mutate() {
	var=$1
	src=$2
	id=$3
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	if ! SRC=$src OUT=$WORK/$id/copy OLD=$4 NEW=$5 /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if env "$var=$WORK/$id/copy" WORK="$WORK/$id" sh "$ROOT/tests/echoke-host-test.sh" "$ROOT" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q 'does not build' "$WORK/$id/run.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -m1 'FAIL' "$WORK/$id/run.log"))"
	fi
}

WORK="$WORK/base" sh "$ROOT/tests/echoke-host-test.sh" "$ROOT" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated sources fail"; cat "$WORK/base.log"; exit 1; }

TTY=$ROOT/src/kern/tty/tty.c
TERMIOS=$ROOT/include/uapi/termios.h

# H1: ECHOKE takes the value of ECHOCTL.
mutate TERMIOS_H "$TERMIOS" H1 '#define ECHOKE	0x00000400U' '#define ECHOKE	0x00000200U'
# H2: the rubout is done without ECHO.
mutate TTY_C "$TTY" H2 '(lflag & (ECHO | ECHOKE)) == (ECHO | ECHOKE)' '(lflag & ECHOKE) != 0'
# H3: the rubout is done for a line of any length.
mutate TTY_C "$TTY" H3 'edit_length <= TTY_ECHO_KILL_RUBOUT_MAX' 'edit_length <= 0xffffU'
# H4: the bound is larger than the echo can hold.
mutate TTY_C "$TTY" H4 '((TTY_ECHO_MAX - 4U) / 6U)' '((TTY_ECHO_MAX - 4U) / 5U)'
# H5: the rubout takes the line back without echoing it.
mutate TTY_C "$TTY" H5 '			erased = tty_edit_remove_last_locked(tty);
			tty_echo_erase(tty, result, erased);' '			erased = tty_edit_remove_last_locked(tty);
			(void)erased;'
# H6: ECHOK no longer ends the line with a new line.
mutate TTY_C "$TTY" H6 '	if ((lflag & ECHOK) != 0)
		tty_echo_append(result, '"'"'\n'"'"');
}' '}'
# H7: the rubout leaves a byte of the line behind.
mutate TTY_C "$TTY" H7 '		while (tty->input_used != tty->line_used) {
			erased' '		while (tty->input_used > tty->line_used + 1U) {
			erased'
# H8: the line is not taken back whole when the rubout is not done.
mutate TTY_C "$TTY" H8 '	tty->input_used = tty->line_used;
	if ((lflag & ECHOK) != 0)' '	if ((lflag & ECHOK) != 0)'
# H9: a control byte is wiped from one column only.
mutate TTY_C "$TTY" H9 '		width = 2U;' '		width = 1U;'
# H10: the wipe is not one backspace, a blank, a backspace.
mutate TTY_C "$TTY" H10 '		tty_echo_append(result, '"'"' '"'"');
		tty_echo_append(result, '"'"'\b'"'"');
		width--;' '		width--;'
# H11: the line is taken back from the wrong end of the ring.
mutate TTY_C "$TTY" H11 'tty->input_head = (tty->input_head + TTY_INPUT_MAX - 1U) % TTY_INPUT_MAX;' 'tty->input_head = (tty->input_head + TTY_INPUT_MAX - 2U) % TTY_INPUT_MAX;'
# H12: the head of the queue is left after the line is taken back whole.
mutate TTY_C "$TTY" H12 'tty->input_head = tty_input_index(tty, tty->line_used);
	tty->input_used = tty->line_used;' 'tty->input_used = tty->line_used;'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
