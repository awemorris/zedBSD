/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the common part of the USB serial drivers on the host against the
 * fake kernel of usb-serial-host-fake.c.
 *
 * The test plays the parts around the port: the device (it ends the
 * transfers the driver submits, with the data and the status it chooses),
 * the terminal (it gives room and output, and calls the terminal's
 * operations), and the chip driver (a recording one defined below).  It
 * calls drv_usb_serial_service() where the worker thread would run.
 *
 * Every expected value is worked out by hand from the contract of the
 * headers: nothing here is copied from the driver's output.  Bytes that
 * travel are a counting pattern, so a byte lost, repeated or moved shows.
 *
 * Build and run from the top of the tree:
 *   sh plan/ws435/tests/run-unit.sh usb-serial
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

/* The most bytes of one transfer's data the recording chip keeps. */
#define TEST_CHIP_DATA_MAX	1024U

/* Runs of bytes with one error, that the chip hands to usb-serial for one transfer. */
#define TEST_RUNS_MAX		8U

/* One run of a script. */
struct test_run {
	/* The bytes of the run. */
	size_t count;

	/* Their error. */
	enum tty_line_error error;
};

/* What the recording chip driver saw, and what it is told to do. */
struct test_chip_state {
	/* open. */
	unsigned open_calls;
	struct tty_line_settings open_settings;
	int open_error;

	/* close. */
	unsigned close_calls;

	/* set_line. */
	unsigned set_line_calls;
	unsigned set_line_items;

	/* set_modem. */
	unsigned modem_calls;
	unsigned modem_last;
	int modem_error;

	/* set_break. */
	unsigned break_calls;
	int break_last;
	int break_error;

	/* drain. */
	unsigned drain_calls;
	unsigned drain_ms;
	int drain_error;

	/* input. */
	unsigned input_calls;
	size_t input_length;
	uint8_t input_data[TEST_CHIP_DATA_MAX];
	struct test_run script[TEST_RUNS_MAX];
	unsigned script_count;

	/* interrupt. */
	unsigned interrupt_calls;
	size_t interrupt_length;
};

/* The recording chip driver's state. */
static struct test_chip_state chip;

/* A value the chip driver's state pointer is checked against. */
static int test_chip_marker;

/* The port the case runs on. */
static struct drv_usb_serial_port *test_port;

/* The configuration the port was attached with. */
static struct drv_usb_serial_config test_config;

/* The fixed-seed generator's state. */
static uint32_t test_random_state = 0x2545f491U;

/* Draws the next number of the fixed sequence. */
static uint32_t
test_random(void)
{
	uint32_t value;

	value = test_random_state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	test_random_state = value;
	return value;
}

/* The chip driver's open. */
static int
chip_open(
	struct drv_usb_serial_port *port,
	const struct tty_line_settings *settings,
	struct tty_line_settings *actual)
{
	(void)port;
	fake_check_unlocked("chip open");
	chip.open_calls++;
	chip.open_settings = *settings;
	*actual = *settings;
	return chip.open_error;
}

/* The chip driver's close. */
static void
chip_close(
	struct drv_usb_serial_port *port)
{
	(void)port;
	fake_check_unlocked("chip close");
	chip.close_calls++;
	fake_note_chip(2U);
}

/* The chip driver's set_line. */
static unsigned
chip_set_line(
	struct drv_usb_serial_port *port,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	(void)port;
	fake_check_unlocked("chip set_line");
	chip.set_line_calls++;
	chip.set_line_items = items;
	*actual = *wanted;
	return items & 0x5U;
}

/* The chip driver's set_modem. */
static int
chip_set_modem(
	struct drv_usb_serial_port *port,
	unsigned lines)
{
	(void)port;
	fake_check_unlocked("chip set_modem");
	chip.modem_calls++;
	chip.modem_last = lines;
	return chip.modem_error;
}

/* The chip driver's set_break. */
static int
chip_set_break(
	struct drv_usb_serial_port *port,
	int on)
{
	(void)port;
	fake_check_unlocked("chip set_break");
	chip.break_calls++;
	chip.break_last = on;
	return chip.break_error;
}

/* The chip driver's drain. */
static int
chip_drain(
	struct drv_usb_serial_port *port,
	unsigned milliseconds)
{
	(void)port;
	fake_check_unlocked("chip drain");
	chip.drain_calls++;
	chip.drain_ms = milliseconds;
	return chip.drain_error;
}

/* The chip driver's input: keeps the data, then hands it to usb-serial as the script says, or whole. */
static void
chip_input(
	struct drv_usb_serial_port *port,
	const uint8_t *data,
	size_t length)
{
	size_t offset;
	size_t keep;
	unsigned index;

	fake_check_unlocked("chip input");
	chip.input_calls++;
	chip.input_length = length;
	keep = length;
	if (keep > TEST_CHIP_DATA_MAX)
		keep = TEST_CHIP_DATA_MAX;
	memcpy(chip.input_data, data, keep);

	/* Without a script the bytes go whole with no error. */
	if (chip.script_count == 0U) {
		drv_usb_serial_input(port, data, length, TTY_LINE_ERROR_NONE);
		return;
	}

	/* With a script they go in the runs the script gives. */
	offset = 0U;
	for (index = 0U; index < chip.script_count; index++) {
		drv_usb_serial_input(port, data + offset, chip.script[index].count, chip.script[index].error);
		offset += chip.script[index].count;
	}
	chip.script_count = 0U;
}

/* The chip driver's interrupt: the first byte is the modem lines. */
static void
chip_interrupt(
	struct drv_usb_serial_port *port,
	const uint8_t *data,
	size_t length)
{
	fake_check_unlocked("chip interrupt");
	chip.interrupt_calls++;
	chip.interrupt_length = length;
	if (length != 0U)
		drv_usb_serial_status(port, data[0]);
}

/* A chip driver with every operation. */
static const struct drv_usb_serial_chip test_chip_full = {
	chip_open,
	chip_close,
	chip_set_line,
	chip_set_modem,
	chip_set_break,
	chip_drain,
	chip_input,
	chip_interrupt
};

/* A chip driver with only the required operations. */
static const struct drv_usb_serial_chip test_chip_minimal = {
	chip_open,
	chip_close,
	chip_set_line,
	chip_set_modem,
	NULL,
	NULL,
	chip_input,
	NULL
};

/* Fills the configuration for the world's adapter. */
static void
test_make_config(
	const struct drv_usb_serial_chip *table)
{
	memset(&test_config, 0, sizeof(test_config));
	test_config.chip = table;
	test_config.chip_data = &test_chip_marker;
	test_config.bulk_in = fake_bulk_in();
	test_config.bulk_out = fake_bulk_out();
	test_config.interrupt_in = fake_interrupt_in();
	test_config.in_size = 512U;
	test_config.description.driver = "usb-test";
	test_config.description.detail = "test adapter at usb1 port 2";
	test_config.description.baud_min = 50U;
	test_config.description.baud_max = 3000000U;
	test_config.description.capabilities = TTY_PORT_CAN_BREAK;
}

/* Starts a case: an empty world with the adapter, no port yet. */
static void
test_world(
	const struct fake_adapter *adapter)
{
	fake_reset();
	memset(&chip, 0, sizeof(chip));
	fake_build(adapter);
	test_make_config(&test_chip_full);
	test_port = NULL;
}

/* Starts a case with the default adapter and a port attached to it. */
static void
test_begin(void)
{
	struct fake_adapter adapter;
	int error;

	fake_adapter_default(&adapter);
	test_world(&adapter);
	error = drv_usb_serial_attach(fake_interface(0), &test_config, &test_port);
	CHECK(error == 0);
}

