/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the decisions of a serial port's terminal on the host: the output
 * ring, the open, the carrier, the room of the input queue and the length
 * of a break.
 *
 * Every expected value is worked out by hand from the contract of the
 * header, or comes from a plain array queue that the test keeps beside the
 * ring: nothing here is copied from the implementation's output.
 *
 * Build and run from the top of the tree:
 *   sh plan/ws435/tests/run-unit.sh tty-port-logic
 */

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include <uapi/termios.h>

#include "kern/tty/tty-port-logic.h"

/* The number of checks that failed; main reports it at the end. */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

/* The ring the cases use; large, so it lives here and not on the stack. */
static struct tty_port_ring test_ring;

/* The bytes a case puts and the bytes it takes back. */
static uint8_t test_put_bytes[TTY_PORT_OUTPUT_MAX + 16U];
static uint8_t test_take_bytes[TTY_PORT_OUTPUT_MAX + 16U];

/*
 * The state of the random generator.
 *
 * It is a fixed-seed xorshift, so a run is the same every time.
 */
static uint32_t test_random_state = 0x1b873593U;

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

/* Runs the ring by hand-worked cases. */
static void
test_ring_cases(void)
{
	unsigned index;
	unsigned bad;

	/* A new ring is empty with the whole room. */
	tty_port_ring_init(&test_ring);
	CHECK(tty_port_ring_used(&test_ring) == 0);
	CHECK(tty_port_ring_room(&test_ring) == 4096);

	/* An empty ring gives nothing, with or without room to put it. */
	CHECK(tty_port_ring_take(&test_ring, test_take_bytes, 10) == 0);
	CHECK(tty_port_ring_take(&test_ring, NULL, 0) == 0);

	/* Fills it; the next byte is not taken. */
	test_fill(0, 4096);
	CHECK(tty_port_ring_put(&test_ring, test_put_bytes, 4096) == 4096);
	CHECK(tty_port_ring_used(&test_ring) == 4096);
	CHECK(tty_port_ring_room(&test_ring) == 0);
	CHECK(tty_port_ring_put(&test_ring, test_put_bytes, 1) == 0);

	/* Takes ten, oldest first; nothing past them is written. */
	memset(test_take_bytes, 0xee, 16);
	CHECK(tty_port_ring_take(&test_ring, test_take_bytes, 10) == 10);
	bad = 0;
	for (index = 0; index < 10; index++) {
		if (test_take_bytes[index] != (uint8_t)index)
			bad++;
	}
	CHECK(bad == 0);
	CHECK(test_take_bytes[10] == 0xee);
	CHECK(tty_port_ring_used(&test_ring) == 4086);
	CHECK(tty_port_ring_room(&test_ring) == 10);

	/* A capacity of 0 takes nothing. */
	CHECK(tty_port_ring_take(&test_ring, test_take_bytes, 0) == 0);
	CHECK(tty_port_ring_used(&test_ring) == 4086);

	/* Puts 20 with room for 10: the first 10 are taken, which wraps the head. */
	test_fill(100, 20);
	CHECK(tty_port_ring_put(&test_ring, test_put_bytes, 20) == 10);
	CHECK(tty_port_ring_used(&test_ring) == 4096);

	/* Takes everything and checks the order across the wrap: 10 .. 4095 then 100 .. 109. */
	CHECK(tty_port_ring_take(&test_ring, test_take_bytes, 5000) == 4096);
	bad = 0;
	for (index = 0; index < 4086; index++) {
		if (test_take_bytes[index] != (uint8_t)((10U + index) & 0xffU))
			bad++;
	}
	for (index = 0; index < 10; index++) {
		if (test_take_bytes[4086U + index] != (uint8_t)(100U + index))
			bad++;
	}
	CHECK(bad == 0);
	CHECK(tty_port_ring_used(&test_ring) == 0);

	/* A clear empties a ring that holds bytes, and a new put starts clean. */
	CHECK(tty_port_ring_put(&test_ring, (const uint8_t *)"abc", 3) == 3);
	tty_port_ring_clear(&test_ring);
	CHECK(tty_port_ring_used(&test_ring) == 0);
	CHECK(tty_port_ring_room(&test_ring) == 4096);
	CHECK(tty_port_ring_take(&test_ring, test_take_bytes, 10) == 0);
	CHECK(tty_port_ring_put(&test_ring, (const uint8_t *)"z", 1) == 1);
	CHECK(tty_port_ring_take(&test_ring, test_take_bytes, 10) == 1);
	CHECK(test_take_bytes[0] == 'z');

	/* A put of no bytes and no pointer takes nothing. */
	CHECK(tty_port_ring_put(&test_ring, NULL, 0) == 0);
	CHECK(tty_port_ring_used(&test_ring) == 0);
}

/* The reference queue the random run compares against. */
static uint8_t test_reference_byte[TTY_PORT_OUTPUT_MAX];
static unsigned test_reference_used;

