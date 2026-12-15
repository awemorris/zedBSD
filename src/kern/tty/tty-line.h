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
 * As tty_line_request_make(), for a line that takes speeds from baud_min
 * to baud_max: a speed outside them is not asked for.
 *
 * tty_line_request_make() asks what this asks with baud_min
 * TTY_LINE_BAUD_MIN and baud_max UINT32_MAX.  The flow item
 * (TTY_LINE_ITEM_FLOW) is never asked for: request->wanted.flow is
 * current->flow, as for the other items left alone.
 *
 * Input: value, the terminal's settings; current, the line's settings;
 * baud_min and baud_max, the speeds the line takes, in bits per second
 * (baud_min of 1 or more, baud_max of baud_min or more); request, where
 * the request goes.  No pointer may be NULL.
 * Output: *request, as tty_line_request_make() writes it.  A speed of B0
 * asks for the hangup whatever the bounds.
 * Precondition: none; it touches no state.
 * Errors: none.  Bounds the wrong way round take no speed.
 * Reference: POSIX.1-2024 XBD 11.2.4 (Control Modes), XSH tcsetattr and
 * cfsetispeed.
 * Untrusted input: value comes from a program; any c_cflag and any speed
 * are valid and only select what is asked.
 */
void
tty_line_request_make_bounded(
	const struct termios *value,
	const struct tty_line_settings *current,
	uint32_t baud_min,
	uint32_t baud_max,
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
