#!/bin/sh
# Host test of which speeds a terminal's settings may carry: the two functions
# of src/kern/tty/tty.c that decide it, taken from the source and run.
#
#   sh tests/tty-termios-speed-host-test.sh [WORKDIR]
#
# Environment: CC (default cc) and TTY_C, a copy of tty.c to test.  A failed
# check prints a line starting with "FAIL:"; the last line is
# `tty-termios-speed-host-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tests/tty-termios-speed}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
mkdir -p "$WORK" || exit 1

# Takes each function from its name to its closing brace.
{
	cat <<'C'
#include <stddef.h>
#include <stdio.h>
#include <termios.h>

C
	for name in tty_speed_named tty_termios_valid; do
		echo "static int"
		sed -n "/^$name(\$/,/^}/p" "$TTY_C"
	done
	cat <<'C'

/* Checks one pair of speeds asked for on a terminal that reports the speed now. */
static int
check(
	speed_t input,
	speed_t output,
	speed_t now,
	int expected)
{
	struct termios value = { 0 };
	struct termios current = { 0 };
	int valid;

	value.c_ispeed = input;
	value.c_ospeed = output;
	current.c_ispeed = now;
	current.c_ospeed = now;
	valid = tty_termios_valid(&value, &current);
	if (valid == expected)
		return 0;

	printf("FAIL: in %u out %u on a terminal at %u: %d, not %d\n",
	       (unsigned)input, (unsigned)output, (unsigned)now, valid, expected);
	return 1;
}

int
main(void)
{
	int failed;

	/* The speed a line runs at is accepted though it has no name. */
	failed = check(1500000U, 1500000U, 1500000U, 1);
	failed |= check(B0, 1500000U, 1500000U, 1);

	/* A speed with a name is accepted whatever the line runs at. */
	failed |= check(B115200, B115200, 1500000U, 1);
	failed |= check(B9600, B9600, B115200, 1);

	/* Another speed with no name is refused, in either place. */
	failed |= check(1500001U, 1500001U, 1500000U, 0);
	failed |= check(1500000U, 1500000U, B115200, 0);
	failed |= check(1500001U, B115200, B115200, 0);
	failed |= check(B115200, 1500001U, B115200, 0);

	printf("tty-termios-speed-host-test: %s\n", failed != 0 ? "FAIL" : "PASS");
	return failed;
}
C
} > "$WORK/test.c"
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -o "$WORK/test" "$WORK/test.c" || exit 1

# The settings compared with must be the ones TCGETS reports, the line's own included.
body=$(sed -n '/^tty_ioctl_instance($/,/^}/p' "$TTY_C" | sed -n '/case TCSETS:/,/case TIOCGWINSZ:/p')
case $body in
*'tty_line_get_termios(tty, &current_termios);'*'tty_termios_valid(&termios_value, &current_termios)'*) ;;
*)
	echo "FAIL: TCSETS does not compare with the settings the line reports"
	echo "tty-termios-speed-host-test: FAIL"
	exit 1
	;;
esac
"$WORK/test"
