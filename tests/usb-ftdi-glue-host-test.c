/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the FTDI chip driver (usb-ftdi.c) with the common part of the USB
 * serial drivers (usb-serial.c) on the host, against the fake kernel of
 * usb-serial-host-fake.c.
 *
 * The test plays the USB core (it calls the registered driver's match,
 * attach and detach), the terminal (it calls the operations the driver
 * registered), and the device (it ends the transfers the driver submits,
 * with the data it chooses, and it answers control transfers from a
 * script).  It calls drv_usb_serial_service() where the worker thread
 * would run.
 *
 * Every expected value is worked out by hand from the FTDI requests and
 * the divisor tables, never taken from the driver's output.  The worked
 * values:
 *   - 9600 baud on the 3 MHz clock: 24000000 / 9600 = 2500 = 0x9c4, so
 *     the whole part is 0x138 and the fraction 4/8, whose code is 1: the
 *     divisor is 0x138 | (1 << 14) = 0x4138.
 *   - 115200 baud on the 3 MHz clock: 24000000 / 115200 = 208.33 -> 208 =
 *     0x1a0, the whole part 0x1a, no fraction: 0x001a.
 *   - 115200 baud on the 12 MHz clock: 96000000 / 115200 = 833.33 -> 833 =
 *     0x341, the whole part 0x68 and the fraction 1/8, whose code is 3:
 *     0xc068, with the bit 0x20000 of the 12 MHz clock, so wValue is 0xc068
 *     and wIndex is 0x0200 | the channel.
 *   - 183 baud: 24000000 / 183 = 131147 -> the whole part 16393, above the
 *     14 bits that fit (0x3fff): no divisor.
 *
 * Build and run from the top of the tree:
 *   sh plan/ws435/tests/run-unit.sh usb-ftdi-glue
 */

#include <stdio.h>
#include <string.h>

#include "usb-serial-host-fake.h"

/* The number of checks that failed; main reports it at the end. */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

