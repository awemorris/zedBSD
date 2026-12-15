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
 * The numerators of the divisor, one for each of the two baud generators:
 * 8 * 3000000 for the 48 MHz generator and 8 * 12000000 for the 120 MHz
 * one.  The chips divide the clock in eighths, so a divisor in eighths
 * (d8) is a numerator over the speed, and the speed a divisor makes is a
 * numerator over d8.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * (ftdi_232bm_baud_base_to_divisor with a base of 48000000, and
 * ftdi_2232h_baud_base_to_divisor with a base of 120000000, which counts
 * ten clocks to a bit rather than sixteen).
 */
#define FTDI_NUMERATOR_SLOW	24000000U
#define FTDI_NUMERATOR_FAST	96000000U

/*
 * The lowest speed at which a high-speed chip uses the fast clock; the
 * fast clock cannot reach below it, so the slow clock is used there.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * (ftdi_2232h_baud_base_to_divisor: the divisor bit that "cannot reach
 * below 1200 baud").
 */
#define FTDI_FAST_BAUD_MIN	1200U

/*
 * The bit of the divisor that turns off the chip's divide by 2.5, which
 * the fast clock needs.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * (ftdi_2232h_baud_base_to_divisor).
 */
#define FTDI_DIVISOR_FAST	0x00020000UL

/*
 * The integral part of a divisor is 14 bits wide, and the fraction code
 * sits above it.
 *
 * Values referenced: FreeBSD 15.0 sys/dev/usb/serial/uftdi.c (the range
 * of the divisor the chip takes).
 */
#define FTDI_INTEGRAL_MAX	0x3fffU
#define FTDI_FRACTION_SHIFT	14U

/*
 * How far the speed the chip makes may be from the speed asked, in
 * percent of the speed asked.
 *
 * Values referenced: FreeBSD 15.0 sys/dev/usb/serial/uftdi.c (the
 * tolerance of 3%).
 */
#define FTDI_TOLERANCE_PERCENT	3U

/*
 * The fields of SET_DATA's wValue above the character size: the parity
 * from bit 8 and the stop bits from bit 11.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h
 * (FTDI_SIO_SET_DATA_PARITY_* and FTDI_SIO_SET_DATA_STOP_BITS_*).
 */
#define FTDI_DATA_PARITY_SHIFT	8U
#define FTDI_DATA_STOP_SHIFT	11U

/*
 * The bits of MODEM_CONTROL's wValue: the byte 0x03 says that both lines
 * are written, the byte 0x00 beside it holds the level of each.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h
 * (FTDI_SIO_SET_DTR_HIGH, FTDI_SIO_SET_RTS_HIGH and the bits that make
 * the chip take both lines).
 */
#define FTDI_MODEM_WRITE_BOTH	0x0300U
#define FTDI_MODEM_DTR_HIGH	0x0001U
#define FTDI_MODEM_RTS_HIGH	0x0002U

/*
 * The part of wMaxPacketSize that is the size; the bits above it count
 * more transactions in a microframe.
 */
#define FTDI_PACKET_SIZE_MASK	0x07ffU

/* The two status bytes that begin every packet. */
#define FTDI_PACKET_HEADER	2U

/*
 * The vendor and product of the chips whose interface 0 may be a JTAG
 * port.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * (ftdi_8u2232c_probe's device table: FTDI_VID 0x0403 and the FT2232
 * product 0x6010).
 */
#define FTDI_JTAG_VENDOR	0x0403U
#define FTDI_JTAG_PRODUCT	0x6010U

/*
 * What each chip can do, in the order of enum drv_ftdi_type.
 *
 * Constant; one entry for each chip, and drv_ftdi_type_info() hands out
 * pointers into it, so it lives as long as the kernel.  The chips with
 * the 120 MHz generator reach 12 Mbit/s, the others 3 Mbit/s.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c (the names
 * of the chips, and the baud base each is given in
 * ftdi_determine_type).  The number of UARTs follows the chip's name:
 * the FT2232 and FT2233 have two, the FT4232 and FT4233 four, the FT232
 * and FT233 one.
 */
