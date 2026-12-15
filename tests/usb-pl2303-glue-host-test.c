/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the PL2303 driver (usb-pl2303.c) on the host, with the common part
 * of the USB serial drivers (usb-serial.c) under it and the fake kernel of
 * usb-serial-host-fake.c around it.
 *
 * The test plays the USB core (it calls the driver's match, attach and
 * detach as the core does), the device (it queues the answers of control
 * transfers and ends the transfers the driver submits) and the terminal
 * (it calls the operations the terminal layer would).  What the driver did
 * is read from the fake's record of control transfers.
 *
 * Every expected value is worked out by hand from the USB requests of the
 * chip as the header of the pure part gives them: the numbers below are
 * written as numbers, not taken from the driver's constants.  A SET_LINE is
 * 7 bytes: the speed in 4 bytes (least significant first), the stop bits,
 * the parity and the character size.
 *
 * Build and run from the top of the tree:
 *   sh plan/ws435/tests/run-unit.sh usb-pl2303-glue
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

/* The driver the USB core was given. */
static struct drv_usb_driver *glue_driver;

/* One step of the startup as the chip expects it: 0 read of value, 1 write of index to value. */
struct glue_step {
	unsigned write;
	unsigned value;
	unsigned index;
};

/* The 11 vendor requests of the startup of every generation but G, but for the last index (0x24 on H, 0x44 on the rest). */
static const struct glue_step glue_startup[11] = {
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

/* Starts a case: the adapter in the world with the descriptor's numbers, the driver registered. */
static void
glue_world(
	const struct fake_adapter *adapter,
	uint16_t vendor,
	uint16_t product,
	uint16_t usb_release,
	uint16_t device_release)
{
	struct drv_usb_device_descriptor *descriptor;
	int error;

	fake_reset();
	fake_build(adapter);
	descriptor = fake_device_descriptor();
	descriptor->vendor = vendor;
	descriptor->product = product;
	descriptor->usb_release = usb_release;
	descriptor->device_release = device_release;
	descriptor->device_class = 0U;
	descriptor->endpoint0_max_packet_size = 0x40U;
	error = drv_usb_pl2303_driver_register();
	CHECK(error == 0);
	glue_driver = fake_registered_driver();
	CHECK(glue_driver != NULL);
}

/* Starts a case with the default adapter of Prolific's own number. */
static void
glue_default(
	uint16_t usb_release,
	uint16_t device_release)
{
	struct fake_adapter adapter;

	fake_adapter_default(&adapter);
	glue_world(&adapter, 0x067bU, 0x2303U, usb_release, device_release);
}

/* The table entry of the device the world has. */
static const struct drv_usb_id *
glue_id(void)
{
	const struct drv_usb_device_descriptor *descriptor;
	const struct drv_usb_id *id;

	descriptor = fake_device_descriptor();
	id = drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, descriptor->vendor, descriptor->product);
	CHECK(id != NULL);
	return id;
}

/* Attaches the driver to an interface as the USB core does. */
static int
glue_attach(
	unsigned number)
{
	return glue_driver->attach(fake_interface(number), glue_id());
}

/* Detaches the driver from an interface and checks that nothing is left. */
static void
glue_detach(
	unsigned number)
{
	int error;

	error = glue_driver->detach(fake_interface(number), 0U);
	CHECK(error == 0);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);
	CHECK(fake_threads_outstanding() == 0U);
	CHECK(fake_locks_held() == 0U);
}

/* One round of the worker of the port the driver attached. */
static void
glue_service(void)
{
	(void)drv_usb_serial_service(fake_tty_port());
	(void)drv_usb_serial_service(fake_tty_port());
}

/* Fills line settings. */
static void
glue_line(
	struct tty_line_settings *line,
	unsigned char_bits,
	unsigned stop_bits,
	enum tty_line_parity parity,
	uint32_t baud,
	enum tty_line_flow flow)
{
	memset(line, 0, sizeof(*line));
	line->char_bits = char_bits;
	line->stop_bits = stop_bits;
	line->parity = parity;
	line->baud = baud;
	line->flow = flow;
}

/* Opens the terminal as its first open does, with the line given. */
static int
glue_open(
	const struct tty_line_settings *settings,
	struct tty_line_settings *actual)
{
	return fake_tty_ops()->open(fake_tty_port(), settings, actual);
}

