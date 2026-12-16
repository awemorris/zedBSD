/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Prolific PL2303 USB serial adapter driver (usb-pl2303.c), and its
 * pure part (usb-pl2303-proto.c): telling the chip generation apart,
 * coding the line for the chip, and reading what the chip reports.  The
 * pure part touches no device, so the same file is compiled into a host
 * test.
 *
 * The conventions are those of <drivers/usb/usb-serial.h>.
 */

#ifndef KERN_DRIVERS_USB_PL2303_H
#define KERN_DRIVERS_USB_PL2303_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/tty.h>

/*
 * Registers the PL2303 driver with the USB core.
 *
 * Input: none.
 * Output: 0, or the error of drv_usb_driver_register().
 * Precondition: process context, once, after the USB core is up.
 * Errors: those of drv_usb_driver_register().
 * Untrusted input: none.
 */
int
drv_usb_pl2303_driver_register(void);

/*
 * The chip generations the driver tells apart, by the device descriptor
 * and one probe (drv_pl2303_classify()).
 */
enum drv_pl2303_type {
	/* The first PL2303 (and its variants 0 and 1). */
	DRV_PL2303_TYPE_H,
	DRV_PL2303_TYPE_HX,
	DRV_PL2303_TYPE_TA,
	DRV_PL2303_TYPE_TB,
	DRV_PL2303_TYPE_HXD,

	/* The PL2303G family: GC, GS, GT, GL, GE, GR. */
	DRV_PL2303_TYPE_G
};

/* The number of enum drv_pl2303_type values. */
#define DRV_PL2303_TYPES	6U

/*
 * Quirks of an adapter, as bits.  STATUS_FIRST and SPLIT_INTERRUPT come
 * from the ID table (driver_data of the entry); NO_BREAK is found at the
 * attach.
 */

/* The status is byte 0 of an interrupt transfer, not byte DRV_PL2303_STATUS_INDEX. */
#define DRV_PL2303_QUIRK_STATUS_FIRST		0x1U

/* The interrupt IN endpoint may be on interface 0 rather than the interface attached. */
#define DRV_PL2303_QUIRK_SPLIT_INTERRUPT	0x2U

/* A clone that stalls GET_LINE cannot send a break. */
#define DRV_PL2303_QUIRK_NO_BREAK		0x4U

/* The fields of the device descriptor the type is told by, in host order. */
struct drv_pl2303_identity {
	/* bDeviceClass. */
	uint8_t device_class;

	/* bMaxPacketSize0. */
	uint8_t control_packet_size;

	/* bcdUSB. */
	uint16_t usb_release;

	/* bcdDevice. */
	uint16_t device_release;
};

/*
 * What a chip generation can do.  One constant entry for each type,
 * owned by usb-pl2303-proto.c and never freed.
 */
struct drv_pl2303_type_info {
	/* The type's name for the log: "H", "HX", "TA", "TB", "HXD", "G". */
	const char *name;

	/* The highest speed, in bits per second. */
	uint32_t baud_max;

	/* How a speed is sent: DRV_PL2303_DIVISORS_ values. */
	unsigned divisors;

	/* Nonzero for H only: its startup value and its flow value differ. */
	unsigned legacy;

	/* Nonzero for G only: vendor requests 0x80 and 0x81, and the G flow register. */
	unsigned register_g;
};

/* The speed is always sent as the number itself. */
#define DRV_PL2303_DIVISORS_NONE	0U

/* A speed outside the chip's table is sent as a divisor of mantissa and a power of 4. */
#define DRV_PL2303_DIVISORS_STANDARD	1U

/* A speed outside the chip's table is sent as a divisor of mantissa and a power of 2. */
#define DRV_PL2303_DIVISORS_ALTERNATE	2U

/*
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * (pl2303_get_supported_baud_rate's table, the request and register
 * numbers, the status bits, the drain delay of pl2303_port_probe).
 */

/* The lowest speed of the chip's speed table, in bits per second. */
#define DRV_PL2303_BAUD_MIN		75U

/* The bytes of the line coding of SET_LINE and GET_LINE. */
#define DRV_PL2303_LINE_CODING_SIZE	7U

