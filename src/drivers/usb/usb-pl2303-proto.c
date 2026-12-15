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
 * The clock every divisor is made from: 12 MHz times 32, in hertz.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_encode_baud_rate_divisor and its alternate: baseline).
 */
#define PL2303_DIVISOR_CLOCK		384000000U

/*
 * The mantissa and exponent limits of the two divisor forms.  The
 * standard form has a mantissa below 512 and an exponent of at most 7
 * that divides by 4.  The alternate form has a mantissa below 2048 and an
 * exponent of at most 15 that divides by 2.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_encode_baud_rate_divisor and its alternate).
 */
#define PL2303_STANDARD_MANTISSA_LIMIT	512U
#define PL2303_STANDARD_EXPONENT_MAX	7U
#define PL2303_ALTERNATE_MANTISSA_LIMIT	2048U
#define PL2303_ALTERNATE_EXPONENT_MAX	15U

/* The byte 3 of a line coding that holds a divisor rather than the speed itself. */
#define PL2303_DIVISOR_FLAG		0x80U

/* The speed the line is coded at when the speed in hand cannot be coded. */
#define PL2303_DEFAULT_BAUD		9600U

/*
 * The values of the line coding bytes 4 and 5: the stop bits and the
 * parity as the chip names them, with the stop bits value the chip uses
 * for 1.5 stop bits.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_set_termios: the layout of the 7 bytes of SET_LINE).
 */
#define PL2303_STOP_BITS_1		0U
#define PL2303_STOP_BITS_1_5		1U
#define PL2303_STOP_BITS_2		2U
#define PL2303_PARITY_NONE		0U
#define PL2303_PARITY_ODD		1U
#define PL2303_PARITY_EVEN		2U

/*
 * The flow control registers.  For every type but G the register is 0
 * and the bits are the top four of it; G has a register of its own.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_set_termios and the flow control register and mask defines).
 */
#define PL2303_FLOW_REGISTER		0x00U
#define PL2303_FLOW_MASK		0xf0U
#define PL2303_FLOW_NONE		0x00U
#define PL2303_FLOW_RTSCTS_LEGACY	0x40U
#define PL2303_FLOW_RTSCTS		0x60U
#define PL2303_FLOW_REGISTER_G		0x0aU
#define PL2303_FLOW_MASK_G		0x1cU
#define PL2303_FLOW_NONE_G		0x1cU
#define PL2303_FLOW_RTSCTS_G		0x18U

/*
 * The descriptor values that tell the chip generations apart.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_detect_type).
 */
#define PL2303_CLASS_COMMUNICATIONS	0x02U
#define PL2303_CONTROL_PACKET_SIZE	0x40U
#define PL2303_USB_1_0_1		0x101U
#define PL2303_USB_1_1			0x110U
#define PL2303_USB_2_0			0x200U
#define PL2303_RELEASE_HXD		0x400U

/*
 * What each chip generation can do, indexed by the type.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_type_data: the names, the highest speeds, and which types use
 * a divisor, an alternate divisor, or no divisor; the legacy quirk of H).
 */
static const struct drv_pl2303_type_info pl2303_types[DRV_PL2303_TYPES] = {
	/* H: the legacy chip; its startup and flow values differ. */
	{ "H", 1228800U, DRV_PL2303_DIVISORS_STANDARD, 1U, 0U },

	/* HX. */
	{ "HX", 6000000U, DRV_PL2303_DIVISORS_STANDARD, 0U, 0U },

	/* TA: the alternate divisor. */
	{ "TA", 6000000U, DRV_PL2303_DIVISORS_ALTERNATE, 0U, 0U },

	/* TB: the alternate divisor. */
	{ "TB", 12000000U, DRV_PL2303_DIVISORS_ALTERNATE, 0U, 0U },

	/* HXD. */
	{ "HXD", 12000000U, DRV_PL2303_DIVISORS_STANDARD, 0U, 0U },

	/* G: the speed is always sent as the number itself. */
	{ "G", 12000000U, DRV_PL2303_DIVISORS_NONE, 0U, 1U }
};

