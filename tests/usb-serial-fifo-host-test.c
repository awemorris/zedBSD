/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the received-byte FIFO of a USB serial port on the host.
 *
 * Every expected value is worked out by hand from the contract of the
 * header, or comes from a plain array queue that the test keeps beside the
 * FIFO: nothing here is copied from the implementation's output.
 *
 * Build and run from the top of the tree:
 *   sh plan/ws435/tests/run-unit.sh usb-serial-fifo
 */

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include <drivers/usb/usb-serial-fifo.h>

/* The number of checks that failed; main reports it at the end. */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

/* The FIFO the cases use; large, so it lives here and not on the stack. */
static struct drv_usb_serial_fifo test_fifo;

/* The bytes a case puts and the bytes it reads back. */
static uint8_t test_put_bytes[DRV_USB_SERIAL_FIFO_ENTRIES + 16U];
static uint8_t test_peek_bytes[DRV_USB_SERIAL_FIFO_ENTRIES + 16U];

/*
 * The state of the random generator.
 *
 * It is a fixed-seed xorshift, so a run is the same every time.
 */
static uint32_t test_random_state = 0x2545f491U;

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

/* Draws the next number of the fixed sequence. */
static uint32_t
test_random(void)
{
	uint32_t value;

	/* Steps the xorshift32 generator. */
	value = test_random_state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	test_random_state = value;

	return value;
}

/* Fills the put buffer with count bytes that run from first on, wrapping at 256. */
static void
test_fill(
	unsigned first,
	unsigned count)
{
	unsigned index;

	/* Writes the counting pattern. */
	for (index = 0; index < count; index++)
		test_put_bytes[index] = (uint8_t)((first + index) & 0xffU);
}

/* Runs the basic put, peek and drop with two errors. */
static void
test_basic(void)
{
	enum tty_line_error error;
	unsigned length;

	/* A new FIFO is empty. */
	drv_usb_serial_fifo_init(&test_fifo);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);
	CHECK(drv_usb_serial_fifo_room(&test_fifo) == 4096);

	/* Puts three bytes without an error and two with a parity error. */
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"abc", 3, TTY_LINE_ERROR_NONE) == 3);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 3);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"de", 2, TTY_LINE_ERROR_PARITY) == 2);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 5);
	CHECK(drv_usb_serial_fifo_room(&test_fifo) == 4091);

	/* The first peek stops at the change of the error. */
	memset(test_peek_bytes, 0x5a, 16);
	error = TTY_LINE_ERROR_OVERRUN;
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 3);
	CHECK(memcmp(test_peek_bytes, "abc", 3) == 0);
	CHECK(test_peek_bytes[3] == 0x5a);
	CHECK(error == TTY_LINE_ERROR_NONE);

	/* A peek removes nothing. */
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 5);

	/* Dropping the run shows the next one. */
	drv_usb_serial_fifo_drop(&test_fifo, 3);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 2);
	error = TTY_LINE_ERROR_NONE;
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 2);
	CHECK(memcmp(test_peek_bytes, "de", 2) == 0);
	CHECK(error == TTY_LINE_ERROR_PARITY);

	/* Dropping the rest leaves it empty. */
	drv_usb_serial_fifo_drop(&test_fifo, 2);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);
	CHECK(drv_usb_serial_fifo_room(&test_fifo) == 4096);
}

/* Runs the cases where a peek is cut by the capacity or finds nothing. */
static void
test_capacity(void)
{
	enum tty_line_error error;
	unsigned length;

	/* Ten bytes of one run, read with a capacity of 4. */
	drv_usb_serial_fifo_init(&test_fifo);
	test_fill(1, 10);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 10, TTY_LINE_ERROR_NONE) == 10);
	memset(test_peek_bytes, 0, 16);
	error = TTY_LINE_ERROR_FRAMING;
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 4, &error);
	CHECK(length == 4);
	CHECK(test_peek_bytes[0] == 1 && test_peek_bytes[3] == 4 && test_peek_bytes[4] == 0);
	CHECK(error == TTY_LINE_ERROR_NONE);

	/* A capacity of 0 gives nothing, and no error, and takes no byte of the buffer. */
	error = TTY_LINE_ERROR_BREAK;
	length = drv_usb_serial_fifo_peek(&test_fifo, NULL, 0, &error);
	CHECK(length == 0);
	CHECK(error == TTY_LINE_ERROR_NONE);

	/* An empty FIFO gives nothing, and no error. */
	drv_usb_serial_fifo_clear(&test_fifo);
	error = TTY_LINE_ERROR_BREAK;
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 0);
	CHECK(error == TTY_LINE_ERROR_NONE);
}