/* The index of the status byte in an interrupt transfer. */
#define DRV_PL2303_STATUS_INDEX		8U

/* The characters the chip may still hold after the last transfer has ended. */
#define DRV_PL2303_DRAIN_CHARACTERS	256U

/* The requests: bmRequestType and bRequest of each. */
#define DRV_PL2303_REQUEST_SET_LINE_TYPE	0x21U
#define DRV_PL2303_REQUEST_SET_LINE		0x20U
#define DRV_PL2303_REQUEST_GET_LINE_TYPE	0xa1U
#define DRV_PL2303_REQUEST_GET_LINE		0x21U
#define DRV_PL2303_REQUEST_SET_CONTROL_TYPE	0x21U
#define DRV_PL2303_REQUEST_SET_CONTROL		0x22U
#define DRV_PL2303_REQUEST_BREAK_TYPE		0x21U
#define DRV_PL2303_REQUEST_BREAK		0x23U
#define DRV_PL2303_REQUEST_VENDOR_WRITE_TYPE	0x40U
#define DRV_PL2303_REQUEST_VENDOR_READ_TYPE	0xc0U
#define DRV_PL2303_REQUEST_VENDOR_WRITE		0x01U
#define DRV_PL2303_REQUEST_VENDOR_READ		0x01U
#define DRV_PL2303_REQUEST_VENDOR_WRITE_G	0x80U
#define DRV_PL2303_REQUEST_VENDOR_READ_G	0x81U

/* wValue of SET_CONTROL: the lines raised. */
#define DRV_PL2303_CONTROL_DTR			0x01U
#define DRV_PL2303_CONTROL_RTS			0x02U

/* wValue of BREAK: on and off. */
#define DRV_PL2303_BREAK_ON			0xffffU
#define DRV_PL2303_BREAK_OFF			0x0000U

/* A vendor read that only the chips of the HX class answer (TA and TB among the 0x300 and 0x500 releases). */
#define DRV_PL2303_PROBE_HX_REGISTER		0x8080U

/* G: the register that resets the pipes, and the value that resets both. */
#define DRV_PL2303_G_RESET_REGISTER		0x07U
#define DRV_PL2303_G_RESET_PIPES		0x03U

/* Not G: the registers written 0 at the open to reset the upstream and downstream pipes. */
#define DRV_PL2303_RESET_UP_REGISTER		0x08U
#define DRV_PL2303_RESET_DOWN_REGISTER		0x09U

/* The status byte of an interrupt transfer. */
#define DRV_PL2303_STATUS_DCD		0x01U
#define DRV_PL2303_STATUS_DSR		0x02U
#define DRV_PL2303_STATUS_BREAK		0x04U
#define DRV_PL2303_STATUS_RING		0x08U
#define DRV_PL2303_STATUS_FRAMING	0x10U
#define DRV_PL2303_STATUS_PARITY	0x20U
#define DRV_PL2303_STATUS_OVERRUN	0x40U
#define DRV_PL2303_STATUS_CTS		0x80U

/* The status bits about the data that comes next: break, framing, parity, overrun. */
#define DRV_PL2303_STATUS_LINE_ERRORS	0x74U

/*
 * One vendor request of the chip's startup: a read of 1 byte from
 * register value (the byte is not used), or a write of index to register
 * value.  The steps are constant, owned by usb-pl2303-proto.c.
 */
struct drv_pl2303_vendor_step {
	/* 0: read; 1: write. */
	uint8_t write;

	/* The register: wValue of the request. */
	uint16_t value;

	/* The value written: wIndex of the request; 0 for a read. */
	uint16_t index;
};