/*
 * The speeds that the chips other than G send as the number itself, in
 * rising order.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_get_supported_baud_rate: baud_sup).
 */
static const uint32_t pl2303_direct_speeds[] = {
	75U, 150U, 300U, 600U, 1200U, 1800U, 2400U, 3600U, 4800U, 7200U,
	9600U, 14400U, 19200U, 28800U, 38400U, 57600U, 115200U, 230400U,
	460800U, 614400U, 921600U, 1228800U, 2457600U, 3000000U, 6000000U
};

/* The number of entries of pl2303_direct_speeds. */
#define PL2303_DIRECT_SPEED_COUNT \
	(sizeof(pl2303_direct_speeds) / sizeof(pl2303_direct_speeds[0]))

/*
 * The vendor requests of the startup of H: a read (write 0) of a register
 * whose byte is not used, or a write of an index to a register.  The last
 * step writes 0x24.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_startup: the order of the reads and writes and their values).
 */
static const struct drv_pl2303_vendor_step pl2303_startup_legacy[] = {
	{ 0U, 0x8484U, 0U },
	{ 1U, 0x0404U, 0U },
	{ 0U, 0x8484U, 0U },
	{ 0U, 0x8383U, 0U },
	{ 0U, 0x8484U, 0U },
	{ 1U, 0x0404U, 1U },
	{ 0U, 0x8484U, 0U },
	{ 0U, 0x8383U, 0U },
	{ 1U, 0x0000U, 1U },
	{ 1U, 0x0001U, 0U },
	{ 1U, 0x0002U, 0x24U }
};

/*
 * The vendor requests of the startup of HX, TA, TB and HXD: those of H
 * but for the last step, which writes 0x44.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_startup: the order of the reads and writes and their values).
 */
static const struct drv_pl2303_vendor_step pl2303_startup_standard[] = {
	{ 0U, 0x8484U, 0U },
	{ 1U, 0x0404U, 0U },
	{ 0U, 0x8484U, 0U },
	{ 0U, 0x8383U, 0U },
	{ 0U, 0x8484U, 0U },
	{ 1U, 0x0404U, 1U },
	{ 0U, 0x8484U, 0U },
	{ 0U, 0x8383U, 0U },
	{ 1U, 0x0000U, 1U },
	{ 1U, 0x0001U, 0U },
	{ 1U, 0x0002U, 0x44U }
};

/* The number of steps of each of the two startup tables (the same). */
#define PL2303_STARTUP_STEP_COUNT \
	(sizeof(pl2303_startup_standard) / sizeof(pl2303_startup_standard[0]))

static int pl2303_classify_usb_2_0(unsigned release, int probe, enum drv_pl2303_type *type);
static int pl2303_is_direct_speed(uint32_t baud);
static int pl2303_within_tolerance(uint32_t actual, uint32_t wanted);
static void pl2303_put_direct(uint32_t baud, uint8_t encoded[4]);
static uint32_t pl2303_encode_standard(uint32_t baud, uint8_t encoded[4]);
static uint32_t pl2303_encode_alternate(uint32_t baud, uint8_t encoded[4]);

/*
 * Tells the chip generation from the device descriptor and a probe.
 *
 * Reports the type, EAGAIN when the probe has to be asked first, or
 * ENODEV for a descriptor of no known chip.
 */
int
drv_pl2303_classify(
	const struct drv_pl2303_identity *identity,
	int hx_status,
	enum drv_pl2303_type *type)
{
	enum drv_pl2303_type found;
	int probe;
	int error;

	/* Refuses a missing descriptor. */
	if (identity == NULL)
		return EINVAL;

	/* Refuses a missing place for the answer. */
	if (type == NULL)
		return EINVAL;

