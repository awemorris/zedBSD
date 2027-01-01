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
mutate TTY_C "$TTY" H3 'columns <= TTY_ECHO_RUBOUT_MAX' 'columns <= 0xffffU'
# H4: the bound is larger than the echo can hold.
mutate TTY_C "$TTY" H4 '((TTY_ECHO_MAX - 4U) / 3U)' '((TTY_ECHO_MAX - 4U) / 2U)'
# H5: the rubout takes the line back without echoing it.
mutate TTY_C "$TTY" H5 '		tty_echo_rub_out(result, columns);
	} else if' '		(void)columns;
	} else if'
# H6: ECHOK no longer ends the line with a new line.
mutate TTY_C "$TTY" H6 '	} else if ((lflag & ECHOK) != 0) {
		tty_echo_append(result, '"'"'\n'"'"');
	}' '	}'
# H7: the kill leaves a byte of the line behind.
mutate TTY_C "$TTY" H7 '	tty->input_used = tty->line_used;

	/* Wipes' '	tty->input_used = tty->line_used + 1U;

	/* Wipes'
# H8: the line is not taken back whole.
mutate TTY_C "$TTY" H8 '	tty->input_used = tty->line_used;

	/* Wipes' '
	/* Wipes'
# H9: a control byte is wiped from one column only.
mutate TTY_C "$TTY" H9 '		return 2U;
	}

	/* Succeeded: the byte is shown' '		return 1U;
	}

	/* Succeeded: the byte is shown'
# H10: the wipe is not one backspace, a blank, a backspace.
mutate TTY_C "$TTY" H10 '		tty_echo_append(result, '"'"' '"'"');
		tty_echo_append(result, '"'"'\b'"'"');
		columns--;' '		columns--;'
# H11: the line is taken back to the wrong slot of the ring.
mutate TTY_C "$TTY" H11 'return (tty->input_tail + offset) % TTY_INPUT_MAX;' 'return (tty->input_tail + offset + 1U) % TTY_INPUT_MAX;'
# H12: the head of the queue is left after the line is taken back whole.
mutate TTY_C "$TTY" H12 'tty->input_head = tty_input_index(tty, tty->line_used);
	tty->input_used = tty->line_used;

	/* Wipes' 'tty->input_used = tty->line_used;

	/* Wipes'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