/*
 * Tells the chip generation from the device descriptor and, for two
 * releases, from a probe.
 *
 * The rules, in order: a device_class of 0x02 is H; a
 * control_packet_size other than 0x40 is H.  A usb_release of 0x101 or
 * 0x110: a device_release of 0x400 is HXD, any other is HX.  A
 * usb_release of 0x200: 0x100 and 0x105 are G; 0x300 is TA when
 * hx_status is 1 and G when it is 0; 0x305, 0x400 and 0x405 are G; 0x500
 * is TB when hx_status is 1 and G when it is 0; 0x505, 0x600, 0x605,
 * 0x700, 0x705, 0x905 and 0x1005 are G.  Anything else is unknown.
 *
 * Input: identity, not NULL; hx_status, the outcome of the vendor read of
 * DRV_PL2303_PROBE_HX_REGISTER: -1 not asked, 0 failed, 1 answered (any
 * other value is taken as -1); type, where the type goes; not NULL.
 * Output: 0 and *type.  On an error *type is not written.
 * Precondition: none.
 * Errors: EAGAIN for a usb_release of 0x200 with a device_release of
 * 0x300 or 0x500 while hx_status is -1 (the caller probes and calls
 * again); ENODEV for an unknown combination; EINVAL for a NULL pointer.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_detect_type (the descriptor values of each type).
 * Untrusted input: the descriptor comes from the device; any value gives
 * a type or ENODEV.
 */
int
drv_pl2303_classify(
	const struct drv_pl2303_identity *identity,
	int hx_status,
	enum drv_pl2303_type *type);

/*
 * Reports what a chip generation can do.
 *
 * The values: H 1228800 bits per second, STANDARD, legacy; HX 6000000,
 * STANDARD; TA 6000000, ALTERNATE; TB 12000000, ALTERNATE; HXD 12000000,
 * STANDARD; G 12000000, NONE, register_g.
 *
 * Input: type, any value.
 * Output: the type's constant entry; NULL for a type outside the enum.
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_type_data (the speeds and the kind of divisor).
 * Untrusted input: none.
 */
const struct drv_pl2303_type_info *
drv_pl2303_type_info(
	enum drv_pl2303_type type);

/*
 * Codes a speed as the 4 bytes of the line coding and reports the speed
 * the chip will make of it, when that is near enough to the speed asked.
 *
 * G (DIVISORS_NONE) always sends the speed itself: encoded is baud,
 * least significant byte first, and the speed is baud.  The others send
 * a speed of the table 75, 150, 300, 600, 1200, 1800, 2400, 3600, 4800,
 * 7200, 9600, 14400, 19200, 28800, 38400, 57600, 115200, 230400, 460800,
 * 614400, 921600, 1228800, 2457600, 3000000, 6000000 itself, and any
 * other as a divisor:
 *
 * STANDARD: mantissa = 384000000 / baud (integer division, at least 1),
 * exponent = 0; while mantissa is 512 or more, if exponent is below 7
 * mantissa is divided by 4 and exponent goes up by 1, else mantissa
 * becomes 511 and the loop ends.  encoded = {mantissa & 0xff, (exponent
 * << 1) | (mantissa >> 8), 0, 0x80}; the speed is (384000000 / mantissa)
 * >> (2 * exponent).
 *
 * ALTERNATE: mantissa = 384000000 / baud (at least 1), exponent = 0;
 * while mantissa is 2048 or more, if exponent is below 15 mantissa is
 * divided by 2 and exponent goes up by 1, else mantissa becomes 2047 and
 * the loop ends.  encoded = {mantissa & 0xff, ((exponent & ~1) << 4) |
 * (mantissa >> 8), exponent & 1, 0x80}; the speed is (384000000 /
 * mantissa) >> exponent.
 *
 * Input: type, any value; baud, bits per second, any value; encoded,
 * room for 4 bytes; not NULL.
 * Output: the speed the chip makes, rounded down, and encoded written; 0
 * when the speed cannot be sent, and encoded is then not written.  It
 * cannot be sent when baud is below DRV_PL2303_BAUD_MIN or above the
 * type's baud_max, for a type outside the enum, and when the speed made
 * differs from baud by more than baud * 3 / 100 (computed in 64 bits;
 * the mantissa is not searched for a nearer one).
 * Precondition: none.
 * Errors: none beyond the 0 above.
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_get_supported_baud_rate, pl2303_encode_baud_rate_divisor and
 * pl2303_encode_baud_rate_divisor_alt (the table and the formulas).
 * Untrusted input: baud comes from a program; any value gives a speed or
 * 0 with no overflow and no division by 0.
 */
uint32_t
drv_pl2303_encode_baud(
	enum drv_pl2303_type type,
	uint32_t baud,
	uint8_t encoded[4]);