/* Ends a case that has a port: detaches it and checks that nothing is left. */
static void
test_end(void)
{
	int error;

	error = drv_usb_serial_detach(test_port);
	CHECK(error == 0);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);
	CHECK(fake_threads_outstanding() == 0U);
	CHECK(fake_locks_held() == 0U);
}

/* Opens the terminal as the terminal's first open does. */
static int
test_open(void)
{
	struct tty_line_settings settings;
	struct tty_line_settings actual;

	memset(&settings, 0, sizeof(settings));
	memset(&actual, 0, sizeof(actual));
	settings.char_bits = 8U;
	settings.stop_bits = 1U;
	settings.baud = 9600U;
	return fake_tty_ops()->open(fake_tty_port(), &settings, &actual);
}

/* One round of the worker. */
static int
test_service(void)
{
	return drv_usb_serial_service(test_port);
}

/* Opens and runs the round that puts the transfers on the bus. */
static void
test_open_and_arm(void)
{
	int error;

	error = test_open();
	CHECK(error == 0);
	(void)test_service();
}

/* Fills bytes with the counting pattern from first on: byte i is (first + i * 7) mod 256. */
static void
test_pattern(
	uint8_t *bytes,
	size_t first,
	size_t count)
{
	size_t index;

	for (index = 0U; index < count; index++)
		bytes[index] = (uint8_t)((first + index * 7U) & 0xffU);
}

/* Ends the oldest transfer of the endpoint with the status and the data. */
static void
test_end_oldest(
	struct drv_usb_endpoint *endpoint,
	enum drv_usb_urb_status status,
	const void *data,
	size_t length)
{
	struct drv_usb_urb *urb;

	urb = fake_urb_pending(endpoint, 0U);
	CHECK(urb != NULL);
	if (urb != NULL)
		(void)fake_urb_complete(urb, status, data, length);
}

/* The attach, its refusals, and what a failure leaves. */
static void
test_attach(void)
{
	struct fake_adapter adapter;
	struct drv_usb_serial_chip table;
	struct drv_usb_serial_port *port;
	struct drv_usb_endpoint *saved_in;
	unsigned allocations;
	unsigned attempt;
	int error;

	/* A good attach: registered once, a thread made and started, no transfer on the bus. */
	test_begin();
	CHECK(test_port != NULL);
	CHECK(fake_tty_registers() == 1U);
	CHECK(fake_threads_created() == 1U);
	CHECK(fake_threads_started() == 1U);
	CHECK(fake_urb_pending_count(NULL) == 0U);
	CHECK(fake_submit_count(fake_bulk_in()) == 0U);
	CHECK(strcmp(fake_tty_description()->driver, "usb-test") == 0);
	CHECK(strcmp(fake_tty_description()->detail, "test adapter at usb1 port 2") == 0);
	CHECK(fake_tty_description()->baud_min == 50U);
	CHECK(fake_tty_description()->baud_max == 3000000U);
	CHECK(fake_tty_description()->capabilities == TTY_PORT_CAN_BREAK);
	CHECK(fake_tty_port() == test_port);

	/* The accessors report what was given. */
	CHECK(drv_usb_serial_chip_data(test_port) == &test_chip_marker);
	CHECK(drv_usb_serial_device(test_port) == fake_device());
	CHECK(drv_usb_serial_interface_number(test_port) == 0U);
	test_end();

	/* Arguments that are missing. */
	fake_adapter_default(&adapter);
	test_world(&adapter);
	port = NULL;
	CHECK(drv_usb_serial_attach(NULL, &test_config, &port) == EINVAL);
	CHECK(drv_usb_serial_attach(fake_interface(0), NULL, &port) == EINVAL);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, NULL) == EINVAL);
	CHECK(port == NULL);

	/* A chip without an operation the port needs, or none. */
	table = test_chip_full;
	table.open = NULL;
	test_make_config(&table);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	table = test_chip_full;
	table.close = NULL;
	test_make_config(&table);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	table = test_chip_full;
	table.set_line = NULL;
	test_make_config(&table);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	table = test_chip_full;
	table.set_modem = NULL;
	test_make_config(&table);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	table = test_chip_full;
	table.input = NULL;
	test_make_config(&table);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.chip = NULL;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);

	/* Missing bulk endpoints. */
	test_make_config(&test_chip_full);
	test_config.bulk_in = NULL;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.bulk_out = NULL;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);

	/* Endpoints of the wrong kind or direction. */
	test_make_config(&test_chip_full);
	test_config.bulk_in = fake_interrupt_in();
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.bulk_in = fake_bulk_out();
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.bulk_out = fake_bulk_in();
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.bulk_out = fake_interrupt_in();
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.interrupt_in = fake_bulk_in();
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_make_config(&test_chip_full);
	test_config.interrupt_in = fake_bulk_out();
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);

	/* in_size of 0, above the most, or not a multiple of the 64-byte packet. */
	test_make_config(&test_chip_full);
	test_config.in_size = 0U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_config.in_size = 513U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_config.in_size = 576U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_config.in_size = 1024U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_config.in_size = 100U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	test_config.in_size = 65U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);

	/* Nothing was made by any of the refusals. */
	CHECK(port == NULL);
	CHECK(fake_tty_registers() == 0U);
	CHECK(fake_threads_created() == 0U);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);

	/* The smallest and the largest in_size that are whole packets are accepted. */
	test_make_config(&test_chip_full);
	test_config.in_size = 64U;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == 0);
	CHECK(drv_usb_serial_detach(port) == 0);
	test_config.in_size = DRV_USB_SERIAL_IN_MAX;
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == 0);
	CHECK(drv_usb_serial_detach(port) == 0);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);

	/* A packet size of 0 in the descriptor is refused, the device being untrusted. */
	fake_adapter_default(&adapter);
	adapter.in_packet = 0U;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	fake_adapter_default(&adapter);
	adapter.out_packet = 0U;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	fake_adapter_default(&adapter);
	adapter.interrupt_packet = 0U;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EINVAL);
	CHECK(fake_memory_outstanding() == 0U);

	/* A refusal of the registration leaves nothing: no transfer, no memory, no thread. */
	fake_adapter_default(&adapter);
	test_world(&adapter);
	fake_tty_register_error(ENOSPC);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == ENOSPC);
	CHECK(fake_tty_registers() == 1U);
	CHECK(fake_threads_created() == 0U);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);

	/* A thread that cannot be made takes the terminal back. */
	fake_adapter_default(&adapter);
	test_world(&adapter);
	fake_thread_create_error(EAGAIN);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &port) == EAGAIN);
	CHECK(fake_tty_withdraws() == 1U);
	CHECK(fake_tty_releases() == 1U);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);

	/* A failed allocation at each point, one after another, leaves nothing and reports ENOMEM. */
	allocations = 0U;
	for (attempt = 1U; attempt < 40U; attempt++) {
		fake_adapter_default(&adapter);
		test_world(&adapter);
		fake_fail_allocation(attempt);
		port = NULL;
		error = drv_usb_serial_attach(fake_interface(0), &test_config, &port);
		if (error == 0) {
			/* The attempt is past the allocations the attach makes. */
			allocations = attempt - 1U;
			CHECK(drv_usb_serial_detach(port) == 0);
			CHECK(fake_memory_outstanding() == 0U);
			CHECK(fake_urbs_outstanding() == 0U);
			break;
		}
		CHECK(error == ENOMEM);
		CHECK(port == NULL);
		CHECK(fake_memory_outstanding() == 0U);
		CHECK(fake_urbs_outstanding() == 0U);
		CHECK(fake_threads_created() == 0U);
	}

	/* The port, two IN transfers with buffers, the OUT transfer and the interrupt transfer: 1 + 4 + 2 + 2. */
	CHECK(allocations == 9U);

	/* A host controller without queueing gets one IN transfer; with it, two. */
	fake_adapter_default(&adapter);
	adapter.queue_limit = 1U;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	test_end();
	test_begin();
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	test_end();

	/* A host controller that does not advertise queueing gets one IN transfer whatever its limit. */
	fake_adapter_default(&adapter);
	adapter.hcd_capabilities = DRV_USB_HCD_CAP_CONCURRENT_URBS;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	test_end();

	/* An interrupt endpoint on the second interface is used as one on the first. */
	fake_adapter_default(&adapter);
	adapter.interrupt_on_second_interface = 1;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	test_end();

	/* An adapter without an interrupt endpoint, and a chip without an interrupt operation, run without one. */
	fake_adapter_default(&adapter);
	adapter.has_interrupt = 0;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(NULL) == 2U);
	test_end();
	fake_adapter_default(&adapter);
	test_world(&adapter);
	test_make_config(&test_chip_minimal);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 0U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();

	/* A long interrupt packet is accepted: its transfer is as long as the packet. */
	fake_adapter_default(&adapter);
	adapter.interrupt_packet = 64U;
	test_world(&adapter);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(test_open() == 0);
	(void)test_service();
	saved_in = fake_interrupt_in();
	CHECK(fake_urb_length(fake_urb_pending(saved_in, 0U)) == 64U);
	test_end();
}