/* Opens at 9600 8N1 with no flow control and lets the worker put the transfers on the bus. */
static void
glue_open_default(void)
{
	struct tty_line_settings settings;
	struct tty_line_settings actual;
	int error;

	glue_line(&settings, 8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	error = glue_open(&settings, &actual);
	CHECK(error == 0);
	glue_service();
}

/* Checks the nth control transfer's request and returns its record for the data. */
static const struct fake_control_record *
glue_control(
	unsigned at,
	unsigned request_type,
	unsigned request,
	unsigned value,
	unsigned index,
	size_t length)
{
	const struct fake_control_record *record;

	CHECK(fake_control_count() > at);
	if (fake_control_count() <= at)
		return fake_control_at(0U);

	record = fake_control_at(at);
	CHECK(record->request_type == request_type);
	CHECK(record->request == request);
	CHECK(record->value == value);
	CHECK(record->index == index);
	CHECK(record->length == length);
	return record;
}

/* Checks a SET_LINE at the nth place with its 7 bytes. */
static void
glue_set_line_at(
	unsigned at,
	const uint8_t *coding)
{
	const struct fake_control_record *record;

	record = glue_control(at, 0x21U, 0x20U, 0U, 0U, 7U);
	CHECK(record->data_length == 7U);
	CHECK(memcmp(record->data, coding, 7U) == 0);
}

/* Checks the 11 steps of the startup from the nth control transfer on, the last one's index being last_index. */
static void
glue_check_startup(
	unsigned first,
	unsigned last_index)
{
	unsigned step;
	unsigned index;

	for (step = 0U; step < 11U; step++) {
		index = glue_startup[step].index;
		if (step == 10U)
			index = last_index;

		if (glue_startup[step].write == 0U)
			(void)glue_control(first + step, 0xc0U, 0x01U, glue_startup[step].value, 0U, 1U);
		else
			(void)glue_control(first + step, 0x40U, 0x01U, glue_startup[step].value, index, 0U);
	}
}

/* The matching of an interface. */
static void
test_match(void)
{
	struct fake_adapter adapter;
	const struct drv_usb_id *id;

	/* The driver's table and name reach the core. */
	glue_default(0x110U, 0x300U);
	CHECK(strcmp(glue_driver->name, "usb-pl2303") == 0);
	CHECK(glue_driver->ids == drv_pl2303_ids);
	CHECK(glue_driver->id_count == drv_pl2303_id_count);

	/* A known adapter with the bulk pair and concurrent transfers scores 100, with no transfer made. */
	id = glue_id();
	CHECK(glue_driver->match(fake_interface(0), id) == 100);
	CHECK(fake_control_count() == 0U);

	/* An ID that is not in the table scores 0. */
	fake_device_descriptor()->vendor = 0x1234U;
	fake_device_descriptor()->product = 0x5678U;
	CHECK(glue_driver->match(fake_interface(0), id) == 0);

	/* No bulk OUT on the interface scores 0. */
	glue_default(0x110U, 0x300U);
	fake_endpoint_move(fake_bulk_out(), 1U);
	CHECK(glue_driver->match(fake_interface(0), glue_id()) == 0);

	/* No bulk IN on the interface scores 0. */
	glue_default(0x110U, 0x300U);
	fake_endpoint_move(fake_bulk_in(), 1U);
	CHECK(glue_driver->match(fake_interface(0), glue_id()) == 0);

	/* A host controller that cannot run transfers at once scores 0. */
	fake_adapter_default(&adapter);
	adapter.hcd_capabilities = DRV_USB_HCD_CAP_QUEUED_BULK;
	glue_world(&adapter, 0x067bU, 0x2303U, 0x110U, 0x300U);
	CHECK(glue_driver->match(fake_interface(0), glue_id()) == 0);
}

/* The attach of an HX adapter, and of an H one. */
static void
test_attach_hx(void)
{
	const struct tty_port_description *description;

	/* HX: bcdUSB 0x110, bcdDevice 0x300, a 64-byte control endpoint, class 0. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);

	/* Exactly the 11 requests of the startup, none else. */
	CHECK(fake_control_count() == 11U);
	glue_check_startup(0U, 0x44U);

	/* The terminal is described as an HX adapter that sends breaks and has flow control. */
	CHECK(fake_tty_registers() == 1U);
	description = fake_tty_description();
	CHECK(strcmp(description->driver, "usb-pl2303") == 0);
	CHECK(description->baud_min == 75U);
	CHECK(description->baud_max == 6000000U);
	CHECK(description->capabilities == (TTY_PORT_CAN_BREAK | TTY_PORT_CAN_RTSCTS));
	CHECK(strstr(description->detail, "PL2303 HX at usb1") != NULL);

	/* Nothing is on the bus before the first open. */
	CHECK(fake_urb_pending_count(NULL) == 0U);

	/* After the open each bulk IN transfer is 512 bytes, a whole number of the 64-byte packets. */
	glue_open_default();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_in(), 0U)) == 512U);
	glue_detach(0U);

	/* H: a control endpoint of 8 bytes; its last startup write is 0x24 and its speed ends at 1228800. */
	glue_default(0x110U, 0x300U);
	fake_device_descriptor()->endpoint0_max_packet_size = 8U;
	CHECK(glue_attach(0U) == 0);
	CHECK(fake_control_count() == 11U);
	glue_check_startup(0U, 0x24U);
	CHECK(fake_tty_description()->baud_max == 1228800U);
	CHECK(strstr(fake_tty_description()->detail, "PL2303 H at") != NULL);
	glue_detach(0U);

	/* A device that is gone ends the attach at the first request. */
	glue_default(0x110U, 0x300U);
	fake_control_answer(ENODEV, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == ENODEV);
	CHECK(fake_control_count() == 1U);
	CHECK(fake_tty_registers() == 0U);
	CHECK(fake_memory_outstanding() == 0U);

	/* Any other answer to a startup request is not looked at. */
	glue_default(0x110U, 0x300U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	fake_control_answer(EIO, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == 0);
	CHECK(fake_control_count() == 11U);
	glue_detach(0U);
}