static const struct drv_ftdi_type_info ftdi_types[DRV_FTDI_TYPES] = {
	{ "FT232A", 3000000U, 0U, 1U, 0U },
	{ "FT232B", 3000000U, 0U, 1U, 1U },
	{ "FT2232C", 3000000U, 0U, 2U, 1U },
	{ "FT232R", 3000000U, 0U, 1U, 1U },
	{ "FT2232H", 12000000U, 1U, 2U, 1U },
	{ "FT4232H", 12000000U, 1U, 4U, 1U },
	{ "FT232H", 12000000U, 1U, 1U, 1U },
	{ "FT-X", 3000000U, 0U, 1U, 1U },
	{ "FT2233HP", 12000000U, 1U, 2U, 1U },
	{ "FT4233HP", 12000000U, 1U, 4U, 1U },
	{ "FT2232HP", 12000000U, 1U, 2U, 1U },
	{ "FT4232HP", 12000000U, 1U, 4U, 1U },
	{ "FT233HP", 12000000U, 1U, 1U, 1U },
	{ "FT232HP", 12000000U, 1U, 1U, 1U },
	{ "FT4232HA", 12000000U, 1U, 4U, 1U }
};

/*
 * The fraction code of a divisor for each eighth, for every chip but the
 * 232A.  The code sits above the integral part, from bit 14; the
 * fractions are not in order, it is the chip's own coding.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * (ftdi_232bm_baud_base_to_divisor and ftdi_2232h_baud_base_to_divisor:
 * the table of fraction codes).
 */
static const uint8_t ftdi_fraction_codes[8] = { 0, 3, 2, 4, 1, 5, 6, 7 };

/*
 * What the 232A puts above the integral part of the divisor for each
 * eighth, and the eighths the chip really makes of it.  The 232A has
 * three fractions only: 1/8 (0xc000), 2/8 (0x8000) and 4/8 (0x4000), so
 * the eighths 2 and 3 are both coded as 2/8 and the eighths 4 to 6 as
 * 4/8.  An eighth of 7 is carried into the integral part before these
 * tables are read, so they have seven entries.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * (ftdi_232am_baud_base_to_divisor: the fraction bits and the carry of
 * x.7/8).
 */
static const uint16_t ftdi_232a_fraction_bits[7] = { 0x0000U, 0xc000U, 0x8000U, 0x8000U, 0x4000U, 0x4000U, 0x4000U };
static const uint8_t ftdi_232a_fraction_eighths[7] = { 0, 1, 2, 2, 4, 4, 4 };

static uint32_t ftdi_round_div(uint64_t numerator, uint32_t denominator);
static int ftdi_divisor_232a(uint32_t d8, uint32_t *divisor, uint32_t *denominator);
static int ftdi_divisor_232b(uint32_t d8, uint32_t *divisor);
static int ftdi_string_equals(const char *text, const char *wanted);

/*
 * Tells the chip from bcdDevice.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_determine_type (the release of each chip, and the 0x200 with no
 * serial number that may be a 232B).
 */
int
drv_ftdi_classify(
	uint16_t device_release,
	uint8_t serial_string,
	int latency_readable,
	enum drv_ftdi_type *type)
{
	enum drv_ftdi_type found;

	/* Refuses a place for the answer that is not there. */
	if (type == NULL)
		return EINVAL;

	/* Picks the chip by the release the device reports. */
	switch (device_release) {
	case 0x0200:
		/*
		 * A 232B that reports 0x200 has no serial number and still
		 * answers the latency timer; a 232A does not.  When the
		 * caller has not asked yet, it is told to ask and call again.
		 */
		found = DRV_FTDI_TYPE_232A;
		if (serial_string == 0U) {
			if (latency_readable == 1) {
				found = DRV_FTDI_TYPE_232B;
			} else if (latency_readable == 0) {
				found = DRV_FTDI_TYPE_232A;
			} else {
				return EAGAIN;
			}
		}
		break;
	case 0x0400:
		found = DRV_FTDI_TYPE_232B;
		break;
	case 0x0500:
		found = DRV_FTDI_TYPE_2232C;
		break;
	case 0x0600:
		found = DRV_FTDI_TYPE_232R;
		break;
	case 0x0700:
		found = DRV_FTDI_TYPE_2232H;
		break;
	case 0x0800:
		found = DRV_FTDI_TYPE_4232H;
		break;
	case 0x0900:
		found = DRV_FTDI_TYPE_232H;
		break;
	case 0x1000:
		found = DRV_FTDI_TYPE_X;
		break;
	case 0x2800:
		found = DRV_FTDI_TYPE_2233HP;
		break;
	case 0x2900:
		found = DRV_FTDI_TYPE_4233HP;
		break;
	case 0x3000:
		found = DRV_FTDI_TYPE_2232HP;
		break;
	case 0x3100:
		found = DRV_FTDI_TYPE_4232HP;
		break;
	case 0x3200:
		found = DRV_FTDI_TYPE_233HP;
		break;
	case 0x3300:
		found = DRV_FTDI_TYPE_232HP;
		break;
	case 0x3600:
		found = DRV_FTDI_TYPE_4232HA;
		break;
	default:
		/* The SIO (below 0x200) and every release not known are not served. */
		return ENODEV;
	}