/* Reports a failed check with where it is, and counts it. */
static void
test_check(
	int condition,
	const char *what,
	int line)
{
	test_checks++;
	if (condition != 0)
		return;

	test_failures++;
	printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(condition) test_check((condition) != 0, #condition, __LINE__)

/* The device's vendor, the product of the usual chips, and the product the JTAG boards share. */
#define TEST_VENDOR		0x0403U
#define TEST_PRODUCT		0x6001U
#define TEST_PRODUCT_JTAG	0x6010U

/* The driver the world registered. */
static struct drv_usb_driver *test_driver;

/* Which interface of the adapter the case attaches. */
static struct drv_usb_interface *test_interface;

/* The most bytes a case builds for one transfer. */
#define TEST_BUFFER_MAX		1024U

/* Fills the bytes of a case's transfer. */
static uint8_t test_transfer[TEST_BUFFER_MAX];

/* Runs the checks on one control transfer the driver made. */
static void
test_control(
	unsigned index,
	uint8_t request_type,
	uint8_t request,
	uint16_t value,
	uint16_t wIndex,
	size_t length,
	int line)
{
	const struct fake_control_record *record;

	record = fake_control_at(index);
	test_check(record != NULL, "a control transfer was made", line);
	if (record == NULL)
		return;
	test_check(record->request_type == request_type, "bmRequestType", line);
	test_check(record->request == request, "bRequest", line);
	test_check(record->value == value, "wValue", line);
	test_check(record->index == wIndex, "wIndex", line);
	test_check(record->length == length, "wLength", line);
}

#define CONTROL(index, request_type, request, value, wIndex, length) \
	test_control((index), (request_type), (request), (value), (wIndex), (length), __LINE__)

/* The requests of the chip, as the data sheet numbers them. */
#define OUT_TYPE	0x40U
#define IN_TYPE		0xc0U
#define REQ_RESET	0x00U
#define REQ_MODEM	0x01U
#define REQ_FLOW	0x02U
#define REQ_BAUD	0x03U
#define REQ_DATA	0x04U
#define REQ_STATUS	0x05U
#define REQ_SET_LAT	0x09U
#define REQ_GET_LAT	0x0aU

/*
 * Starts a case: an empty world with an adapter of one interface of the
 * given chip, the driver registered, and no attach yet.
 *
 * release is bcdDevice, serial the iSerialNumber index, packet the bulk
 * endpoints' size, product the idProduct, number the interface's number.
 */
static void
test_world(
	unsigned release,
	unsigned serial,
	unsigned packet,
	unsigned product,
	unsigned number)
{
	struct drv_usb_interface_descriptor *interface_descriptor;
	struct drv_usb_device_descriptor *descriptor;
	struct fake_adapter adapter;
	int error;

	fake_adapter_default(&adapter);
	adapter.has_interrupt = 0;
	adapter.in_packet = packet;
	adapter.out_packet = packet;
	fake_reset();
	fake_build(&adapter);

	descriptor = fake_device_descriptor();
	descriptor->vendor = TEST_VENDOR;
	descriptor->product = (uint16_t)product;
	descriptor->device_release = (uint16_t)release;
	descriptor->serial_string = (uint8_t)serial;
	descriptor->manufacturer_string = 0U;
	descriptor->product_string = 0U;

	/* The fake's interface 0 has the bulk pair; its number is what the driver reads as the channel's. */
	test_interface = fake_interface(0);
	interface_descriptor = (struct drv_usb_interface_descriptor *)drv_usb_interface_descriptor(test_interface);
	interface_descriptor->interface_number = (uint8_t)number;

	error = drv_usb_ftdi_driver_register();
	CHECK(error == 0);
	test_driver = fake_registered_driver();
	CHECK(test_driver != NULL);
}

/* The attach of the case's interface, as the USB core does it. */
static int
test_attach(void)
{
	return test_driver->attach(test_interface, NULL);
}

/* The detach of the case's interface, as the USB core does it, and a check that nothing is left. */
static void
test_detach(void)
{
	int error;

	error = test_driver->detach(test_interface, 0U);
	CHECK(error == 0);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);
	CHECK(fake_threads_outstanding() == 0U);
	CHECK(fake_locks_held() == 0U);
	CHECK(drv_usb_interface_driver_data(test_interface) == NULL);
}

/* The port the driver registered with the terminal. */
static struct drv_usb_serial_port *
test_port(void)
{
	return fake_tty_port();
}

/* Runs the worker's rounds until it has no more work. */
static void
test_service(void)
{
	unsigned round;

	for (round = 0U; round < 64U; round++) {
		if (drv_usb_serial_service(test_port()) == 0)
			break;
	}
}

/* Opens the terminal at the speed, 8 bits, no parity, one stop bit, with the flow control. */
static int
test_open_with(
	uint32_t baud,
	enum tty_line_flow flow,
	struct tty_line_settings *actual)
{
	struct tty_line_settings settings;

	memset(&settings, 0, sizeof(settings));
	memset(actual, 0, sizeof(*actual));
	settings.char_bits = 8U;
	settings.stop_bits = 1U;
	settings.parity = TTY_LINE_PARITY_NONE;
	settings.baud = baud;
	settings.flow = flow;
	return fake_tty_ops()->open(fake_tty_port(), &settings, actual);
}

/* Opens at 9600 with no flow control, and lets the worker put the transfers on the bus. */
static void
test_open(void)
{
	struct tty_line_settings actual;
	int error;

	error = test_open_with(9600U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == 0);
	test_service();
}

/* Asks the terminal's set operation for the items; returns the items changed. */
static unsigned
test_set(
	unsigned items,
	unsigned char_bits,
	unsigned stop_bits,
	enum tty_line_parity parity,
	uint32_t baud,
	enum tty_line_flow flow,
	struct tty_line_settings *actual)
{
	struct tty_line_settings wanted;

	memset(&wanted, 0, sizeof(wanted));
	memset(actual, 0, sizeof(*actual));
	wanted.char_bits = char_bits;
	wanted.stop_bits = stop_bits;
	wanted.parity = parity;
	wanted.baud = baud;
	wanted.flow = flow;
	return fake_tty_ops()->set(fake_tty_port(), &wanted, items, actual);
}

/* The 130-byte transfer's bytes of the data of packets: byte i of a run starts from a counting pattern. */
static uint8_t
test_pattern(
	size_t index)
{
	return (uint8_t)((index * 7U + 3U) & 0xffU);
}

/* The match of the driver: which interfaces it takes. */
static void
test_match(void)
{
	struct fake_adapter adapter;
	struct drv_usb_endpoint *bulk_in;

	/* Registered once under its name, with the table of adapters. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	CHECK(strcmp(test_driver->name, "usb-ftdi") == 0);
	CHECK(test_driver->ids == drv_ftdi_ids);
	CHECK(test_driver->id_count == drv_ftdi_id_count);
	CHECK(test_driver->id_count > 0U);

	/* A listed adapter with both bulk endpoints and a host controller that runs transfers together. */
	CHECK(test_driver->match(test_interface, NULL) == 100);

	/* An interface that has no endpoints at all. */
	CHECK(test_driver->match(fake_interface(1), NULL) == 0);

	/* An interface whose only IN endpoint is turned round: two OUT endpoints and no bulk IN. */
	bulk_in = fake_bulk_in();
	fake_endpoint_describe(bulk_in, 0x01U, 0x02U, 64U);
	CHECK(test_driver->match(test_interface, NULL) == 0);
	fake_endpoint_describe(bulk_in, 0x81U, 0x02U, 64U);
	CHECK(test_driver->match(test_interface, NULL) == 100);

	/* An interface with no bulk OUT endpoint: it is turned into an IN one. */
	fake_endpoint_describe(fake_bulk_out(), 0x82U, 0x02U, 64U);
	CHECK(test_driver->match(test_interface, NULL) == 0);
	fake_endpoint_describe(fake_bulk_out(), 0x02U, 0x02U, 64U);
	CHECK(test_driver->match(test_interface, NULL) == 100);

	/* An interrupt endpoint is not a bulk one. */
	fake_endpoint_describe(bulk_in, 0x81U, 0x03U, 64U);
	CHECK(test_driver->match(test_interface, NULL) == 0);
	fake_endpoint_describe(bulk_in, 0x81U, 0x02U, 64U);

	/* A product that is not in the table, and another vendor's device. */
	fake_device_descriptor()->product = 0x9999U;
	CHECK(test_driver->match(test_interface, NULL) == 0);
	fake_device_descriptor()->product = TEST_PRODUCT;
	fake_device_descriptor()->vendor = 0x067bU;
	CHECK(test_driver->match(test_interface, NULL) == 0);
	fake_device_descriptor()->vendor = TEST_VENDOR;
	CHECK(test_driver->match(test_interface, NULL) == 100);

	/* The match makes no control transfer and reads no string. */
	CHECK(fake_control_count() == 0U);
	CHECK(fake_string_reads() == 0U);

	/* A host controller that cannot run transfers together. */
	fake_adapter_default(&adapter);
	adapter.has_interrupt = 0;
	adapter.hcd_capabilities = DRV_USB_HCD_CAP_QUEUED_BULK;
	fake_reset();
	fake_build(&adapter);
	fake_device_descriptor()->vendor = TEST_VENDOR;
	fake_device_descriptor()->product = TEST_PRODUCT;
	CHECK(drv_usb_ftdi_driver_register() == 0);
	test_driver = fake_registered_driver();
	CHECK(test_driver->match(fake_interface(0), NULL) == 0);
}

/* The attach of an FT232R: the latency timer, the description. */
static void
test_attach_232r(void)
{
	const struct tty_port_description *description;
	struct drv_usb_urb *urb;
	int error;

	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);

	/* The only control transfer is the latency timer's set: 16 ms, channel 0. */
	CHECK(fake_control_count() == 1U);
	CONTROL(0U, OUT_TYPE, REQ_SET_LAT, 16U, 0U, 0U);

	/* One terminal, described as the chip. */
	CHECK(fake_tty_registers() == 1U);
	description = fake_tty_description();
	CHECK(strcmp(description->driver, "usb-ftdi") == 0);
	CHECK(strcmp(description->detail, "FT232R at usb1 port 2") == 0);
	CHECK(description->baud_min == 184U);
	CHECK(description->baud_max == 3000000U);
	CHECK(description->capabilities == (TTY_PORT_CAN_BREAK | TTY_PORT_CAN_RTSCTS));
	CHECK(drv_usb_interface_driver_data(test_interface) != NULL);

	/* Nothing is on the bus before the first open; after it the transfers are 512 bytes, two deep. */
	CHECK(fake_urb_pending_count(NULL) == 0U);
	test_open();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	urb = fake_urb_pending(fake_bulk_in(), 0U);
	CHECK(urb != NULL);
	if (urb != NULL)
		CHECK(fake_urb_length(urb) == 512U);

	/* Takes the port away. */
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
	CHECK(fake_tty_withdraws() == 1U);
	CHECK(fake_tty_releases() == 1U);
}