/* The generations that are told apart by a probe: TA, and G for a chip that does not answer it. */
static void
test_attach_probe(void)
{
	struct tty_line_settings settings;
	struct tty_line_settings actual;
	static const uint8_t ta_coding[7] = { 0x00U, 0x06U, 0x00U, 0x80U, 0x00U, 0x00U, 0x08U };
	static const uint8_t g_coding[7] = { 0x90U, 0xd0U, 0x03U, 0x00U, 0x00U, 0x00U, 0x08U };
	unsigned base;

	/* bcdUSB 0x200 and bcdDevice 0x300: the first request is the probe, a read of 0x8080. */
	glue_default(0x200U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	CHECK(fake_control_count() == 12U);
	(void)glue_control(0U, 0xc0U, 0x01U, 0x8080U, 0U, 1U);

	/* It answered: TA, which has the 11 startup requests after the probe and a speed limit of 6000000. */
	glue_check_startup(1U, 0x44U);
	CHECK(fake_tty_description()->baud_max == 6000000U);
	CHECK(strstr(fake_tty_description()->detail, "PL2303 TA at") != NULL);

	/* 250000 is sent as a divisor of the alternate form: 384000000 / 250000 = 1536, exponent 0. */
	base = fake_control_count();
	glue_line(&settings, 8U, 1U, TTY_LINE_PARITY_NONE, 250000U, TTY_LINE_FLOW_NONE);
	CHECK(glue_open(&settings, &actual) == 0);
	glue_set_line_at(base + 2U, ta_coding);
	CHECK(actual.baud == 250000U);
	glue_detach(0U);

	/* The probe refused (a stall): G, which has no startup request and sends the speed as it is. */
	glue_default(0x200U, 0x300U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == 0);
	CHECK(fake_control_count() == 1U);
	(void)glue_control(0U, 0xc0U, 0x01U, 0x8080U, 0U, 1U);
	CHECK(fake_tty_description()->baud_max == 12000000U);
	CHECK(strstr(fake_tty_description()->detail, "PL2303 G at") != NULL);
	base = fake_control_count();
	CHECK(glue_open(&settings, &actual) == 0);
	glue_set_line_at(base + 1U, g_coding);
	glue_detach(0U);

	/* A device that is gone during the probe ends the attach. */
	glue_default(0x200U, 0x300U);
	fake_control_answer(ENODEV, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == ENODEV);
	CHECK(fake_memory_outstanding() == 0U);
}

/* An HXD adapter: whether it stalls the read of the line says whether it can send a break. */
static void
test_attach_hxd(void)
{
	unsigned base;

	/* A clone that stalls GET_LINE: no break in the description, and set_break is refused with no transfer. */
	glue_default(0x110U, 0x400U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == 0);
	(void)glue_control(0U, 0xa1U, 0x21U, 0U, 0U, 7U);
	CHECK(fake_control_count() == 12U);
	glue_check_startup(1U, 0x44U);
	CHECK(fake_tty_description()->capabilities == TTY_PORT_CAN_RTSCTS);
	CHECK(strstr(fake_tty_description()->detail, "PL2303 HXD at") != NULL);
	CHECK(fake_tty_description()->baud_max == 12000000U);
	glue_open_default();
	base = fake_control_count();
	CHECK(fake_tty_ops()->set_break(fake_tty_port(), 1) == ENOTSUP);
	CHECK(fake_control_count() == base);
	glue_detach(0U);

	/* A genuine one answers: it can send a break. */
	glue_default(0x110U, 0x400U);
	CHECK(glue_attach(0U) == 0);
	(void)glue_control(0U, 0xa1U, 0x21U, 0U, 0U, 7U);
	CHECK(fake_tty_description()->capabilities == (TTY_PORT_CAN_BREAK | TTY_PORT_CAN_RTSCTS));
	glue_open_default();
	base = fake_control_count();
	CHECK(fake_tty_ops()->set_break(fake_tty_port(), 1) == 0);
	CHECK(fake_control_count() == base + 1U);
	glue_detach(0U);
}

/* The interrupt endpoint on another interface, and the refusals of the attach. */
static void
test_attach_endpoints(void)
{
	struct fake_adapter adapter;
	struct tty_line_settings settings;
	struct tty_line_settings actual;
	unsigned allocations;
	unsigned attempt;
	int error;

	/* 0557:2008 has the split quirk: the bulk pair is on interface 1 and the interrupt endpoint on interface 0. */
	fake_adapter_default(&adapter);
	glue_world(&adapter, 0x0557U, 0x2008U, 0x110U, 0x300U);
	fake_endpoint_move(fake_bulk_in(), 1U);
	fake_endpoint_move(fake_bulk_out(), 1U);
	CHECK(glue_attach(1U) == 0);
	CHECK(fake_claim_count() == 1U);
	CHECK(drv_usb_serial_interface_number(fake_tty_port()) == 1U);

	/* The transfers: bulk on interface 1's endpoints, the interrupt transfer on interface 0's. */
	glue_open_default();
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) >= 1U);

	/* The core drops the claim with the binding: the driver releases nothing. */
	glue_detach(1U);
	CHECK(fake_release_count() == 0U);

	/* An adapter without the quirk and without an interrupt endpoint on the interface is refused. */
	fake_adapter_default(&adapter);
	glue_world(&adapter, 0x067bU, 0x04bbU, 0x110U, 0x300U);
	fake_endpoint_move(fake_bulk_in(), 1U);
	fake_endpoint_move(fake_bulk_out(), 1U);
	CHECK(glue_attach(1U) == ENODEV);
	CHECK(fake_claim_count() == 0U);
	CHECK(fake_control_count() == 0U);
	CHECK(fake_memory_outstanding() == 0U);

	/* The quirk on interface 0 itself has no other interface to look at. */
	fake_adapter_default(&adapter);
	adapter.has_interrupt = 0;
	glue_world(&adapter, 0x067bU, 0x2303U, 0x110U, 0x300U);
	CHECK(glue_attach(0U) == ENODEV);
	CHECK(fake_claim_count() == 0U);
	CHECK(fake_memory_outstanding() == 0U);

	/* The quirk with no interrupt endpoint on interface 0 either. */
	fake_adapter_default(&adapter);
	adapter.has_interrupt = 0;
	glue_world(&adapter, 0x0557U, 0x2008U, 0x110U, 0x300U);
	fake_endpoint_move(fake_bulk_in(), 1U);
	fake_endpoint_move(fake_bulk_out(), 1U);
	CHECK(glue_attach(1U) == ENODEV);
	CHECK(fake_claim_count() == 0U);
	CHECK(fake_memory_outstanding() == 0U);

	/* A claim that fails fails the attach with its error and leaves nothing. */
	fake_adapter_default(&adapter);
	glue_world(&adapter, 0x0557U, 0x2008U, 0x110U, 0x300U);
	fake_endpoint_move(fake_bulk_in(), 1U);
	fake_endpoint_move(fake_bulk_out(), 1U);
	fake_claim_error(EBUSY);
	CHECK(glue_attach(1U) == EBUSY);
	CHECK(fake_control_count() == 0U);
	CHECK(fake_memory_outstanding() == 0U);

	/* A chip of an unknown generation: no request, one line in the log, nothing left. */
	glue_default(0x200U, 0x800U);
	CHECK(glue_attach(0U) == ENODEV);
	CHECK(fake_control_count() == 0U);
	CHECK(fake_log_count() == 1U);
	CHECK(fake_log_find("usb-pl2303") == 1U);
	CHECK(fake_tty_registers() == 0U);
	CHECK(fake_memory_outstanding() == 0U);

	/* A missing argument. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_driver->attach(fake_interface(0), NULL) == EINVAL);
	CHECK(fake_memory_outstanding() == 0U);

	/* A refusal of memory at any allocation leaves nothing behind. */
	for (attempt = 1U; attempt < 12U; attempt++) {
		glue_default(0x110U, 0x300U);
		fake_fail_allocation(attempt);
		error = glue_attach(0U);
		allocations = fake_allocations();
		if (error != 0) {
			CHECK(error == ENOMEM);
			CHECK(fake_memory_outstanding() == 0U);
			CHECK(fake_urbs_outstanding() == 0U);
			CHECK(fake_threads_outstanding() == 0U);
			CHECK(glue_driver->detach(fake_interface(0), 0U) == 0);
			continue;
		}

		/* The attempt is past the allocations the attach makes: it worked. */
		CHECK(allocations < attempt);
		glue_line(&settings, 8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
		CHECK(glue_open(&settings, &actual) == 0);
		glue_detach(0U);
	}
}

