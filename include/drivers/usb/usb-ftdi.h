/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The FTDI USB serial adapter driver (usb-ftdi.c), and its pure part
 * (usb-ftdi-proto.c): telling the chip apart, coding the speed and the
 * line for the chip, and splitting what the chip sends into its packets.
 * The pure part touches no device, so the same file is compiled into a
 * host test.
 *
 * A chip with several UARTs (FT2232, FT4232) has one interface for each;
 * each interface is a port of its own, and its channel number (1 for the
 * first UART) goes in wIndex of every request.  The single-UART chips of
 * the first generations take channel 0.
 *
 * The conventions are those of <drivers/usb/usb-serial.h>.
 */

#ifndef KERN_DRIVERS_USB_FTDI_H
#define KERN_DRIVERS_USB_FTDI_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/tty.h>

/*
 * Registers the FTDI driver with the USB core.
 *
 * Input: none.
 * Output: 0, or the error of drv_usb_driver_register().
 * Precondition: process context, once, after the USB core is up.
 * Errors: those of drv_usb_driver_register().
 * Untrusted input: none.
 */
int
drv_usb_ftdi_driver_register(void);

/* The chips the driver tells apart, by bcdDevice (drv_ftdi_classify()). */
enum drv_ftdi_type {
	DRV_FTDI_TYPE_232A,
	DRV_FTDI_TYPE_232B,
	DRV_FTDI_TYPE_2232C,
	DRV_FTDI_TYPE_232R,
	DRV_FTDI_TYPE_2232H,
	DRV_FTDI_TYPE_4232H,
	DRV_FTDI_TYPE_232H,
	DRV_FTDI_TYPE_X,
	DRV_FTDI_TYPE_2233HP,
	DRV_FTDI_TYPE_4233HP,
	DRV_FTDI_TYPE_2232HP,
	DRV_FTDI_TYPE_4232HP,
	DRV_FTDI_TYPE_233HP,
	DRV_FTDI_TYPE_232HP,
	DRV_FTDI_TYPE_4232HA
};

/* The number of enum drv_ftdi_type values. */
#define DRV_FTDI_TYPES	15U

/*
 * What a chip can do.  One constant entry for each type, owned by
 * usb-ftdi-proto.c and never freed.
 */
struct drv_ftdi_type_info {
	/* The chip's name for the log: "FT232A", "FT232R", "FT2232H", "FT-X", ... */
	const char *name;

	/* The highest speed, in bits per second: 3000000, or 12000000 for the high-speed chips. */
	uint32_t baud_max;

	/* Nonzero for a chip with the 120 MHz baud generator (the H and HP chips). */
	unsigned high_speed_clock;

	/* The UARTs on the chip: 1, 2 or 4. */
	unsigned channels;

	/* Nonzero for a chip with the latency timer (all but the 232A). */
	unsigned latency;
};

/*
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h (the
 * request numbers and their values, the bits of the two status bytes)
 * and drivers/usb/serial/ftdi_sio.c (the default latency of 16 ms, the
 * packet size of 64); FreeBSD 15.0 sys/dev/usb/serial/uftdi_reg.h, which
 * agrees.
 */

/* bmRequestType of a request to the chip and of a read from it. */
#define DRV_FTDI_REQUEST_OUT_TYPE		0x40U
#define DRV_FTDI_REQUEST_IN_TYPE		0xc0U

/* bRequest of each request. */
#define DRV_FTDI_REQUEST_RESET			0x00U
#define DRV_FTDI_REQUEST_MODEM_CONTROL		0x01U
#define DRV_FTDI_REQUEST_SET_FLOW		0x02U
#define DRV_FTDI_REQUEST_SET_BAUD		0x03U
#define DRV_FTDI_REQUEST_SET_DATA		0x04U
#define DRV_FTDI_REQUEST_GET_MODEM_STATUS	0x05U
#define DRV_FTDI_REQUEST_SET_LATENCY		0x09U
#define DRV_FTDI_REQUEST_GET_LATENCY		0x0aU

/* wValue of RESET that resets the channel's UART and its buffers. */
#define DRV_FTDI_RESET_ALL			0x0000U

/* The bit of SET_FLOW's wIndex, above the channel, that turns RTS/CTS on. */
#define DRV_FTDI_FLOW_RTS_CTS			0x0100U

/* The bit of SET_DATA's wValue that holds a break. */
#define DRV_FTDI_DATA_BREAK			0x4000U

/* The latency timer set at the attach, in milliseconds (the chip's own default). */
#define DRV_FTDI_LATENCY_MS			16U

