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