/* The open: the pipes are reset, the line set, the flow set. */
static void
test_open(void)
{
	static const uint8_t line_9600[7] = { 0x80U, 0x25U, 0x00U, 0x00U, 0x00U, 0x00U, 0x08U };
	struct tty_line_settings settings;
	struct tty_line_settings actual;
	unsigned base;

	/* HX: pipes 8 and 9 written 0, then SET_LINE, then the flow register read and written back. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	base = fake_control_count();
	glue_line(&settings, 8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	CHECK(glue_open(&settings, &actual) == 0);
	CHECK(fake_control_count() == base + 5U);
	(void)glue_control(base, 0x40U, 0x01U, 8U, 0U, 0U);
	(void)glue_control(base + 1U, 0x40U, 0x01U, 9U, 0U, 0U);
	glue_set_line_at(base + 2U, line_9600);
	(void)glue_control(base + 3U, 0xc0U, 0x01U, 0x0080U, 0U, 1U);
	(void)glue_control(base + 4U, 0x40U, 0x01U, 0x0000U, 0x0000U, 0U);
	CHECK(actual.char_bits == 8U);
	CHECK(actual.stop_bits == 1U);
	CHECK(actual.parity == TTY_LINE_PARITY_NONE);
	CHECK(actual.baud == 9600U);
	CHECK(actual.flow == TTY_LINE_FLOW_NONE);
	glue_detach(0U);

	/* G: the pipes reset by register 0x07 = 0x03, SET_LINE, the G flow register 0x0a. */
	glue_default(0x200U, 0x300U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == 0);
	base = fake_control_count();
	CHECK(glue_open(&settings, &actual) == 0);
	CHECK(fake_control_count() == base + 4U);
	(void)glue_control(base, 0x40U, 0x80U, 0x07U, 0x03U, 0U);
	glue_set_line_at(base + 1U, line_9600);
	(void)glue_control(base + 2U, 0xc0U, 0x81U, 0x0aU, 0U, 1U);
	(void)glue_control(base + 3U, 0x40U, 0x80U, 0x0aU, 0x1cU, 0U);
	glue_detach(0U);

	/* An open that finds the chip silent fails with EIO. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	base = fake_control_count();
	fake_control_answer(0, NULL, 0U, 0U);
	fake_control_answer(0, NULL, 0U, 0U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(glue_open(&settings, &actual) == EIO);
	CHECK(fake_control_count() == base + 3U);
	glue_detach(0U);
}

/* The changes of the line after the open: SET_LINE only when the 7 bytes change, and the flow register. */
static void
test_set_line(void)
{
	static const uint8_t line_115200_7e2[7] = { 0x00U, 0xc2U, 0x01U, 0x00U, 0x02U, 0x02U, 0x07U };
	struct tty_line_settings wanted;
	struct tty_line_settings actual;
	unsigned changed;
	unsigned base;
	uint8_t old;

	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();

	/* The same line again sends nothing, and every item is reported taken. */
	base = fake_control_count();
	glue_line(&wanted, 8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, 0xfU, &actual);
	CHECK(changed == 0xfU);
	CHECK(fake_control_count() == base);

	/* 115200 7E2: 115200 = 0x0001c200, 2 stop bits is 2, even parity is 2, 7 bits. */
	glue_line(&wanted, 7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_NONE);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, 0xfU, &actual);
	CHECK(changed == 0xfU);
	CHECK(fake_control_count() == base + 1U);
	glue_set_line_at(base, line_115200_7e2);
	CHECK(actual.baud == 115200U);
	CHECK(actual.char_bits == 7U);
	CHECK(actual.stop_bits == 2U);
	CHECK(actual.parity == TTY_LINE_PARITY_EVEN);

	/* The same again: nothing is sent. */
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, 0xfU, &actual);
	CHECK(changed == 0xfU);
	CHECK(fake_control_count() == base + 1U);

	/* A speed above the chip's 6000000 is not taken, and the line coding is unchanged, so nothing is sent. */
	glue_line(&wanted, 7U, 2U, TTY_LINE_PARITY_EVEN, 7000000U, TTY_LINE_FLOW_NONE);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, TTY_LINE_ITEM_BAUD, &actual);
	CHECK(changed == 0U);
	CHECK(actual.baud == 115200U);
	CHECK(fake_control_count() == base + 1U);

	/* A change of the flow alone sends no SET_LINE. */
	base = fake_control_count();
	old = 0x1fU;
	fake_control_answer(0, &old, 1U, 1U);
	glue_line(&wanted, 7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_RTSCTS);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, TTY_LINE_ITEM_FLOW, &actual);
	CHECK(changed == TTY_LINE_ITEM_FLOW);
	CHECK(actual.flow == TTY_LINE_FLOW_RTSCTS);
	CHECK(fake_control_count() == base + 2U);

	/* HX: register 0 read as 0x80, the top 4 bits replaced by 0x6: (0x1f & ~0xf0) | 0x60 = 0x6f. */
	(void)glue_control(base, 0xc0U, 0x01U, 0x0080U, 0U, 1U);
	(void)glue_control(base + 1U, 0x40U, 0x01U, 0x0000U, 0x006fU, 0U);

	/* And back to none: (0x1f & ~0xf0) | 0 = 0x0f. */
	base = fake_control_count();
	fake_control_answer(0, &old, 1U, 1U);
	glue_line(&wanted, 7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_NONE);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, TTY_LINE_ITEM_FLOW, &actual);
	CHECK(changed == TTY_LINE_ITEM_FLOW);
	CHECK(actual.flow == TTY_LINE_FLOW_NONE);
	(void)glue_control(base + 1U, 0x40U, 0x01U, 0x0000U, 0x000fU, 0U);

	/* A flow register that cannot be read leaves the flow as it was. */
	base = fake_control_count();
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	glue_line(&wanted, 7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_RTSCTS);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, TTY_LINE_ITEM_FLOW, &actual);
	CHECK(changed == 0U);
	CHECK(actual.flow == TTY_LINE_FLOW_NONE);
	CHECK(fake_control_count() == base + 1U);
	glue_detach(0U);

	/* G: register 0x0a read by request 0x81, (0x24 & ~0x1c) | 0x18 = 0x38 written by request 0x80. */
	glue_default(0x200U, 0x300U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	base = fake_control_count();
	old = 0x24U;
	fake_control_answer(0, &old, 1U, 1U);
	glue_line(&wanted, 8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_RTSCTS);
	changed = fake_tty_ops()->set(fake_tty_port(), &wanted, TTY_LINE_ITEM_FLOW, &actual);
	CHECK(changed == TTY_LINE_ITEM_FLOW);
	CHECK(fake_control_count() == base + 2U);
	(void)glue_control(base, 0xc0U, 0x81U, 0x000aU, 0U, 1U);
	(void)glue_control(base + 1U, 0x40U, 0x80U, 0x000aU, 0x0038U, 0U);
	glue_detach(0U);
}

