/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The translation between a terminal's control modes and the settings of
 * the serial line it is shown on.
 *
 * A terminal asks for a line shape with c_cflag and the two speeds.  The
 * line can take only some of what is asked, so what the terminal reports
 * back is what the line has, not what was asked.
 */

#include "tty-line.h"

/*
 * Works out what value asks of a console's serial line, whose settings are
 * current.
 *
 * A speed below the lowest is not taken, as a slow send would hold off
 * interrupts for long.
 */
void
tty_line_request_make(
	const struct termios *value,
	const struct tty_line_settings *current,
	struct tty_line_request *request)
{
	/* The console's line takes any speed from the lowest up. */
	tty_line_request_make_bounded(value, current, TTY_LINE_BAUD_MIN, UINT32_MAX, request);
}

/*
 * Writes the line's settings into value.
 *
 * The control modes the line cannot hold itself come from soft_cflag, the
 * ones the line holds from current.
 */
void
tty_line_fill_termios(
	struct termios *value,
	const struct tty_line_settings *current,
	unsigned soft_cflag,
	int hungup)
{
	unsigned cflag;

	/* Drops what the line decides, and keeps the bits it does not. */
	cflag = value->c_cflag;
	cflag &= ~(CSIZE | CSTOPB | PARENB | PARODD | TTY_LINE_SOFT_CFLAG);

	/* Reports the character size; a size outside 5 to 8 is shown as 8. */
	if (current->char_bits == 5)
		cflag |= CS5;
	else if (current->char_bits == 6)
		cflag |= CS6;
	else if (current->char_bits == 7)
		cflag |= CS7;
	else
		cflag |= CS8;

	/* Reports two stop bits. */
	if (current->stop_bits == 2)
		cflag |= CSTOPB;

	/* Reports the parity. */
	if (current->parity == TTY_LINE_PARITY_EVEN)
		cflag |= PARENB;
	else if (current->parity == TTY_LINE_PARITY_ODD)
		cflag |= PARENB | PARODD;

	/* Reports the modes the line keeps for every terminal. */
	cflag |= soft_cflag & TTY_LINE_SOFT_CFLAG;
	value->c_cflag = cflag;

	/* Reports B0 while the modem lines are down, and the speed otherwise. */
	if (hungup != 0) {
		value->c_ispeed = B0;
		value->c_ospeed = B0;
	} else {
		value->c_ispeed = current->baud;
		value->c_ospeed = current->baud;
	}
}

/*
 * Works out what value asks of a line whose settings are current and that
 * takes speeds from baud_min to baud_max.
 *
 * An item that the terminal does not ask for in a form the line can take
 * keeps the line's present value, so the request never names a setting the
 * line would have to guess.  The flow control is never asked for: wanted
 * starts as the line's own, so its flow stays.
 */
void
tty_line_request_make_bounded(
	const struct termios *value,
	const struct tty_line_settings *current,
	uint32_t baud_min,
	uint32_t baud_max,
	struct tty_line_request *request)
{
	unsigned size_bits;
	unsigned char_bits;
	unsigned input_speed;
	unsigned output_speed;
	int baud_taken;

	/* Starts from the line as it is, so an item left out asks for no change. */
	request->wanted = *current;
	request->items = 0;
	request->hangup = 0;
	request->soft_cflag = value->c_cflag & TTY_LINE_SOFT_CFLAG;

	/* Reads the character size: exactly one size bit names a size. */
	size_bits = value->c_cflag & CSIZE;
	char_bits = 0;
	if (size_bits == CS5)
		char_bits = 5;
	else if (size_bits == CS6)
		char_bits = 6;
	else if (size_bits == CS7)
		char_bits = 7;
	else if (size_bits == CS8)
		char_bits = 8;

	/* Asks for a size only when one was named, and for a change only when it differs. */
	if (char_bits != 0) {
		request->wanted.char_bits = char_bits;
		if (char_bits != current->char_bits)
			request->items |= TTY_LINE_ITEM_CHAR_BITS;
	}

	/* Reads the number of stop bits. */
	if ((value->c_cflag & CSTOPB) != 0)
		request->wanted.stop_bits = 2;
	else
		request->wanted.stop_bits = 1;

	/* Asks for a change of stop bits only when they differ. */
	if (request->wanted.stop_bits != current->stop_bits)
		request->items |= TTY_LINE_ITEM_STOP_BITS;

	/* Reads the parity: PARENB turns it on, PARODD picks odd over even. */
	if ((value->c_cflag & PARENB) == 0)
		request->wanted.parity = TTY_LINE_PARITY_NONE;
	else if ((value->c_cflag & PARODD) != 0)
		request->wanted.parity = TTY_LINE_PARITY_ODD;
	else
		request->wanted.parity = TTY_LINE_PARITY_EVEN;

	/* Asks for a change of parity only when it differs. */
	if (request->wanted.parity != current->parity)
		request->items |= TTY_LINE_ITEM_PARITY;

	/* An input speed of 0 means the same as the output speed (XSH cfsetispeed). */
	output_speed = value->c_ospeed;
	input_speed = value->c_ispeed;
	if (input_speed == 0)
		input_speed = output_speed;

	/*
	 * Decides whether the speed can be taken.  A speed of B0 hangs the
	 * line up and leaves the speed alone.  The line has one divisor, so
	 * different speeds in and out cannot be taken.  A speed outside the
	 * line's own range is not taken.
	 */
	baud_taken = 0;
	if (output_speed == 0)
		request->hangup = 1;
	else if (input_speed != output_speed)
		baud_taken = 0;
	else if (output_speed < baud_min || output_speed > baud_max)
		baud_taken = 0;
	else
		baud_taken = 1;

	/* Asks for the speed, and for a change only when it differs. */
	if (baud_taken != 0) {
		request->wanted.baud = output_speed;
		if (output_speed != current->baud)
			request->items |= TTY_LINE_ITEM_BAUD;
	}
}