	/* Gives the chip to the caller. */
	*type = found;

	/* Succeeded: the chip is known. */
	return 0;
}

/*
 * Reports what a chip can do.
 */
const struct drv_ftdi_type_info *
drv_ftdi_type_info(
	enum drv_ftdi_type type)
{
	unsigned position;

	/* Refuses a type outside the enum. */
	position = (unsigned)type;
	if (position >= DRV_FTDI_TYPES)
		return NULL;

	/* Succeeded: the chip's entry. */
	return &ftdi_types[position];
}

/*
 * Reports the channel number of an interface.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_determine_type (channel 0 for the 232A, 232B and 232R, and
 * CHANNEL_A + the interface number for the others, CHANNEL_A being 1).
 */
unsigned
drv_ftdi_channel(
	enum drv_ftdi_type type,
	unsigned interface_number)
{
	unsigned position;

	/* Gives a type outside the enum the channel 0. */
	position = (unsigned)type;
	if (position >= DRV_FTDI_TYPES)
		return 0U;

	/* The single-UART chips of the first generations take no channel. */
	if (type == DRV_FTDI_TYPE_232A)
		return 0U;
	if (type == DRV_FTDI_TYPE_232B)
		return 0U;
	if (type == DRV_FTDI_TYPE_232R)
		return 0U;

	/* Keeps the channel inside the byte of wIndex it is sent in. */
	if (interface_number > 254U)
		interface_number = 254U;

	/* Succeeded: the first UART is channel 1. */
	return interface_number + 1U;
}

/*
 * Works out SET_BAUD's wValue and wIndex for a speed.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_232am_baud_base_to_divisor, ftdi_232bm_baud_base_to_divisor and
 * ftdi_2232h_baud_base_to_divisor (the divisor in eighths, rounded to the
 * nearest, and its coding); FreeBSD 15.0 sys/dev/usb/serial/uftdi.c (the
 * bound on the error).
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
	const struct drv_ftdi_type_info *info;
	uint32_t numerator;
	uint32_t fast_bit;
	uint32_t d8;
	uint32_t divisor;
	uint32_t denominator;
	uint32_t speed;
	uint32_t difference;
	uint32_t index_bits;
	uint64_t allowed;
	int error;

	/* Refuses a place for the answer that is not there. */
	if (value == NULL)
		return EINVAL;
	if (index == NULL)
		return EINVAL;
	if (actual == NULL)
		return EINVAL;

	/* Refuses a type outside the enum. */
	info = drv_ftdi_type_info(type);
	if (info == NULL)
		return EINVAL;

	/* Refuses a speed of 0, and one above what the chip makes. */
	if (baud == 0U)
		return ERANGE;
	if (baud > info->baud_max)
		return ERANGE;

	/*
	 * Picks the clock: the fast one for a high-speed chip at 1200 and
	 * above, the slow one otherwise.  The divisor in eighths is the
	 * numerator over the speed, rounded to the nearest.
	 */
	numerator = FTDI_NUMERATOR_SLOW;
	fast_bit = 0U;
	if (info->high_speed_clock != 0U && baud >= FTDI_FAST_BAUD_MIN) {
		numerator = FTDI_NUMERATOR_FAST;
		fast_bit = FTDI_DIVISOR_FAST;
	}
	d8 = ftdi_round_div(numerator, baud);

	/* Codes the divisor, and finds the eighths of the clock it makes. */
	divisor = 0U;
	denominator = 0U;
	if (type == DRV_FTDI_TYPE_232A) {
		/* The 232A has the coarse fractions of its own. */
		error = ftdi_divisor_232a(d8, &divisor, &denominator);
		if (error != 0)
			return error;
	} else {
		/* Every later chip has the full table of fractions, and makes exactly d8. */
		error = ftdi_divisor_232b(d8, &divisor);
		if (error != 0)
			return error;

		denominator = d8;
	}

	/* Refuses a divisor that makes no speed, which no speed asked leads to. */
	if (denominator == 0U)
		return ERANGE;

	/* Works out the speed the chip makes of it, rounded down. */
	speed = numerator / denominator;

	/* Refuses a speed farther from the one asked than the tolerance. */
	if (speed > baud)
		difference = speed - baud;
	else
		difference = baud - speed;
	allowed = ((uint64_t)baud * FTDI_TOLERANCE_PERCENT) / 100U;
	if ((uint64_t)difference > allowed)
		return ERANGE;

	/*
	 * Splits the divisor into wValue and the bits of wIndex; a channel
	 * other than 0 takes the low byte of wIndex and the bits go above it.
	 */
	divisor |= fast_bit;
	index_bits = divisor >> 16;
	if (channel != 0U)
		index_bits = (index_bits << 8) | (channel & 0xffU);

	/* Gives the request and the speed to the caller. */
	*value = (uint16_t)(divisor & 0xffffU);
	*index = (uint16_t)index_bits;
	*actual = speed;

	/* Succeeded: the divisor is coded and the speed is within the tolerance. */
	return 0;
}