/*
 * Works out the line coding for SET_LINE: the items of wanted the chip
 * takes on top of current.
 *
 * result is current with each item of items that the chip takes copied
 * from wanted.  An item is taken when: char_bits 5 to 8; stop_bits 1 or
 * 2; parity NONE, ODD or EVEN; baud when drv_pl2303_encode_baud() gives a
 * speed s other than 0 (so within 3% of it).  A baud taken is reported as
 * wanted's (the speed asked), not s.  TTY_LINE_ITEM_FLOW is never taken
 * here (the flow is a vendor register, drv_pl2303_flow_request());
 * result.flow is current's.
 *
 * coding is result coded: bytes 0-3 drv_pl2303_encode_baud(result.baud);
 * byte 4 the stop bits (1 is 0, 2 is 2, but 2 with 5 data bits is 1, the
 * 1.5 stop bits of the chip); byte 5 the parity (NONE 0, ODD 1, EVEN 2);
 * byte 6 char_bits.  When result.baud cannot be coded (current's speed
 * was 0 or out of the type's range and no new speed was taken), the line
 * is coded at 9600, result.baud is 9600 and TTY_LINE_ITEM_BAUD is added
 * to the items returned.
 *
 * Input: type, a type of the enum; current, the chip's present line
 * (char_bits 5 to 8, stop_bits 1 or 2, a parity of the enum; baud any
 * value); wanted, the line asked for (any values); items,
 * TTY_LINE_ITEM_ bits (others ignored); coding, room for
 * DRV_PL2303_LINE_CODING_SIZE bytes; result, where the line goes.  No
 * pointer may be NULL.
 * Output: the items taken, a subset of TTY_LINE_ITEM_CHAR_BITS,
 * TTY_LINE_ITEM_STOP_BITS, TTY_LINE_ITEM_PARITY and TTY_LINE_ITEM_BAUD;
 * coding and *result written.  For a type outside the enum: 0, and
 * nothing written.
 * Precondition: none.
 * Errors: none; what is not taken is reported by the items returned.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_set_termios (the byte layout and its values); FreeBSD 15.0
 * sys/dev/usb/serial/uftdi.c (the 3% bound of a speed).
 * Untrusted input: wanted comes from a program; any value is valid.
 */
unsigned
drv_pl2303_line_coding(
	enum drv_pl2303_type type,
	const struct tty_line_settings *current,
	const struct tty_line_settings *wanted,
	unsigned items,
	uint8_t coding[DRV_PL2303_LINE_CODING_SIZE],
	struct tty_line_settings *result);

/*
 * Works out the vendor register write that sets the hardware flow
 * control.
 *
 * G: register 0x0a, mask 0x1c, value 0x1c for NONE and 0x18 for RTSCTS.
 * Others: register 0, mask 0xf0, value 0x00 for NONE, and for RTSCTS
 * 0x40 on H and 0x60 on the rest.  The caller reads the register (G:
 * register itself with VENDOR_READ_G; others: register | 0x80 with
 * VENDOR_READ), keeps the bits outside mask, puts value in, and writes it
 * back to register.
 *
 * Input: type and flow, any values; reg, mask and value, where the answer
 * goes; not NULL.
 * Output: 0 and *reg, *mask, *value.  On an error nothing is written.
 * Precondition: none.
 * Errors: EINVAL for a type or a flow outside its enum, or a NULL pointer.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_set_termios and pl2303_update_reg (the registers, masks and
 * values).
 * Untrusted input: none.
 */
int
drv_pl2303_flow_request(
	enum drv_pl2303_type type,
	enum tty_line_flow flow,
	uint16_t *reg,
	uint8_t *mask,
	uint8_t *value);

/*
 * Finds the status byte of an interrupt transfer.
 *
 * The status is byte 0 with DRV_PL2303_QUIRK_STATUS_FIRST in quirks and
 * byte DRV_PL2303_STATUS_INDEX otherwise.
 *
 * Input: quirks, DRV_PL2303_QUIRK_ bits (others ignored); data, length
 * bytes; length, any number; status, where the byte goes.  data and
 * status may not be NULL (data may be NULL when length is 0).
 * Output: 0 and *status.  On an error *status is not written.
 * Precondition: none.
 * Errors: EINVAL when length does not reach the status byte (length is
 * the index or less), or for a NULL pointer.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_update_line_status (the index of the status byte).
 * Untrusted input: data and length come from the device; nothing outside
 * data[0 .. length - 1] is read.
 */