/* Runs a long mixed sequence of puts and takes against the reference queue. */
static void
test_ring_random(void)
{
	unsigned step;
	unsigned count;
	unsigned taken;
	unsigned expected;
	unsigned index;
	unsigned mismatches;

	/* Starts both empty. */
	tty_port_ring_init(&test_ring);
	test_reference_used = 0;
	mismatches = 0;

	/* Mixes puts and takes fifty thousand times. */
	for (step = 0; step < 50000U; step++) {
		if ((test_random() & 1U) == 0) {
			/* Puts a random number of bytes, often more than fit. */
			count = test_random() % 1500U;
			for (index = 0; index < count; index++)
				test_put_bytes[index] = (uint8_t)(test_random() & 0xffU);
			taken = tty_port_ring_put(&test_ring, test_put_bytes, count);

			expected = TTY_PORT_OUTPUT_MAX - test_reference_used;
			if (expected > count)
				expected = count;
			if (taken != expected)
				mismatches++;
			for (index = 0; index < expected; index++)
				test_reference_byte[test_reference_used + index] = test_put_bytes[index];
			test_reference_used += expected;
		} else {
			/* Takes a random capacity and compares with the oldest bytes of the reference. */
			count = test_random() % 1200U;
			taken = tty_port_ring_take(&test_ring, test_take_bytes, count);

			expected = count;
			if (expected > test_reference_used)
				expected = test_reference_used;
			if (taken != expected)
				mismatches++;
			for (index = 0; index < expected && index < taken; index++) {
				if (test_take_bytes[index] != test_reference_byte[index])
					mismatches++;
			}
			for (index = expected; index < test_reference_used; index++)
				test_reference_byte[index - expected] = test_reference_byte[index];
			test_reference_used -= expected;
		}

		/* The held count agrees after every step. */
		if (tty_port_ring_used(&test_ring) != test_reference_used)
			mismatches++;
		if (tty_port_ring_room(&test_ring) != TTY_PORT_OUTPUT_MAX - test_reference_used)
			mismatches++;
	}

	CHECK(mismatches == 0);
}

/* Runs the open decision over the cases of the contract. */
static void
test_open(void)
{
	/* A port that is not live refuses, whatever the rest says. */
	CHECK(tty_port_open_decide(0, CLOCAL, TTY_MODEM_DCD, 0) == TTY_PORT_OPEN_REFUSE);
	CHECK(tty_port_open_decide(0, 0, 0, 1) == TTY_PORT_OPEN_REFUSE);

	/* CLOCAL, a raised carrier, or an open that must not sleep goes on. */
	CHECK(tty_port_open_decide(1, CLOCAL, 0, 0) == TTY_PORT_OPEN_NOW);
	CHECK(tty_port_open_decide(1, 0, TTY_MODEM_DCD, 0) == TTY_PORT_OPEN_NOW);
	CHECK(tty_port_open_decide(1, 0, 0, 1) == TTY_PORT_OPEN_NOW);

	/* Nothing of the three waits for the carrier. */
	CHECK(tty_port_open_decide(1, 0, 0, 0) == TTY_PORT_OPEN_WAIT);

	/* Only the carrier counts among the lines. */
	CHECK(tty_port_open_decide(1, 0, TTY_MODEM_CTS | TTY_MODEM_DSR, 0) == TTY_PORT_OPEN_WAIT);
	CHECK(tty_port_open_decide(1, 0, TTY_MODEM_RI, 0) == TTY_PORT_OPEN_WAIT);

	/* Only CLOCAL counts among the control modes. */
	CHECK(tty_port_open_decide(1, CS8 | CREAD | HUPCL, 0, 0) == TTY_PORT_OPEN_WAIT);
	CHECK(tty_port_open_decide(1, CS8 | CLOCAL, 0, 0) == TTY_PORT_OPEN_NOW);

	/* A nonzero flag of any value counts as set. */
	CHECK(tty_port_open_decide(5, 0, 0, -1) == TTY_PORT_OPEN_NOW);
}

/* Runs the carrier decision over the cases of the contract. */
static void
test_carrier(void)
{
	/* A rise. */
	CHECK(tty_port_carrier_change(0, TTY_MODEM_DCD, 0) == TTY_PORT_CARRIER_RAISED);
	CHECK(tty_port_carrier_change(0, TTY_MODEM_DCD, CLOCAL) == TTY_PORT_CARRIER_RAISED);
	CHECK(tty_port_carrier_change(TTY_MODEM_CTS, TTY_MODEM_CTS | TTY_MODEM_DCD, 0) == TTY_PORT_CARRIER_RAISED);

	/* A fall hangs up unless CLOCAL is set. */
	CHECK(tty_port_carrier_change(TTY_MODEM_DCD, 0, 0) == TTY_PORT_CARRIER_HANGUP);
	CHECK(tty_port_carrier_change(TTY_MODEM_DCD, 0, CLOCAL) == TTY_PORT_CARRIER_NONE);
	CHECK(tty_port_carrier_change(TTY_MODEM_DCD | TTY_MODEM_CTS, TTY_MODEM_CTS, 0) == TTY_PORT_CARRIER_HANGUP);

	/* No change of the carrier does nothing. */
	CHECK(tty_port_carrier_change(TTY_MODEM_DCD, TTY_MODEM_DCD | TTY_MODEM_CTS, 0) == TTY_PORT_CARRIER_NONE);
	CHECK(tty_port_carrier_change(TTY_MODEM_DCD, TTY_MODEM_DCD, 0) == TTY_PORT_CARRIER_NONE);
	CHECK(tty_port_carrier_change(0, 0, 0) == TTY_PORT_CARRIER_NONE);
	CHECK(tty_port_carrier_change(TTY_MODEM_CTS, 0, 0) == TTY_PORT_CARRIER_NONE);
	CHECK(tty_port_carrier_change(0, TTY_MODEM_CTS | TTY_MODEM_DSR | TTY_MODEM_RI, 0) == TTY_PORT_CARRIER_NONE);
}

