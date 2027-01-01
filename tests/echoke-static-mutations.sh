#!/bin/sh
# Mutation check of tests/echoke-static-test.sh.
#
#   sh tests/echoke-static-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/tty/tty.c or
# include/uapi/termios.h; the static test, run with that copy, must FAIL (its
# log holds a "FAIL:" line).  Prints `En: KILLED` or `En: SURVIVED` and a last
# line with the count; exits 1 if any mutation survived or did not apply.  The
# unmutated sources must pass first.  The tree's sources are not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/echoke-static-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# mutate VAR SOURCE ID OLD NEW: replaces the first OLD (an exact string) with
# NEW in a copy of SOURCE and runs the static test with VAR naming the copy.
mutate() {
	var=$1
	src=$2
	id=$3
	n=$((n + 1))
	if ! SRC=$src OUT=$WORK/$id.copy OLD=$4 NEW=$5 /usr/bin/python3 -I -c '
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
	if env "$var=$WORK/$id.copy" sh "$ROOT/tests/echoke-static-test.sh" "$ROOT" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL: ' "$WORK/$id.log"; then
		echo "$id: KILLED ($(grep -m1 '^FAIL: ' "$WORK/$id.log"))"
	else
		echo "$id: FAILED WITHOUT A CHECK"
		survived=$((survived + 1))
	fi
}

sh "$ROOT/tests/echoke-static-test.sh" "$ROOT" >"$WORK/base.log" 2>&1 ||
	{ echo "unmutated sources fail"; cat "$WORK/base.log"; exit 1; }

TTY=$ROOT/src/kern/tty/tty.c
TERMIOS=$ROOT/include/uapi/termios.h

# E1: ECHOKE takes the value of ECHOCTL.
mutate TERMIOS_H "$TERMIOS" E1 '#define ECHOKE	0x00000400U' '#define ECHOKE	0x00000200U'
# E2: the rubout is done without ECHO.
mutate TTY_C "$TTY" E2 '(lflag & (ECHO | ECHOKE)) == (ECHO | ECHOKE)' '(lflag & ECHOKE) != 0'
# E3: the rubout is done for a line of any length.
mutate TTY_C "$TTY" E3 'columns <= TTY_ECHO_RUBOUT_MAX' '1'
# E4: the bound is larger than the echo can hold.
mutate TTY_C "$TTY" E4 '((TTY_ECHO_MAX - 4U) / 3U)' '((TTY_ECHO_MAX - 4U) / 2U)'
# E5: the rubout takes the line back without echoing it.
mutate TTY_C "$TTY" E5 '		tty_echo_rub_out(result, columns);
	} else if' '		(void)columns;
	} else if'
# E6: ECHOK no longer ends the line with a new line.
mutate TTY_C "$TTY" E6 '	} else if ((lflag & ECHOK) != 0) {
		tty_echo_append(result, '"'"'\n'"'"');
	}' '	}'
# E7: the columns of the line are not counted.
mutate TTY_C "$TTY" E7 'column = tty_edit_column(tty);
	columns = 0;' 'column = 0;
	columns = 0;'
# E8: the line is no longer taken back whole.
mutate TTY_C "$TTY" E8 '	tty->input_used = tty->line_used;

	/* Wipes' '
	/* Wipes'
# E9: the kill character does not go through the function that wipes.
mutate TTY_C "$TTY" E9 '		tty_kill_line_locked(tty, result);
		break;' '		tty->input_used = tty->line_used;
		break;'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
