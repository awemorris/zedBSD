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

/* The length of a break for a duration of 0, and the unit of a nonzero one, in milliseconds. */
#define TTY_PORT_BREAK_UNIT_MS		250U

/* The most durations of the unit that a break lasts; a longer request is held to it. */
#define TTY_PORT_BREAK_UNITS_MAX	10U

/*
 * Makes a ring empty.
 *
 * The bytes are left as they are: only those from tail on, used of them,
 * are read.
 */
void
tty_port_ring_init(
	struct tty_port_ring *ring)
{
	/* Empties the ring. */
	ring->head = 0;
	ring->tail = 0;
	ring->used = 0;
}

/*
 * Reports how many more bytes a ring holds.
 */
unsigned
tty_port_ring_room(
	const struct tty_port_ring *ring)
{
	return TTY_PORT_OUTPUT_MAX - ring->used;
}

/*
 * Reports how many bytes a ring holds.
 */
unsigned
tty_port_ring_used(
	const struct tty_port_ring *ring)
{
	return ring->used;
}

/*
 * Appends bytes to a ring, as many as it has room for.
 *
 * Only the first bytes that fit are taken; the caller keeps the rest.
 */
unsigned
tty_port_ring_put(
	struct tty_port_ring *ring,
	const uint8_t *bytes,
	unsigned count)
{
	unsigned room;
	unsigned taken;
	unsigned index;

	/* Takes as many bytes as there is room for. */
	room = TTY_PORT_OUTPUT_MAX - ring->used;
	taken = count;
	if (taken > room)
		taken = room;

	/* Writes each byte at the head, wrapping at the end. */
	for (index = 0; index < taken; index++) {
		ring->bytes[ring->head] = bytes[index];
		ring->head++;
		if (ring->head == TTY_PORT_OUTPUT_MAX)
			ring->head = 0;
	}
	ring->used += taken;

	/* Reports how many were taken. */
	return taken;
}

/*
 * Removes the oldest bytes of a ring.
 *
 * What does not fit in out stays in the ring.
 */
unsigned
tty_port_ring_take(
	struct tty_port_ring *ring,
	uint8_t *out,
	unsigned capacity)
{
	unsigned removed;
	unsigned index;

	/* Removes at most what is held and what out has room for. */
	removed = capacity;
	if (removed > ring->used)
		removed = ring->used;

	/* Copies each byte from the tail, wrapping at the end. */
	for (index = 0; index < removed; index++) {
		out[index] = ring->bytes[ring->tail];
		ring->tail++;
		if (ring->tail == TTY_PORT_OUTPUT_MAX)
			ring->tail = 0;
	}
	ring->used -= removed;

	/* Reports how many were removed. */
	return removed;
}

/*
 * Discards every byte of a ring.
 */
void
tty_port_ring_clear(
	struct tty_port_ring *ring)
{
	/* Empties the ring. */
	ring->head = 0;
	ring->tail = 0;
	ring->used = 0;
}

/*
 * Decides whether an open of a port goes on, waits or fails.
 *
 * Values referenced: POSIX.1-2024 XBD 11.1.1 (an open of a terminal waits
 * for the carrier unless CLOCAL is set or the open is nonblocking).
 */
enum tty_port_open_action
tty_port_open_decide(
	int live,
	unsigned cflag,
	unsigned modem_lines,
	int nonblocking)
{
	/* A port that is no longer registered cannot be opened. */
	if (live == 0)
		return TTY_PORT_OPEN_REFUSE;

	/* A line that ignores the carrier needs none. */
	if ((cflag & CLOCAL) != 0)
		return TTY_PORT_OPEN_NOW;

	/* A raised carrier needs no wait. */
	if ((modem_lines & TTY_MODEM_DCD) != 0)
		return TTY_PORT_OPEN_NOW;

	/* An open that must not sleep goes on without the carrier. */
	if (nonblocking != 0)
		return TTY_PORT_OPEN_NOW;

	/* Waits for the carrier to rise. */
	return TTY_PORT_OPEN_WAIT;
}

/*
 * Decides what a change of the modem lines means.
 *
 * Values referenced: POSIX.1-2024 XBD 11.1.10 (a terminal is hung up when
 * the carrier is lost, unless CLOCAL is set).
 */
enum tty_port_carrier_action
tty_port_carrier_change(
	unsigned old_lines,
	unsigned new_lines,
	unsigned cflag)
{
	unsigned was_raised;
	unsigned is_raised;

	/* Reads only the carrier line of each state. */
	was_raised = old_lines & TTY_MODEM_DCD;
	is_raised = new_lines & TTY_MODEM_DCD;

	/* A carrier that rose lets the waiting opens go on. */
	if (was_raised == 0 && is_raised != 0)
		return TTY_PORT_CARRIER_RAISED;

	/* A carrier that was and is not changes nothing for a line that ignores it. */
	if (was_raised == 0 || is_raised != 0)
		return TTY_PORT_CARRIER_NONE;
	if ((cflag & CLOCAL) != 0)
		return TTY_PORT_CARRIER_NONE;

	/* A carrier that fell on a line that watches it hangs the terminal up. */
	return TTY_PORT_CARRIER_HANGUP;
}

/*
 * Decides whether one more received byte may go to an input queue.
 *
 * The byte is taken only when the queue surely has room for all it may
 * become, so nothing is lost by taking it.
 */
enum tty_port_input_action
tty_port_input_admit(
	unsigned input_used,
	unsigned line_used,
	unsigned capacity,
	unsigned lflag)
{
	unsigned need;
	unsigned room;

	/* A canonical queue also keeps room for the end of the line. */
	need = TTY_PORT_INPUT_COST_MAX;
	if ((lflag & ICANON) != 0)
		need++;

	/* Takes the byte when the room left holds all it may become; a queue over its capacity has none. */
	if (input_used <= capacity) {
		room = capacity - input_used;
		if (room >= need)
			return TTY_PORT_INPUT_TAKE;
	}

	/* A canonical queue with no completed line has no reader to make room: the byte is dropped as it comes. */
	if ((lflag & ICANON) != 0 && line_used == 0)
		return TTY_PORT_INPUT_DISCARD;

	/* A reader will make room, so the byte waits. */
	return TTY_PORT_INPUT_WAIT;
}

/*
 * Reports how long a break lasts.
 *
 * Values referenced: POSIX.1-2024 XSH tcsendbreak (a zero duration lasts
 * at least 0.25 seconds and not more than 0.5 seconds; a nonzero one is
 * implementation-defined).  A nonzero duration lasts that many units of
 * 0.25 seconds, up to a limit.
 */
unsigned
tty_port_break_milliseconds(
	int duration)
{
	unsigned units;

	/* A negative duration sends no break. */
	if (duration < 0)
		return 0;

	/* A zero duration is one unit. */
	if (duration == 0)
		return TTY_PORT_BREAK_UNIT_MS;

	/* A long duration is held to the limit. */
	if ((unsigned)duration > TTY_PORT_BREAK_UNITS_MAX)
		return TTY_PORT_BREAK_UNIT_MS * TTY_PORT_BREAK_UNITS_MAX;

	/* Lasts as many units as asked. */
	units = (unsigned)duration;
	return TTY_PORT_BREAK_UNIT_MS * units;
}
