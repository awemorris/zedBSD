/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The output processing of a terminal (POSIX.1-2024 XBD 11.2.3).
 *
 * It turns one byte a program writes into the bytes the terminal is sent,
 * keeps the column the terminal's cursor is in, and names the delay the
 * byte asks for.  It touches no terminal and no kernel state, so the same
 * file is compiled into a host test.
 */

#ifndef KERN_TTY_OUTPUT_H
#define KERN_TTY_OUTPUT_H

#include <stdint.h>

#include "tty-column.h"

/*
 * The most bytes one byte becomes: a newline sent as a carriage return
 * and a newline with six fill characters, or a tab as eight spaces.
 */
#define TTY_OUTPUT_STEP_MAX 16U

/* What one written byte becomes. */
struct tty_output_step {
	uint8_t bytes[TTY_OUTPUT_STEP_MAX];
	unsigned length;
	unsigned delay_milliseconds;
};

/*
 * Processes one byte under the output flags oflag (a c_oflag value).
 *
 * column is the terminal's column before the byte and is updated, as
 * tty_column_advance() counts characters.  With OPOST clear the byte passes
 * as it is and the column is left alone.
 * delay_milliseconds is the timed delay to keep after the bytes are sent;
 * it is zero under OFILL, where fill characters stand in for it.
 */
void
tty_output_process(
	unsigned oflag,
	struct tty_column *column,
	uint8_t byte,
	struct tty_output_step *step);

#endif
