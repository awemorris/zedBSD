/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The translation between a terminal's control modes and the settings of
 * the serial line it is shown on (POSIX.1-2024 XBD 11.2.4).
 *
 * It touches no terminal and no kernel state, so the same file is
 * compiled into a host test.
 */

#ifndef KERN_TTY_LINE_H
#define KERN_TTY_LINE_H

#include <uapi/termios.h>

#include "kern/tty.h"

/* The control modes the line keeps for every terminal shown on it. */
#define TTY_LINE_SOFT_CFLAG	(CREAD | HUPCL | CLOCAL)

/* The lowest speed a line is set to. */
#define TTY_LINE_BAUD_MIN	9600U

/* What a terminal's settings ask of its line. */
struct tty_line_request {
	struct tty_line_settings wanted;
	unsigned items;
	unsigned soft_cflag;
	int hangup;
};

/*
 * Works out what value asks of a line whose settings are current: the
 * items that differ and can be asked for, the soft control modes, and
 * whether the modem lines go down (a speed of B0).
 */
void
tty_line_request_make(
	const struct termios *value,
	const struct tty_line_settings *current,
	struct tty_line_request *request);

/*
 * Writes the line's settings into value: the character size, stop bits
 * and parity of c_cflag, the soft control modes, and both speeds (B0
 * while hungup is nonzero).  The rest of value is left alone.
 */
void
tty_line_fill_termios(
	struct termios *value,
	const struct tty_line_settings *current,
	unsigned soft_cflag,
	int hungup);

#endif