/* The open: the chip's open, then the transfers. */
static void
test_open_case(void)
{
	struct tty_line_settings settings;
	struct tty_line_settings actual;
	int error;

	/* The chip is opened with the settings, and nothing is on the bus until the worker has run. */
	test_begin();
	memset(&settings, 0, sizeof(settings));
	memset(&actual, 0, sizeof(actual));
	settings.char_bits = 7U;
	settings.stop_bits = 2U;
	settings.baud = 115200U;
	error = fake_tty_ops()->open(fake_tty_port(), &settings, &actual);
	CHECK(error == 0);
	CHECK(chip.open_calls == 1U);
	CHECK(chip.open_settings.baud == 115200U);
	CHECK(chip.open_settings.char_bits == 7U);
	CHECK(actual.baud == 115200U);
	CHECK(fake_urb_pending_count(NULL) == 0U);

	/* The open woke the worker. */
	CHECK(fake_worker()->wakeups >= 1U);

	/* The worker puts two IN transfers and the interrupt transfer on the bus. */
	CHECK(test_service() == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_in(), 0U)) == 512U);
	test_end();

	/* A chip that does not answer fails the open and starts nothing. */
	test_begin();
	chip.open_error = EIO;
	CHECK(test_open() == EIO);
	(void)test_service();
	CHECK(fake_urb_pending_count(NULL) == 0U);
	CHECK(fake_submit_count(fake_bulk_in()) == 0U);
	test_end();

	/* A port that is not open puts no transfer on the bus however often the worker runs. */
	test_begin();
	(void)test_service();
	(void)test_service();
	CHECK(fake_urb_pending_count(NULL) == 0U);
	test_end();
}