	/*
	 * Folds the probe's outcome to the three values that mean something:
	 * not asked, failed and answered.
	 */
	probe = -1;
	if (hx_status == 0)
		probe = 0;
	if (hx_status == 1)
		probe = 1;

	/* A communications class device is the first chip, whatever else it says. */
	if (identity->device_class == PL2303_CLASS_COMMUNICATIONS) {
		*type = DRV_PL2303_TYPE_H;

		/* Succeeded: the first chip. */
		return 0;
	}

	/* A control endpoint of any other size is the first chip as well. */
	if (identity->control_packet_size != PL2303_CONTROL_PACKET_SIZE) {
		*type = DRV_PL2303_TYPE_H;

		/* Succeeded: the first chip. */
		return 0;
	}

	/* Tells the rest by the USB release the chip claims. */
	switch (identity->usb_release) {
	case PL2303_USB_1_0_1:
	case PL2303_USB_1_1:
		/* A USB 1.1 chip is the HXD at the release 0x400 and the HX at any other. */
		if (identity->device_release == PL2303_RELEASE_HXD)
			*type = DRV_PL2303_TYPE_HXD;
		else
			*type = DRV_PL2303_TYPE_HX;

		/* Succeeded: the HX or the HXD. */
		return 0;

	case PL2303_USB_2_0:
		/* A USB 2.0 chip is told by its device release and maybe the probe. */
		error = pl2303_classify_usb_2_0(identity->device_release, probe, &found);
		if (error != 0)
			return error;

		/* Reports the chip the USB 2.0 rules found. */
		*type = found;

		/* Succeeded: a TA, a TB or a G. */
		return 0;

	default:
		break;
	}

	/* A USB release of no known chip. */
	return ENODEV;
}

/*
 * Reports what a chip generation can do.
 *
 * Reports the constant entry of the type, or NULL for a value outside the
 * enum.
 */
const struct drv_pl2303_type_info *
drv_pl2303_type_info(
	enum drv_pl2303_type type)
{
	/* A value outside the enum has no entry. */
	if ((unsigned)type >= DRV_PL2303_TYPES)
		return NULL;

	/* Reports the entry of the type. */
	return &pl2303_types[(unsigned)type];
}

/*
 * Codes a speed for the chip and reports the speed it makes.
 *
 * Reports the speed the chip makes, or 0 (and writes nothing) when the
 * speed is out of the chip's range or the speed made is more than 3% off.
 */
uint32_t
drv_pl2303_encode_baud(
	enum drv_pl2303_type type,
	uint32_t baud,
	uint8_t encoded[4])
{
	const struct drv_pl2303_type_info *info;
	uint8_t candidate[4];
	uint32_t made;
	int direct;
	int near_enough;

	/* Finds what the type can do; a value outside the enum cannot send. */
	info = drv_pl2303_type_info(type);
	if (info == NULL)
		return 0;

	/* A speed below the chip's table cannot be sent. */
	if (baud < DRV_PL2303_BAUD_MIN)
		return 0;

	/* A speed above the chip's highest cannot be sent. */
	if (baud > info->baud_max)
		return 0;

	/* G sends the speed itself, whatever it is. */
	if (info->divisors == DRV_PL2303_DIVISORS_NONE) {
		pl2303_put_direct(baud, encoded);

		/* Succeeded: G makes the speed asked. */
		return baud;
	}

	/* A speed of the chip's table is sent as the number itself. */
	direct = pl2303_is_direct_speed(baud);
	if (direct != 0) {
		pl2303_put_direct(baud, encoded);

		/* Succeeded: the table's speed is made exactly. */
		return baud;
	}

	/* Any other speed is sent as a divisor of the kind the chip has. */
	if (info->divisors == DRV_PL2303_DIVISORS_ALTERNATE)
		made = pl2303_encode_alternate(baud, candidate);
	else
		made = pl2303_encode_standard(baud, candidate);

	/* Refuses a divisor whose speed is too far from the speed asked. */
	near_enough = pl2303_within_tolerance(made, baud);
	if (near_enough == 0)
		return 0;

	/* Hands the divisor's four bytes over. */
	encoded[0] = candidate[0];
	encoded[1] = candidate[1];
	encoded[2] = candidate[2];
	encoded[3] = candidate[3];

	/* Succeeded: the speed the divisor makes. */
	return made;
}