/* The packet size used when the endpoint reports one of 0. */
#define DRV_FTDI_PACKET_DEFAULT			64U

/*
 * The lowest speed taken, in bits per second: the lowest that a 14-bit
 * divisor of the 3 MHz clock reaches within 3%.
 */
#define DRV_FTDI_BAUD_MIN			184U

/* Byte 0 of a received packet: the modem lines. */
#define DRV_FTDI_STATUS_CTS			0x10U
#define DRV_FTDI_STATUS_DSR			0x20U
#define DRV_FTDI_STATUS_RI			0x40U
#define DRV_FTDI_STATUS_DCD			0x80U

/* Byte 1 of a received packet: the line status. */
#define DRV_FTDI_LINE_OVERRUN			0x02U
#define DRV_FTDI_LINE_PARITY			0x04U
#define DRV_FTDI_LINE_FRAMING			0x08U
#define DRV_FTDI_LINE_BREAK			0x10U
#define DRV_FTDI_LINE_TRANSMITTER_EMPTY		0x40U

/*
 * One packet of a received transfer: its two status bytes and its data.
 * Filled by drv_ftdi_packet_next(); data points into the caller's
 * transfer and lives as long as it.
 */
struct drv_ftdi_packet {
	/* Byte 0: DRV_FTDI_STATUS_ bits. */
	uint8_t modem;

	/* Byte 1: DRV_FTDI_LINE_ bits. */
	uint8_t line;

	/* The bytes after the two, inside the transfer; not NULL when length is 0. */
	const uint8_t *data;

	/* The data bytes: 0 for a packet of status only. */
	size_t length;
};

/*
 * Tells the chip from bcdDevice.
 *
 * 0x200 is 232A, but with a serial_string of 0 it is 232B when the
 * latency timer is readable (an FT232B that reports 0x200 without a
 * serial number).  0x400 is 232B, 0x500 2232C, 0x600 232R, 0x700 2232H,
 * 0x800 4232H, 0x900 232H, 0x1000 X, 0x2800 2233HP, 0x2900 4233HP,
 * 0x3000 2232HP, 0x3100 4232HP, 0x3200 233HP, 0x3300 232HP, 0x3600
 * 4232HA.  Below 0x200 (the SIO) and anything else is not served.
 *
 * Input: device_release, bcdDevice; serial_string, iSerialNumber;
 * latency_readable, the outcome of GET_LATENCY: -1 not asked, 0 failed,
 * 1 answered (any other value is taken as -1); type, where the type
 * goes; not NULL.
 * Output: 0 and *type.  On an error *type is not written.
 * Precondition: none.
 * Errors: EAGAIN for 0x200 with a serial_string of 0 while
 * latency_readable is -1 (the caller asks and calls again); ENODEV for a
 * release not served; EINVAL for a NULL type.
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_determine_type (the release of each chip).
 * Untrusted input: the descriptor comes from the device; any value gives
 * a type or ENODEV.
 */
int
drv_ftdi_classify(
	uint16_t device_release,
	uint8_t serial_string,
	int latency_readable,
	enum drv_ftdi_type *type);

/*
 * Reports what a chip can do.
 *
 * 232A, 232B, 232R and X: 1 channel; 2232C: 2; all of them baud_max
 * 3000000 and no high-speed clock.  2232H, 2232HP and 2233HP: 2
 * channels; 4232H, 4232HP, 4233HP and 4232HA: 4; 232H, 232HP and 233HP:
 * 1; all of them baud_max 12000000 with the high-speed clock.  latency
 * is 0 for the 232A only.
 *
 * Input: type, any value.
 * Output: the type's constant entry; NULL for a type outside the enum.
 * Precondition: none.
 * Errors: none.
 * Untrusted input: none.
 */
const struct drv_ftdi_type_info *
drv_ftdi_type_info(
	enum drv_ftdi_type type);

/*
 * Reports the channel number of an interface, for wIndex.
 *
 * 0 for the 232A, 232B and 232R; 1 + interface_number for every other
 * chip (the first UART is 1).
 *
 * Input: type, any value; interface_number, bInterfaceNumber.
 * Output: the channel; 0 for a type outside the enum.
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_determine_type (the channel of each chip).
 * Untrusted input: interface_number comes from the device; any value
 * gives a channel without overflow (the caller's interface numbers are
 * at most 255).
 */
unsigned
drv_ftdi_channel(
	enum drv_ftdi_type type,
	unsigned interface_number);