/* Runs the full FIFO. */
static void
test_full(void)
{
	enum tty_line_error error;

	/* Fills it. */
	drv_usb_serial_fifo_init(&test_fifo);
	test_fill(0, 4096);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 4096, TTY_LINE_ERROR_NONE) == 4096);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 4096);
	CHECK(drv_usb_serial_fifo_room(&test_fifo) == 0);

	/* A full FIFO takes nothing more. */
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 1, TTY_LINE_ERROR_NONE) == 0);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 4096);

	/* With 4095 held, three bytes give one taken: the first of them. */
	drv_usb_serial_fifo_drop(&test_fifo, 4096);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 4095, TTY_LINE_ERROR_NONE) == 4095);
	test_put_bytes[0] = 0xa1;
	test_put_bytes[1] = 0xa2;
	test_put_bytes[2] = 0xa3;
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 3, TTY_LINE_ERROR_NONE) == 1);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 4096);

	/* The one that was taken is the last entry. */
	drv_usb_serial_fifo_drop(&test_fifo, 4095);
	error = TTY_LINE_ERROR_NONE;
	CHECK(drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error) == 1);
	CHECK(test_peek_bytes[0] == 0xa1);
}

/* Runs a queue that wraps past the end of the entries. */
static void
test_wrap(void)
{
	enum tty_line_error error;
	unsigned length;
	unsigned index;
	unsigned bad;

	/* Moves the tail to 4000 with 4000 bytes put and dropped, then puts 200 across the end. */
	drv_usb_serial_fifo_init(&test_fifo);
	test_fill(0, 4000);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 4000, TTY_LINE_ERROR_NONE) == 4000);
	drv_usb_serial_fifo_drop(&test_fifo, 4000);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);
	test_fill(7, 200);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 200, TTY_LINE_ERROR_NONE) == 200);

	/* The run goes on across the wrap, in order. */
	error = TTY_LINE_ERROR_PARITY;
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 4096, &error);
	CHECK(length == 200);
	CHECK(error == TTY_LINE_ERROR_NONE);
	bad = 0;
	for (index = 0; index < 200; index++) {
		if (test_peek_bytes[index] != (uint8_t)((7U + index) & 0xffU))
			bad++;
	}
	CHECK(bad == 0);

	/* Dropping across the wrap leaves the right bytes: drops 150 and reads the last 50. */
	drv_usb_serial_fifo_drop(&test_fifo, 150);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 4096, &error);
	CHECK(length == 50);
	CHECK(test_peek_bytes[0] == (uint8_t)((7U + 150U) & 0xffU));
	CHECK(test_peek_bytes[49] == (uint8_t)((7U + 199U) & 0xffU));
}