/*
 * Works out the line coding for SET_LINE.
 *
 * Takes the items of wanted the chip can use on top of current, codes
 * the result, and reports the items taken.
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
	const struct drv_pl2303_type_info *info;
	struct tty_line_settings line;
	uint8_t encoded[4];
	uint8_t stop_bits_byte;
	uint8_t parity_byte;
	unsigned taken;
	uint32_t made;

	/* A value outside the enum has no line coding. */
	info = drv_pl2303_type_info(type);
	if (info == NULL)
		return 0;

	/*
	 * Starts from the line the chip has.  The copy is made first so that
	 * result may be current or wanted itself.
	 */
	line = *current;
	taken = 0;
	encoded[0] = 0;
	encoded[1] = 0;
	encoded[2] = 0;
	encoded[3] = 0;

	/* Takes the character size when it is one of 5 to 8 bits. */
	if ((items & TTY_LINE_ITEM_CHAR_BITS) != 0) {
		if (wanted->char_bits >= 5U && wanted->char_bits <= 8U) {
			line.char_bits = wanted->char_bits;
			taken |= TTY_LINE_ITEM_CHAR_BITS;
		}
	}

	/* Takes the stop bits when they are 1 or 2. */
	if ((items & TTY_LINE_ITEM_STOP_BITS) != 0) {
		if (wanted->stop_bits == 1U || wanted->stop_bits == 2U) {
			line.stop_bits = wanted->stop_bits;
			taken |= TTY_LINE_ITEM_STOP_BITS;
		}
	}

	/* Takes the parity when it is none, odd or even. */
	if ((items & TTY_LINE_ITEM_PARITY) != 0) {
		switch (wanted->parity) {
		case TTY_LINE_PARITY_NONE:
		case TTY_LINE_PARITY_ODD:
		case TTY_LINE_PARITY_EVEN:
			line.parity = wanted->parity;
			taken |= TTY_LINE_ITEM_PARITY;
			break;

		default:
			break;
		}
	}

	/* Takes the speed when the chip can make one near enough to it. */
	if ((items & TTY_LINE_ITEM_BAUD) != 0) {
		made = drv_pl2303_encode_baud(type, wanted->baud, encoded);
		if (made != 0) {
			line.baud = wanted->baud;
			taken |= TTY_LINE_ITEM_BAUD;
		}
	}

	/*
	 * Codes the speed of the line.  A line whose speed the chip cannot
	 * make (the speed it has is 0 or out of its range) is coded at 9600
	 * and reported as changed.
	 */
	made = drv_pl2303_encode_baud(type, line.baud, encoded);
	if (made == 0) {
		line.baud = PL2303_DEFAULT_BAUD;
		taken |= TTY_LINE_ITEM_BAUD;
		made = drv_pl2303_encode_baud(type, line.baud, encoded);
	}

	/* Chooses the stop bits byte: 5 data bits with 2 stop bits make 1.5. */
	if (line.stop_bits == 2U) {
		if (line.char_bits == 5U)
			stop_bits_byte = PL2303_STOP_BITS_1_5;
		else
			stop_bits_byte = PL2303_STOP_BITS_2;
	} else {
		stop_bits_byte = PL2303_STOP_BITS_1;
	}

	/* Chooses the parity byte, which numbers odd and even the other way round from the terminal. */
	if (line.parity == TTY_LINE_PARITY_ODD)
		parity_byte = PL2303_PARITY_ODD;
	else if (line.parity == TTY_LINE_PARITY_EVEN)
		parity_byte = PL2303_PARITY_EVEN;
	else
		parity_byte = PL2303_PARITY_NONE;

	/* Writes the seven bytes of SET_LINE. */
	coding[0] = encoded[0];
	coding[1] = encoded[1];
	coding[2] = encoded[2];
	coding[3] = encoded[3];
	coding[4] = stop_bits_byte;
	coding[5] = parity_byte;
	coding[6] = (uint8_t)line.char_bits;

	/* Hands the line that is coded over. */
	*result = line;

	/* Reports the items that changed. */
	return taken;
}