int
drv_pl2303_status_byte(
	unsigned quirks,
	const uint8_t *data,
	size_t length,
	uint8_t *status);

/*
 * Turns a status byte into the modem lines the terminal reads.
 *
 * DCD gives TTY_MODEM_DCD, DSR TTY_MODEM_DSR, RING TTY_MODEM_RI and CTS
 * TTY_MODEM_CTS; the other bits give nothing.
 *
 * Input: status, any value.
 * Output: TTY_MODEM_INPUTS bits.
 * Precondition: none.
 * Errors: none.
 * Untrusted input: status comes from the device; any value is valid.
 */
unsigned
drv_pl2303_status_lines(
	uint8_t status);

/*
 * Works out the error of one received byte from the line errors the chip
 * reported before its transfer.
 *
 * BREAK in line_errors gives TTY_LINE_ERROR_BREAK to the last byte of the
 * transfer (index length - 1) when it is 0, and to no other byte.
 * Otherwise PARITY gives TTY_LINE_ERROR_PARITY to every byte; else
 * FRAMING gives TTY_LINE_ERROR_FRAMING to every byte; else OVERRUN gives
 * TTY_LINE_ERROR_OVERRUN to the first byte (index 0); everything else is
 * TTY_LINE_ERROR_NONE.
 *
 * Input: line_errors, the DRV_PL2303_STATUS_LINE_ERRORS bits gathered
 * from the interrupt transfers since the last data (others ignored);
 * index, the byte's place in the transfer; length, the transfer's bytes;
 * byte, the byte.
 * Output: the error.  An index of length or more gives
 * TTY_LINE_ERROR_NONE.
 * Precondition: none.
 * Errors: none.
 * Procedure referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_process_read_urb (which error comes first).  The break marks
 * only a last NUL, as FTDI's packets do, rather than every byte, so that
 * BRKINT raises one signal for one break.
 * Untrusted input: every argument may come from the device; any value is
 * valid.
 */
enum tty_line_error
drv_pl2303_byte_error(
	uint8_t line_errors,
	size_t index,
	size_t length,
	uint8_t byte);

/*
 * Reports the vendor requests of a chip's startup at the attach.
 *
 * G has none.  The others have 11, in order: read 0x8484; write 0x0404 =
 * 0; read 0x8484; read 0x8383; read 0x8484; write 0x0404 = 1; read
 * 0x8484; read 0x8383; write 0 = 1; write 1 = 0; write 2 = 0x24 on H and
 * 0x44 on the rest.
 *
 * Input: type, any value; count, where the number of steps goes, or
 * NULL when it is not wanted.
 * Output: the constant steps and *count (when count is not NULL); NULL
 * and a count of 0 for G and for a type outside the enum.
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_startup (the registers and values of the steps).
 * Untrusted input: none.
 */
const struct drv_pl2303_vendor_step *
drv_pl2303_startup_steps(
	enum drv_pl2303_type type,
	unsigned *count);

/*
 * Reports how long the chip may take to send the characters it still
 * holds once the last transfer has ended, in milliseconds.
 *
 * The time of DRV_PL2303_DRAIN_CHARACTERS frames, rounded up:
 * ceil(256 * frame_bits * 1000 / baud), frame_bits = 1 + char_bits + (1
 * with a parity) + stop_bits, computed in 64 bits.
 *
 * Input: line, the chip's line; not NULL.  Any values.
 * Output: the milliseconds; 0 for a baud of 0.  A time beyond what an
 * unsigned holds is reported as the largest unsigned (UINT_MAX).
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c
 * pl2303_port_probe (the drain delay of 256 characters).
 * Untrusted input: none; any value gives a result without overflow.
 */
unsigned
drv_pl2303_drain_ms(
	const struct tty_line_settings *line);

#endif
