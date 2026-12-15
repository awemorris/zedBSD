/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decisions of a serial port's terminal that need no lock and no
 * sleep: the output ring, the open and the carrier, the room of the input
 * queue, and the length of a break.
 */

#include <uapi/termios.h>

#include "tty-port-logic.h"

/*
 * Makes a ring empty.
 *
 * Not implemented yet.
 */
void
tty_port_ring_init(
	struct tty_port_ring *ring)
{
	(void)ring;

	/* Not implemented yet. */
}

/*
 * Reports how many more bytes a ring holds.
 *
 * Not implemented yet.
 */
unsigned
tty_port_ring_room(
	const struct tty_port_ring *ring)
{
	(void)ring;

	/* Not implemented yet. */
	return 0;
}

/*
 * Reports how many bytes a ring holds.
 *
 * Not implemented yet.
 */
unsigned
tty_port_ring_used(
	const struct tty_port_ring *ring)
{
	(void)ring;

	/* Not implemented yet. */
	return 0;
}

/*
 * Appends bytes to a ring, as many as it has room for.
 *
 * Not implemented yet.
 */
unsigned
tty_port_ring_put(
	struct tty_port_ring *ring,
	const uint8_t *bytes,
	unsigned count)
{
	(void)ring;
	(void)bytes;
	(void)count;

	/* Not implemented yet. */
	return 0;
}

/*
 * Removes the oldest bytes of a ring.
 *
 * Not implemented yet.
 */
unsigned
tty_port_ring_take(
	struct tty_port_ring *ring,
	uint8_t *out,
	unsigned capacity)
{
	(void)ring;
	(void)out;
	(void)capacity;

	/* Not implemented yet. */
	return 0;
}

/*
 * Discards every byte of a ring.
 *
 * Not implemented yet.
 */
void
tty_port_ring_clear(
	struct tty_port_ring *ring)
{
	(void)ring;

	/* Not implemented yet. */
}

/*
 * Decides whether an open of a port goes on, waits or fails.
 *
 * Not implemented yet.
 */
enum tty_port_open_action
tty_port_open_decide(
	int live,
	unsigned cflag,
	unsigned modem_lines,
	int nonblocking)
{
	(void)live;
	(void)cflag;
	(void)modem_lines;
	(void)nonblocking;

	/* Not implemented yet. */
	return TTY_PORT_OPEN_REFUSE;
}

/*
 * Decides what a change of the modem lines means.
 *
 * Not implemented yet.
 */
enum tty_port_carrier_action
tty_port_carrier_change(
	unsigned old_lines,
	unsigned new_lines,
	unsigned cflag)
{
	(void)old_lines;
	(void)new_lines;
	(void)cflag;

	/* Not implemented yet. */
	return TTY_PORT_CARRIER_NONE;
}

/*
 * Decides whether one more received byte may go to an input queue.
 *
 * Not implemented yet.
 */
enum tty_port_input_action
tty_port_input_admit(
	unsigned input_used,
	unsigned line_used,
	unsigned capacity,
	unsigned lflag)
{
	(void)input_used;
	(void)line_used;
	(void)capacity;
	(void)lflag;

	/* Not implemented yet. */
	return TTY_PORT_INPUT_WAIT;
}

/*
 * Reports how long a break lasts.
 *
 * Not implemented yet.
 */
unsigned
tty_port_break_milliseconds(
	int duration)
{
	(void)duration;

	/* Not implemented yet. */
	return 0;
}