/*
 * Works out the vendor register write that sets the flow control.
 *
 * Reports the register, the bits it holds the flow control in and their
 * value, or EINVAL for a type or flow outside the enums.
 */
int
drv_pl2303_flow_request(
	enum drv_pl2303_type type,
	enum tty_line_flow flow,
	uint16_t *reg,
	uint8_t *mask,
	uint8_t *value)
{
	const struct drv_pl2303_type_info *info;

	/* Refuses a missing place for the answer. */
	if (reg == NULL)
		return EINVAL;
	if (mask == NULL)
		return EINVAL;
	if (value == NULL)
		return EINVAL;

	/* Refuses a type outside the enum. */
	info = drv_pl2303_type_info(type);
	if (info == NULL)
		return EINVAL;

	/* Refuses a flow control the chip does not have. */
	if (flow != TTY_LINE_FLOW_NONE && flow != TTY_LINE_FLOW_RTSCTS)
		return EINVAL;

	/* G keeps its flow control in a register of its own. */
	if (info->register_g != 0U) {
		*reg = PL2303_FLOW_REGISTER_G;
		*mask = PL2303_FLOW_MASK_G;
		if (flow == TTY_LINE_FLOW_RTSCTS)
			*value = PL2303_FLOW_RTSCTS_G;
		else
			*value = PL2303_FLOW_NONE_G;

		/* Succeeded: the register of G. */
		return 0;
	}

	/* The other chips keep it in the top bits of register 0. */
	*reg = PL2303_FLOW_REGISTER;
	*mask = PL2303_FLOW_MASK;
	if (flow == TTY_LINE_FLOW_NONE)
		*value = PL2303_FLOW_NONE;
	else if (info->legacy != 0U)
		*value = PL2303_FLOW_RTSCTS_LEGACY;
	else
		*value = PL2303_FLOW_RTSCTS;

	/* Succeeded: the register of the other chips. */
	return 0;
}

/*
 * Finds the status byte of an interrupt transfer.
 *
 * Reports the byte, or EINVAL when the transfer is too short to hold it.
 */
int
drv_pl2303_status_byte(
	unsigned quirks,
	const uint8_t *data,
	size_t length,
	uint8_t *status)
{
	size_t index;

	/* Refuses a missing transfer or a missing place for the answer. */
	if (data == NULL)
		return EINVAL;
	if (status == NULL)
		return EINVAL;

	/* Finds where the chip puts the status in this adapter's transfers. */
	index = DRV_PL2303_STATUS_INDEX;
	if ((quirks & DRV_PL2303_QUIRK_STATUS_FIRST) != 0U)
		index = 0;

	/* Refuses a transfer that ends before the status byte. */
	if (length <= index)
		return EINVAL;

	/* Reads the status byte. */
	*status = data[index];

	/* Succeeded: the status byte. */
	return 0;
}

/*
 * Turns a status byte into the modem lines the terminal reads.
 *
 * Reports the TTY_MODEM_INPUTS bits the byte sets.
 */