/* Receiving: the chip parses, the terminal gets the bytes, the transfer is submitted again. */
static void
test_receive(void)
{
	uint8_t data[600];
	struct fake_input_call call;

	/* 100 bytes reach the chip whole and the terminal in pieces of at most 64. */
	test_begin();
	test_open_and_arm();
	test_pattern(data, 0U, 100U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 100U);
	CHECK(test_service() == 0);
	CHECK(chip.input_calls == 1U);
	CHECK(chip.input_length == 100U);
	CHECK(memcmp(chip.input_data, data, 100U) == 0);
	CHECK(fake_tty_received_count() == 100U);
	CHECK(memcmp(fake_tty_received(), data, 100U) == 0);
	CHECK(fake_tty_input_calls() == 2U);
	call = fake_tty_input_call(0U);
	CHECK(call.offered == 64U && call.taken == 64U && call.error == TTY_LINE_ERROR_NONE);
	call = fake_tty_input_call(1U);
	CHECK(call.offered == 36U && call.taken == 36U);

	/* The transfer that ended is on the bus again. */
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();

	/* A transfer that completes with no bytes reaches the chip as an empty one and is submitted again. */
	test_begin();
	test_open_and_arm();
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	(void)test_service();
	CHECK(chip.input_calls == 1U);
	CHECK(chip.input_length == 0U);
	CHECK(fake_tty_received_count() == 0U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();

	/* A length above the transfer's buffer is taken as the buffer's size. */
	test_begin();
	test_open_and_arm();
	test_pattern(data, 5U, 600U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 600U);
	(void)test_service();
	CHECK(chip.input_length == 512U);
	CHECK(fake_tty_received_count() == 512U);
	CHECK(memcmp(fake_tty_received(), data, 512U) == 0);
	test_end();

	/* Two transfers that ended before the worker ran are taken in the order they were submitted. */
	test_begin();
	test_open_and_arm();
	test_pattern(data, 0U, 300U);
	{
		struct drv_usb_urb *first;
		struct drv_usb_urb *second;

		first = fake_urb_pending(fake_bulk_in(), 0U);
		second = fake_urb_pending(fake_bulk_in(), 1U);
		(void)fake_urb_complete(first, DRV_USB_URB_COMPLETE, data, 100U);
		(void)fake_urb_complete(second, DRV_USB_URB_COMPLETE, data + 100, 200U);
	}
	(void)test_service();
	CHECK(fake_tty_received_count() == 300U);
	CHECK(memcmp(fake_tty_received(), data, 300U) == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);

	/* The transfers were submitted in turn: after the first two, the next two go in the same order. */
	test_pattern(data, 40U, 300U);
	{
		struct drv_usb_urb *first;
		struct drv_usb_urb *second;

		first = fake_urb_pending(fake_bulk_in(), 0U);
		second = fake_urb_pending(fake_bulk_in(), 1U);
		(void)fake_urb_complete(first, DRV_USB_URB_COMPLETE, data, 50U);
		(void)fake_urb_complete(second, DRV_USB_URB_COMPLETE, data + 50, 60U);
	}
	(void)test_service();
	CHECK(fake_tty_received_count() == 410U);
	CHECK(memcmp(fake_tty_received() + 300, data, 110U) == 0);
	test_end();
}

/* Flow control: a terminal that is full holds the device back, and nothing is lost when it empties. */
static void
test_flow(void)
{
	uint8_t expected[8192];
	uint8_t data[512];
	size_t total;
	int again;

	/* The terminal has no room: the first transfer's bytes wait, and the transfer is not submitted again. */
	test_begin();
	fake_tty_room_silent(0U);
	test_open_and_arm();
	total = 0U;
	test_pattern(data, 0U, 512U);
	memcpy(expected, data, 512U);
	total = 512U;
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 512U);
	again = test_service();
	CHECK(again == 0);
	CHECK(fake_tty_received_count() == 0U);
	CHECK(fake_tty_input_calls() == 1U);
	CHECK(fake_tty_input_call(0U).offered == 64U);
	CHECK(fake_tty_input_call(0U).taken == 0U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	CHECK(fake_submit_count(fake_bulk_in()) == 2U);

	/* The other transfer ends too; still no transfer is submitted. */
	test_pattern(data, 99U, 512U);
	memcpy(expected + total, data, 512U);
	total += 512U;
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 512U);
	again = test_service();
	CHECK(again == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
	CHECK(fake_submit_count(fake_bulk_in()) == 2U);
	CHECK(fake_tty_received_count() == 0U);

	/* The terminal makes room: it tells the driver, which runs, hands everything over and starts the device again. */
	CHECK(fake_tty_input_room_calls() == 0U);
	fake_tty_room(4096U);
	CHECK(fake_tty_input_room_calls() == 1U);
	again = test_service();
	CHECK(again == 0);
	CHECK(fake_tty_received_count() == total);
	CHECK(memcmp(fake_tty_received(), expected, total) == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();

	/*
	 * A queue that is full holds the device back even when the terminal owes
	 * nothing: the terminal tells the driver of room while it takes none, and
	 * the queue holds 4096 bytes.
	 */
	test_begin();
	test_open_and_arm();
	fake_tty_room_silent(0U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	{
		static uint8_t big[4096];

		test_pattern(big, 3U, 4096U);
		drv_usb_serial_input(test_port, big, 4096U, TTY_LINE_ERROR_NONE);

		/* The terminal tells of room while it is deciding and takes nothing. */
		fake_tty_script_early_room(0U);
		again = test_service();

		/* Bytes remain and the terminal owes nothing: another round at once; and no transfer is put on the bus for a queue with no room. */
		CHECK(again == 1);
		CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
		CHECK(fake_tty_received_count() == 0U);
		CHECK(fake_tty_input_calls() == 1U);

		/* Room comes, silently: the next round hands all of it over and the device is started again. */
		fake_tty_room_silent(10000U);
		again = test_service();
		CHECK(again == 0);
		CHECK(fake_tty_received_count() == 4096U);
		CHECK(memcmp(fake_tty_received(), big, 4096U) == 0);
		CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	}
	test_end();

	/* The terminal still owes room and the queue is empty: the device is held back, then released by the terminal's call. */
	test_begin();
	test_open_and_arm();
	fake_tty_room_silent(0U);
	test_pattern(data, 11U, 10U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 10U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	fake_tty_room(1000U);
	(void)test_service();
	CHECK(fake_tty_received_count() == 10U);
	CHECK(memcmp(fake_tty_received(), data, 10U) == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();
}

/* Closing while the device is held back, and opening again, starts receiving again. */
static void
test_close_held_back(void)
{
	uint8_t data[512];
	size_t before;
	size_t calls;

	test_begin();
	fake_tty_room_silent(0U);
	test_open_and_arm();
	test_pattern(data, 0U, 512U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 512U);
	(void)test_service();

	/* The terminal is still owed room, and only one transfer is on the bus. */
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	CHECK(fake_tty_received_count() == 0U);

	/* Closes, then opens with the terminal's room back, but the terminal is not told of it. */
	calls = fake_tty_input_calls();
	fake_tty_ops()->close(fake_tty_port());
	CHECK(chip.close_calls == 1U);

	/* The bytes that were held back are gone: a worker round after the close offers the terminal nothing. */
	(void)test_service();
	CHECK(fake_tty_input_calls() == calls);
	fake_tty_room_silent(4096U);
	CHECK(test_open() == 0);
	(void)test_service();

	/* The transfers are on the bus again, and the old bytes are gone. */
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(fake_tty_received_count() == 0U);

	/* Receiving goes on. */
	before = fake_tty_received_count();
	test_pattern(data, 77U, 10U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 10U);
	(void)test_service();
	CHECK(fake_tty_received_count() == before + 10U);
	CHECK(memcmp(fake_tty_received(), data, 10U) == 0);
	test_end();
}

/* The terminal calls input_room while it is still inside tty_port_input(): nothing is lost. */
static void
test_early_room(void)
{
	uint8_t data[100];
	unsigned wakeups;
	int again;

	test_begin();
	fake_tty_room_silent(0U);
	test_open_and_arm();
	test_pattern(data, 0U, 100U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 100U);

	/* Room comes while the terminal is deciding; it takes nothing and calls input_room before it returns. */
	fake_tty_script_early_room(4096U);
	wakeups = fake_worker()->wakeups;
	again = test_service();
	CHECK(fake_tty_input_calls() == 1U);
	CHECK(fake_tty_input_call(0U).taken == 0U);
	CHECK(fake_tty_input_room_calls() == 1U);
	CHECK(fake_worker()->wakeups > wakeups);

	/* The bytes that were not taken are offered again at once. */
	CHECK(again == 1);
	again = test_service();
	CHECK(again == 0);
	CHECK(fake_tty_received_count() == 100U);
	CHECK(memcmp(fake_tty_received(), data, 100U) == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();
}

/* The errors the chip reports reach the terminal as runs. */
static void
test_error_runs(void)
{
	static const uint8_t data[6] = { 'a', 'b', 'c', 'd', 'e', 'f' };
	static const uint8_t errors[6] = { 0U, 0U, 0U, 1U, 1U, 0U };
	struct fake_input_call call;

	test_begin();
	test_open_and_arm();

	/* The chip hands three bytes with no error, two with a parity error, one with none. */
	chip.script[0].count = 3U;
	chip.script[0].error = TTY_LINE_ERROR_NONE;
	chip.script[1].count = 2U;
	chip.script[1].error = TTY_LINE_ERROR_PARITY;
	chip.script[2].count = 1U;
	chip.script[2].error = TTY_LINE_ERROR_NONE;
	chip.script_count = 3U;
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 6U);
	(void)test_service();
	CHECK(fake_tty_input_calls() == 3U);
	call = fake_tty_input_call(0U);
	CHECK(call.offered == 3U && call.error == TTY_LINE_ERROR_NONE);
	call = fake_tty_input_call(1U);
	CHECK(call.offered == 2U && call.error == TTY_LINE_ERROR_PARITY);
	call = fake_tty_input_call(2U);
	CHECK(call.offered == 1U && call.error == TTY_LINE_ERROR_NONE);
	CHECK(fake_tty_received_count() == 6U);
	CHECK(memcmp(fake_tty_received(), data, 6U) == 0);
	CHECK(memcmp(fake_tty_received_errors(), errors, 6U) == 0);
	test_end();
}

/* The modem lines the interrupt endpoint reports. */
static void
test_interrupt(void)
{
	uint8_t data[40];

	test_begin();
	test_open_and_arm();

	/* A transfer of 0xff: the chip reports 0xff, the terminal is told the input lines of it. */
	memset(data, 0xff, sizeof(data));
	test_end_oldest(fake_interrupt_in(), DRV_USB_URB_COMPLETE, data, 10U);
	(void)test_service();
	CHECK(chip.interrupt_calls == 1U);
	CHECK(chip.interrupt_length == 10U);
	CHECK(fake_tty_modem_calls() == 1U);
	CHECK(fake_tty_modem_last() == (TTY_MODEM_CTS | TTY_MODEM_DCD | TTY_MODEM_RI));
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);

	/* A length above 16 reaches the chip as 16. */
	test_end_oldest(fake_interrupt_in(), DRV_USB_URB_COMPLETE, data, 40U);
	(void)test_service();
	CHECK(chip.interrupt_length == DRV_USB_SERIAL_INTERRUPT_MAX);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);

	/* The interrupt transfer goes on while the terminal is full: a held-back terminal does not stop the modem lines. */
	fake_tty_room_silent(0U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 10U);
	(void)test_service();
	test_end_oldest(fake_interrupt_in(), DRV_USB_URB_COMPLETE, data, 4U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	test_end();
}

/* Sending. */
static void
test_send(void)
{
	static uint8_t out[3000];
	const uint8_t *sent;

	/* 2000 bytes go out in transfers of 1024 and 976. */
	test_begin();
	test_open_and_arm();
	test_pattern(out, 0U, 2000U);
	fake_tty_output_put(out, 2000U);
	fake_tty_ops()->output_ready(fake_tty_port());
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_out(), 0U)) == 1024U);
	sent = fake_urb_bytes(fake_urb_pending(fake_bulk_out(), 0U));
	CHECK(memcmp(sent, out, 1024U) == 0);

	/* Nothing more goes while a transfer is on the bus. */
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	CHECK(fake_tty_output_left() == 976U);

	/* Its end brings the rest. */
	test_end_oldest(fake_bulk_out(), DRV_USB_URB_COMPLETE, NULL, 1024U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_out(), 0U)) == 976U);
	sent = fake_urb_bytes(fake_urb_pending(fake_bulk_out(), 0U));
	CHECK(memcmp(sent, out + 1024, 976U) == 0);
	test_end_oldest(fake_bulk_out(), DRV_USB_URB_COMPLETE, NULL, 976U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	CHECK(fake_tty_output_left() == 0U);
	test_end();

	/* A flow-control byte goes ahead of the output not yet sent. */
	test_begin();
	test_open_and_arm();
	test_pattern(out, 9U, 100U);
	fake_tty_output_put(out, 100U);
	fake_tty_ops()->send_control(fake_tty_port(), 0x13U);
	(void)test_service();
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_out(), 0U)) == 101U);
	sent = fake_urb_bytes(fake_urb_pending(fake_bulk_out(), 0U));
	CHECK(sent[0] == 0x13U);
	CHECK(memcmp(sent + 1, out, 100U) == 0);
	test_end_oldest(fake_bulk_out(), DRV_USB_URB_COMPLETE, NULL, 101U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	test_end();

	/* A flow-control byte alone is a transfer of one byte. */
	test_begin();
	test_open_and_arm();
	fake_tty_ops()->send_control(fake_tty_port(), 0x11U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_out(), 0U)) == 1U);
	CHECK(fake_urb_bytes(fake_urb_pending(fake_bulk_out(), 0U))[0] == 0x11U);
	test_end_oldest(fake_bulk_out(), DRV_USB_URB_COMPLETE, NULL, 1U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	test_end();

	/* A flow-control byte that comes while a transfer is on the bus leads the next one. */
	test_begin();
	test_open_and_arm();
	test_pattern(out, 0U, 10U);
	fake_tty_output_put(out, 10U);
	(void)test_service();
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_out(), 0U)) == 10U);
	fake_tty_ops()->send_control(fake_tty_port(), 0x13U);
	test_pattern(out, 50U, 5U);
	fake_tty_output_put(out, 5U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	test_end_oldest(fake_bulk_out(), DRV_USB_URB_COMPLETE, NULL, 10U);
	(void)test_service();
	CHECK(fake_urb_length(fake_urb_pending(fake_bulk_out(), 0U)) == 6U);
	sent = fake_urb_bytes(fake_urb_pending(fake_bulk_out(), 0U));
	CHECK(sent[0] == 0x13U);
	CHECK(memcmp(sent + 1, out, 5U) == 0);
	test_end();

	/* A port that is not open still sends what the terminal gives (the chip's line may be set up before the open). */
	test_begin();
	test_pattern(out, 1U, 20U);
	fake_tty_output_put(out, 20U);
	fake_tty_ops()->output_ready(fake_tty_port());
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	test_end();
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
		(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, NULL, 50U);
		(void)drv_usb_serial_service(test_port);
	}
}