/* DTR, RTS and the break. */
static void
test_modem_break(void)
{
	const struct tty_port_ops *ops;
	unsigned base;

	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	ops = fake_tty_ops();

	/* DTR and RTS: SET_CONTROL with 0x03; then DTR alone 0x01; then none 0x00. */
	base = fake_control_count();
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_DTR | TTY_MODEM_RTS, 0U) == 0);
	(void)glue_control(base, 0x21U, 0x22U, 0x0003U, 0U, 0U);
	CHECK(ops->modem(fake_tty_port(), 0U, TTY_MODEM_RTS) == 0);
	(void)glue_control(base + 1U, 0x21U, 0x22U, 0x0001U, 0U, 0U);
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_RTS, TTY_MODEM_DTR) == 0);
	(void)glue_control(base + 2U, 0x21U, 0x22U, 0x0002U, 0U, 0U);
	CHECK(ops->modem(fake_tty_port(), 0U, TTY_MODEM_DTR | TTY_MODEM_RTS) == 0);
	(void)glue_control(base + 3U, 0x21U, 0x22U, 0x0000U, 0U, 0U);
	CHECK(fake_control_count() == base + 4U);

	/* A control transfer that fails is an I/O error. */
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_DTR, 0U) == EIO);

	/* The break: BREAK with 0xffff to start, 0 to end. */
	base = fake_control_count();
	CHECK(ops->set_break(fake_tty_port(), 1) == 0);
	(void)glue_control(base, 0x21U, 0x23U, 0xffffU, 0U, 0U);
	CHECK(ops->set_break(fake_tty_port(), 0) == 0);
	(void)glue_control(base + 1U, 0x21U, 0x23U, 0x0000U, 0U, 0U);
	fake_control_answer(EPIPE, NULL, 0U, 0U);
	CHECK(ops->set_break(fake_tty_port(), 1) == EIO);
	glue_detach(0U);
}