unsigned
drv_pl2303_status_lines(
	uint8_t status)
{
	unsigned lines;

	/* Starts with every line low. */
	lines = 0;

	/* Carries the carrier detect line over. */
	if ((status & DRV_PL2303_STATUS_DCD) != 0U)
		lines |= TTY_MODEM_DCD;

	/* Carries the data set ready line over. */
	if ((status & DRV_PL2303_STATUS_DSR) != 0U)
		lines |= TTY_MODEM_DSR;

	/* Carries the ring indicator over. */
	if ((status & DRV_PL2303_STATUS_RING) != 0U)
		lines |= TTY_MODEM_RI;

	/* Carries the clear to send line over. */
	if ((status & DRV_PL2303_STATUS_CTS) != 0U)
		lines |= TTY_MODEM_CTS;

	/* Reports the lines that are high. */
	return lines;
}

/*
 * Works out the error of one received byte.
 *
 * Reports the error the line errors give this byte of the transfer, or
 * TTY_LINE_ERROR_NONE.
 */
enum tty_line_error
drv_pl2303_byte_error(
	uint8_t line_errors,
	size_t index,
	size_t length,
	uint8_t byte)
{
	/* A byte beyond the transfer has no error. */
	if (index >= length)
		return TTY_LINE_ERROR_NONE;

	/*
	 * A break marks the transfer's last byte when that byte is a NUL,
	 * which is what the line delivers for a break.
	 */
	if ((line_errors & DRV_PL2303_STATUS_BREAK) != 0U) {
		if (index == length - 1U && byte == 0U)
			return TTY_LINE_ERROR_BREAK;
	}

	/* A parity error marks every byte of the transfer. */
	if ((line_errors & DRV_PL2303_STATUS_PARITY) != 0U)
		return TTY_LINE_ERROR_PARITY;

	/* A framing error marks every byte of the transfer. */
	if ((line_errors & DRV_PL2303_STATUS_FRAMING) != 0U)
		return TTY_LINE_ERROR_FRAMING;

	/* An overrun marks the first byte, the one after the lost ones. */
	if ((line_errors & DRV_PL2303_STATUS_OVERRUN) != 0U) {
		if (index == 0)
			return TTY_LINE_ERROR_OVERRUN;
	}

	/* No error belongs to this byte. */
	return TTY_LINE_ERROR_NONE;
}

/*
 * Reports the vendor requests of a chip's startup.
 *
 * Reports the steps and writes their number, or reports NULL and 0 for G
 * and for a value outside the enum.
 */
const struct drv_pl2303_vendor_step *
drv_pl2303_startup_steps(
	enum drv_pl2303_type type,
	unsigned *count)
{
	const struct drv_pl2303_type_info *info;

	/* Starts with no steps, which is the answer for the types that have none. */
	if (count != NULL)
		*count = 0;

	/* A value outside the enum has no steps. */
	info = drv_pl2303_type_info(type);
	if (info == NULL)
		return NULL;

	/* G has no startup requests. */
	if (info->register_g != 0U)
		return NULL;

	/* Reports the number of steps. */
	if (count != NULL)
		*count = (unsigned)PL2303_STARTUP_STEP_COUNT;

	/* The legacy chip ends its startup with a value of its own. */
	if (info->legacy != 0U)
		return pl2303_startup_legacy;

	/* Reports the steps of the other chips. */
	return pl2303_startup_standard;
}

/*
 * Reports how long the chip may take to send what it holds.
 *
 * Reports the milliseconds, 0 for a speed of 0, and the largest unsigned
 * for a time that does not fit one.
 */
unsigned
drv_pl2303_drain_ms(
	const struct tty_line_settings *line)
{
	uint64_t frame_bits;
	uint64_t numerator;
	uint64_t milliseconds;

	/* A line with no speed sends nothing, so there is nothing to wait for. */
	if (line->baud == 0U)
		return 0;

	/*
	 * Counts the bits of one character on the wire: the start bit, the
	 * data bits, the parity bit when there is one, and the stop bits.
	 */
	frame_bits = 1U;
	frame_bits += line->char_bits;
	if (line->parity != TTY_LINE_PARITY_NONE)
		frame_bits += 1U;
	frame_bits += line->stop_bits;

	/*
	 * Works out the time of the characters the chip may still hold, in
	 * milliseconds, rounded up.  The numerator stays below 2^53.
	 */
	numerator = (uint64_t)DRV_PL2303_DRAIN_CHARACTERS * frame_bits * 1000U;
	milliseconds = (numerator + (uint64_t)line->baud - 1U) / (uint64_t)line->baud;

	/* A time beyond what an unsigned holds is reported as the largest. */
	if (milliseconds > (uint64_t)~0U)
		return ~0U;

	/* Reports the time in milliseconds. */
	return (unsigned)milliseconds;
}