/* The drain. */
static void
test_drain(void)
{
	static uint8_t out[64];
	uint64_t start;
	uint64_t at;
	int error;

	/* A transfer that never ends: the drain gives up after 2000 ms and the chip is not asked. */
	test_begin();
	test_open_and_arm();
	test_pattern(out, 0U, 50U);
	fake_tty_output_put(out, 50U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	start = fake_clock();
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == ETIMEDOUT);
	CHECK(fake_clock() - start == DRV_USB_SERIAL_DRAIN_MS);
	CHECK(chip.drain_calls == 0U);
	test_end();

	/* A transfer that ends 300 ms in: the chip waits for the 1700 ms that are left. */
	test_begin();
	test_open_and_arm();
	fake_tty_output_put(out, 50U);
	(void)test_service();
	start = fake_clock();
	at = start + 300U;
	fake_sleep_hook(test_drain_hook, &at);
	error = fake_tty_ops()->drain(fake_tty_port());
	fake_sleep_hook(NULL, NULL);
	CHECK(error == 0);
	CHECK(chip.drain_calls == 1U);
	CHECK(chip.drain_ms == 1700U);
	test_end();

	/* The chip's own timeout is passed on. */
	test_begin();
	test_open_and_arm();
	chip.drain_error = ETIMEDOUT;
	error = fake_tty_ops()->drain(fake_tty_port());
	CHECK(error == ETIMEDOUT);
	CHECK(chip.drain_calls == 1U);
	CHECK(chip.drain_ms == DRV_USB_SERIAL_DRAIN_MS);
	test_end();
}

/* The sleep a chip uses. */
static void
test_sleep(void)
{
	uint64_t start;

	test_begin();
	start = fake_clock();
	drv_usb_serial_sleep(0U);
	CHECK(fake_clock() == start);
	drv_usb_serial_sleep(5U);
	CHECK(fake_clock() - start == 5U);
	test_end();
}

/* The modem lines, the break and the line. */
static void
test_modem(void)
{
	struct tty_line_settings wanted;
	struct tty_line_settings actual;
	struct fake_adapter adapter;
	unsigned changed;
	const struct tty_port_ops *ops;

	test_begin();
	ops = fake_tty_ops();

	/* DTR and RTS are raised. */
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_DTR | TTY_MODEM_RTS, 0U) == 0);
	CHECK(chip.modem_last == (TTY_MODEM_DTR | TTY_MODEM_RTS));

	/* RTS is dropped. */
	CHECK(ops->modem(fake_tty_port(), 0U, TTY_MODEM_RTS) == 0);
	CHECK(chip.modem_last == TTY_MODEM_DTR);

	/* A line in both sets is dropped. */
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_RTS, TTY_MODEM_RTS) == 0);
	CHECK(chip.modem_last == TTY_MODEM_DTR);

	/* Bits that are not outputs are not driven. */
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_CTS | TTY_MODEM_RTS, 0U) == 0);
	CHECK(chip.modem_last == (TTY_MODEM_DTR | TTY_MODEM_RTS));

	/* A chip that fails leaves the lines as they were. */
	chip.modem_error = EIO;
	CHECK(ops->modem(fake_tty_port(), 0U, TTY_MODEM_DTR) == EIO);
	chip.modem_error = 0;
	CHECK(ops->modem(fake_tty_port(), 0U, 0U) == 0);
	CHECK(chip.modem_last == (TTY_MODEM_DTR | TTY_MODEM_RTS));

	/* The open leaves the lines down: the next change starts from none. */
	CHECK(test_open() == 0);
	CHECK(ops->modem(fake_tty_port(), TTY_MODEM_RTS, 0U) == 0);
	CHECK(chip.modem_last == TTY_MODEM_RTS);

	/* The break. */
	CHECK(ops->set_break(fake_tty_port(), 1) == 0);
	CHECK(chip.break_calls == 1U && chip.break_last == 1);
	CHECK(ops->set_break(fake_tty_port(), 0) == 0);
	CHECK(chip.break_last == 0);
	chip.break_error = EIO;
	CHECK(ops->set_break(fake_tty_port(), 1) == EIO);

	/* The line: the chip's answer is the items it changed. */
	memset(&wanted, 0, sizeof(wanted));
	memset(&actual, 0, sizeof(actual));
	wanted.baud = 19200U;
	changed = ops->set(fake_tty_port(), &wanted, TTY_LINE_ITEM_BAUD | TTY_LINE_ITEM_CHAR_BITS, &actual);
	CHECK(chip.set_line_calls == 1U);
	CHECK(chip.set_line_items == (TTY_LINE_ITEM_BAUD | TTY_LINE_ITEM_CHAR_BITS));
	CHECK(changed == TTY_LINE_ITEM_CHAR_BITS);
	CHECK(actual.baud == 19200U);
	test_end();

	/* A chip that cannot break, and has nothing of its own to drain. */
	fake_adapter_default(&adapter);
	test_world(&adapter);
	test_make_config(&test_chip_minimal);
	CHECK(drv_usb_serial_attach(fake_interface(0), &test_config, &test_port) == 0);
	CHECK(fake_tty_ops()->set_break(fake_tty_port(), 1) == ENOTSUP);
	CHECK(fake_tty_ops()->drain(fake_tty_port()) == 0);
	test_end();
}