/*
 * Works out SET_BAUD's wValue and wIndex for a speed, and the speed the
 * chip makes of it.
 *
 * The clock: with the high-speed clock and a baud of 1200 or more, d8 =
 * round(96000000 / baud) and the divisor takes the bit 0x20000; otherwise
 * d8 = round(24000000 / baud).  round(n / d) is (2n + d) / (2d) in
 * integers (a half rounds up), in 64 bits.
 *
 * 232A: when d8 & 7 is 7, d8 goes up by 1.  integral = d8 >> 3 and frac
 * = d8 & 7: frac 1 adds 0xc000, frac 2 and 3 add 0x8000, frac 4 to 7 add
 * 0x4000, and frac 0 with an integral of 1 makes the divisor 0.  The
 * speed made is 24000000 / (8 * integral + e) with e = 0, 1, 2, 2, 4, 4,
 * 4 for frac 0 to 6.
 *
 * Others: integral = d8 >> 3, divisor = integral | (code << 14) with code
 * = 0, 3, 2, 4, 1, 5, 6, 7 for d8 & 7 = 0 to 7; a divisor of 1 becomes 0
 * and one of 0x4001 becomes 1.  The speed made is (clock * 8) / d8, the
 * clock being 12000000 or 3000000.
 *
 * An integral above 0x3fff cannot be sent.  value = divisor & 0xffff;
 * index = divisor >> 16, and for a channel other than 0 index =
 * (index << 8) | channel.
 *
 * Input: type, any value; channel, from drv_ftdi_channel() (0 to 255);
 * baud, bits per second, any value; value, index and actual, where the
 * answer goes; not NULL.
 * Output: 0 with *value, *index, and in *actual the speed the chip makes,
 * rounded down (the caller reports the baud asked).  On an error nothing
 * is written.
 * Precondition: none.
 * Errors: ERANGE for a baud of 0, above the type's baud_max, with an
 * integral above 0x3fff, or with |actual - baud| above baud * 3 / 100;
 * EINVAL for a type outside the enum or a NULL pointer.
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_232am_baud_base_to_divisor, ftdi_232bm_baud_base_to_divisor and
 * ftdi_2232h_baud_base_to_divisor (the rounding, the fraction codes and
 * the special cases); FreeBSD 15.0 sys/dev/usb/serial/uftdi.c (the 3%
 * bound and the 14-bit range).
 * Untrusted input: baud comes from a program; any value gives an answer
 * with no overflow and no division by 0.
 */
int
drv_ftdi_baud_request(
	enum drv_ftdi_type type,
	unsigned channel,
	uint32_t baud,
	uint16_t *value,
	uint16_t *index,
	uint32_t *actual);

/*
 * Works out SET_DATA's wValue for a line shape and a break.
 *
 * value = char_bits | (parity << 8) | (stop << 11) | (DRV_FTDI_DATA_BREAK
 * when break_on), with parity NONE 0, ODD 1, EVEN 2 and stop 0 for 1
 * stop bit and 2 for 2.
 *
 * Input: line, the shape (char_bits, stop_bits, parity; baud and flow are
 * not read); break_on, nonzero to hold a break; value, where the answer
 * goes.  line and value may not be NULL.
 * Output: 0 and *value.  On an error *value is not written.
 * Precondition: none.
 * Errors: EINVAL for char_bits other than 7 and 8, stop_bits other than
 * 1 and 2, a parity outside the enum, or a NULL pointer.
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h
 * (FTDI_SIO_SET_DATA's fields).
 * Untrusted input: the line may come from a program; any value gives an
 * answer or EINVAL.
 */
int
drv_ftdi_data_value(
	const struct tty_line_settings *line,
	int break_on,
	uint16_t *value);

/*
 * Works out MODEM_CONTROL's wValue that drives DTR and RTS to lines.
 *
 * 0x0300 (both lines are written) | 0x01 with TTY_MODEM_DTR | 0x02 with
 * TTY_MODEM_RTS.
 *
 * Input: lines, TTY_MODEM_ bits (others ignored).
 * Output: the value.
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.h
 * (FTDI_SIO_SET_MODEM_CTRL's fields).
 * Untrusted input: none.
 */
uint16_t
drv_ftdi_modem_value(
	unsigned lines);

/*
 * Works out SET_FLOW's wIndex.
 *
 * (DRV_FTDI_FLOW_RTS_CTS for TTY_LINE_FLOW_RTSCTS, 0 otherwise) |
 * channel.
 *
 * Input: flow, any value (one outside the enum is taken as none);
 * channel, 0 to 255.
 * Output: the index.
 * Precondition: none.
 * Errors: none.
 * Untrusted input: none.
 */
uint16_t
drv_ftdi_flow_index(
	enum tty_line_flow flow,
	unsigned channel);