/*
 * Tells the chip generation of a USB 2.0 chip by its device release.
 *
 * Reports the type, EAGAIN when the release needs the probe and it has
 * not been asked (probe is -1), or ENODEV for an unknown release.  The
 * releases 0x300 and 0x500 are the TA and the TB when the chip answers the
 * probe, and a G when it does not.
 */
static int
pl2303_classify_usb_2_0(
	unsigned release,
	int probe,
	enum drv_pl2303_type *type)
{
	/*
	 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
	 * (pl2303_detect_type: the device releases of the USB 2.0 chips).
	 */
	switch (release) {
	case 0x100U:
	case 0x105U:
	case 0x305U:
	case 0x400U:
	case 0x405U:
	case 0x505U:
	case 0x600U:
	case 0x605U:
	case 0x700U:
	case 0x705U:
	case 0x905U:
	case 0x1005U:
		/* These releases are the G family. */
		*type = DRV_PL2303_TYPE_G;

		/* Succeeded: a G. */
		return 0;

	case 0x300U:
		/* The probe has to be asked before this release can be told. */
		if (probe < 0)
			return EAGAIN;

		/* A chip that answers the probe is a TA, and one that does not is a G. */
		if (probe == 1)
			*type = DRV_PL2303_TYPE_TA;
		else
			*type = DRV_PL2303_TYPE_G;

		/* Succeeded: a TA or a G. */
		return 0;

	case 0x500U:
		/* The probe has to be asked before this release can be told. */
		if (probe < 0)
			return EAGAIN;

		/* A chip that answers the probe is a TB, and one that does not is a G. */
		if (probe == 1)
			*type = DRV_PL2303_TYPE_TB;
		else
			*type = DRV_PL2303_TYPE_G;

		/* Succeeded: a TB or a G. */
		return 0;

	default:
		break;
	}

	/* A release of no known chip. */
	return ENODEV;
}

/*
 * Tells whether the chip sends a speed as the number itself.
 *
 * Reports 1 for a speed of the table of the chips other than G, and 0 for
 * any other.
 */
static int
pl2303_is_direct_speed(
	uint32_t baud)
{
	size_t i;

	/* Looks for the speed in the table; only an exact match counts. */
	for (i = 0;
	     i < PL2303_DIRECT_SPEED_COUNT;
	     i++) {
		if (pl2303_direct_speeds[i] == baud)
			return 1;
	}

	/* The speed is not in the table. */
	return 0;
}

/*
 * Tells whether a speed the chip makes is near enough to the speed asked.
 *
 * Reports 1 when the two differ by at most 3% of the speed asked, worked
 * out in 64 bits, and 0 otherwise.
 */
static int
pl2303_within_tolerance(
	uint32_t actual,
	uint32_t wanted)
{
	uint64_t difference;

	/* Works out how far the two speeds are apart. */
	if (actual >= wanted)
		difference = (uint64_t)actual - (uint64_t)wanted;
	else
		difference = (uint64_t)wanted - (uint64_t)actual;

	/* A difference of more than 3% of the speed asked is too far. */
	if (difference * 100U > (uint64_t)wanted * 3U)
		return 0;

	/* The speed made is near enough. */
	return 1;
}

/*
 * Writes a speed as the 4 bytes of the line coding, least significant
 * byte first.
 */