/* Pipes that keep failing are given up. */
static void
test_failures_in_a_row(void)
{
	uint8_t data[8];
	unsigned index;

	/* IO errors up to the limit go on; one more gives the pipe up, with one line in the log. */
	test_begin();
	test_open_and_arm();
	for (index = 1U; index <= DRV_USB_SERIAL_ERRORS_MAX; index++) {
		test_end_oldest(fake_bulk_in(), DRV_USB_URB_IO_ERROR, NULL, 0U);
		(void)test_service();
		CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	}
	CHECK(fake_log_count() == 0U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_IO_ERROR, NULL, 0U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	CHECK(fake_log_count() == 1U);
	CHECK(fake_log_find("stopped") == 1U);

	/* An IO error does not clear a halt. */
	CHECK(fake_clear_halt_calls() == 0U);

	/* The pipe stays given up; the log is not repeated. */
	(void)test_service();
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	CHECK(fake_log_count() == 1U);
	test_end();

	/* A transfer that completes ends the run: a long run of failures with completions between never gives the pipe up. */
	test_begin();
	test_open_and_arm();
	memset(data, 1, sizeof(data));
	for (index = 0U; index < 40U; index++) {
		if (index % 5U == 4U)
			test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 4U);
		else
			test_end_oldest(fake_bulk_in(), DRV_USB_URB_TIMEOUT, NULL, 0U);
		(void)test_service();
		CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	}
	CHECK(fake_log_count() == 0U);
	test_end();

	/* The same holds for the interrupt pipe and for the OUT pipe. */
	test_begin();
	test_open_and_arm();
	for (index = 0U; index <= DRV_USB_SERIAL_ERRORS_MAX; index++) {
		test_end_oldest(fake_interrupt_in(), DRV_USB_URB_TIMEOUT, NULL, 0U);
		(void)test_service();
	}
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 0U);
	CHECK(fake_log_find("interrupt pipe stopped") == 1U);
	test_end();
}

/* A stall: every transfer stopped, then the halt cleared on the one endpoint, then the transfers again. */
static void
test_stall(void)
{
	uint8_t data[10];
	static uint8_t out[16];
	const struct fake_control_record *record;
	unsigned clear_index;
	unsigned last_cancel;
	unsigned index;
	unsigned submits_after;
	struct drv_usb_urb *first;
	struct drv_usb_urb *second;

	/* One IN transfer completes with data, the next stalls; the interrupt and the OUT transfers are on the bus. */
	test_begin();
	test_open_and_arm();
	test_pattern(out, 0U, 10U);
	fake_tty_output_put(out, 10U);
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	test_pattern(data, 20U, 5U);
	first = fake_urb_pending(fake_bulk_in(), 0U);
	second = fake_urb_pending(fake_bulk_in(), 1U);
	(void)fake_urb_complete(first, DRV_USB_URB_COMPLETE, data, 5U);
	(void)fake_urb_complete(second, DRV_USB_URB_STALL, NULL, 0U);
	CHECK(fake_endpoint_halted(fake_bulk_in()));
	fake_event_clear();
	(void)test_service();

	/* What came before the stall reached the terminal. */
	CHECK(fake_tty_received_count() == 5U);
	CHECK(memcmp(fake_tty_received(), data, 5U) == 0);

	/* The interrupt and OUT transfers were cancelled and retired, and only then the halt was cleared, on the IN endpoint alone. */
	CHECK(fake_event_total(FAKE_EVENT_URB_CANCEL) == 2U);
	CHECK(fake_clear_halt_calls() == 1U);
	CHECK(!fake_endpoint_halted(fake_bulk_in()));
	last_cancel = 0U;
	for (index = 0U; index < fake_event_count(); index++) {
		if (fake_event_at(index).type == FAKE_EVENT_URB_CANCEL)
			last_cancel = index;
	}
	clear_index = fake_event_find(FAKE_EVENT_CLEAR_HALT, 0U);
	CHECK(clear_index < FAKE_EVENT_MAX);
	CHECK(clear_index > last_cancel);
	CHECK(fake_event_at(clear_index).value == 0x81U);
	record = fake_control_at(0U);
	CHECK(record != NULL);
	if (record != NULL) {
		CHECK(record->request_type == DRV_USB_RECIP_ENDPOINT);
		CHECK(record->request == 1U);
		CHECK(record->index == 0x81U);
	}

	/* The transfers are on the bus again, in the same round; the bytes of the cancelled OUT transfer were lost. */
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	submits_after = fake_event_find(FAKE_EVENT_URB_SUBMIT, clear_index);
	CHECK(submits_after < FAKE_EVENT_MAX);

	/* Nothing is left to recover. */
	CHECK(test_service() == 0);
	CHECK(fake_clear_halt_calls() == 1U);
	test_end();

	/* A stall of the interrupt endpoint clears that endpoint's halt only. */
	test_begin();
	test_open_and_arm();
	test_end_oldest(fake_interrupt_in(), DRV_USB_URB_STALL, NULL, 0U);
	(void)test_service();
	CHECK(fake_clear_halt_calls() == 1U);
	CHECK(fake_event_at(fake_event_find(FAKE_EVENT_CLEAR_HALT, 0U)).value == 0x83U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();

	/* A halt the driver did not see: the submission is refused with EPIPE and brings the same recovery. */
	test_begin();
	test_open_and_arm();
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	fake_endpoint_halt(fake_bulk_in());
	CHECK(test_service() == 1);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(test_service() == 0);
	CHECK(fake_clear_halt_calls() == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	test_end();
}

/* A recovery that cannot finish is tried again, and given up at the limit. */
static void
test_stall_retry(void)
{
	uint8_t out[8];
	struct drv_usb_urb *out_urb;
	unsigned rounds;
	int again;

	/* A transfer that does not retire stops the recovery; the next round, once it retires, finishes it. */
	test_begin();
	test_open_and_arm();
	memset(out, 3, sizeof(out));
	fake_tty_output_put(out, 8U);
	(void)test_service();
	out_urb = fake_urb_pending(fake_bulk_out(), 0U);
	CHECK(out_urb != NULL);
	fake_urb_keep(out_urb, 1);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_STALL, NULL, 0U);
	again = test_service();
	CHECK(again == 1);
	CHECK(fake_clear_halt_calls() == 0U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
	fake_urb_keep(out_urb, 0);
	again = test_service();
	CHECK(again == 0);
	CHECK(fake_clear_halt_calls() == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	test_end();

	/* A halt that cannot be cleared is tried at every round, and the pipe is given up with one line of log; then the rounds stop. */
	test_begin();
	test_open_and_arm();
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_STALL, NULL, 0U);
	fake_clear_halt_error(EBUSY);
	rounds = 0U;
	do {
		again = test_service();
		rounds++;
	} while (again != 0 && rounds < 30U);
	CHECK(again == 0);

	/* The stall counted once, and every failed clear counted: 1 + 8 failures pass the limit of 8. */
	CHECK(fake_clear_halt_calls() == DRV_USB_SERIAL_ERRORS_MAX);
	CHECK(rounds == DRV_USB_SERIAL_ERRORS_MAX);
	CHECK(fake_log_count() == 1U);
	CHECK(fake_log_find("clear halt") == 1U);

	/* The other pipes run again; the IN pipe is given up, so it is not resubmitted. */
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 1U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
	CHECK(test_service() == 0);
	CHECK(fake_clear_halt_calls() == DRV_USB_SERIAL_ERRORS_MAX);
	test_end();
}

/* A transfer that cannot be submitted. */
static void
test_submit_failures(void)
{
	static uint8_t out[400];
	unsigned count;
	unsigned submits;
	struct drv_usb_urb *urb;

	/* The device is gone: the pipe is given up and never submitted again. */
	test_begin();
	test_open_and_arm();
	fake_submit_error(fake_bulk_in(), ENODEV);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	(void)test_service();
	submits = fake_submit_count(fake_bulk_in());
	(void)test_service();
	(void)test_service();
	CHECK(fake_submit_count(fake_bulk_in()) == submits);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	test_end();

	/* A transfer ended with DISCONNECTED gives the pipe up the same way. */
	test_begin();
	test_open_and_arm();
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_DISCONNECTED, NULL, 0U);
	submits = fake_submit_count(fake_bulk_in());
	(void)test_service();
	(void)test_service();
	CHECK(fake_submit_count(fake_bulk_in()) == submits);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	test_end();

	/* No memory: the round does not ask for another at once, and the next wakeup submits. */
	test_begin();
	test_open_and_arm();
	fake_submit_error(fake_bulk_in(), ENOMEM);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, NULL, 0U);
	submits = fake_submit_count(fake_bulk_in());
	CHECK(test_service() == 0);
	CHECK(fake_submit_count(fake_bulk_in()) == submits + 1U);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 1U);
	fake_submit_error(fake_bulk_in(), 0);
	CHECK(test_service() == 0);
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 2U);
	test_end();

	/* No memory for an OUT transfer: the bytes are kept and sent at the next round. */
	test_begin();
	test_open_and_arm();
	test_pattern(out, 4U, 100U);
	fake_tty_output_put(out, 100U);
	fake_submit_error(fake_bulk_out(), ENOMEM);
	CHECK(test_service() == 0);
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	CHECK(fake_tty_output_left() == 0U);
	fake_submit_error(fake_bulk_out(), 0);
	CHECK(test_service() == 0);
	urb = fake_urb_pending(fake_bulk_out(), 0U);
	CHECK(urb != NULL);
	if (urb != NULL) {
		CHECK(fake_urb_length(urb) == 100U);
		CHECK(memcmp(fake_urb_bytes(urb), out, 100U) == 0);
	}
	test_end();

	/* An OUT pipe that is given up: the output is taken and dropped, and the writers are not left waiting. */
	test_begin();
	test_open_and_arm();
	fake_tty_output_put(out, 100U);
	fake_submit_error(fake_bulk_out(), ENODEV);
	(void)test_service();
	CHECK(fake_tty_output_left() == 0U);
	count = fake_tty_output_takes();
	fake_tty_output_put(out, 200U);
	fake_tty_ops()->send_control(fake_tty_port(), 0x13U);
	(void)test_service();
	CHECK(fake_tty_output_left() == 0U);
	CHECK(fake_tty_output_takes() > count);
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 0U);
	count = fake_tty_output_takes();
	(void)test_service();
	CHECK(fake_tty_output_takes() > count);
	test_end();
}