/* The attach of an FT2232H: the channel of each interface, the high-speed limit, the JTAG exclusion. */
static void
test_attach_2232h(void)
{
	const struct tty_port_description *description;
	struct drv_usb_urb *urb;
	int error;

	/* Interface 1 is channel 2, named B. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 1U);
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_device_descriptor()->product_string = 2U;
	fake_string_set(1U, "CALAO Systems");
	fake_string_set(2U, "Arrow USB Blaster");
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_control_count() == 1U);
	CONTROL(0U, OUT_TYPE, REQ_SET_LAT, 16U, 2U, 0U);
	description = fake_tty_description();
	CHECK(strcmp(description->detail, "FT2232H channel B at usb1 port 2") == 0);
	CHECK(description->baud_max == 12000000U);
	CHECK(description->baud_min == 184U);

	/* Interface 1 is never taken for a JTAG port: its strings are not read, though they would exclude it. */
	CHECK(fake_string_reads() == 0U);
	CHECK(fake_log_count() == 0U);

	/* A transfer of a high-speed chip is one packet of 512 bytes. */
	test_open();
	urb = fake_urb_pending(fake_bulk_in(), 0U);
	CHECK(urb != NULL);
	if (urb != NULL)
		CHECK(fake_urb_length(urb) == 512U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* Interface 0 with the manufacturer of a board's JTAG port: refused, and logged once. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_device_descriptor()->product_string = 2U;
	fake_string_set(1U, "CALAO Systems");
	fake_string_set(2U, "something");
	error = test_attach();
	CHECK(error == ENODEV);
	CHECK(fake_string_reads() == 2U);
	CHECK(fake_string_last_language() == 0U);
	CHECK(fake_log_count() == 1U);
	CHECK(fake_log_find("JTAG") == 1U);
	CHECK(fake_tty_registers() == 0U);
	CHECK(fake_control_count() == 0U);
	CHECK(drv_usb_interface_driver_data(test_interface) == NULL);
	test_detach();

	/* The product's name alone excludes, too. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_device_descriptor()->product_string = 2U;
	fake_string_set(1U, "FTDI");
	fake_string_set(2U, "BeagleBone/XDS100V2");
	error = test_attach();
	CHECK(error == ENODEV);
	CHECK(fake_tty_registers() == 0U);
	test_detach();

	/* A device with no manufacturer string is judged by its product string, read in the device's first language. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->product_string = 2U;
	fake_string_set(2U, "SNAP Connect E10");
	error = test_attach();
	CHECK(error == ENODEV);
	CHECK(fake_string_reads() == 1U);
	CHECK(fake_string_last_language() == 0U);
	test_detach();

	/* A device with no product string is judged by its manufacturer string, in the first language too. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_string_set(1U, "CALAO Systems");
	error = test_attach();
	CHECK(error == ENODEV);
	CHECK(fake_string_reads() == 1U);
	CHECK(fake_string_last_language() == 0U);
	test_detach();

	/* Another vendor's device with the same product number is no candidate: no string is read. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->vendor = 0x067bU;
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_string_set(1U, "CALAO Systems");
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_string_reads() == 0U);
	test_detach();

	/* A string that cannot be read leaves the interface a serial port. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->manufacturer_string = 1U;
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_string_reads() == 1U);
	test_detach();

	/* Interface 0 of an ordinary FT2232H: channel A, strings read, taken. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT_JTAG, 0U);
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_device_descriptor()->product_string = 2U;
	fake_string_set(1U, "FTDI");
	fake_string_set(2U, "Dual RS232-HS");
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_string_reads() == 2U);
	CHECK(fake_string_last_language() == 0U);
	CONTROL(0U, OUT_TYPE, REQ_SET_LAT, 16U, 1U, 0U);
	CHECK(strcmp(fake_tty_description()->detail, "FT2232H channel A at usb1 port 2") == 0);
	test_detach();

	/* The strings are read only for the product the boards share. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	fake_device_descriptor()->manufacturer_string = 1U;
	fake_string_set(1U, "CALAO Systems");
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_string_reads() == 0U);
	test_detach();
}

/* The two oldest chips: told apart by the serial number and by the latency timer's read. */
static void
test_attach_old_chips(void)
{
	static const uint8_t latency_answer[1] = { 16U };
	int error;

	/* 0x200 with no serial number and a timer that answers: FT232B, which has the timer to set. */
	test_world(0x200U, 0U, 64U, TEST_PRODUCT, 0U);
	fake_control_answer(0, latency_answer, 1U, 1U);
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_control_count() == 2U);
	CONTROL(0U, IN_TYPE, REQ_GET_LAT, 0U, 0U, 1U);
	CONTROL(1U, OUT_TYPE, REQ_SET_LAT, 16U, 0U, 0U);
	CHECK(strcmp(fake_tty_description()->detail, "FT232B at usb1 port 2") == 0);
	test_detach();

	/* A timer that does not answer: FT232A, which has none to set. */
	test_world(0x200U, 0U, 64U, TEST_PRODUCT, 0U);
	fake_control_answer(EIO, NULL, 0U, 0U);
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_control_count() == 1U);
	CONTROL(0U, IN_TYPE, REQ_GET_LAT, 0U, 0U, 1U);
	CHECK(strcmp(fake_tty_description()->detail, "FT232A at usb1 port 2") == 0);
	test_detach();

	/* An answer with no byte in it is no answer. */
	test_world(0x200U, 0U, 64U, TEST_PRODUCT, 0U);
	fake_control_answer(0, NULL, 0U, 0U);
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_control_count() == 1U);
	CHECK(strcmp(fake_tty_description()->detail, "FT232A at usb1 port 2") == 0);
	test_detach();

	/* 0x200 with a serial number is an FT232A without asking. */
	test_world(0x200U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_control_count() == 0U);
	CHECK(strcmp(fake_tty_description()->detail, "FT232A at usb1 port 2") == 0);
	test_detach();

	/* 0x400 is an FT232B with its timer. */
	test_world(0x400U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	CHECK(fake_control_count() == 1U);
	CONTROL(0U, OUT_TYPE, REQ_SET_LAT, 16U, 0U, 0U);
	CHECK(strcmp(fake_tty_description()->detail, "FT232B at usb1 port 2") == 0);
	test_detach();
}

