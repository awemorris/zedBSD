/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decisions of a serial port's terminal that need no lock and no
 * sleep: the ring of output a port holds for its driver, whether an open
 * goes on or waits for the carrier, what a change of the carrier means,
 * whether one more received byte fits the input queue, and how long a
 * break lasts.
 *
 * It touches no terminal and no kernel state, so the same file is
 * compiled into a host test.  Every function takes the values it decides
 * on as arguments; the caller holds whatever lock guards them.
 *
 * Conventions: the C of the kernel (ANSI C with the reserved extensions,
 * see the coding style); no function reports an error, every input is
 * valid and decides an answer; no arithmetic overflows, whatever the
 * arguments.
 */

#ifndef KERN_TTY_PORT_LOGIC_H
#define KERN_TTY_PORT_LOGIC_H

#include <stdint.h>

#include "kern/tty.h"

/*
 * The output a port holds for its driver: a ring of TTY_PORT_OUTPUT_MAX
 * bytes.
 *
 * One lives in each port and is guarded by the port's lock.  The writers
 * put bytes in, the driver takes them out in the same order.  All zero is
 * not a valid ring: tty_port_ring_init() makes it empty.
 */
struct tty_port_ring {
	/* The bytes; those from tail on, used of them, wrapping at the end. */
	uint8_t bytes[TTY_PORT_OUTPUT_MAX];

	/* Where the next byte goes, 0 to TTY_PORT_OUTPUT_MAX - 1. */
	unsigned head;

	/* Where the oldest byte is, 0 to TTY_PORT_OUTPUT_MAX - 1. */
	unsigned tail;

	/* The bytes held, 0 to TTY_PORT_OUTPUT_MAX. */
	unsigned used;
};

/*
 * Makes a ring empty.
 *
 * Input: ring, not NULL; its contents may be anything.
 * Output: *ring empty (head, tail and used 0).
 * Precondition: none.
 * Errors: none.
 * Untrusted input: none.
 */
void
tty_port_ring_init(
	struct tty_port_ring *ring);

/*
 * Reports how many more bytes a ring holds.
 *
 * Input: ring, an initialized ring; not NULL.
 * Output: TTY_PORT_OUTPUT_MAX - used, 0 to TTY_PORT_OUTPUT_MAX.
 * Precondition: ring was made by tty_port_ring_init() and changed only by
 * these functions.
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
tty_port_ring_room(
	const struct tty_port_ring *ring);

/*
 * Reports how many bytes a ring holds.
 *
 * Input: ring, an initialized ring; not NULL.
 * Output: used, 0 to TTY_PORT_OUTPUT_MAX.
 * Precondition: as for tty_port_ring_room().
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
tty_port_ring_used(
	const struct tty_port_ring *ring);

/*
 * Appends bytes to a ring, as many as it has room for.
 *
 * Input: ring, an initialized ring; bytes, count bytes (NULL only when
 * count is 0); count, any number.
 * Output: the number appended, min(count, room); those are the first
 * bytes of bytes, now the newest of the ring.  The rest are not taken.
 * Precondition: as for tty_port_ring_room().
 * Errors: none; a full ring takes 0.
 * Untrusted input: the bytes are a program's output; any value is data.
 * Nothing outside bytes[0 .. count - 1] and the ring is touched.
 */
unsigned
tty_port_ring_put(
	struct tty_port_ring *ring,
	const uint8_t *bytes,
	unsigned count);

/*
 * Removes the oldest bytes of a ring into out, as many as fit.
 *
 * Input: ring, an initialized ring; out, room for capacity bytes (NULL
 * only when capacity is 0); capacity, any number.
 * Output: the number removed, min(capacity, used), copied to out in
 * order, oldest first.  out beyond them is not written.
 * Precondition: as for tty_port_ring_room().
 * Errors: none; an empty ring gives 0.
 * Untrusted input: none.
 */
unsigned
tty_port_ring_take(
	struct tty_port_ring *ring,
	uint8_t *out,
	unsigned capacity);

/*
 * Discards every byte of a ring.
 *
 * Input: ring, an initialized ring; not NULL.
 * Output: *ring empty.
 * Precondition: as for tty_port_ring_room().
 * Errors: none.
 * Untrusted input: none.
 */
void
tty_port_ring_clear(
	struct tty_port_ring *ring);

/* What an open of a port does. */
enum tty_port_open_action {
	/* The open goes on now. */
	TTY_PORT_OPEN_NOW,

	/* The open sleeps until the carrier (DCD) rises. */
	TTY_PORT_OPEN_WAIT,

	/* The open fails: the port is no longer a live terminal. */
	TTY_PORT_OPEN_REFUSE
};