/* Runs the odd arguments. */
static void
test_odd(void)
{
	enum tty_line_error error;
	unsigned length;

	/* An error outside the enum is kept as no error. */
	drv_usb_serial_fifo_init(&test_fifo);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"xy", 2, (enum tty_line_error)99) == 2);
	error = TTY_LINE_ERROR_OVERRUN;
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 2);
	CHECK(error == TTY_LINE_ERROR_NONE);
	CHECK(memcmp(test_peek_bytes, "xy", 2) == 0);

	/* A drop of more than is held empties the FIFO without a wrong state. */
	drv_usb_serial_fifo_drop(&test_fifo, 100);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);
	CHECK(drv_usb_serial_fifo_room(&test_fifo) == 4096);
	drv_usb_serial_fifo_drop(&test_fifo, UINT_MAX);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);

	/* A put of no bytes and no pointer takes nothing. */
	CHECK(drv_usb_serial_fifo_put(&test_fifo, NULL, 0, TTY_LINE_ERROR_NONE) == 0);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);

	/* A clear empties a FIFO that holds bytes, and a new put starts clean. */
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"abc", 3, TTY_LINE_ERROR_BREAK) == 3);
	drv_usb_serial_fifo_clear(&test_fifo);
	CHECK(drv_usb_serial_fifo_used(&test_fifo) == 0);
	CHECK(drv_usb_serial_fifo_room(&test_fifo) == 4096);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"q", 1, TTY_LINE_ERROR_NONE) == 1);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 1);
	CHECK(test_peek_bytes[0] == 'q');
	CHECK(error == TTY_LINE_ERROR_NONE);

	/* Every error of the enum is kept as it is, one at a time. */
	drv_usb_serial_fifo_clear(&test_fifo);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"1", 1, TTY_LINE_ERROR_PARITY) == 1);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"2", 1, TTY_LINE_ERROR_FRAMING) == 1);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"3", 1, TTY_LINE_ERROR_BREAK) == 1);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, (const uint8_t *)"4", 1, TTY_LINE_ERROR_OVERRUN) == 1);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 1 && error == TTY_LINE_ERROR_PARITY && test_peek_bytes[0] == '1');
	drv_usb_serial_fifo_drop(&test_fifo, 1);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 1 && error == TTY_LINE_ERROR_FRAMING && test_peek_bytes[0] == '2');
	drv_usb_serial_fifo_drop(&test_fifo, 1);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 1 && error == TTY_LINE_ERROR_BREAK && test_peek_bytes[0] == '3');
	drv_usb_serial_fifo_drop(&test_fifo, 1);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 1 && error == TTY_LINE_ERROR_OVERRUN && test_peek_bytes[0] == '4');

	/* Bytes of value 0 and 255 stay whole beside an error. */
	drv_usb_serial_fifo_clear(&test_fifo);
	test_put_bytes[0] = 0x00;
	test_put_bytes[1] = 0xff;
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 2, TTY_LINE_ERROR_OVERRUN) == 2);
	length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, 16, &error);
	CHECK(length == 2 && error == TTY_LINE_ERROR_OVERRUN);
	CHECK(test_peek_bytes[0] == 0x00 && test_peek_bytes[1] == 0xff);
}

/*
 * Runs the transfer decision.
 *
 * The room is made by putting bytes into a FIFO that was emptied, so each
 * case says how many bytes are held.
 */
static void
test_may_arm(void)
{
	/* An empty FIFO with none armed takes a transfer of 512. */
	drv_usb_serial_fifo_init(&test_fifo);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, 512) == 1);

	/* Seven armed: the eighth makes 8 * 512 = 4096, which fits exactly. */
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 7, 512) == 1);

	/* Eight armed: the ninth would make 4608. */
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 8, 512) == 0);

	/* One byte held leaves 4095, which does not hold 8 * 512. */
	test_fill(0, 1);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 1, TTY_LINE_ERROR_NONE) == 1);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 7, 512) == 0);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 6, 512) == 1);

	/* A count that would overflow when one is added is refused. */
	drv_usb_serial_fifo_clear(&test_fifo);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, UINT_MAX, 512) == 0);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, UINT_MAX - 1U, 512) == 0);

	/* A product that would wrap round in 32 bits is refused. */
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0x1000000U, 256) == 0);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 1, UINT_MAX) == 0);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, UINT_MAX) == 0);

	/* A transfer of no bytes always fits, whatever is armed or held. */
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, 0) == 1);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, UINT_MAX, 0) == 1);
	test_fill(0, 4096);
	CHECK(drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, 4096, TTY_LINE_ERROR_NONE) == 4096);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, 0) == 1);

	/* A full FIFO takes no transfer of any size. */
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, 1) == 0);

	/* A transfer of the whole room fits when none is armed, and one of one byte more does not. */
	drv_usb_serial_fifo_clear(&test_fifo);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, 4096) == 1);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 0, 4097) == 0);
	CHECK(drv_usb_serial_fifo_may_arm(&test_fifo, 1, 4096) == 0);
}

