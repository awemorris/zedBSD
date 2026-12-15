/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure part of the FTDI driver: the chip, the coding of the speed and
 * the line, and the packets of a received transfer.
 */

#include <drivers/usb/usb-ftdi.h>

#include <uapi/errno.h>

/*
 * Tells the chip from bcdDevice.
 *
 * Not implemented yet.
 */
int
drv_ftdi_classify(
	uint16_t device_release,
	uint8_t serial_string,
	int latency_readable,
	enum drv_ftdi_type *type)
{
	(void)device_release;
	(void)serial_string;
	(void)latency_readable;
	(void)type;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reports what a chip can do.
 *
 * Not implemented yet.
 */
const struct drv_ftdi_type_info *
drv_ftdi_type_info(
	enum drv_ftdi_type type)
{
	(void)type;

	/* Not implemented yet. */
	return NULL;
}

/*
 * Reports the channel number of an interface.
 *
 * Not implemented yet.
 */
unsigned
drv_ftdi_channel(
	enum drv_ftdi_type type,
	unsigned interface_number)
{
	(void)type;
	(void)interface_number;

	/* Not implemented yet. */
	return 0;
}

/*
 * Works out SET_BAUD's wValue and wIndex for a speed.
 *
 * Not implemented yet.
 */
int
drv_ftdi_baud_request(
	enum drv_ftdi_type type,
	unsigned channel,
	uint32_t baud,
	uint16_t *value,
	uint16_t *index,
	uint32_t *actual)
{
	(void)type;
	(void)channel;
	(void)baud;
	(void)value;
	(void)index;
	(void)actual;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Works out SET_DATA's wValue.
 *
 * Not implemented yet.
 */
int
drv_ftdi_data_value(
	const struct tty_line_settings *line,
	int break_on,
	uint16_t *value)
{
	(void)line;
	(void)break_on;
	(void)value;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Works out MODEM_CONTROL's wValue.
 *
 * Not implemented yet.
 */
uint16_t
drv_ftdi_modem_value(
	unsigned lines)
{
	(void)lines;

	/* Not implemented yet. */
	return 0;
}

/*
 * Works out SET_FLOW's wIndex.
 *
 * Not implemented yet.
 */
uint16_t
drv_ftdi_flow_index(
	enum tty_line_flow flow,
	unsigned channel)
{
	(void)flow;
	(void)channel;

	/* Not implemented yet. */
	return 0;
}

/*
 * Reports the size of the packets of a bulk IN transfer.
 *
 * Not implemented yet.
 */
size_t
drv_ftdi_packet_size(
	uint16_t max_packet_size)
{
	(void)max_packet_size;

	/* Not implemented yet. */
	return 0;
}

/*
 * Takes the next packet of a received transfer.
 *
 * Not implemented yet.
 */
int
drv_ftdi_packet_next(
	const uint8_t *data,
	size_t length,
	size_t packet_size,
	size_t *offset,
	struct drv_ftdi_packet *packet)
{
	(void)data;
	(void)length;
	(void)packet_size;
	(void)offset;
	(void)packet;

	/* Not implemented yet. */
	return 0;
}

/*
 * Turns byte 0 of a packet into the modem lines.
 *
 * Not implemented yet.
 */
unsigned
drv_ftdi_status_lines(
	uint8_t modem)
{
	(void)modem;

	/* Not implemented yet. */
	return 0;
}

/*
 * Works out the error of one received byte.
 *
 * Not implemented yet.
 */
enum tty_line_error
drv_ftdi_byte_error(
	uint8_t line,
	size_t index,
	size_t length,
	uint8_t byte)
{
	(void)line;
	(void)index;
	(void)length;
	(void)byte;

	/* Not implemented yet. */
	return TTY_LINE_ERROR_NONE;
}

/*
 * Tells whether an interface is a JTAG port rather than a serial port.
 *
 * Not implemented yet.
 */
int
drv_ftdi_interface_excluded(
	uint16_t vendor,
	uint16_t product,
	unsigned interface_number,
	const char *manufacturer,
	const char *product_name)
{
	(void)vendor;
	(void)product;
	(void)interface_number;
	(void)manufacturer;
	(void)product_name;

	/* Not implemented yet. */
	return 0;
}