/* The close. */
static void
test_close(void)
{
	static uint8_t out[8];
	uint8_t data[512];
	unsigned wakeups;

	test_begin();
	fake_tty_room_silent(0U);
	test_open_and_arm();
	fake_tty_output_put(out, 8U);
	(void)test_service();
	test_pattern(data, 0U, 100U);
	test_end_oldest(fake_bulk_in(), DRV_USB_URB_COMPLETE, data, 100U);
	(void)test_service();
	fake_event_clear();
	wakeups = fake_worker()->wakeups;
	fake_tty_ops()->close(fake_tty_port());

	/* The IN and interrupt transfers are cancelled and retired; the chip is quieted; the OUT transfer is left. */
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 0U);
	CHECK(fake_urb_pending_count(fake_bulk_out()) == 1U);
	CHECK(fake_event_total(FAKE_EVENT_URB_CANCEL) == 2U);
	CHECK(fake_event_total(FAKE_EVENT_URB_DRAIN) >= 2U);
	CHECK(chip.close_calls == 1U);
	CHECK(fake_worker()->wakeups > wakeups);

	/* The cancelled transfers' ends do not bring them back. */
	(void)test_service();
	(void)test_service();
	CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
	CHECK(fake_urb_pending_count(fake_interrupt_in()) == 0U);
	CHECK(fake_submit_count(fake_bulk_in()) == 2U);

	/* The bytes held when it closed are gone: opening with room gives nothing from before. */
	fake_tty_room_silent(4096U);
	CHECK(test_open() == 0);
	(void)test_service();
	CHECK(fake_tty_received_count() == 0U);
	test_end();
}

/* The detach and its order. */
static void
test_detach(void)
{
	static uint8_t out[8];
	unsigned withdraw;
	unsigned cancel;
	unsigned exit_wait;
	unsigned wait;
	unsigned release;
	unsigned free_urb;
	unsigned submits;
	struct drv_usb_urb *urb;

	/* A transfer ended by the device's removal gives the pipe up; the others are cancelled by the detach. */
	test_begin();
	test_open_and_arm();
	fake_tty_output_put(out, 8U);
	(void)test_service();
	urb = fake_urb_pending(fake_bulk_in(), 0U);
	(void)fake_urb_complete(urb, DRV_USB_URB_DISCONNECTED, NULL, 0U);
	submits = fake_submit_count(fake_bulk_in());
	(void)test_service();
	CHECK(fake_submit_count(fake_bulk_in()) == submits);
	fake_event_clear();
	CHECK(drv_usb_serial_detach(test_port) == 0);

	/* The order: the terminal withdrawn, the transfers cancelled and retired, the worker joined, the node released, the memory freed. */
	withdraw = fake_event_find(FAKE_EVENT_TTY_WITHDRAW, 0U);
	cancel = fake_event_find(FAKE_EVENT_URB_CANCEL, 0U);
	exit_wait = fake_event_find(FAKE_EVENT_THREAD_WAIT_EXIT, 0U);
	wait = fake_event_find(FAKE_EVENT_THREAD_WAIT, 0U);
	release = fake_event_find(FAKE_EVENT_TTY_RELEASE, 0U);
	free_urb = fake_event_find(FAKE_EVENT_URB_FREE, 0U);
	CHECK(withdraw < FAKE_EVENT_MAX);
	CHECK(withdraw < cancel);
	CHECK(cancel < exit_wait);
	CHECK(exit_wait < wait);
	CHECK(wait < release);
	CHECK(release < free_urb);
	CHECK(fake_event_total(FAKE_EVENT_URB_CANCEL) == 3U);
	CHECK(fake_event_total(FAKE_EVENT_URB_FREE) == 4U);
	CHECK(fake_tty_withdraws() == 1U);
	CHECK(fake_tty_releases() == 1U);

	/* The chip is not closed: the device may be gone. */
	CHECK(chip.close_calls == 0U);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);
	CHECK(fake_threads_outstanding() == 0U);

	/* A port that was never opened is detached just the same. */
	test_begin();
	test_end();
	CHECK(fake_tty_withdraws() == 1U);

	/* The bytes dropped for want of room and the OUT transfers that failed are logged once at the detach. */
	test_begin();
	{
		static uint8_t big[5000];

		test_pattern(big, 0U, 5000U);
		fake_tty_room_silent(0U);
		drv_usb_serial_input(test_port, big, 5000U, TTY_LINE_ERROR_NONE);
		test_end();
		CHECK(fake_log_find("904 received bytes") == 1U);
	}
}