/* The reference queue the random run compares against: one entry is a byte and an error. */
static uint8_t test_reference_byte[DRV_USB_SERIAL_FIFO_ENTRIES];
static unsigned test_reference_error[DRV_USB_SERIAL_FIFO_ENTRIES];
static unsigned test_reference_used;

/* Runs a long mixed sequence of puts, peeks and drops against the reference queue. */
static void
test_random_run(void)
{
	unsigned step;
	unsigned action;
	unsigned count;
	unsigned taken;
	unsigned expected;
	unsigned index;
	unsigned error_pick;
	unsigned expected_error;
	unsigned mismatches;
	unsigned length;
	enum tty_line_error error;

	/* Starts both empty. */
	drv_usb_serial_fifo_init(&test_fifo);
	test_reference_used = 0;
	mismatches = 0;

	/* Mixes the three operations a hundred thousand times. */
	for (step = 0; step < 100000U; step++) {
		action = test_random() % 3U;
		if (action == 0) {
			/* Puts a random number of bytes with a random error, mostly none, often enough to fill the FIFO. */
			count = test_random() % 1500U;
			error_pick = test_random() % 8U;
			if (error_pick > 4U)
				error_pick = 0;
			for (index = 0; index < count; index++)
				test_put_bytes[index] = (uint8_t)(test_random() & 0xffU);
			taken = drv_usb_serial_fifo_put(&test_fifo, test_put_bytes, count, (enum tty_line_error)error_pick);

			expected = DRV_USB_SERIAL_FIFO_ENTRIES - test_reference_used;
			if (expected > count)
				expected = count;
			if (taken != expected)
				mismatches++;
			for (index = 0; index < expected; index++) {
				test_reference_byte[test_reference_used + index] = test_put_bytes[index];
				test_reference_error[test_reference_used + index] = error_pick;
			}
			test_reference_used += expected;
		} else if (action == 1) {
			/* Peeks with a random capacity and compares the run with the reference's. */
			count = test_random() % 900U;
			length = drv_usb_serial_fifo_peek(&test_fifo, test_peek_bytes, count, &error);

			expected = 0;
			expected_error = 0;
			if (test_reference_used != 0 && count != 0) {
				expected_error = test_reference_error[0];
				while (expected < test_reference_used && expected < count &&
				       test_reference_error[expected] == expected_error)
					expected++;
			}
			if (length != expected || (unsigned)error != expected_error)
				mismatches++;
			for (index = 0; index < expected && index < length; index++) {
				if (test_peek_bytes[index] != test_reference_byte[index])
					mismatches++;
			}
		} else {
			/* Drops a random number, sometimes more than is held. */
			count = test_random() % 900U;
			drv_usb_serial_fifo_drop(&test_fifo, count);

			expected = count;
			if (expected > test_reference_used)
				expected = test_reference_used;
			for (index = expected; index < test_reference_used; index++) {
				test_reference_byte[index - expected] = test_reference_byte[index];
				test_reference_error[index - expected] = test_reference_error[index];
			}
			test_reference_used -= expected;
		}

		/* The held count agrees after every step. */
		if (drv_usb_serial_fifo_used(&test_fifo) != test_reference_used)
			mismatches++;
		if (drv_usb_serial_fifo_room(&test_fifo) != DRV_USB_SERIAL_FIFO_ENTRIES - test_reference_used)
			mismatches++;
	}

	CHECK(mismatches == 0);
}

/* Runs every case and reports. */
int
main(void)
{
	test_basic();
	test_capacity();
	test_full();
	test_wrap();
	test_odd();
	test_may_arm();
	test_random_run();

	if (test_failures != 0) {
		printf("usb-serial-fifo: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	printf("usb-serial-fifo: PASS (%u checks)\n", test_checks);
	return 0;
}