/*
 * Works out SET_DATA's wValue.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h
 * (FTDI_SIO_SET_DATA_PARITY_NONE, _ODD and _EVEN, and
 * FTDI_SIO_SET_DATA_STOP_BITS_1 and _2, and FTDI_SIO_SET_BREAK).
 */
int
drv_ftdi_data_value(
	const struct tty_line_settings *line,
	int break_on,
	uint16_t *value)
{
	uint32_t result;
	uint32_t parity_code;
	uint32_t stop_code;

	/* Refuses a line or a place for the answer that is not there. */
	if (line == NULL)
		return EINVAL;
	if (value == NULL)
		return EINVAL;

	/* Takes the two character sizes the chip has. */
	if (line->char_bits != 7U && line->char_bits != 8U)
		return EINVAL;

	/* Codes the parity: none 0, odd 1, even 2. */
	if (line->parity == TTY_LINE_PARITY_NONE) {
		parity_code = 0U;
	} else if (line->parity == TTY_LINE_PARITY_ODD) {
		parity_code = 1U;
	} else if (line->parity == TTY_LINE_PARITY_EVEN) {
		parity_code = 2U;
	} else {
		return EINVAL;
	}

	/* Codes the stop bits: one is 0, two is 2. */
	if (line->stop_bits == 1U) {
		stop_code = 0U;
	} else if (line->stop_bits == 2U) {
		stop_code = 2U;
	} else {
		return EINVAL;
	}

	/* Puts the fields in their places. */
	result = line->char_bits;
	result |= parity_code << FTDI_DATA_PARITY_SHIFT;
	result |= stop_code << FTDI_DATA_STOP_SHIFT;
	if (break_on != 0)
		result |= DRV_FTDI_DATA_BREAK;

	/* Gives the value to the caller. */
	*value = (uint16_t)result;

	/* Succeeded: the line is coded. */
	return 0;
}

/*
 * Works out MODEM_CONTROL's wValue.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h
 * (FTDI_SIO_SET_DTR_HIGH, FTDI_SIO_SET_RTS_HIGH and the bits that make
 * the chip take both lines).
 */
uint16_t
drv_ftdi_modem_value(
	unsigned lines)
{
	uint32_t result;

	/* Writes both lines, each at the level asked. */
	result = FTDI_MODEM_WRITE_BOTH;
	if ((lines & TTY_MODEM_DTR) != 0U)
		result |= FTDI_MODEM_DTR_HIGH;
	if ((lines & TTY_MODEM_RTS) != 0U)
		result |= FTDI_MODEM_RTS_HIGH;

	/* Succeeded: the value for both lines. */
	return (uint16_t)result;
}

/*
 * Works out SET_FLOW's wIndex.
 */
uint16_t
drv_ftdi_flow_index(
	enum tty_line_flow flow,
	unsigned channel)
{
	uint32_t result;

	/* Puts the channel in the low byte, and the hardware flow control above it. */
	result = channel & 0xffU;
	if (flow == TTY_LINE_FLOW_RTSCTS)
		result |= DRV_FTDI_FLOW_RTS_CTS;

	/* Succeeded: the index. */
	return (uint16_t)result;
}

/*
 * Reports the size of the packets of a bulk IN transfer.
 */