/*
 * Reports the size of the packets a bulk IN transfer is split into.
 *
 * Input: max_packet_size, wMaxPacketSize of the bulk IN endpoint.
 * Output: max_packet_size & 0x7ff; DRV_FTDI_PACKET_DEFAULT when that is 0.
 * Precondition: none.
 * Errors: none.
 * Untrusted input: the size comes from the device; any value gives 1 to
 * 2047.
 */
size_t
drv_ftdi_packet_size(
	uint16_t max_packet_size);

/*
 * Takes the next packet of a received transfer.
 *
 * Packets are packet_size bytes from the start of the transfer, the last
 * one shorter.  Each begins with the two status bytes.  A last piece of
 * fewer than 2 bytes is broken and is dropped.
 *
 * Input: data, length bytes of the transfer (NULL only when length is 0);
 * packet_size, from drv_ftdi_packet_size(); offset, where the next packet
 * starts (0 for the first), in and out; packet, where the packet goes.
 * offset and packet may not be NULL.
 * Output: 1 with *packet and *offset moved past it; 0 when no packet is
 * left (offset at or past length; a broken last piece, offset then set to
 * length) or for a packet_size of 0.  On 0 *packet is not written.
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_process_read_urb and ftdi_process_packet (the packets and their
 * two status bytes).
 * Untrusted input: the transfer and its length come from the device;
 * nothing outside data[0 .. length - 1] is read or pointed to, and every
 * call moves offset forward or returns 0.
 */
int
drv_ftdi_packet_next(
	const uint8_t *data,
	size_t length,
	size_t packet_size,
	size_t *offset,
	struct drv_ftdi_packet *packet);

/*
 * Turns byte 0 of a packet into the modem lines the terminal reads.
 *
 * CTS gives TTY_MODEM_CTS, DSR TTY_MODEM_DSR, RI TTY_MODEM_RI and DCD
 * TTY_MODEM_DCD; the other bits give nothing.
 *
 * Input: modem, any value.
 * Output: TTY_MODEM_INPUTS bits.
 * Precondition: none.
 * Errors: none.
 * Untrusted input: modem comes from the device; any value is valid.
 */
unsigned
drv_ftdi_status_lines(
	uint8_t modem);

/*
 * Works out the error of one received byte from its packet's line status.
 *
 * BREAK gives TTY_LINE_ERROR_BREAK to the last byte of the packet (index
 * length - 1) when it is 0, and to no other byte.  Otherwise PARITY gives
 * TTY_LINE_ERROR_PARITY to every byte; else FRAMING gives
 * TTY_LINE_ERROR_FRAMING to every byte; else OVERRUN gives
 * TTY_LINE_ERROR_OVERRUN to the first byte (index 0); everything else is
 * TTY_LINE_ERROR_NONE.
 *
 * Input: line, byte 1 of the packet (DRV_FTDI_LINE_ bits; others
 * ignored); index, the byte's place among the packet's data bytes;
 * length, the packet's data bytes; byte, the byte.
 * Output: the error.  An index of length or more gives
 * TTY_LINE_ERROR_NONE.
 * Precondition: none.
 * Errors: none.
 * Procedure referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_process_packet (which error comes first, the break on the last
 * NUL).  An overrun marks the first byte rather than adding a NUL, as the
 * terminal takes an OVERRUN byte as data.
 * Untrusted input: every argument may come from the device; any value is
 * valid.
 */
enum tty_line_error
drv_ftdi_byte_error(
	uint8_t line,
	size_t index,
	size_t length,
	uint8_t byte);

/*
 * Tells whether an interface of an FTDI chip is a JTAG port of a board,
 * not a serial port.
 *
 * 1 for vendor 0x0403, product 0x6010 and interface 0 when manufacturer
 * is "CALAO Systems" or product_name is "Arrow USB Blaster",
 * "BeagleBone/XDS100V2" or "SNAP Connect E10"; 0 otherwise.
 *
 * Input: vendor and product, idVendor and idProduct; interface_number,
 * bInterfaceNumber; manufacturer and product_name, the device's strings,
 * NUL-terminated, or NULL when not read (NULL matches nothing).
 * Output: 1 or 0.
 * Precondition: none.
 * Errors: none.
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio.c
 * ftdi_8u2232c_probe (the strings).
 * Untrusted input: the strings come from the device; they are read only
 * up to their NUL.
 */
int
drv_ftdi_interface_excluded(
	uint16_t vendor,
	uint16_t product,
	unsigned interface_number,
	const char *manufacturer,
	const char *product_name);

#endif