/* The closing ends a break that is on, and sends nothing when none is. */
static void
test_close(void)
{
	unsigned base;

	/* A break on at the close is ended. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	CHECK(fake_tty_ops()->set_break(fake_tty_port(), 1) == 0);
	base = fake_control_count();
	fake_tty_ops()->close(fake_tty_port());
	CHECK(fake_control_count() == base + 1U);
	(void)glue_control(base, 0x21U, 0x23U, 0x0000U, 0U, 0U);

	/* A second open and close with no break sends nothing: the break is not on any more. */
	glue_open_default();
	base = fake_control_count();
	fake_tty_ops()->close(fake_tty_port());
	CHECK(fake_control_count() == base);
	glue_detach(0U);

	/* A break that was ended is not ended again. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	CHECK(fake_tty_ops()->set_break(fake_tty_port(), 1) == 0);
	CHECK(fake_tty_ops()->set_break(fake_tty_port(), 0) == 0);
	base = fake_control_count();
	fake_tty_ops()->close(fake_tty_port());
	CHECK(fake_control_count() == base);
	glue_detach(0U);
}

/* Completes the oldest transfer of an endpoint with the data. */
static void
glue_complete(
	struct drv_usb_endpoint *endpoint,
	const uint8_t *data,
	size_t length)
{
	struct drv_usb_urb *urb;

	urb = fake_urb_pending(endpoint, 0U);
	CHECK(urb != NULL);
	if (urb != NULL)
		(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, data, length);
	glue_service();
}

/* An interrupt transfer of 10 bytes with the status byte at index 8. */
static void
glue_status(
	uint8_t status)
{
	uint8_t data[10];

	memset(data, 0, sizeof(data));
	data[8] = status;
	glue_complete(fake_interrupt_in(), data, sizeof(data));
}

/* What the terminal took: the errors of the bytes from the nth on, as the bytes the test expects. */
static int
glue_received_is(
	size_t first,
	const uint8_t *bytes,
	const uint8_t *errors,
	size_t count)
{
	size_t index;

	if (fake_tty_received_count() < first + count)
		return 0;

	for (index = 0U; index < count; index++) {
		if (fake_tty_received()[first + index] != bytes[index])
			return 0;

		if (fake_tty_received_errors()[first + index] != errors[index])
			return 0;
	}

	return 1;
}

/* The status of the interrupt transfers and the errors they give the data that follows. */
static void
test_receive(void)
{
	static const uint8_t first_bytes[3] = { 0x41U, 0x00U, 0x42U };
	static const uint8_t first_errors[3] = { TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_BREAK, TTY_LINE_ERROR_NONE };
	static const uint8_t parity_errors[3] = { TTY_LINE_ERROR_PARITY, TTY_LINE_ERROR_PARITY, TTY_LINE_ERROR_PARITY };
	static const uint8_t framing_errors[2] = { TTY_LINE_ERROR_FRAMING, TTY_LINE_ERROR_FRAMING };
	static const uint8_t overrun_errors[3] = { TTY_LINE_ERROR_OVERRUN, TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_NONE };
	static const uint8_t plain_errors[3] = { TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_NONE };
	static const uint8_t data_a[2] = { 0x41U, 0x00U };
	static const uint8_t data_b[1] = { 0x42U };
	static const uint8_t data_c[3] = { 0x10U, 0x20U, 0x30U };
	static const uint8_t data_d[2] = { 0x11U, 0x22U };
	static const uint8_t short_status[8] = { 0x84U, 0x84U, 0x84U, 0x84U, 0x84U, 0x84U, 0x84U, 0x84U };
	static const uint8_t first_status[1] = { 0x01U };
	struct fake_adapter adapter;
	unsigned modem_calls;
	unsigned calls;

	/* The status byte of an interrupt transfer is at index 8; CTS|BREAK (0x84) tells the terminal CTS. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	glue_status(0x84U);
	CHECK(fake_tty_modem_calls() == 1U);
	CHECK(fake_tty_modem_last() == TTY_MODEM_CTS);

	/* The break is for the last byte of the next data, if that byte is a NUL. */
	glue_complete(fake_bulk_in(), data_a, 2U);
	CHECK(fake_tty_received_count() == 2U);
	CHECK(glue_received_is(0U, first_bytes, first_errors, 2U));

	/* The errors are used once: the data after has none. */
	glue_complete(fake_bulk_in(), data_b, 1U);
	CHECK(fake_tty_received_count() == 3U);
	CHECK(glue_received_is(2U, first_bytes + 2U, first_errors + 2U, 1U));

	/* Parity (0x20) marks every byte of the next data. */
	glue_status(0x20U);
	calls = fake_tty_input_calls();
	glue_complete(fake_bulk_in(), data_c, 3U);
	CHECK(fake_tty_input_calls() == calls + 1U);
	CHECK(fake_tty_received_count() == 6U);
	CHECK(glue_received_is(3U, data_c, parity_errors, 3U));

	/* Framing (0x10) marks every byte of the next data. */
	glue_status(0x10U);
	glue_complete(fake_bulk_in(), data_d, 2U);
	CHECK(fake_tty_received_count() == 8U);
	CHECK(glue_received_is(6U, data_d, framing_errors, 2U));

	/* Overrun (0x40) marks the first byte only. */
	glue_status(0x40U);
	calls = fake_tty_input_calls();
	glue_complete(fake_bulk_in(), data_c, 3U);
	CHECK(fake_tty_input_calls() == calls + 2U);
	CHECK(fake_tty_received_count() == 11U);
	CHECK(glue_received_is(8U, data_c, overrun_errors, 3U));

	/* Two status bytes before the data add their errors up: the break goes to the last byte, a NUL, and the parity to the other. */
	glue_status(0x20U);
	glue_status(0x04U);
	glue_complete(fake_bulk_in(), data_a, 2U);
	CHECK(fake_tty_received_count() == 13U);
	CHECK(fake_tty_received_errors()[11] == TTY_LINE_ERROR_PARITY);
	CHECK(fake_tty_received_errors()[12] == TTY_LINE_ERROR_BREAK);

	/* A status with no line error (DCD alone, 0x01) leaves the next data plain, and tells the terminal DCD. */
	glue_status(0x01U);
	CHECK(fake_tty_modem_last() == TTY_MODEM_DCD);
	glue_complete(fake_bulk_in(), data_c, 3U);
	CHECK(glue_received_is(13U, data_c, plain_errors, 3U));

	/* An interrupt transfer too short to reach the status byte says nothing. */
	modem_calls = fake_tty_modem_calls();
	glue_complete(fake_interrupt_in(), short_status, 8U);
	CHECK(fake_tty_modem_calls() == modem_calls);
	glue_complete(fake_bulk_in(), data_b, 1U);
	CHECK(fake_tty_received_errors()[16] == TTY_LINE_ERROR_NONE);

	/* Errors waiting for data are dropped by a new open. */
	glue_status(0x20U);
	fake_tty_ops()->close(fake_tty_port());
	glue_open_default();
	glue_complete(fake_bulk_in(), data_b, 1U);
	CHECK(fake_tty_received_errors()[17] == TTY_LINE_ERROR_NONE);
	glue_detach(0U);

	/* An adapter whose status is the first byte (11f5:0001): {0x01} is DCD. */
	fake_adapter_default(&adapter);
	glue_world(&adapter, 0x11f5U, 0x0001U, 0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	glue_complete(fake_interrupt_in(), first_status, 1U);
	CHECK(fake_tty_modem_calls() == 1U);
	CHECK(fake_tty_modem_last() == TTY_MODEM_DCD);
	glue_detach(0U);

	/* Without the quirk the same transfer is too short to say anything. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	glue_complete(fake_interrupt_in(), first_status, 1U);
	CHECK(fake_tty_modem_calls() == 0U);
	glue_detach(0U);
}

/* The wait for the chip's transmitter. */
static void
test_drain(void)
{
	struct tty_line_settings wanted;
	struct tty_line_settings actual;
	uint64_t before;

	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();

	/* 256 characters of 10 bits at 9600: 256 * 10 * 1000 / 9600 = 266.67, so 267 ms, within the 2000. */
	before = fake_clock();
	CHECK(fake_tty_ops()->drain(fake_tty_port()) == 0);
	CHECK(fake_clock() - before == 267U);

	/* At 75 baud the same takes 34134 ms: only the 2000 are waited, and the answer is a timeout. */
	glue_line(&wanted, 8U, 1U, TTY_LINE_PARITY_NONE, 75U, TTY_LINE_FLOW_NONE);
	CHECK(fake_tty_ops()->set(fake_tty_port(), &wanted, 0xfU, &actual) == 0xfU);
	CHECK(actual.baud == 75U);
	before = fake_clock();
	CHECK(fake_tty_ops()->drain(fake_tty_port()) == ETIMEDOUT);
	CHECK(fake_clock() - before == 2000U);

	/*
	 * At 1280 baud the 256 characters take exactly 256 * 10 * 1000 / 1280 =
	 * 2000 ms, which is the time there is: the wait is complete and not a
	 * timeout.  (384000000 / 1280 is a divisor within 0.3% of the speed.)
	 */
	glue_line(&wanted, 8U, 1U, TTY_LINE_PARITY_NONE, 1280U, TTY_LINE_FLOW_NONE);
	CHECK(fake_tty_ops()->set(fake_tty_port(), &wanted, 0xfU, &actual) == 0xfU);
	before = fake_clock();
	CHECK(fake_tty_ops()->drain(fake_tty_port()) == 0);
	CHECK(fake_clock() - before == 2000U);
	glue_detach(0U);
}

/* The detach gives the state back, and an interface without it is nothing to give up. */
static void
test_detach(void)
{
	glue_default(0x110U, 0x300U);
	CHECK(glue_attach(0U) == 0);
	glue_open_default();
	CHECK(fake_memory_outstanding() > 0U);
	glue_detach(0U);
	CHECK(fake_tty_withdraws() == 1U);
	CHECK(fake_tty_releases() == 1U);

	/* An interface the driver was not bound to has no state: the detach is not an error. */
	glue_default(0x110U, 0x300U);
	CHECK(glue_driver->detach(fake_interface(1), 0U) == 0);
	CHECK(fake_memory_outstanding() == 0U);
}

/* Runs every case and reports. */
int
main(void)
{
	test_match();
	test_attach_hx();
	test_attach_probe();
	test_attach_hxd();
	test_attach_endpoints();
	test_open();
	test_set_line();
	test_modem_break();
	test_close();
	test_receive();
	test_drain();
	test_detach();

	if (test_failures != 0U) {
		printf("usb-pl2303-glue: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	printf("usb-pl2303-glue: PASS (%u checks)\n", test_checks);
	return 0;
}