/*
 * Decides whether an open of a port goes on, waits for the carrier, or
 * fails.
 *
 * REFUSE when live is 0.  Otherwise NOW when CLOCAL is set in cflag, when
 * TTY_MODEM_DCD is set in modem_lines, or when nonblocking is nonzero;
 * WAIT in every other case.
 *
 * Input: live, nonzero while the port is registered and not withdrawn;
 * cflag, the terminal's c_cflag (only CLOCAL is read); modem_lines, the
 * TTY_MODEM_INPUTS bits last reported (only TTY_MODEM_DCD is read);
 * nonblocking, nonzero for an open with O_NONBLOCK.
 * Output: the action.
 * Precondition: none.
 * Errors: none.
 * Reference: POSIX.1-2024 XBD 11.1.1 (Opening a Terminal Device File)
 * and XBD 11.2.4 (CLOCAL).
 * Untrusted input: cflag comes from a program and modem_lines from the
 * hardware; any value is valid.
 */
enum tty_port_open_action
tty_port_open_decide(
	int live,
	unsigned cflag,
	unsigned modem_lines,
	int nonblocking);

/* What a change of the modem lines a port reads means to its terminal. */
enum tty_port_carrier_action {
	/* Nothing to do. */
	TTY_PORT_CARRIER_NONE,

	/* The carrier rose: the opens waiting for it go on. */
	TTY_PORT_CARRIER_RAISED,

	/* The carrier fell without CLOCAL: the terminal is hung up. */
	TTY_PORT_CARRIER_HANGUP
};

/*
 * Decides what a change of the modem lines means.
 *
 * RAISED when TTY_MODEM_DCD is clear in old_lines and set in new_lines.
 * HANGUP when it is set in old_lines and clear in new_lines while CLOCAL
 * is clear in cflag.  NONE otherwise (DCD unchanged, or a fall with
 * CLOCAL set).
 *
 * Input: old_lines and new_lines, TTY_MODEM_INPUTS bits before and after
 * (only TTY_MODEM_DCD is read); cflag, the terminal's c_cflag (only
 * CLOCAL is read).
 * Output: the action.
 * Precondition: none.
 * Errors: none.
 * Reference: POSIX.1-2024 XBD 11.1.10 (Modem Disconnect).
 * Untrusted input: the lines come from the hardware; any value is valid.
 */
enum tty_port_carrier_action
tty_port_carrier_change(
	unsigned old_lines,
	unsigned new_lines,
	unsigned cflag);

/*
 * The most bytes one received byte becomes in the input queue: a byte
 * with an error, marked by PARMRK, is three (0377, 0, the byte).  The
 * terminal layer checks at compile time that its own count is the same.
 *
 * Reference: POSIX.1-2024 XBD 11.2.2 (Input Modes, PARMRK).
 */
#define TTY_PORT_INPUT_COST_MAX	3U

/* Whether one more received byte goes to the line discipline. */
enum tty_port_input_action {
	/* The queue surely has room for all the byte may become: it is taken. */
	TTY_PORT_INPUT_TAKE,

	/* No room, and a reader will make some: the byte waits. */
	TTY_PORT_INPUT_WAIT,

	/*
	 * No room, and no reader will make any (a canonical queue without a
	 * completed line): the byte is taken and the line discipline drops
	 * what does not fit.
	 */
	TTY_PORT_INPUT_DISCARD
};

/*
 * Decides whether one more received byte may go to an input queue.
 *
 * need is TTY_PORT_INPUT_COST_MAX, plus 1 when ICANON is set in lflag
 * (the room kept for the line's end).  TAKE when input_used is capacity
 * or less and input_used + need is capacity or less.  Otherwise DISCARD
 * when ICANON is set and line_used is 0, and WAIT in every other case.
 * An input_used above capacity is treated as a full queue.
 *
 * Input: input_used, the bytes the queue holds; line_used, how many of
 * them are completed lines (a reader can take them); capacity, the most
 * the queue holds; lflag, the terminal's c_lflag (only ICANON is read).
 * Output: the action.
 * Precondition: none.
 * Errors: none.
 * Reference: POSIX.1-2024 XBD 11.1.5 (Input Processing and Reading Data)
 * and XBD 11.1.6 (Canonical Mode Input Processing), MAX_INPUT.
 * Untrusted input: none of the arguments is trusted to be in order; the
 * sum is computed without overflow for any values.
 */
enum tty_port_input_action
tty_port_input_admit(
	unsigned input_used,
	unsigned line_used,
	unsigned capacity,
	unsigned lflag);

/*
 * Reports how long a break lasts for TCSBRK's duration, in milliseconds.
 *
 * 0 gives 250; 1 to 10 give 250 for each; above 10 gives 2500; a negative
 * duration gives 0 (no break).
 *
 * Input: duration, the argument of tcsendbreak(); any value.
 * Output: the milliseconds, 0 to 2500.
 * Precondition: none.
 * Errors: none.
 * Reference: POSIX.1-2024 XSH tcsendbreak (a zero duration lasts at
 * least 0.25 seconds and not more than 0.5 seconds; a nonzero one is
 * implementation-defined).
 * Untrusted input: duration comes from a program; any value is valid.
 */
unsigned
tty_port_break_milliseconds(
	int duration);

#endif