/* Runs the input decision over the cases of the contract, with a capacity of 4096. */
static void
test_input(void)
{
	/* Without ICANON the byte needs 3 bytes of room. */
	CHECK(tty_port_input_admit(0, 0, 4096, 0) == TTY_PORT_INPUT_TAKE);
	CHECK(tty_port_input_admit(4093, 0, 4096, 0) == TTY_PORT_INPUT_TAKE);
	CHECK(tty_port_input_admit(4094, 0, 4096, 0) == TTY_PORT_INPUT_WAIT);

	/* With ICANON it needs 4: three for the byte and one for the end of a line. */
	CHECK(tty_port_input_admit(4092, 0, 4096, ICANON) == TTY_PORT_INPUT_TAKE);
	CHECK(tty_port_input_admit(4093, 0, 4096, ICANON) == TTY_PORT_INPUT_DISCARD);

	/* With a line completed a reader will make room, so the byte waits. */
	CHECK(tty_port_input_admit(4093, 1, 4096, ICANON) == TTY_PORT_INPUT_WAIT);

	/* A full queue waits, and one over its capacity waits without overflow. */
	CHECK(tty_port_input_admit(4096, 0, 4096, 0) == TTY_PORT_INPUT_WAIT);
	CHECK(tty_port_input_admit(5000, 0, 4096, 0) == TTY_PORT_INPUT_WAIT);
	CHECK(tty_port_input_admit(UINT_MAX, 0, 4096, 0) == TTY_PORT_INPUT_WAIT);
	CHECK(tty_port_input_admit(UINT_MAX, 0, 4096, ICANON) == TTY_PORT_INPUT_DISCARD);
	CHECK(tty_port_input_admit(UINT_MAX, 1, 4096, ICANON) == TTY_PORT_INPUT_WAIT);

	/* A queue too small to be sure of one byte takes none. */
	CHECK(tty_port_input_admit(0, 0, 2, 0) == TTY_PORT_INPUT_WAIT);
	CHECK(tty_port_input_admit(0, 0, 0, 0) == TTY_PORT_INPUT_WAIT);
	CHECK(tty_port_input_admit(0, 0, 3, 0) == TTY_PORT_INPUT_TAKE);
	CHECK(tty_port_input_admit(0, 0, 3, ICANON) == TTY_PORT_INPUT_DISCARD);
	CHECK(tty_port_input_admit(0, 0, 4, ICANON) == TTY_PORT_INPUT_TAKE);

	/* Only ICANON counts among the local modes. */
	CHECK(tty_port_input_admit(4093, 0, 4096, ECHO | ISIG | IEXTEN) == TTY_PORT_INPUT_TAKE);

	/* A capacity of the largest number does not overflow the sum. */
	CHECK(tty_port_input_admit(UINT_MAX - 1U, 0, UINT_MAX, 0) == TTY_PORT_INPUT_WAIT);
	CHECK(tty_port_input_admit(UINT_MAX - 3U, 0, UINT_MAX, 0) == TTY_PORT_INPUT_TAKE);
}

/* Runs the break length: one unit for 0, one per unit of a duration to 10, then the limit. */
static void
test_break(void)
{
	CHECK(tty_port_break_milliseconds(0) == 250);
	CHECK(tty_port_break_milliseconds(1) == 250);
	CHECK(tty_port_break_milliseconds(2) == 500);
	CHECK(tty_port_break_milliseconds(4) == 1000);
	CHECK(tty_port_break_milliseconds(10) == 2500);
	CHECK(tty_port_break_milliseconds(11) == 2500);
	CHECK(tty_port_break_milliseconds(INT_MAX) == 2500);
	CHECK(tty_port_break_milliseconds(-1) == 0);
	CHECK(tty_port_break_milliseconds(INT_MIN) == 0);
}

/* Runs every case and reports. */
int
main(void)
{
	test_ring_cases();
	test_ring_random();
	test_open();
	test_carrier();
	test_input();
	test_break();

	if (test_failures != 0) {
		printf("tty-port-logic: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	printf("tty-port-logic: PASS (%u checks)\n", test_checks);
	return 0;
}
