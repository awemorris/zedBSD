/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure part of the PL2303 driver: the chip generation, the coding of
 * the line, and the reading of what the chip reports.
 */

#include <drivers/usb/usb-pl2303.h>

#include <uapi/errno.h>

/*
 * Tells the chip generation from the device descriptor and a probe.
 *
 * Not implemented yet.
 */
int
drv_pl2303_classify(
	const struct drv_pl2303_identity *identity,
	int hx_status,
	enum drv_pl2303_type *type)
{
	(void)identity;
	(void)hx_status;
	(void)type;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reports what a chip generation can do.
 *
 * Not implemented yet.
 */
const struct drv_pl2303_type_info *
drv_pl2303_type_info(
	enum drv_pl2303_type type)
{
	(void)type;

	/* Not implemented yet. */
	return NULL;
}

/*
 * Codes a speed for the chip and reports the speed it makes.
 *
 * Not implemented yet.
 */
uint32_t
drv_pl2303_encode_baud(
	enum drv_pl2303_type type,
	uint32_t baud,
	uint8_t encoded[4])
{
	(void)type;
	(void)baud;
	(void)encoded;

	/* Not implemented yet. */
	return 0;
}

/*
 * Works out the line coding for SET_LINE.
 *
 * Not implemented yet.
 */
unsigned
drv_pl2303_line_coding(
	enum drv_pl2303_type type,
	const struct tty_line_settings *current,
	const struct tty_line_settings *wanted,
	unsigned items,
	uint8_t coding[DRV_PL2303_LINE_CODING_SIZE],
	struct tty_line_settings *result)
{
	(void)type;
	(void)current;
	(void)wanted;
	(void)items;
	(void)coding;
	(void)result;

	/* Not implemented yet. */
	return 0;
}

/*
 * Works out the vendor register write that sets the flow control.
 *
 * Not implemented yet.
 */
int
drv_pl2303_flow_request(
	enum drv_pl2303_type type,
	enum tty_line_flow flow,
	uint16_t *reg,
	uint8_t *mask,
	uint8_t *value)
{
	(void)type;
	(void)flow;
	(void)reg;
	(void)mask;
	(void)value;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Finds the status byte of an interrupt transfer.
 *
 * Not implemented yet.
 */
int
drv_pl2303_status_byte(
	unsigned quirks,
	const uint8_t *data,
	size_t length,
	uint8_t *status)
{
	(void)quirks;
	(void)data;
	(void)length;
	(void)status;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Turns a status byte into the modem lines.
 *
 * Not implemented yet.
 */
unsigned
drv_pl2303_status_lines(
	uint8_t status)
{
	(void)status;

	/* Not implemented yet. */
	return 0;
}

/*
 * Works out the error of one received byte.
 *
 * Not implemented yet.
 */
enum tty_line_error
drv_pl2303_byte_error(
	uint8_t line_errors,
	size_t index,
	size_t length,
	uint8_t byte)
{
	(void)line_errors;
	(void)index;
	(void)length;
	(void)byte;

	/* Not implemented yet. */
	return TTY_LINE_ERROR_NONE;
}

/*
 * Reports the vendor requests of a chip's startup.
 *
 * Not implemented yet.
 */
const struct drv_pl2303_vendor_step *
drv_pl2303_startup_steps(
	enum drv_pl2303_type type,
	unsigned *count)
{
	(void)type;
	(void)count;

	/* Not implemented yet. */
	return NULL;
}

/*
 * Reports how long the chip may take to send what it holds.
 *
 * Not implemented yet.
 */
unsigned
drv_pl2303_drain_ms(
	const struct tty_line_settings *line)
{
	(void)line;

	/* Not implemented yet. */
	return 0;
}