/* Releases the driver does not serve: refused with a log line, and nothing left. */
static void
test_attach_unserved(void)
{
	int error;

	/* The oldest chip, the SIO. */
	test_world(0x100U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == ENODEV);
	CHECK(fake_log_count() == 1U);
	CHECK(fake_log_find("0x0100") == 1U);
	CHECK(fake_tty_registers() == 0U);
	CHECK(fake_control_count() == 0U);
	test_detach();

	/* A release no chip has. */
	test_world(0x1100U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == ENODEV);
	CHECK(fake_log_count() == 1U);
	CHECK(fake_log_find("0x1100") == 1U);
	CHECK(fake_tty_registers() == 0U);
	test_detach();
}

/* An attach that fails at any step leaves nothing behind. */
static void
test_attach_failures(void)
{
	struct drv_usb_urb *urb;
	unsigned attempt;
	unsigned failed;
	int error;

	/* Fails the nth allocation in turn until the attach goes through. */
	failed = 0U;
	for (attempt = 1U; attempt < 40U; attempt++) {
		test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
		fake_fail_allocation(attempt);
		error = test_attach();
		if (error == 0) {
			fake_fail_allocation(0U);
			test_detach();
			break;
		}
		failed++;
		CHECK(error == ENOMEM);
		CHECK(fake_tty_registers() == 0U);
		CHECK(drv_usb_interface_driver_data(test_interface) == NULL);
		test_detach();
	}
	CHECK(failed > 3U);
	CHECK(attempt < 40U);

	/* The terminal that cannot be registered. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	fake_tty_register_error(ENOSPC);
	error = test_attach();
	CHECK(error == ENOSPC);
	CHECK(drv_usb_interface_driver_data(test_interface) == NULL);
	test_detach();

	/* An endpoint that reports a packet of no bytes. */
	test_world(0x600U, 1U, 0U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == EINVAL);
	CHECK(fake_tty_registers() == 0U);
	test_detach();

	/* A packet size that does not divide 512: a transfer holds a whole number of packets, two here, 384 bytes. */
	test_world(0x600U, 1U, 192U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	urb = fake_urb_pending(fake_bulk_in(), 0U);
	CHECK(urb != NULL);
	if (urb != NULL)
		CHECK(fake_urb_length(urb) == 384U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* A packet size with the high bits that do not count: the packet is the low 11 bits. */
	test_world(0x600U, 1U, 0x840U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_detach();
}

/* The first open: reset, speed, data format, flow control, in that order, with the channel. */
static void
test_open_sequence(void)
{
	struct tty_line_settings actual;
	int error;

	/* An FT232R at 9600 8N1: the speed is 0x4138 and there is no channel. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	error = test_open_with(9600U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == 0);
	CHECK(fake_control_count() == 5U);
	CONTROL(1U, OUT_TYPE, REQ_RESET, 0x0000U, 0x0000U, 0U);
	CONTROL(2U, OUT_TYPE, REQ_BAUD, 0x4138U, 0x0000U, 0U);
	CONTROL(3U, OUT_TYPE, REQ_DATA, 0x0008U, 0x0000U, 0U);
	CONTROL(4U, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0000U, 0U);
	CHECK(actual.char_bits == 8U);
	CHECK(actual.stop_bits == 1U);
	CHECK(actual.parity == TTY_LINE_PARITY_NONE);
	CHECK(actual.baud == 9600U);
	CHECK(actual.flow == TTY_LINE_FLOW_NONE);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* An FT2232H, interface 0 (channel 1), at 115200 with RTS/CTS: the channel is in every wIndex. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	error = test_open_with(115200U, TTY_LINE_FLOW_RTSCTS, &actual);
	CHECK(error == 0);
	CHECK(fake_control_count() == 5U);
	CONTROL(1U, OUT_TYPE, REQ_RESET, 0x0000U, 0x0001U, 0U);
	CONTROL(2U, OUT_TYPE, REQ_BAUD, 0xc068U, 0x0201U, 0U);
	CONTROL(3U, OUT_TYPE, REQ_DATA, 0x0008U, 0x0001U, 0U);
	CONTROL(4U, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0101U, 0U);
	CHECK(actual.baud == 115200U);
	CHECK(actual.flow == TTY_LINE_FLOW_RTSCTS);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* Interface 1 of the same chip is channel 2. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 1U);
	error = test_attach();
	CHECK(error == 0);
	error = test_open_with(115200U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == 0);
	CONTROL(1U, OUT_TYPE, REQ_RESET, 0x0000U, 0x0002U, 0U);
	CONTROL(2U, OUT_TYPE, REQ_BAUD, 0xc068U, 0x0202U, 0U);
	CONTROL(3U, OUT_TYPE, REQ_DATA, 0x0008U, 0x0002U, 0U);
	CONTROL(4U, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0002U, 0U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* A chip that does not answer the reset: the open fails and no later request is made. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	fake_control_answer(EIO, NULL, 0U, 0U);
	error = test_open_with(9600U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == EIO);
	CHECK(fake_control_count() == 2U);
	test_detach();

	/* A chip that does not answer the speed: the open fails. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	fake_control_answer(0, NULL, 0U, 0U);
	fake_control_answer(EIO, NULL, 0U, 0U);
	error = test_open_with(9600U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == EIO);
	test_detach();

	/* A stop bit count and a parity the chip cannot code are not failures of the open: those items keep what they had. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	{
		struct tty_line_settings settings;

		memset(&settings, 0, sizeof(settings));
		memset(&actual, 0, sizeof(actual));
		settings.char_bits = 8U;
		settings.stop_bits = 3U;
		settings.parity = (enum tty_line_parity)5;
		settings.baud = 9600U;
		error = fake_tty_ops()->open(fake_tty_port(), &settings, &actual);
	}
	CHECK(error == 0);
	CONTROL(3U, OUT_TYPE, REQ_DATA, 0x0008U, 0x0000U, 0U);
	CHECK(actual.stop_bits == 1U);
	CHECK(actual.parity == TTY_LINE_PARITY_NONE);
	CHECK(actual.char_bits == 8U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* A speed the chip cannot make is not a failure of the open: the line keeps what it had. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	error = test_open_with(183U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == 0);
	CHECK(fake_control_count() == 4U);
	CHECK(actual.baud == 0U);
	test_detach();
}

/* The line after the open: each item the terminal changes. */
static void
test_set_line(void)
{
	struct tty_line_settings actual;
	unsigned changed;
	unsigned before;
	int error;

	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	before = fake_control_count();

	/* 115200 on the 3 MHz clock: divisor 0x1a, no fraction. */
	changed = test_set(TTY_LINE_ITEM_BAUD, 0U, 0U, TTY_LINE_PARITY_NONE, 115200U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == TTY_LINE_ITEM_BAUD);
	CHECK(fake_control_count() == before + 1U);
	CONTROL(before, OUT_TYPE, REQ_BAUD, 0x001aU, 0x0000U, 0U);
	CHECK(actual.baud == 115200U);
	CHECK(actual.char_bits == 8U);
	CHECK(actual.stop_bits == 1U);
	before = fake_control_count();

	/* 183 baud is below the lowest the chip makes: no request, nothing changed, the speed stays. */
	changed = test_set(TTY_LINE_ITEM_BAUD, 0U, 0U, TTY_LINE_PARITY_NONE, 183U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == 0U);
	CHECK(fake_control_count() == before);
	CHECK(actual.baud == 115200U);

	/* 4000000 baud is above the 3 Mbaud of the chip. */
	changed = test_set(TTY_LINE_ITEM_BAUD, 0U, 0U, TTY_LINE_PARITY_NONE, 4000000U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == 0U);
	CHECK(fake_control_count() == before);
	CHECK(actual.baud == 115200U);

	/* 6 bits cannot be sent: the character size stays, the other two items go out in one request. */
	changed = test_set(TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY, 6U, 2U, TTY_LINE_PARITY_EVEN, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == (TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY));
	CHECK(fake_control_count() == before + 1U);
	CONTROL(before, OUT_TYPE, REQ_DATA, 0x1208U, 0x0000U, 0U);
	CHECK(actual.char_bits == 8U);
	CHECK(actual.stop_bits == 2U);
	CHECK(actual.parity == TTY_LINE_PARITY_EVEN);
	before = fake_control_count();

	/* 6 bits alone: nothing to send. */
	changed = test_set(TTY_LINE_ITEM_CHAR_BITS, 6U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == 0U);
	CHECK(fake_control_count() == before);
	CHECK(actual.char_bits == 8U);

	/* 3 stop bits cannot be sent. */
	changed = test_set(TTY_LINE_ITEM_STOP_BITS, 0U, 3U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == 0U);
	CHECK(fake_control_count() == before);
	CHECK(actual.stop_bits == 2U);

	/* 7 bits: the request carries the other items as they stand. */
	changed = test_set(TTY_LINE_ITEM_CHAR_BITS, 7U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == TTY_LINE_ITEM_CHAR_BITS);
	CONTROL(before, OUT_TYPE, REQ_DATA, 0x1207U, 0x0000U, 0U);
	CHECK(actual.char_bits == 7U);
	CHECK(actual.parity == TTY_LINE_PARITY_EVEN);
	CHECK(actual.stop_bits == 2U);
	before = fake_control_count();

	/* Odd parity. */
	changed = test_set(TTY_LINE_ITEM_PARITY, 0U, 0U, TTY_LINE_PARITY_ODD, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == TTY_LINE_ITEM_PARITY);
	CONTROL(before, OUT_TYPE, REQ_DATA, 0x1107U, 0x0000U, 0U);
	before = fake_control_count();

	/* RTS/CTS on, then off: the flow bit is in wIndex above the channel. */
	changed = test_set(TTY_LINE_ITEM_FLOW, 0U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_RTSCTS, &actual);
	CHECK(changed == TTY_LINE_ITEM_FLOW);
	CONTROL(before, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0100U, 0U);
	CHECK(actual.flow == TTY_LINE_FLOW_RTSCTS);
	before = fake_control_count();
	changed = test_set(TTY_LINE_ITEM_FLOW, 0U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == TTY_LINE_ITEM_FLOW);
	CONTROL(before, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0000U, 0U);
	CHECK(actual.flow == TTY_LINE_FLOW_NONE);
	before = fake_control_count();

	/* A request the chip does not answer leaves the item as it was. */
	fake_control_answer(EIO, NULL, 0U, 0U);
	changed = test_set(TTY_LINE_ITEM_BAUD, 0U, 0U, TTY_LINE_PARITY_NONE, 19200U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == 0U);
	CHECK(actual.baud == 115200U);
	fake_control_answer(EIO, NULL, 0U, 0U);
	changed = test_set(TTY_LINE_ITEM_PARITY, 0U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(changed == 0U);
	CHECK(actual.parity == TTY_LINE_PARITY_ODD);
	fake_control_answer(EIO, NULL, 0U, 0U);
	changed = test_set(TTY_LINE_ITEM_FLOW, 0U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_RTSCTS, &actual);
	CHECK(changed == 0U);
	CHECK(actual.flow == TTY_LINE_FLOW_NONE);

	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* The high-speed chip on its second channel. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 1U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	before = fake_control_count();
	changed = test_set(TTY_LINE_ITEM_BAUD | TTY_LINE_ITEM_FLOW, 0U, 0U, TTY_LINE_PARITY_NONE, 115200U, TTY_LINE_FLOW_RTSCTS, &actual);
	CHECK(changed == (TTY_LINE_ITEM_BAUD | TTY_LINE_ITEM_FLOW));
	CONTROL(before, OUT_TYPE, REQ_BAUD, 0xc068U, 0x0202U, 0U);
	CONTROL(before + 1U, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0102U, 0U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
}

/* DTR and RTS, and the break. */
static void
test_modem_and_break(void)
{
	struct tty_line_settings actual;
	unsigned before;
	int error;

	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	before = fake_control_count();

	/* Both lines in one request. */
	error = fake_tty_ops()->modem(fake_tty_port(), TTY_MODEM_DTR | TTY_MODEM_RTS, 0U);
	CHECK(error == 0);
	CHECK(fake_control_count() == before + 1U);
	CONTROL(before, OUT_TYPE, REQ_MODEM, 0x0303U, 0x0000U, 0U);

	/* DTR dropped: RTS stays raised and the request writes both. */
	error = fake_tty_ops()->modem(fake_tty_port(), 0U, TTY_MODEM_DTR);
	CHECK(error == 0);
	CONTROL(before + 1U, OUT_TYPE, REQ_MODEM, 0x0302U, 0x0000U, 0U);

	/* RTS dropped and DTR raised. */
	error = fake_tty_ops()->modem(fake_tty_port(), TTY_MODEM_DTR, TTY_MODEM_RTS);
	CHECK(error == 0);
	CONTROL(before + 2U, OUT_TYPE, REQ_MODEM, 0x0301U, 0x0000U, 0U);

	/* A chip that does not answer. */
	fake_control_answer(EIO, NULL, 0U, 0U);
	error = fake_tty_ops()->modem(fake_tty_port(), TTY_MODEM_RTS, 0U);
	CHECK(error == EIO);
	before = fake_control_count();

	/* A break: the data format request with the bit 0x4000, then without it. */
	error = fake_tty_ops()->set_break(fake_tty_port(), 1);
	CHECK(error == 0);
	CONTROL(before, OUT_TYPE, REQ_DATA, 0x4008U, 0x0000U, 0U);
	error = fake_tty_ops()->set_break(fake_tty_port(), 0);
	CHECK(error == 0);
	CONTROL(before + 1U, OUT_TYPE, REQ_DATA, 0x0008U, 0x0000U, 0U);
	before = fake_control_count();

	/* A change of the line while a break is held keeps the break. */
	error = fake_tty_ops()->set_break(fake_tty_port(), 1);
	CHECK(error == 0);
	(void)test_set(TTY_LINE_ITEM_PARITY, 0U, 0U, TTY_LINE_PARITY_EVEN, 0U, TTY_LINE_FLOW_NONE, &actual);
	CONTROL(before + 1U, OUT_TYPE, REQ_DATA, 0x4208U, 0x0000U, 0U);

	/* A break request the chip does not answer leaves the break as it was. */
	fake_control_answer(EIO, NULL, 0U, 0U);
	error = fake_tty_ops()->set_break(fake_tty_port(), 0);
	CHECK(error == EIO);
	before = fake_control_count();
	(void)test_set(TTY_LINE_ITEM_PARITY, 0U, 0U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE, &actual);
	CONTROL(before, OUT_TYPE, REQ_DATA, 0x4008U, 0x0000U, 0U);
	error = fake_tty_ops()->set_break(fake_tty_port(), 0);
	CHECK(error == 0);

	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* The channel of the second UART is in the index. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 1U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	before = fake_control_count();
	error = fake_tty_ops()->modem(fake_tty_port(), TTY_MODEM_DTR | TTY_MODEM_RTS, 0U);
	CHECK(error == 0);
	CONTROL(before, OUT_TYPE, REQ_MODEM, 0x0303U, 0x0002U, 0U);
	error = fake_tty_ops()->set_break(fake_tty_port(), 1);
	CHECK(error == 0);
	CONTROL(before + 1U, OUT_TYPE, REQ_DATA, 0x4008U, 0x0002U, 0U);
	error = fake_tty_ops()->set_break(fake_tty_port(), 0);
	CHECK(error == 0);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
}

/* Ends the oldest IN transfer with the bytes and lets the worker take them. */
static void
test_deliver(
	const uint8_t *bytes,
	size_t length)
{
	struct drv_usb_urb *urb;

	urb = fake_urb_pending(fake_bulk_in(), 0U);
	CHECK(urb != NULL);
	if (urb == NULL)
		return;
	(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, bytes, length);
	test_service();
}

/* The packets of a received transfer: their status bytes and their data. */
static void
test_input(void)
{
	unsigned status_event;
	unsigned received;
	size_t index;
	size_t at;
	int error;

	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();

	/*
	 * Three packets of 64 bytes, the last one only its status: CTS and DCD
	 * with 62 bytes, CTS alone with 62 bytes, nothing with none.
	 */
	memset(test_transfer, 0, sizeof(test_transfer));
	test_transfer[0] = 0x10U | 0x80U;
	test_transfer[1] = 0x60U;
	for (index = 0U; index < 62U; index++)
		test_transfer[2U + index] = test_pattern(index);
	test_transfer[64] = 0x10U;
	test_transfer[65] = 0x00U;
	for (index = 0U; index < 62U; index++)
		test_transfer[66U + index] = test_pattern(62U + index);
	test_transfer[128] = 0x00U;
	test_transfer[129] = 0x00U;
	test_deliver(test_transfer, 130U);

	/* The modem lines in the order of the packets. */
	CHECK(fake_tty_modem_calls() == 3U);
	status_event = fake_event_find(FAKE_EVENT_TTY_MODEM_STATUS, 0U);
	CHECK(status_event != FAKE_EVENT_MAX);
	CHECK(fake_event_at(status_event).value == (TTY_MODEM_CTS | TTY_MODEM_DCD));
	status_event = fake_event_find(FAKE_EVENT_TTY_MODEM_STATUS, status_event + 1U);
	CHECK(status_event != FAKE_EVENT_MAX);
	CHECK(fake_event_at(status_event).value == TTY_MODEM_CTS);
	status_event = fake_event_find(FAKE_EVENT_TTY_MODEM_STATUS, status_event + 1U);
	CHECK(status_event != FAKE_EVENT_MAX);
	CHECK(fake_event_at(status_event).value == 0U);
	CHECK(fake_tty_modem_last() == 0U);

	/* The 124 data bytes, none of the status bytes, with no error. */
	CHECK(fake_tty_received_count() == 124U);
	for (index = 0U; index < 124U; index++) {
		if (index < fake_tty_received_count()) {
			CHECK(fake_tty_received()[index] == test_pattern(index));
			CHECK(fake_tty_received_errors()[index] == TTY_LINE_ERROR_NONE);
		}
	}

	/* Two bytes: a status and no data. */
	received = (unsigned)fake_tty_received_count();
	test_transfer[0] = 0x40U;
	test_transfer[1] = 0x00U;
	test_deliver(test_transfer, 2U);
	CHECK(fake_tty_modem_calls() == 4U);
	CHECK(fake_tty_modem_last() == TTY_MODEM_RI);
	CHECK(fake_tty_received_count() == received);

	/* One byte is a broken packet: nothing at all. */
	test_transfer[0] = 0xf0U;
	test_deliver(test_transfer, 1U);
	CHECK(fake_tty_modem_calls() == 4U);
	CHECK(fake_tty_received_count() == received);

	/* A transfer with no byte. */
	test_deliver(test_transfer, 0U);
	CHECK(fake_tty_modem_calls() == 4U);
	CHECK(fake_tty_received_count() == received);

	/* A parity error with a break: every byte has the parity error but the last, a 0, which is the break. */
	test_transfer[0] = 0x00U;
	test_transfer[1] = 0x14U;
	for (index = 0U; index < 61U; index++)
		test_transfer[2U + index] = (uint8_t)(index + 1U);
	test_transfer[63] = 0x00U;
	test_deliver(test_transfer, 64U);
	CHECK(fake_tty_received_count() == received + 62U);
	for (index = 0U; index < 61U; index++) {
		CHECK(fake_tty_received()[received + index] == (uint8_t)(index + 1U));
		CHECK(fake_tty_received_errors()[received + index] == TTY_LINE_ERROR_PARITY);
	}
	CHECK(fake_tty_received()[received + 61U] == 0x00U);
	CHECK(fake_tty_received_errors()[received + 61U] == TTY_LINE_ERROR_BREAK);
	received = (unsigned)fake_tty_received_count();

	/* A break line status on a last byte that is not 0 is a parity error like the others. */
	test_transfer[0] = 0x00U;
	test_transfer[1] = 0x14U;
	test_transfer[2] = 0x11U;
	test_transfer[3] = 0x22U;
	test_deliver(test_transfer, 4U);
	CHECK(fake_tty_received_count() == received + 2U);
	CHECK(fake_tty_received_errors()[received] == TTY_LINE_ERROR_PARITY);
	CHECK(fake_tty_received_errors()[received + 1U] == TTY_LINE_ERROR_PARITY);
	received = (unsigned)fake_tty_received_count();

	/* A framing error marks every byte of the packet; it comes before an overrun. */
	test_transfer[0] = 0x00U;
	test_transfer[1] = 0x0aU;
	test_transfer[2] = 0x01U;
	test_transfer[3] = 0x02U;
	test_transfer[4] = 0x03U;
	test_deliver(test_transfer, 5U);
	CHECK(fake_tty_received_count() == received + 3U);
	for (at = 0U; at < 3U; at++)
		CHECK(fake_tty_received_errors()[received + at] == TTY_LINE_ERROR_FRAMING);
	received = (unsigned)fake_tty_received_count();

	/* An overrun marks the first byte of the packet only. */
	test_transfer[0] = 0x00U;
	test_transfer[1] = 0x02U;
	test_transfer[2] = 0x0aU;
	test_transfer[3] = 0x0bU;
	test_transfer[4] = 0x0cU;
	test_deliver(test_transfer, 5U);
	CHECK(fake_tty_received_count() == received + 3U);
	CHECK(fake_tty_received_errors()[received] == TTY_LINE_ERROR_OVERRUN);
	CHECK(fake_tty_received_errors()[received + 1U] == TTY_LINE_ERROR_NONE);
	CHECK(fake_tty_received_errors()[received + 2U] == TTY_LINE_ERROR_NONE);
	CHECK(fake_tty_received()[received] == 0x0aU);
	CHECK(fake_tty_received()[received + 2U] == 0x0cU);
	received = (unsigned)fake_tty_received_count();

	/* The status bytes of the line status that are not errors (the transmitter's) mark nothing. */
	test_transfer[0] = 0x00U;
	test_transfer[1] = 0x60U;
	test_transfer[2] = 0x77U;
	test_deliver(test_transfer, 3U);
	CHECK(fake_tty_received_count() == received + 1U);
	CHECK(fake_tty_received_errors()[received] == TTY_LINE_ERROR_NONE);
	CHECK(fake_log_count() == 0U);

	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* A chip with 512-byte packets: the status bytes are at 0 and 1 and the data is 510 bytes long. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	memset(test_transfer, 0, sizeof(test_transfer));
	test_transfer[0] = 0x20U;
	test_transfer[1] = 0x60U;
	for (index = 0U; index < 510U; index++)
		test_transfer[2U + index] = test_pattern(index);
	test_deliver(test_transfer, 512U);
	CHECK(fake_tty_modem_calls() == 1U);
	CHECK(fake_tty_modem_last() == TTY_MODEM_DSR);
	CHECK(fake_tty_received_count() == 510U);
	for (index = 0U; index < 510U; index++) {
		if (index < fake_tty_received_count())
			CHECK(fake_tty_received()[index] == test_pattern(index));
	}
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
}

/* Remembers the clock when the drain began. */
static uint64_t test_clock_start;

/* The drain: the chip's transmitter, asked every 5 ms. */
static void
test_drain(void)
{
	static const uint8_t busy[2] = { 0x00U, 0x00U };
	static const uint8_t empty[2] = { 0x00U, 0x40U };
	static const uint8_t trap[2] = { 0x40U, 0x00U };
	unsigned asked;
	unsigned index;
	int error;

	/* Two answers with the transmitter busy, then empty: three requests and 10 ms. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 1U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	fake_control_answer(0, busy, 2U, 2U);
	fake_control_answer(0, busy, 2U, 2U);
	fake_control_answer(0, empty, 2U, 2U);
	asked = fake_control_count();
	test_clock_start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == 0);
	CHECK(fake_control_count() == asked + 3U);
	for (index = 0U; index < 3U; index++)
		CONTROL(asked + index, IN_TYPE, REQ_STATUS, 0x0000U, 0x0002U, 2U);
	CHECK(fake_clock() - test_clock_start == 10U);

	/* A transmitter that is empty at once costs no time. */
	fake_control_answer(0, empty, 2U, 2U);
	test_clock_start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == 0);
	CHECK(fake_clock() - test_clock_start == 0U);

	/* Byte 0 is the modem lines: a bit in it that is the transmitter's place in byte 1 does not end the wait. */
	fake_control_answer(0, trap, 2U, 2U);
	fake_control_answer(0, empty, 2U, 2U);
	test_clock_start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == 0);
	CHECK(fake_clock() - test_clock_start == 5U);

	/* Always busy: the drain gives up at the end of its time, 2000 ms. */
	test_clock_start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == ETIMEDOUT);
	CHECK(fake_clock() - test_clock_start == DRV_USB_SERIAL_DRAIN_MS);

	/* A chip that does not answer: the drain ends at once. */
	fake_control_answer(EIO, NULL, 0U, 0U);
	test_clock_start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == ETIMEDOUT);
	CHECK(fake_clock() - test_clock_start == 0U);

	/* An answer of one byte holds no line status: the same. */
	fake_control_answer(0, empty, 2U, 1U);
	test_clock_start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == ETIMEDOUT);
	CHECK(fake_clock() - test_clock_start == 0U);

	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* The first channel of the same chip, and the chip with no channel. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	fake_control_answer(0, empty, 2U, 2U);
	asked = fake_control_count();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == 0);
	CONTROL(asked, IN_TYPE, REQ_STATUS, 0x0000U, 0x0000U, 2U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
}

/* The hook that ends the OUT transfer while a drain waits. */
static void
test_drain_hook(
	void *argument)
{
	uint64_t *at;
	struct drv_usb_urb *urb;

	at = argument;
	if (fake_clock() < *at)
		return;
	*at = (uint64_t)-1;
	urb = fake_urb_pending(fake_bulk_out(), 0U);
	if (urb != NULL) {
		(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, NULL, 4U);
		(void)drv_usb_serial_service(test_port());
	}
}

/* The drain after output: the chip is given the time that is left of the 2000 ms. */
static void
test_drain_output(void)
{
	static const uint8_t empty[2] = { 0x00U, 0x40U };
	static const uint8_t out[4] = { 1U, 2U, 3U, 4U };
	uint64_t at;
	int error;

	/* The transfer ends 4 ms in; the chip never empties: the whole wait is still 2000 ms, to the millisecond. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	fake_tty_output_put(out, sizeof(out));
	fake_tty_ops()->output_ready(fake_tty_port());
	test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	test_clock_start = fake_clock();
	at = test_clock_start + 4U;
	fake_sleep_hook(test_drain_hook, &at);
	error = fake_tty_ops()->drain(fake_tty_port());
	fake_sleep_hook(NULL, NULL);
	CHECK(error == ETIMEDOUT);
	CHECK(fake_clock() - test_clock_start == DRV_USB_SERIAL_DRAIN_MS);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();

	/* A transfer that ends at once and a chip that empties on the second look. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	fake_tty_output_put(out, sizeof(out));
	fake_tty_ops()->output_ready(fake_tty_port());
	test_service();
	fake_control_answer(0, NULL, 0U, 2U);
	fake_control_answer(0, empty, 2U, 2U);
	test_clock_start = fake_clock();
	at = test_clock_start + 3U;
	fake_sleep_hook(test_drain_hook, &at);
	error = fake_tty_ops()->drain(fake_tty_port());
	fake_sleep_hook(NULL, NULL);
	CHECK(error == 0);
	CHECK(fake_clock() - test_clock_start == 8U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
}

/* The close: the flow control is turned off, whatever it was. */
static void
test_close(void)
{
	struct tty_line_settings actual;
	unsigned before;
	int error;

	/* On a channel, with RTS/CTS on: the request clears the flow and keeps the channel. */
	test_world(0x700U, 1U, 512U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	error = test_open_with(9600U, TTY_LINE_FLOW_RTSCTS, &actual);
	CHECK(error == 0);
	test_service();
	before = fake_control_count();
	fake_tty_ops()->close(fake_tty_port());
	CHECK(fake_control_count() == before + 1U);
	CONTROL(before, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0001U, 0U);
	CHECK(fake_urb_pending_count(NULL) == 0U);
	test_detach();

	/* A chip with no channel. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	error = test_open_with(9600U, TTY_LINE_FLOW_RTSCTS, &actual);
	CHECK(error == 0);
	before = fake_control_count();
	fake_tty_ops()->close(fake_tty_port());
	CONTROL(before, OUT_TYPE, REQ_FLOW, 0x0000U, 0x0000U, 0U);

	/* The port can be opened again, with the line given anew. */
	before = fake_control_count();
	error = test_open_with(19200U, TTY_LINE_FLOW_NONE, &actual);
	CHECK(error == 0);
	CHECK(fake_control_count() == before + 4U);
	CONTROL(before, OUT_TYPE, REQ_RESET, 0x0000U, 0x0000U, 0U);
	fake_tty_ops()->close(fake_tty_port());
	test_detach();
}

/* The detach: the record goes with the port, and a retry after the common part's refusal finds it still there. */
static void
test_detach_cases(void)
{
	struct drv_usb_urb *urb;
	int error;

	/* A detach while the port is open: the transfers are stopped and everything is freed. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	CHECK(fake_urb_pending_count(NULL) != 0U);
	test_detach();
	CHECK(fake_tty_withdraws() == 1U);

	/* A transfer that will not retire: the common part keeps the port, and the record stays for the retry. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_attach();
	CHECK(error == 0);
	test_open();
	urb = fake_urb_pending(fake_bulk_in(), 1U);
	CHECK(urb != NULL);
	if (urb != NULL)
		fake_urb_keep(urb, 1);
	error = test_driver->detach(test_interface, 0U);
	CHECK(error == EBUSY);
	CHECK(drv_usb_interface_driver_data(test_interface) != NULL);
	if (urb != NULL)
		fake_urb_keep(urb, 0);
	test_detach();

	/* A detach of an interface the attach never took: nothing to do. */
	test_world(0x600U, 1U, 64U, TEST_PRODUCT, 0U);
	error = test_driver->detach(test_interface, DRV_USB_DETACH_ATTACH_FAILED);
	CHECK(error == 0);
	CHECK(fake_memory_outstanding() == 0U);
}

/* Runs every case and reports. */
int
main(void)
{
	test_match();
	test_attach_232r();
	test_attach_2232h();
	test_attach_old_chips();
	test_attach_unserved();
	test_attach_failures();
	test_open_sequence();
	test_set_line();
	test_modem_and_break();
	test_input();
	test_drain();
	test_drain_output();
	test_close();
	test_detach_cases();

	if (test_failures != 0U) {
		printf("usb-ftdi-glue: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	printf("usb-ftdi-glue: PASS (%u checks)\n", test_checks);
	return 0;
}
