/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that `stty sane` gives a terminal the settings the kernel starts one
 * with, whatever they were before.
 *
 * tests/stty-sane-host-test.sh cuts set_sane() and the tables out of stty, and
 * tty_default_termios() out of the kernel's terminal layer.
 */

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <uapi/termios.h>

#define _POSIX_VDISABLE ((unsigned char)0xff)
#define kern_memset memset

#include EXTRACTED

/* The line's own settings, which sane keeps. */
#define LINE_FLAGS (CSIZE | CSTOPB | PARENB | PARODD | CLOCAL | HUPCL)

static unsigned failures;

static void check(int condition, const char *what);
static void check_from(tcflag_t bits, cc_t character);
static void check_names(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* From every setting off, and from every setting on. */
	check_from(0U, 0U);
	check_from(~(tcflag_t)0U, 'x');

	/* What sane sets can also be set by name. */
	check_names();

	/* Reports a failure. */
	if (failures != 0U) {
		printf("stty-sane-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("stty-sane-host-test: ok\n");
	return 0;
}

/* Counts and prints a check that does not hold. */
static void
check(
	int condition,
	const char *what)
{
	if (condition)
		return;

	printf("FAIL: %s\n", what);
	failures++;
}

/* Applies sane to settings with all the given bits, and compares them with a new terminal's. */
static void
check_from(
	tcflag_t bits,
	cc_t character)
{
	struct termios fresh;
	struct termios settings;

	/* The settings a terminal starts with. */
	tty_default_termios(&fresh);

	/* Settings as far from them as the bits make them. */
	memset(&settings, 0, sizeof(settings));
	settings.c_iflag = bits;
	settings.c_oflag = bits;
	settings.c_cflag = bits;
	settings.c_lflag = bits;
	memset(settings.c_cc, character, sizeof(settings.c_cc));
	settings.c_ispeed = B300;
	settings.c_ospeed = B1200;

	/* Only the bits <uapi/termios.h> names are compared: 0x80 of the output flags has no name. */
	set_sane(&settings);
	check((settings.c_iflag & 0xfffU) == (fresh.c_iflag | BRKINT), "the input modes are a new terminal's and brkint");
	check((settings.c_oflag & 0xff7fU) == fresh.c_oflag, "the output modes are a new terminal's");
	check((settings.c_lflag & 0x7ffU) == fresh.c_lflag, "the local modes are a new terminal's");

	/* The line stays as it was, with its receiver on. */
	check((settings.c_cflag & CREAD) != 0U, "the receiver is on");
	check((settings.c_cflag & LINE_FLAGS) == (bits & LINE_FLAGS), "the character size and the parity are kept");
	check(settings.c_ispeed == B300 && settings.c_ospeed == B1200, "the speeds are kept");

	/* The control characters, VMIN and VTIME among them. */
	check(memcmp(settings.c_cc, fresh.c_cc, VREPRINT + 1U) == 0, "the control characters are a new terminal's");
}

/* Checks that the two echo modes POSIX does not have are in the table of modes. */
static void
check_names(
	void)
{
	const struct stty_mode *mode;
	tcflag_t named;

	/* Gathers the local modes stty has a name for. */
	named = 0U;
	for (mode = stty_modes; mode->name != NULL; mode++) {
		if (mode->field == STTY_LOCAL)
			named |= mode->mask;
	}

	/* Every local mode of the system has one. */
	check(named == 0x7ffU, "every local mode has a name");
}
