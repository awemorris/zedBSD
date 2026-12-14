/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shape a received byte takes in a terminal's input queue.
 *
 * Under PARMRK a reader can be told of a received error by a mark, the
 * bytes 0xff and 0x00 in front of the byte concerned.  So that a data
 * byte of 0xff is not taken for the start of a mark, it is queued twice.
 */

#include <uapi/termios.h>

#include "tty-input.h"

/* The data byte that would start a mark, and so is doubled. */
#define TTY_INPUT_MARK_BYTE 0xffU

/*
 * Gives the bytes a received data byte is queued as.
 *
 * The caller has already stripped the byte under ISTRIP, which is why a
 * set ISTRIP leaves nothing to double: no stripped byte is 0xff.
 */
unsigned
tty_input_data_bytes(
	unsigned iflag,
	uint8_t byte,
	uint8_t bytes[TTY_INPUT_BYTES_MAX])
{
	/* The byte itself is always the first one queued. */
	bytes[0] = byte;

	/* Only 0xff can be mistaken for the start of a mark. */
	if (byte != TTY_INPUT_MARK_BYTE)
		return 1;

	/* Without PARMRK no mark exists, so nothing needs telling apart. */
	if ((iflag & PARMRK) == 0)
		return 1;

	/* With IGNPAR a received error is dropped, so no mark is queued either. */
	if ((iflag & IGNPAR) != 0)
		return 1;

	/* A stripped byte cannot be 0xff; the case is kept for a caller that did not strip. */
	if ((iflag & ISTRIP) != 0)
		return 1;

	/* Doubles the byte so a reader can tell it from the start of a mark. */
	bytes[1] = byte;

	/* Reports that the byte takes two places in the queue. */
	return 2;
}

/*
 * Decides what becomes of a byte a line received with an error.
 *
 * A break is dropped under IGNBRK, turns into an interrupt under BRKINT
 * and otherwise reaches the reader as a null byte.  A parity error
 * (checked only under INPCK) and a framing error are dropped under
 * IGNPAR, and otherwise reach the reader as a null byte, or as a mark
 * under PARMRK.  An overrun loses other bytes, not this one, so this one
 * is still good data.
 */
enum tty_input_action
tty_input_error_bytes(
	unsigned iflag,
	uint8_t byte,
	enum tty_line_error error,
	uint8_t bytes[TTY_INPUT_BYTES_MAX],
	unsigned *count)
{
	/* No byte is queued unless a decision below says so. */
	*count = 0;

	/* A byte with no error is data like any other. */
	if (error == TTY_LINE_ERROR_NONE)
		return TTY_INPUT_ACTION_DATA;

	/* An overrun is not this byte's fault, so the byte is data too. */
	if (error == TTY_LINE_ERROR_OVERRUN)
		return TTY_INPUT_ACTION_DATA;

	/* Decides a break (XBD 11.2.2): ignored, an interrupt, or a mark or null byte. */
	if (error == TTY_LINE_ERROR_BREAK) {
		/* IGNBRK drops the break. */
		if ((iflag & IGNBRK) != 0)
			return TTY_INPUT_ACTION_DROP;

		/* BRKINT turns the break into an interrupt. */
		if ((iflag & BRKINT) != 0)
			return TTY_INPUT_ACTION_INTERRUPT;

		/* A mark of 0xff 0x00 then the null byte the break stands for. */
		if ((iflag & PARMRK) != 0) {
			bytes[0] = TTY_INPUT_MARK_BYTE;
			bytes[1] = 0;
			bytes[2] = 0;
			*count = 3;

			/* Succeeded: the reader sees the mark and the null byte. */
			return TTY_INPUT_ACTION_LITERAL;
		}

		/* Without a mark the reader sees one null byte. */
		bytes[0] = 0;
		*count = 1;

		/* Succeeded: the reader sees a null byte. */
		return TTY_INPUT_ACTION_LITERAL;
	}

	/* A parity error is checked only under INPCK; without it the byte is data. */
	if (error == TTY_LINE_ERROR_PARITY) {
		if ((iflag & INPCK) == 0)
			return TTY_INPUT_ACTION_DATA;
	}

	/* A byte in error is dropped under IGNPAR. */
	if ((iflag & IGNPAR) != 0)
		return TTY_INPUT_ACTION_DROP;

	/* Under PARMRK the reader sees a mark and the byte as received. */
	if ((iflag & PARMRK) != 0) {
		bytes[0] = TTY_INPUT_MARK_BYTE;
		bytes[1] = 0;
		bytes[2] = byte;
		*count = 3;

		/* Succeeded: the reader sees the mark and the byte. */
		return TTY_INPUT_ACTION_LITERAL;
	}

	/* Without a mark the reader sees one null byte. */
	bytes[0] = 0;
	*count = 1;

	/* Succeeded: the reader sees a null byte. */
	return TTY_INPUT_ACTION_LITERAL;
}
