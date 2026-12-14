/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shape a received byte takes in a terminal's input queue
 * (POSIX.1-2024 XBD 11.2.2).
 *
 * It touches no terminal and no kernel state, so the same file is
 * compiled into a host test.
 */

#ifndef KERN_TTY_INPUT_H
#define KERN_TTY_INPUT_H

#include <stdint.h>

/* The most bytes one received byte becomes in the input queue. */
#define TTY_INPUT_BYTES_MAX 3U

/*
 * Gives the bytes a received data byte is queued as, under the input
 * flags iflag (a c_iflag value), and returns their count, 1 or 2.
 *
 * byte has already been stripped under ISTRIP.  With PARMRK set and
 * IGNPAR and ISTRIP clear, 0xff is doubled so that a reader can tell it
 * from the start of a mark.
 */
unsigned
tty_input_data_bytes(
	unsigned iflag,
	uint8_t byte,
	uint8_t bytes[TTY_INPUT_BYTES_MAX]);

#endif