size_t
drv_ftdi_packet_size(
	uint16_t max_packet_size)
{
	size_t size;

	/* Keeps the size, without the bits that count transactions. */
	size = (size_t)(max_packet_size & FTDI_PACKET_SIZE_MASK);

	/* Takes the default for an endpoint that reports no size. */
	if (size == 0U)
		size = DRV_FTDI_PACKET_DEFAULT;

	/* Succeeded: the size of a packet. */
	return size;
}

/*
 * Takes the next packet of a received transfer.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_process_read_urb and ftdi_process_packet (the transfer cut into
 * packets of the endpoint's size, a piece of under two bytes being
 * malformed).
 */
int
drv_ftdi_packet_next(
	const uint8_t *data,
	size_t length,
	size_t packet_size,
	size_t *offset,
	struct drv_ftdi_packet *packet)
{
	size_t start;
	size_t piece;

	/* Takes no packet when there is nowhere to keep the place or the answer. */
	if (offset == NULL)
		return 0;
	if (packet == NULL)
		return 0;

	/* Takes no packet of size 0, which would never move on. */
	if (packet_size == 0U)
		return 0;

	/* Takes no packet when none is left. */
	start = *offset;
	if (start >= length)
		return 0;
	if (data == NULL)
		return 0;

	/* Cuts the next piece: a whole packet, or what is left of the transfer. */
	piece = length - start;
	if (piece > packet_size)
		piece = packet_size;

	/* Drops a last piece too short to hold the two status bytes. */
	if (piece < FTDI_PACKET_HEADER) {
		*offset = length;
		return 0;
	}

	/* Gives the packet: the two status bytes, then the data inside the transfer. */
	packet->modem = data[start];
	packet->line = data[start + 1U];
	packet->data = data + start + FTDI_PACKET_HEADER;
	packet->length = piece - FTDI_PACKET_HEADER;

	/* Moves past the packet. */
	*offset = start + piece;

	/* Succeeded: one packet. */
	return 1;
}

/*
 * Turns byte 0 of a packet into the modem lines the terminal reads.
 */
unsigned
drv_ftdi_status_lines(
	uint8_t modem)
{
	unsigned lines;

	/* Takes each line the chip reports, and no other bit. */
	lines = 0U;
	if ((modem & DRV_FTDI_STATUS_CTS) != 0U)
		lines |= TTY_MODEM_CTS;
	if ((modem & DRV_FTDI_STATUS_DSR) != 0U)
		lines |= TTY_MODEM_DSR;
	if ((modem & DRV_FTDI_STATUS_RI) != 0U)
		lines |= TTY_MODEM_RI;
	if ((modem & DRV_FTDI_STATUS_DCD) != 0U)
		lines |= TTY_MODEM_DCD;

	/* Succeeded: the lines that are raised. */
	return lines;
}

/*
 * Works out the error of one received byte.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_process_packet (a break on the last byte when it is NUL, then
 * parity before framing, and the overrun apart from the data).
 */
enum tty_line_error
drv_ftdi_byte_error(
	uint8_t line,
	size_t index,
	size_t length,
	uint8_t byte)
{
	/* A byte outside the packet has no error. */
	if (index >= length)
		return TTY_LINE_ERROR_NONE;

	/* A break is the last byte of the packet, and only when it is NUL. */
	if ((line & DRV_FTDI_LINE_BREAK) != 0U && index == length - 1U && byte == 0U)
		return TTY_LINE_ERROR_BREAK;

	/* A parity error marks every byte of the packet, and wins over framing. */
	if ((line & DRV_FTDI_LINE_PARITY) != 0U)
		return TTY_LINE_ERROR_PARITY;

	/* A framing error marks every byte of the packet. */
	if ((line & DRV_FTDI_LINE_FRAMING) != 0U)
		return TTY_LINE_ERROR_FRAMING;

	/* An overrun belongs to no byte; the first one carries it. */
	if ((line & DRV_FTDI_LINE_OVERRUN) != 0U && index == 0U)
		return TTY_LINE_ERROR_OVERRUN;

	/* Succeeded: the byte has no error. */
	return TTY_LINE_ERROR_NONE;
}

/*
 * Tells whether an interface is a JTAG port rather than a serial port.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_8u2232c_probe (the manufacturer "CALAO Systems" and the products
 * "Arrow USB Blaster", "BeagleBone/XDS100V2" and "SNAP Connect E10", on
 * interface 0).
 */