static void
pl2303_put_direct(
	uint32_t baud,
	uint8_t encoded[4])
{
	/* Writes the speed's four bytes, the lowest first. */
	encoded[0] = (uint8_t)(baud & 0xffU);
	encoded[1] = (uint8_t)((baud >> 8) & 0xffU);
	encoded[2] = (uint8_t)((baud >> 16) & 0xffU);
	encoded[3] = (uint8_t)((baud >> 24) & 0xffU);
}

/*
 * Codes a speed as the standard divisor of H, HX and HXD (a mantissa of
 * 9 bits and an exponent that divides by 4) and reports the speed it
 * makes.
 *
 * baud is at least 75 here, so the mantissa is never 0.
 */
static uint32_t
pl2303_encode_standard(
	uint32_t baud,
	uint8_t encoded[4])
{
	uint32_t mantissa;
	uint32_t exponent;

	/*
	 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
	 * (pl2303_encode_baud_rate_divisor: the mantissa, the exponent and
	 * the layout of the bytes).
	 */

	/* Finds the mantissa the clock gives for the speed. */
	mantissa = PL2303_DIVISOR_CLOCK / baud;
	exponent = 0;

	/* Divides the mantissa by 4 until it fits its 9 bits. */
	while (mantissa >= PL2303_STANDARD_MANTISSA_LIMIT) {
		if (exponent < PL2303_STANDARD_EXPONENT_MAX) {
			mantissa >>= 2;
			exponent++;
		} else {
			/* The exponent is at its largest, so the mantissa is cut. */
			mantissa = PL2303_STANDARD_MANTISSA_LIMIT - 1U;
			break;
		}
	}

	/* Writes the divisor: the mantissa's low byte, the exponent above its top bit, a flag. */
	encoded[0] = (uint8_t)(mantissa & 0xffU);
	encoded[1] = (uint8_t)((exponent << 1) | (mantissa >> 8));
	encoded[2] = 0;
	encoded[3] = (uint8_t)PL2303_DIVISOR_FLAG;

	/* Reports the speed the divisor makes, rounded down. */
	return (PL2303_DIVISOR_CLOCK / mantissa) >> (exponent << 1);
}

/*
 * Codes a speed as the alternate divisor of the TA and the TB (a mantissa
 * of 11 bits and an exponent that divides by 2) and reports the speed it
 * makes.
 *
 * baud is at least 75 here, so the mantissa is never 0.
 */
static uint32_t
pl2303_encode_alternate(
	uint32_t baud,
	uint8_t encoded[4])
{
	uint32_t mantissa;
	uint32_t exponent;

	/*
	 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
	 * (pl2303_encode_baud_rate_divisor_alt: the mantissa, the exponent
	 * and the layout of the bytes).
	 */

	/* Finds the mantissa the clock gives for the speed. */
	mantissa = PL2303_DIVISOR_CLOCK / baud;
	exponent = 0;

	/* Divides the mantissa by 2 until it fits its 11 bits. */
	while (mantissa >= PL2303_ALTERNATE_MANTISSA_LIMIT) {
		if (exponent < PL2303_ALTERNATE_EXPONENT_MAX) {
			mantissa >>= 1;
			exponent++;
		} else {
			/* The exponent is at its largest, so the mantissa is cut. */
			mantissa = PL2303_ALTERNATE_MANTISSA_LIMIT - 1U;
			break;
		}
	}

	/*
	 * Writes the divisor: the mantissa's low byte, the even part of the
	 * exponent above the mantissa's top bits, the exponent's low bit, a
	 * flag.
	 */
	encoded[0] = (uint8_t)(mantissa & 0xffU);
	encoded[1] = (uint8_t)(((exponent & ~1U) << 4) | (mantissa >> 8));
	encoded[2] = (uint8_t)(exponent & 1U);
	encoded[3] = (uint8_t)PL2303_DIVISOR_FLAG;

	/* Reports the speed the divisor makes, rounded down. */
	return (PL2303_DIVISOR_CLOCK / mantissa) >> exponent;
}