/* The detach of a port with a transfer that will not retire. */
static void
test_detach_busy(void)
{
	struct drv_usb_urb *urb;
	int error;

	test_begin();
	test_open_and_arm();
	urb = fake_urb_pending(fake_bulk_in(), 1U);
	CHECK(urb != NULL);
	fake_urb_keep(urb, 1);

	/* The detach reports EBUSY and keeps the port, withdrawn. */
	error = drv_usb_serial_detach(test_port);
	CHECK(error == EBUSY);
	CHECK(fake_tty_withdraws() == 1U);
	CHECK(fake_tty_releases() == 0U);
	CHECK(fake_thread_waits() == 0U);
	CHECK(fake_memory_outstanding() != 0U);
	CHECK(fake_urbs_outstanding() != 0U);

	/* The worker does nothing once the detach has begun. */
	CHECK(test_service() == 0);

	/* The core calls again after the transfer has retired: the port goes, and the terminal is not withdrawn twice. */
	fake_urb_keep(urb, 0);
	error = drv_usb_serial_detach(test_port);
	CHECK(error == 0);
	CHECK(fake_tty_withdraws() == 1U);
	CHECK(fake_tty_releases() == 1U);
	CHECK(fake_thread_waits() == 1U);
	CHECK(fake_memory_outstanding() == 0U);
	CHECK(fake_urbs_outstanding() == 0U);
	CHECK(fake_threads_outstanding() == 0U);
}

/* The model of the random run. */
#define TEST_RANDOM_EVENTS	10000U
#define TEST_RANDOM_STREAM	(1U << 22)

/* The bytes the device sent, the bytes the terminal was offered and took, and the bytes put out. */
static uint8_t test_stream_sent[TEST_RANDOM_STREAM];
static uint8_t test_stream_output[TEST_RANDOM_STREAM];
static uint8_t test_stream_wire[TEST_RANDOM_STREAM];

/* Runs the random mixture of device, terminal and open and close events. */
static void
test_random_run(void)
{
	struct drv_usb_urb *urb;
	size_t sent_total;
	size_t serviced_total;
	size_t pending_total;
	size_t output_total;
	size_t wire_total;
	size_t length;
	size_t count;
	unsigned event;
	unsigned choice;
	unsigned index;
	unsigned opened;
	uint32_t base;
	int again;

	test_begin();
	opened = 0U;
	sent_total = 0U;
	serviced_total = 0U;
	pending_total = 0U;
	output_total = 0U;
	wire_total = 0U;
	fake_tty_room_silent(0U);

	for (event = 0U; event < TEST_RANDOM_EVENTS; event++) {
		choice = test_random() % 12U;
		switch (choice) {
		case 0:
		case 1:
		case 2:
			/* A transfer of the device ends with some bytes. */
			if (!opened)
				break;
			urb = fake_urb_pending(fake_bulk_in(), 0U);
			if (urb == NULL)
				break;
			length = test_random() % 513U;
			base = test_random();
			test_pattern(test_stream_sent + sent_total, base, length);
			(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, test_stream_sent + sent_total, length);
			sent_total += length;
			pending_total += length;
			break;
		case 3:
		case 4:
			/* The worker runs: every transfer that ended is taken. */
			if (!opened)
				break;
			(void)test_service();
			serviced_total += pending_total;
			pending_total = 0U;
			CHECK(fake_tty_received_count() <= serviced_total);
			break;
		case 5:
		case 6:
			/* The terminal's room changes. */
			if (!opened)
				break;
			fake_tty_room((size_t)(test_random() % 3000U));
			break;
		case 7:
			/* The terminal writes. */
			if (!opened)
				break;
			count = test_random() % 300U;
			base = test_random();
			test_pattern(test_stream_output + output_total, base, count);
			fake_tty_output_put(test_stream_output + output_total, count);
			output_total += count;
			fake_tty_ops()->output_ready(fake_tty_port());
			break;
		case 8:
			/* A transfer to the device ends. */
			if (!opened)
				break;
			urb = fake_urb_pending(fake_bulk_out(), 0U);
			if (urb == NULL)
				break;
			length = fake_urb_length(urb);
			memcpy(test_stream_wire + wire_total, fake_urb_bytes(urb), length);
			wire_total += length;
			(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, NULL, length);
			break;
		case 9:
			/* The terminal closes and opens again, after everything was handed over. */
			if (!opened)
				break;
			fake_tty_room_silent((size_t)1 << 30);
			index = 0U;
			do {
				again = test_service();
				serviced_total += pending_total;
				pending_total = 0U;
				index++;
			} while (again != 0 && index < 100U);
			CHECK(again == 0);
			CHECK(fake_tty_received_count() == sent_total);
			fake_tty_ops()->close(fake_tty_port());
			CHECK(fake_urb_pending_count(fake_bulk_in()) == 0U);
			opened = 0U;
			break;
		default:
			/* Opens the terminal. */
			if (opened)
				break;
			fake_tty_room_silent((size_t)test_random() % 2000U);
			CHECK(test_open() == 0);
			(void)test_service();
			opened = 1U;
			break;
		}
	}

	/* Everything the device sent reaches the terminal, in order, once the terminal has room. */
	if (!opened) {
		CHECK(test_open() == 0);
		(void)test_service();
		opened = 1U;
	}
	fake_tty_room_silent((size_t)1 << 30);
	index = 0U;
	do {
		again = test_service();
		index++;
	} while (again != 0 && index < 100U);
	CHECK(again == 0);
	CHECK(fake_tty_received_count() == sent_total);
	CHECK(memcmp(fake_tty_received(), test_stream_sent, sent_total) == 0);

	/* Everything the terminal wrote reaches the wire once the transfers have ended, in order. */
	for (index = 0U; index < 100000U; index++) {
		(void)test_service();
		urb = fake_urb_pending(fake_bulk_out(), 0U);
		if (urb == NULL)
			break;
		length = fake_urb_length(urb);
		memcpy(test_stream_wire + wire_total, fake_urb_bytes(urb), length);
		wire_total += length;
		(void)fake_urb_complete(urb, DRV_USB_URB_COMPLETE, NULL, length);
	}
	CHECK(wire_total == output_total);
	CHECK(fake_tty_output_left() == 0U);
	CHECK(memcmp(test_stream_wire, test_stream_output, output_total) == 0);

	/* The sizes of the transfers never passed the limit, and the log is empty. */
	CHECK(fake_log_count() == 0U);
	CHECK(fake_locks_held() == 0U);
	test_end();
}

/* Runs every case and reports. */
int
main(void)
{
	test_attach();
	test_open_case();
	test_receive();
	test_flow();
	test_close_held_back();
	test_early_room();
	test_error_runs();
	test_interrupt();
	test_send();
	test_drain();
	test_sleep();
	test_modem();
	test_failures_in_a_row();
	test_stall();
	test_stall_retry();
	test_submit_failures();
	test_close();
	test_detach();
	test_detach_busy();
	test_random_run();

	if (test_failures != 0U) {
		printf("usb-serial: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	printf("usb-serial: PASS (%u checks)\n", test_checks);
	return 0;
}