int
drv_ftdi_interface_excluded(
	uint16_t vendor,
	uint16_t product,
	unsigned interface_number,
	const char *manufacturer,
	const char *product_name)
{
	/* Only the first interface of the one chip is ever a JTAG port. */
	if (vendor != FTDI_JTAG_VENDOR)
		return 0;
	if (product != FTDI_JTAG_PRODUCT)
		return 0;
	if (interface_number != 0U)
		return 0;

	/* A board whose manufacturer string says it. */
	if (ftdi_string_equals(manufacturer, "CALAO Systems") != 0)
		return 1;

	/* A board whose product string says it. */
	if (ftdi_string_equals(product_name, "Arrow USB Blaster") != 0)
		return 1;
	if (ftdi_string_equals(product_name, "BeagleBone/XDS100V2") != 0)
		return 1;
	if (ftdi_string_equals(product_name, "SNAP Connect E10") != 0)
		return 1;

	/* Succeeded: a serial port. */
	return 0;
}

/*
 * Divides a count and rounds to the nearest, a half rounding up.
 *
 * The numerator is at most 96000000, so twice it and the denominator
 * fit 64 bits and the result fits 32.
 */
static uint32_t
ftdi_round_div(
	uint64_t numerator,
	uint32_t denominator)
{
	uint64_t quotient;

	/* Adds half the denominator before dividing. */
	quotient = (2U * numerator + denominator) / (2U * (uint64_t)denominator);

	/* Succeeded: the rounded quotient. */
	return (uint32_t)quotient;
}

/*
 * Codes a divisor in eighths for the 232A, and reports the eighths of
 * the clock the chip then divides by.
 *
 * Fails with ERANGE when the integral part does not fit 14 bits.
 */
static int
ftdi_divisor_232a(
	uint32_t d8,
	uint32_t *divisor,
	uint32_t *denominator)
{
	uint32_t integral;
	uint32_t fraction;
	uint32_t coded;

	/* Carries an eighth of 7 into the integral part, as the chip cannot make it. */
	if ((d8 & 7U) == 7U)
		d8++;

	/* Splits the divisor into whole clocks and eighths. */
	integral = d8 >> 3;
	fraction = d8 & 7U;

	/* Refuses an integral part the divisor cannot hold. */
	if (integral > FTDI_INTEGRAL_MAX)
		return ERANGE;

	/* Codes the divisor; whole clocks of 1 is the highest speed, which is 0. */
	coded = integral | ftdi_232a_fraction_bits[fraction];
	if (fraction == 0U && integral == 1U)
		coded = 0U;

	/* Gives the divisor and the eighths it makes to the caller. */
	*divisor = coded;
	*denominator = integral * 8U + ftdi_232a_fraction_eighths[fraction];

	/* Succeeded: the divisor is coded. */
	return 0;
}

/*
 * Codes a divisor in eighths for the chips after the 232A, which have
 * the full table of fractions.
 *
 * Fails with ERANGE when the integral part does not fit 14 bits.
 */
static int
ftdi_divisor_232b(
	uint32_t d8,
	uint32_t *divisor)
{
	uint32_t integral;
	uint32_t coded;

	/* Refuses an integral part the divisor cannot hold. */
	integral = d8 >> 3;
	if (integral > FTDI_INTEGRAL_MAX)
		return ERANGE;

	/* Puts the fraction code above the integral part. */
	coded = integral | ((uint32_t)ftdi_fraction_codes[d8 & 7U] << FTDI_FRACTION_SHIFT);

	/* The two highest speeds are written as 0 (1.0) and 1 (1.5). */
	if (coded == 1U) {
		coded = 0U;
	} else if (coded == 0x4001U) {
		coded = 1U;
	}

	/* Gives the divisor to the caller. */
	*divisor = coded;

	/* Succeeded: the divisor is coded. */
	return 0;
}

/*
 * Tells whether a string a device sent is exactly the one wanted.
 *
 * A NULL string is one that was not read, and matches nothing.
 */
static int
ftdi_string_equals(
	const char *text,
	const char *wanted)
{
	size_t position;

	/* A string that was not read matches nothing. */
	if (text == NULL)
		return 0;

	/* Walks both strings while neither has ended and they agree. */
	position = 0U;
	while (text[position] != '\0' && wanted[position] != '\0') {
		if (text[position] != wanted[position])
			return 0;

		position++;
	}

	/* Equal only when both ended at the same place. */
	if (text[position] != wanted[position])
		return 0;

	/* Succeeded: the strings are equal. */
	return 1;
}
