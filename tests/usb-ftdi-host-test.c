/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the pure part of the FTDI driver (usb-ftdi-proto.c) on the host.
 *
 * Every expected value is worked out by hand from the chips' divisor
 * rules (the clock over the speed in eighths, rounded to the nearest, and
 * the table of fraction codes) and from the request fields of the chips:
 * nothing here is copied from the implementation's output.  The random
 * checks decode a request with a decoder written here apart from the
 * implementation and compare the speed it gives with the speed reported.
 *
 * Build and run from the top of the tree (run-unit.sh does this):
 *   cc -std=gnu99 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Isrc -Iinclude \
 *      src/drivers/usb/usb-ftdi-proto.c tests/usb-ftdi-host-test.c \
 *      -o build/tmp/usb-ftdi-host-test
 *   build/tmp/usb-ftdi-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include <drivers/usb/usb-ftdi.h>
#include <kern/tty.h>

/*
 * The allocator of the host C library.
 *
 * <stdlib.h> cannot be included beside the kernel's own types in this
 * build, and the packet checks need blocks of the exact length, so the two
 * calls are declared here.
 */
extern void *malloc(size_t size);
extern void free(void *block);

/*
 * The number of checks that failed.
 *
 * Every check adds to it on failure; main reports it at the end and exits
 * with failure when it is not zero.
 */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

/*
 * The state of the random generator the random checks draw from.
 *
 * Seeded with a fixed number, so a failure repeats.
 */
static uint32_t test_random_state = 0x2545f491U;

static void test_expect(int condition, const char *what);
static uint32_t test_random(void);
static void test_baud(enum drv_ftdi_type type, unsigned channel, uint32_t baud, int expected_error, unsigned expected_value, unsigned expected_index, uint32_t expected_actual, const char *what);
static void test_data(unsigned char_bits, unsigned stop_bits, enum tty_line_parity parity, int break_on, unsigned expected, const char *what);
static void test_data_error(unsigned char_bits, unsigned stop_bits, enum tty_line_parity parity, const char *what);
static void test_byte_errors(uint8_t line, const uint8_t *data, size_t length, const enum tty_line_error *expected, const char *what);
static uint32_t test_decode_speed(enum drv_ftdi_type type, unsigned channel, uint16_t value, uint16_t index, uint32_t baud, int *consistent);
static void test_classify(void);
static void test_type_info(void);
static void test_baud_table(void);
static void test_baud_boundaries(void);
static void test_baud_errors(void);
static void test_data_values(void);
static void test_modem_flow(void);
static void test_packets(void);
static void test_packets_random(void);
static void test_status_and_errors(void);
static void test_excluded(void);
static void test_baud_random(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_classify();
	test_type_info();
	test_baud_table();
	test_baud_boundaries();
	test_baud_errors();
	test_data_values();
	test_modem_flow();
	test_packets();
	test_packets_random();
	test_status_and_errors();
	test_excluded();
	test_baud_random();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("usb-ftdi-host-test: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("usb-ftdi: PASS (%u checks)\n", test_checks);
	return 0;
}

/* Counts a check and names one that did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	test_checks++;

	/* Names a check that failed. */
	if (condition == 0) {
		test_failures++;
		printf("FAILED: %s\n", what);
	}
}

/* Draws the next number of a fixed xorshift sequence. */
static uint32_t
test_random(void)
{
	uint32_t state;

	/* Advances the sequence. */
	state = test_random_state;
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	test_random_state = state;

	/* Succeeded: the next number. */
	return state;
}

/*
 * Asks for the speed and checks the answer: an error, or the value, the
 * index and the speed made.  After an error nothing may have been written.
 */
static void
test_baud(
	enum drv_ftdi_type type,
	unsigned channel,
	uint32_t baud,
	int expected_error,
	unsigned expected_value,
	unsigned expected_index,
	uint32_t expected_actual,
	const char *what)
{
	uint16_t value;
	uint16_t index;
	uint32_t actual;
	int error;

	/* Fills the answers with marks, so an unwanted write shows. */
	value = 0xa5a5U;
	index = 0x5a5aU;
	actual = 0xdeadbeefU;

	/* Asks the chip's code for the speed. */
	error = drv_ftdi_baud_request(type, channel, baud, &value, &index, &actual);

	/* Checks the error, and that an error wrote nothing. */
	test_expect(error == expected_error, what);
	if (expected_error != 0) {
		test_expect(value == 0xa5a5U && index == 0x5a5aU && actual == 0xdeadbeefU, what);
		return;
	}

	/* Checks the request and the speed made. */
	test_expect(value == expected_value, what);
	test_expect(index == expected_index, what);
	test_expect(actual == expected_actual, what);
}

/* Codes a line shape and checks the value. */
static void
test_data(
	unsigned char_bits,
	unsigned stop_bits,
	enum tty_line_parity parity,
	int break_on,
	unsigned expected,
	const char *what)
{
	struct tty_line_settings line;
	uint16_t value;
	int error;

	/* Builds the line. */
	memset(&line, 0, sizeof(line));
	line.char_bits = char_bits;
	line.stop_bits = stop_bits;
	line.parity = parity;
	line.baud = 9600U;
	line.flow = TTY_LINE_FLOW_NONE;

	/* Codes it. */
	value = 0xa5a5U;
	error = drv_ftdi_data_value(&line, break_on, &value);
	test_expect(error == 0, what);
	test_expect(value == expected, what);
}

/* Codes a line shape the chip does not have and checks the refusal. */
static void
test_data_error(
	unsigned char_bits,
	unsigned stop_bits,
	enum tty_line_parity parity,
	const char *what)
{
	struct tty_line_settings line;
	uint16_t value;
	int error;

	/* Builds the line. */
	memset(&line, 0, sizeof(line));
	line.char_bits = char_bits;
	line.stop_bits = stop_bits;
	line.parity = parity;
	line.baud = 9600U;
	line.flow = TTY_LINE_FLOW_NONE;

	/* Codes it, and checks that nothing was written. */
	value = 0xa5a5U;
	error = drv_ftdi_data_value(&line, 0, &value);
	test_expect(error == EINVAL, what);
	test_expect(value == 0xa5a5U, what);
}

/* Checks the error of each byte of a packet against the expected ones. */
static void
test_byte_errors(
	uint8_t line,
	const uint8_t *data,
	size_t length,
	const enum tty_line_error *expected,
	const char *what)
{
	size_t position;
	enum tty_line_error error;

	/* Compares each byte's error. */
	for (position = 0U;
	     position < length;
	     position++) {
		error = drv_ftdi_byte_error(line, position, length, data[position]);
		test_expect(error == expected[position], what);
	}

	/* A byte past the end has no error. */
	error = drv_ftdi_byte_error(line, length, length, 0U);
	test_expect(error == TTY_LINE_ERROR_NONE, what);
}

/*
 * Decodes a request back into the speed it makes, apart from the
 * implementation: it strips the channel from the index, joins the bits
 * of the divisor, reads the fraction code through the inverse of the
 * chip's table, and divides the clock by it.  It also reports whether the
 * request has the clock bit the speed asked for.
 */
static uint32_t
test_decode_speed(
	enum drv_ftdi_type type,
	unsigned channel,
	uint16_t value,
	uint16_t index,
	uint32_t baud,
	int *consistent)
{
	static const unsigned code_to_eighths[8] = { 0, 4, 2, 1, 3, 5, 6, 7 };
	static const unsigned bits_to_eighths_232a[4] = { 0, 4, 2, 1 };
	const struct drv_ftdi_type_info *info;
	uint32_t divisor;
	uint32_t index_bits;
	uint32_t numerator;
	uint32_t integral;
	uint32_t code;
	uint32_t d8;
	int fast_expected;
	int fast_seen;

	/* Strips the channel from the index. */
	index_bits = index;
	*consistent = 1;
	if (channel != 0U) {
		if ((index_bits & 0xffU) != channel)
			*consistent = 0;
		index_bits >>= 8;
	}

	/* Joins the bits of the divisor. */
	divisor = (uint32_t)value | (index_bits << 16);

	/* Reads the clock bit and checks it against the speed asked. */
	info = drv_ftdi_type_info(type);
	fast_expected = 0;
	if (info->high_speed_clock != 0U && baud >= 1200U)
		fast_expected = 1;
	fast_seen = (int)((divisor >> 17) & 1U);
	if (fast_seen != fast_expected)
		*consistent = 0;
	numerator = 24000000U;
	if (fast_seen != 0)
		numerator = 96000000U;
	divisor &= 0x1ffffU;

	/* Divides by what the 232A's three fractions make. */
	if (type == DRV_FTDI_TYPE_232A) {
		if (divisor > 0xffffU)
			*consistent = 0;
		integral = divisor & 0x3fffU;
		code = (divisor >> 14) & 3U;
		if (divisor == 0U)
			integral = 1U;
		d8 = integral * 8U + bits_to_eighths_232a[code];
		return numerator / d8;
	}

	/* Divides by what the full table of fractions makes. */
	if (divisor == 0U) {
		d8 = 8U;
	} else if (divisor == 1U) {
		d8 = 12U;
	} else {
		integral = divisor & 0x3fffU;
		code = (divisor >> 14) & 7U;
		d8 = integral * 8U + code_to_eighths[code];
	}

	/* Succeeded: the speed the request makes. */
	return numerator / d8;
}

/* Checks the telling of the chips from bcdDevice. */
static void
test_classify(void)
{
	static const struct {
		uint16_t release;
		enum drv_ftdi_type type;
	} releases[] = {
		{ 0x0400U, DRV_FTDI_TYPE_232B },
		{ 0x0500U, DRV_FTDI_TYPE_2232C },
		{ 0x0600U, DRV_FTDI_TYPE_232R },
		{ 0x0700U, DRV_FTDI_TYPE_2232H },
		{ 0x0800U, DRV_FTDI_TYPE_4232H },
		{ 0x0900U, DRV_FTDI_TYPE_232H },
		{ 0x1000U, DRV_FTDI_TYPE_X },
		{ 0x2800U, DRV_FTDI_TYPE_2233HP },
		{ 0x2900U, DRV_FTDI_TYPE_4233HP },
		{ 0x3000U, DRV_FTDI_TYPE_2232HP },
		{ 0x3100U, DRV_FTDI_TYPE_4232HP },
		{ 0x3200U, DRV_FTDI_TYPE_233HP },
		{ 0x3300U, DRV_FTDI_TYPE_232HP },
		{ 0x3600U, DRV_FTDI_TYPE_4232HA }
	};
	static const uint16_t refused[] = { 0x0000U, 0x00ffU, 0x01ffU, 0x0201U, 0x0300U, 0x0401U, 0x0a00U, 0x1100U, 0x2700U, 0x3400U, 0x3500U, 0x3700U, 0xffffU };
	enum drv_ftdi_type type;
	unsigned position;
	int error;
	int latency;

	/* Each release is its chip, whatever the serial number string and the latency answer. */
	for (position = 0U;
	     position < sizeof(releases) / sizeof(releases[0]);
	     position++) {
		type = DRV_FTDI_TYPES;
		error = drv_ftdi_classify(releases[position].release, 1U, -1, &type);
		test_expect(error == 0 && type == releases[position].type, "classify each release");

		type = DRV_FTDI_TYPES;
		error = drv_ftdi_classify(releases[position].release, 0U, 1, &type);
		test_expect(error == 0 && type == releases[position].type, "classify each release, no serial number");
	}

	/* 0x200 with a serial number is the 232A, whatever the latency answer. */
	for (latency = -2;
	     latency <= 3;
	     latency++) {
		type = DRV_FTDI_TYPE_X;
		error = drv_ftdi_classify(0x0200U, 1U, latency, &type);
		test_expect(error == 0 && type == DRV_FTDI_TYPE_232A, "classify 0x200 with a serial number");
	}

	/* 0x200 with no serial number waits for the latency answer; anything but 0 and 1 is "not asked". */
	type = DRV_FTDI_TYPE_X;
	error = drv_ftdi_classify(0x0200U, 0U, -1, &type);
	test_expect(error == EAGAIN && type == DRV_FTDI_TYPE_X, "classify 0x200 not asked");
	type = DRV_FTDI_TYPE_X;
	error = drv_ftdi_classify(0x0200U, 0U, 2, &type);
	test_expect(error == EAGAIN && type == DRV_FTDI_TYPE_X, "classify 0x200, an answer of 2 is not asked");
	type = DRV_FTDI_TYPE_X;
	error = drv_ftdi_classify(0x0200U, 0U, 1, &type);
	test_expect(error == 0 && type == DRV_FTDI_TYPE_232B, "classify 0x200 readable");
	type = DRV_FTDI_TYPE_X;
	error = drv_ftdi_classify(0x0200U, 0U, 0, &type);
	test_expect(error == 0 && type == DRV_FTDI_TYPE_232A, "classify 0x200 not readable");

	/* The SIO and the releases that are not known are not served, and the type is left alone. */
	for (position = 0U;
	     position < sizeof(refused) / sizeof(refused[0]);
	     position++) {
		type = DRV_FTDI_TYPE_X;
		error = drv_ftdi_classify(refused[position], 1U, 1, &type);
		test_expect(error == ENODEV && type == DRV_FTDI_TYPE_X, "classify a release not served");
	}

	/* A NULL place for the answer is refused. */
	error = drv_ftdi_classify(0x0600U, 1U, 1, NULL);
	test_expect(error == EINVAL, "classify NULL type");
}

/* Checks what each chip can do, and the channel of each interface. */
static void
test_type_info(void)
{
	static const struct {
		enum drv_ftdi_type type;
		unsigned channels;
		uint32_t baud_max;
		unsigned high;
		unsigned latency;
	} expected[DRV_FTDI_TYPES] = {
		{ DRV_FTDI_TYPE_232A, 1U, 3000000U, 0U, 0U },
		{ DRV_FTDI_TYPE_232B, 1U, 3000000U, 0U, 1U },
		{ DRV_FTDI_TYPE_2232C, 2U, 3000000U, 0U, 1U },
		{ DRV_FTDI_TYPE_232R, 1U, 3000000U, 0U, 1U },
		{ DRV_FTDI_TYPE_2232H, 2U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_4232H, 4U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_232H, 1U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_X, 1U, 3000000U, 0U, 1U },
		{ DRV_FTDI_TYPE_2233HP, 2U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_4233HP, 4U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_2232HP, 2U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_4232HP, 4U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_233HP, 1U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_232HP, 1U, 12000000U, 1U, 1U },
		{ DRV_FTDI_TYPE_4232HA, 4U, 12000000U, 1U, 1U }
	};
	const struct drv_ftdi_type_info *info;
	unsigned position;
	unsigned interface_number;
	unsigned channel;

	/* Every chip has its own constant entry with the values of the table. */
	for (position = 0U;
	     position < DRV_FTDI_TYPES;
	     position++) {
		info = drv_ftdi_type_info(expected[position].type);
		test_expect(info != NULL, "type_info entry exists");
		if (info == NULL)
			continue;

		test_expect(info->channels == expected[position].channels, "type_info channels");
		test_expect(info->baud_max == expected[position].baud_max, "type_info baud_max");
		test_expect(info->high_speed_clock == expected[position].high, "type_info high_speed_clock");
		test_expect(info->latency == expected[position].latency, "type_info latency");
		test_expect(info->name != NULL && info->name[0] == 'F', "type_info name");

		/* The entry is the same one each time. */
		test_expect(drv_ftdi_type_info(expected[position].type) == info, "type_info entry stable");
	}

	/* A type outside the enum has no entry. */
	test_expect(drv_ftdi_type_info((enum drv_ftdi_type)DRV_FTDI_TYPES) == NULL, "type_info past the end");
	test_expect(drv_ftdi_type_info((enum drv_ftdi_type)-1) == NULL, "type_info -1");

	/* The names of the chips the phase spells out. */
	test_expect(strcmp(drv_ftdi_type_info(DRV_FTDI_TYPE_232R)->name, "FT232R") == 0, "name 232R");
	test_expect(strcmp(drv_ftdi_type_info(DRV_FTDI_TYPE_2232H)->name, "FT2232H") == 0, "name 2232H");
	test_expect(strcmp(drv_ftdi_type_info(DRV_FTDI_TYPE_X)->name, "FT-X") == 0, "name X");

	/* The single-UART chips of the first generations take channel 0 on interface 0. */
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_232R, 0U) == 0U, "channel 232R");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_232A, 0U) == 0U, "channel 232A");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_232B, 0U) == 0U, "channel 232B");

	/* The others take 1 + the interface number. */
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_2232H, 0U) == 1U, "channel 2232H if0");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_2232H, 1U) == 2U, "channel 2232H if1");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_4232H, 3U) == 4U, "channel 4232H if3");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_X, 0U) == 1U, "channel X");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_2232C, 1U) == 2U, "channel 2232C if1");
	test_expect(drv_ftdi_channel(DRV_FTDI_TYPE_232H, 0U) == 1U, "channel 232H");

	/* A type outside the enum gives channel 0. */
	test_expect(drv_ftdi_channel((enum drv_ftdi_type)DRV_FTDI_TYPES, 1U) == 0U, "channel past the end");

	/* An interface number from the device never overflows the channel byte. */
	for (position = 0U;
	     position < DRV_FTDI_TYPES;
	     position++) {
		for (interface_number = 250U;
		     interface_number < 260U;
		     interface_number++) {
			channel = drv_ftdi_channel(expected[position].type, interface_number);
			test_expect(channel <= 255U, "channel fits the byte");
		}

		channel = drv_ftdi_channel(expected[position].type, 0xffffffffU);
		test_expect(channel <= 255U, "channel of a huge interface number fits the byte");
	}
}

/* Checks the speeds worked out by hand. */
static void
test_baud_table(void)
{
	/* 232R at 115200: d8 = 24e6/115200 = 208.33, 208; integral 26, eighths 0; makes 24e6/208 = 115384. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 115200U, 0, 0x001aU, 0x0000U, 115384U, "232R 115200");

	/* 232R at 9600: d8 = 2500; integral 312 = 0x138, eighths 4 -> code 1 -> 0x4000. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 9600U, 0, 0x4138U, 0x0000U, 9600U, "232R 9600");

	/* 232R at 3000000: d8 = 8, divisor 1 is the special case 0. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 3000000U, 0, 0x0000U, 0x0000U, 3000000U, "232R 3000000");

	/* 232R at 2000000: d8 = 12, integral 1, eighths 4 -> 0x4001, the special case 1. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 2000000U, 0, 0x0001U, 0x0000U, 2000000U, "232R 2000000");

	/* 232R at 921600: d8 = 26.04 -> 26; integral 3, eighths 2 -> code 2 -> 0x8003; makes 24e6/26 = 923076. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 921600U, 0, 0x8003U, 0x0000U, 923076U, "232R 921600");

	/* 232R at 9604: d8 = 2498.96 -> 2499; integral 312, eighths 3 -> code 4 -> 4 << 14 = 0x10000: index 1. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 9604U, 0, 0x0138U, 0x0001U, 9603U, "232R 9604");

	/* 232R at 300: d8 = 80000; integral 10000 = 0x2710. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 300U, 0, 0x2710U, 0x0000U, 300U, "232R 300");

	/* 232R at 183: d8 = 131148, integral 16393 is above 0x3fff. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 183U, ERANGE, 0U, 0U, 0U, "232R 183");

	/* 232R at 184: d8 = 130435, integral 16304 = 0x3fb0, eighths 3 -> code 4; makes 183. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 184U, 0, 0x3fb0U, 0x0001U, 183U, "232R 184");

	/* 232R above its 3000000. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 3500000U, ERANGE, 0U, 0U, 0U, "232R 3500000");

	/* 2232H channel 1 at 115200: fast clock, d8 = 96e6/115200 = 833.33 -> 833; integral 104 = 0x68, eighths 1 -> 0xc000; bit 0x20000 -> index 2 -> (2 << 8) | 1. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 115200U, 0, 0xc068U, 0x0201U, 115246U, "2232H 115200");

	/* 2232H channel 1 at 12000000: d8 = 8 -> divisor 0 | 0x20000. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 12000000U, 0, 0x0000U, 0x0201U, 12000000U, "2232H 12000000");

	/* 2232H channel 2 at 300: below 1200, the slow clock: d8 = 80000 -> 0x2710, index 0 << 8 | 2. */
	test_baud(DRV_FTDI_TYPE_2232H, 2U, 300U, 0, 0x2710U, 0x0002U, 300U, "2232H ch2 300");

	/* 2232H channel 1 at 1200: fast clock, d8 = 96e6/1200 = 80000 -> integral 10000, eighths 0; | 0x20000. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 1200U, 0, 0x2710U, 0x0201U, 1200U, "2232H 1200");

	/* 2232H channel 1 at 1199: slow clock: d8 = 24e6/1199 = 20016.68 -> 20017; integral 2502 = 0x9c6, eighths 1 -> 0xc000; makes 1198. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 1199U, 0, 0xc9c6U, 0x0001U, 1198U, "2232H 1199");

	/* 2232H above its 12000000. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 12000001U, ERANGE, 0U, 0U, 0U, "2232H 12000001");

	/* X, channel 1 at 115200: the slow clock, d8 = 208, 0x1a, index (0 << 8) | 1. */
	test_baud(DRV_FTDI_TYPE_X, 1U, 115200U, 0, 0x001aU, 0x0001U, 115384U, "X 115200");

	/* 232A at 115200: d8 = 208, eighths 0. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 115200U, 0, 0x001aU, 0x0000U, 115384U, "232A 115200");

	/* 232A at 9600: d8 = 2500, integral 312, eighths 4 -> 0x4000; makes 24e6/2500. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 9600U, 0, 0x4138U, 0x0000U, 9600U, "232A 9600");

	/* 232A at 9589: d8 = 2502.87 -> 2503, eighths 7 carries to 2504: integral 313 = 0x139, eighths 0; makes 24e6/2504 = 9584. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 9589U, 0, 0x0139U, 0x0000U, 9584U, "232A 9589");

	/* 232A at 9612: d8 = 2496.88 -> 2497, integral 312, eighths 1 -> 0xc000; makes 24e6/2497 = 9611. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 9612U, 0, 0xc138U, 0x0000U, 9611U, "232A 9612");

	/* 232A at 9603: d8 = 2499.2 -> 2499, integral 312, eighths 3 -> 0x8000; makes 24e6/(2496 + 2) = 9607. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 9603U, 0, 0x8138U, 0x0000U, 9607U, "232A 9603");

	/* 232A at 3000000: d8 = 8, integral 1, eighths 0 -> 0. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 3000000U, 0, 0x0000U, 0x0000U, 3000000U, "232A 3000000");

	/* 232A at 2000000: d8 = 12, integral 1, eighths 4 -> 0x4001, with no special case on the 232A; makes 24e6/12. */
	test_baud(DRV_FTDI_TYPE_232A, 0U, 2000000U, 0, 0x4001U, 0x0000U, 2000000U, "232A 2000000");

	/* 232B at 2000000: the later chips fold 0x4001 into 1. */
	test_baud(DRV_FTDI_TYPE_232B, 0U, 2000000U, 0, 0x0001U, 0x0000U, 2000000U, "232B 2000000");

	/* A channel with a 232A takes the same index rule: only the channel byte. */
	test_baud(DRV_FTDI_TYPE_232A, 3U, 9600U, 0, 0x4138U, 0x0003U, 9600U, "232A channel 3");

	/* A four-channel chip at channel 4 and a slow speed: d8 = 80000 -> 0x2710, index (0 << 8) | 4. */
	test_baud(DRV_FTDI_TYPE_4232H, 4U, 300U, 0, 0x2710U, 0x0004U, 300U, "4232H channel 4");

	/* The same chip at 3000000: fast clock, d8 = 96e6/3e6 = 32 -> integral 4; bit 0x20000 -> index 2 -> 0x0204. */
	test_baud(DRV_FTDI_TYPE_4232H, 4U, 3000000U, 0, 0x0004U, 0x0204U, 3000000U, "4232H 3000000 fast clock");

	/* The same chip at 9600: fast clock, d8 = 96e6/9600 = 10000 -> integral 1250 = 0x4e2. */
	test_baud(DRV_FTDI_TYPE_4232H, 4U, 9600U, 0, 0x04e2U, 0x0204U, 9600U, "4232H 9600 fast clock");
}

/* Checks the tolerance of 3% at its edges. */
static void
test_baud_boundaries(void)
{
	/* 232R at 2800000: d8 = 9 -> makes 24e6/9 = 2666666, 4.8% off. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 2800000U, ERANGE, 0U, 0U, 0U, "232R 2800000");

	/* 232R at 2900000: d8 = 8 -> makes 3000000, 3.4% off. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 2900000U, ERANGE, 0U, 0U, 0U, "232R 2900000");

	/* 232R at 2950000: d8 = 8 -> makes 3000000, 1.7% off. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 2950000U, 0, 0x0000U, 0x0000U, 3000000U, "232R 2950000");

	/*
	 * 232R at 2912622: makes 3000000, 87378 above; 3% of 2912622 is
	 * 87378.66, taken down to 87378: exactly at the bound, which holds.
	 */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 2912622U, 0, 0x0000U, 0x0000U, 3000000U, "232R 2912622 exactly 3%");

	/* 232R at 2912621: 87379 above, with a bound of 87378: one over. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 2912621U, ERANGE, 0U, 0U, 0U, "232R 2912621 one over 3%");

	/* 2232H at 11650486: d8 = 8, makes 12000000, 349514 above; 3% is 349514.58 -> 349514: at the bound. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 11650486U, 0, 0x0000U, 0x0201U, 12000000U, "2232H 11650486 exactly 3%");

	/* 2232H at 11650485: 349515 above, with a bound of 349514. */
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 11650485U, ERANGE, 0U, 0U, 0U, "2232H 11650485 one over 3%");
}

/* Checks the refusals of bad arguments. */
static void
test_baud_errors(void)
{
	uint16_t value;
	uint16_t index;
	uint32_t actual;
	int error;

	/* A speed of 0 is out of range for every chip. */
	test_baud(DRV_FTDI_TYPE_232R, 0U, 0U, ERANGE, 0U, 0U, 0U, "232R 0");
	test_baud(DRV_FTDI_TYPE_232A, 0U, 0U, ERANGE, 0U, 0U, 0U, "232A 0");
	test_baud(DRV_FTDI_TYPE_2232H, 1U, 0U, ERANGE, 0U, 0U, 0U, "2232H 0");

	/* The largest speed a number holds is above every chip's top. */
	test_baud(DRV_FTDI_TYPE_4232HA, 1U, 0xffffffffU, ERANGE, 0U, 0U, 0U, "4232HA 0xffffffff");

	/* A type outside the enum is invalid, whatever else is asked. */
	value = 0xa5a5U;
	index = 0x5a5aU;
	actual = 0xdeadbeefU;
	error = drv_ftdi_baud_request((enum drv_ftdi_type)15, 0U, 9600U, &value, &index, &actual);
	test_expect(error == EINVAL, "type 15");
	error = drv_ftdi_baud_request((enum drv_ftdi_type)-1, 0U, 9600U, &value, &index, &actual);
	test_expect(error == EINVAL, "type -1");
	test_expect(value == 0xa5a5U && index == 0x5a5aU && actual == 0xdeadbeefU, "type outside the enum writes nothing");

	/* A NULL place for an answer is invalid. */
	error = drv_ftdi_baud_request(DRV_FTDI_TYPE_232R, 0U, 9600U, NULL, &index, &actual);
	test_expect(error == EINVAL, "NULL value");
	error = drv_ftdi_baud_request(DRV_FTDI_TYPE_232R, 0U, 9600U, &value, NULL, &actual);
	test_expect(error == EINVAL, "NULL index");
	error = drv_ftdi_baud_request(DRV_FTDI_TYPE_232R, 0U, 9600U, &value, &index, NULL);
	test_expect(error == EINVAL, "NULL actual");
}

/* Checks the line shapes. */
static void
test_data_values(void)
{
	struct tty_line_settings line;
	uint16_t value;
	int error;

	/* The shapes of the phase, and their break forms. */
	test_data(8U, 1U, TTY_LINE_PARITY_NONE, 0, 0x0008U, "8N1");
	test_data(7U, 1U, TTY_LINE_PARITY_EVEN, 0, 0x0207U, "7E1");
	test_data(8U, 2U, TTY_LINE_PARITY_ODD, 0, 0x1108U, "8O2");
	test_data(8U, 1U, TTY_LINE_PARITY_NONE, 1, 0x4008U, "8N1 break");
	test_data(7U, 2U, TTY_LINE_PARITY_ODD, 1, 0x5107U, "7O2 break");

	/* The shapes the table leaves out. */
	test_data(7U, 1U, TTY_LINE_PARITY_NONE, 0, 0x0007U, "7N1");
	test_data(8U, 1U, TTY_LINE_PARITY_EVEN, 0, 0x0208U, "8E1");
	test_data(8U, 2U, TTY_LINE_PARITY_NONE, 0, 0x1008U, "8N2");

	/* Any nonzero break value holds the break. */
	test_data(8U, 1U, TTY_LINE_PARITY_NONE, 5, 0x4008U, "break 5");

	/* The shapes the chip does not have are refused. */
	test_data_error(6U, 1U, TTY_LINE_PARITY_NONE, "6 bits");
	test_data_error(5U, 1U, TTY_LINE_PARITY_NONE, "5 bits");
	test_data_error(9U, 1U, TTY_LINE_PARITY_NONE, "9 bits");
	test_data_error(0U, 1U, TTY_LINE_PARITY_NONE, "0 bits");
	test_data_error(8U, 3U, TTY_LINE_PARITY_NONE, "3 stop bits");
	test_data_error(8U, 0U, TTY_LINE_PARITY_NONE, "0 stop bits");
	test_data_error(8U, 1U, (enum tty_line_parity)3, "parity 3");
	test_data_error(8U, 1U, (enum tty_line_parity)-1, "parity -1");

	/* A NULL line or place is refused. */
	memset(&line, 0, sizeof(line));
	line.char_bits = 8U;
	line.stop_bits = 1U;
	line.parity = TTY_LINE_PARITY_NONE;
	error = drv_ftdi_data_value(NULL, 0, &value);
	test_expect(error == EINVAL, "NULL line");
	error = drv_ftdi_data_value(&line, 0, NULL);
	test_expect(error == EINVAL, "NULL value for data");
}

/* Checks the modem control and flow control values. */
static void
test_modem_flow(void)
{
	/* The modem value writes both lines at the level asked. */
	test_expect(drv_ftdi_modem_value(0U) == 0x0300U, "modem none");
	test_expect(drv_ftdi_modem_value(TTY_MODEM_DTR) == 0x0301U, "modem DTR");
	test_expect(drv_ftdi_modem_value(TTY_MODEM_RTS) == 0x0302U, "modem RTS");
	test_expect(drv_ftdi_modem_value(TTY_MODEM_DTR | TTY_MODEM_RTS) == 0x0303U, "modem DTR RTS");

	/* A line that is an input is not an output of the chip. */
	test_expect(drv_ftdi_modem_value(TTY_MODEM_CTS) == 0x0300U, "modem CTS only");
	test_expect(drv_ftdi_modem_value(TTY_MODEM_INPUTS) == 0x0300U, "modem inputs");
	test_expect(drv_ftdi_modem_value(TTY_MODEM_INPUTS | TTY_MODEM_DTR) == 0x0301U, "modem inputs and DTR");

	/* The flow index has the hardware flow control above the channel. */
	test_expect(drv_ftdi_flow_index(TTY_LINE_FLOW_RTSCTS, 2U) == 0x0102U, "flow RTSCTS ch2");
	test_expect(drv_ftdi_flow_index(TTY_LINE_FLOW_NONE, 0U) == 0x0000U, "flow none ch0");
	test_expect(drv_ftdi_flow_index(TTY_LINE_FLOW_RTSCTS, 0U) == 0x0100U, "flow RTSCTS ch0");
	test_expect(drv_ftdi_flow_index(TTY_LINE_FLOW_NONE, 4U) == 0x0004U, "flow none ch4");
	test_expect(drv_ftdi_flow_index((enum tty_line_flow)7, 1U) == 0x0001U, "flow outside the enum is none");
}

/* Checks the packet size and the cutting of a transfer, by the cases worked out by hand. */
static void
test_packets(void)
{
	uint8_t transfer[600];
	struct drv_ftdi_packet packet;
	size_t offset;
	size_t position;
	int more;

	/* The packet size is the size bits of wMaxPacketSize, 64 when that is 0. */
	test_expect(drv_ftdi_packet_size(0x0040U) == 64U, "packet_size 64");
	test_expect(drv_ftdi_packet_size(0x0200U) == 512U, "packet_size 512");
	test_expect(drv_ftdi_packet_size(0x1840U) == 0x40U, "packet_size with transaction bits");
	test_expect(drv_ftdi_packet_size(0x0000U) == 64U, "packet_size 0");
	test_expect(drv_ftdi_packet_size(0x1800U) == 64U, "packet_size only transaction bits");
	test_expect(drv_ftdi_packet_size(0x07ffU) == 2047U, "packet_size 2047");
	test_expect(drv_ftdi_packet_size(0xffffU) == 2047U, "packet_size 0xffff");

	/* A transfer whose bytes say where they are. */
	for (position = 0U;
	     position < sizeof(transfer);
	     position++)
		transfer[position] = (uint8_t)(position * 7U + 3U);

	/* 130 bytes in packets of 64: two full packets of 62 data bytes, then a packet of 2 with none. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 130U, 64U, &offset, &packet);
	test_expect(more == 1 && offset == 64U && packet.length == 62U, "130: first packet");
	test_expect(packet.data == transfer + 2 && packet.modem == transfer[0] && packet.line == transfer[1], "130: first packet bytes");
	more = drv_ftdi_packet_next(transfer, 130U, 64U, &offset, &packet);
	test_expect(more == 1 && offset == 128U && packet.length == 62U, "130: second packet");
	test_expect(packet.data == transfer + 66 && packet.modem == transfer[64] && packet.line == transfer[65], "130: second packet bytes");
	more = drv_ftdi_packet_next(transfer, 130U, 64U, &offset, &packet);
	test_expect(more == 1 && offset == 130U && packet.length == 0U, "130: status-only packet");
	test_expect(packet.data == transfer + 130 && packet.modem == transfer[128] && packet.line == transfer[129], "130: status-only bytes");
	more = drv_ftdi_packet_next(transfer, 130U, 64U, &offset, &packet);
	test_expect(more == 0 && offset == 130U, "130: no more");

	/* 65 bytes: one packet of 62, then a piece of 1 byte that is dropped, and the offset goes to the end. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 65U, 64U, &offset, &packet);
	test_expect(more == 1 && offset == 64U && packet.length == 62U, "65: first packet");
	packet.length = 99U;
	more = drv_ftdi_packet_next(transfer, 65U, 64U, &offset, &packet);
	test_expect(more == 0 && offset == 65U && packet.length == 99U, "65: broken last piece dropped, packet not written");
	more = drv_ftdi_packet_next(transfer, 65U, 64U, &offset, &packet);
	test_expect(more == 0 && offset == 65U, "65: stays done");

	/* 2 bytes: one packet with no data, then nothing. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 2U, 64U, &offset, &packet);
	test_expect(more == 1 && offset == 2U && packet.length == 0U, "2: status only");
	more = drv_ftdi_packet_next(transfer, 2U, 64U, &offset, &packet);
	test_expect(more == 0, "2: no more");

	/* 1 byte is a broken piece, and nothing comes out. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 1U, 64U, &offset, &packet);
	test_expect(more == 0 && offset == 1U, "1: broken");

	/* 0 bytes, with and without a pointer: nothing. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 0U, 64U, &offset, &packet);
	test_expect(more == 0, "0: nothing");
	more = drv_ftdi_packet_next(NULL, 0U, 64U, &offset, &packet);
	test_expect(more == 0, "0: nothing, NULL data");

	/* A packet size of 0 takes nothing and leaves the offset. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 130U, 0U, &offset, &packet);
	test_expect(more == 0 && offset == 0U, "packet size 0");

	/* An offset past the end takes nothing. */
	offset = 131U;
	more = drv_ftdi_packet_next(transfer, 130U, 64U, &offset, &packet);
	test_expect(more == 0, "offset past the end");
	offset = 130U;
	more = drv_ftdi_packet_next(transfer, 130U, 64U, &offset, &packet);
	test_expect(more == 0, "offset at the end");

	/* A packet size of 1 makes every piece broken. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 10U, 1U, &offset, &packet);
	test_expect(more == 0 && offset == 10U, "packet size 1");

	/* A packet size of 2 makes packets that are all status. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 5U, 2U, &offset, &packet);
	test_expect(more == 1 && offset == 2U && packet.length == 0U, "packet size 2: first");
	more = drv_ftdi_packet_next(transfer, 5U, 2U, &offset, &packet);
	test_expect(more == 1 && offset == 4U && packet.length == 0U && packet.modem == transfer[2], "packet size 2: second");
	more = drv_ftdi_packet_next(transfer, 5U, 2U, &offset, &packet);
	test_expect(more == 0 && offset == 5U, "packet size 2: broken tail");

	/* A packet size of 512 takes one packet of the whole of a short transfer. */
	offset = 0U;
	more = drv_ftdi_packet_next(transfer, 100U, 512U, &offset, &packet);
	test_expect(more == 1 && offset == 100U && packet.length == 98U, "512: one packet");
}

/*
 * Cuts random transfers into packets and checks that the data adds up
 * to what is worked out apart from the cutting, that every packet lies
 * inside the transfer, and that no byte outside it is read (the transfer
 * is allocated to its exact length, under the sanitizer).
 */
static void
test_packets_random(void)
{
	static const size_t sizes[3] = { 64U, 512U, 0U };
	uint8_t *transfer;
	struct drv_ftdi_packet packet;
	size_t offset;
	size_t length;
	size_t packet_size;
	size_t expected_total;
	size_t total;
	size_t start;
	size_t piece;
	size_t calls;
	unsigned round;
	int more;
	int inside;

	/* Cuts many transfers of random length with the two real sizes and a random one. */
	for (round = 0U;
	     round < 3000U;
	     round++) {
		length = (size_t)(test_random() % 2001U);
		packet_size = sizes[round % 3U];
		if (packet_size == 0U)
			packet_size = (size_t)(test_random() % 130U) + 1U;

		/* Builds the transfer at its exact size, with no spare. */
		transfer = NULL;
		if (length != 0U) {
			transfer = (uint8_t *)malloc(length);
			if (transfer == NULL) {
				test_expect(0, "malloc for a transfer");
				return;
			}

			for (start = 0U;
			     start < length;
			     start++)
				transfer[start] = (uint8_t)test_random();
		}

		/* Works out the data the packets must hold, from the pieces. */
		expected_total = 0U;
		for (start = 0U;
		     start < length;
		     start += packet_size) {
			piece = length - start;
			if (piece > packet_size)
				piece = packet_size;

			if (piece >= 2U)
				expected_total += piece - 2U;
		}

		/* Takes the packets and adds up their data. */
		offset = 0U;
		total = 0U;
		calls = 0U;
		inside = 1;
		for (;;) {
			more = drv_ftdi_packet_next(transfer, length, packet_size, &offset, &packet);
			if (more == 0)
				break;

			calls++;
			total += packet.length;
			if (packet.length != 0U) {
				if (packet.data < transfer || packet.data + packet.length > transfer + length)
					inside = 0;
			} else {
				if (packet.data < transfer || packet.data > transfer + length)
					inside = 0;
			}
			if (offset > length || calls > length + 1U) {
				inside = 0;
				break;
			}
		}

		/* Checks the sum, the place of the data, and the offset at the end. */
		test_expect(total == expected_total, "random packets: data adds up");
		test_expect(inside != 0, "random packets: inside the transfer");
		test_expect(offset == length, "random packets: ends at the length");
		free(transfer);
	}
}

/* Checks the lines and the byte errors. */
static void
test_status_and_errors(void)
{
	static const uint8_t two[2] = { 0x41U, 0x00U };
	static const uint8_t two_reversed[2] = { 0x00U, 0x41U };
	static const uint8_t four[4] = { 0x41U, 0x00U, 0x42U, 0x00U };
	static const enum tty_line_error none_none[2] = { TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_NONE };
	static const enum tty_line_error none_break[2] = { TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_BREAK };
	static const enum tty_line_error parity_break[2] = { TTY_LINE_ERROR_PARITY, TTY_LINE_ERROR_BREAK };
	static const enum tty_line_error framing_framing[2] = { TTY_LINE_ERROR_FRAMING, TTY_LINE_ERROR_FRAMING };
	static const enum tty_line_error parity_parity[2] = { TTY_LINE_ERROR_PARITY, TTY_LINE_ERROR_PARITY };
	static const enum tty_line_error overrun_none[2] = { TTY_LINE_ERROR_OVERRUN, TTY_LINE_ERROR_NONE };
	static const enum tty_line_error four_break[4] = { TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_NONE, TTY_LINE_ERROR_BREAK };
	unsigned modem;
	unsigned all_lines;

	/* The four lines, each from its own bit. */
	all_lines = TTY_MODEM_CTS | TTY_MODEM_DSR | TTY_MODEM_RI | TTY_MODEM_DCD;
	test_expect(drv_ftdi_status_lines(0xf0U) == all_lines, "status 0xf0");
	test_expect(drv_ftdi_status_lines(0x10U) == TTY_MODEM_CTS, "status CTS");
	test_expect(drv_ftdi_status_lines(0x20U) == TTY_MODEM_DSR, "status DSR");
	test_expect(drv_ftdi_status_lines(0x40U) == TTY_MODEM_RI, "status RI");
	test_expect(drv_ftdi_status_lines(0x80U) == TTY_MODEM_DCD, "status DCD");
	test_expect(drv_ftdi_status_lines(0x0fU) == 0U, "status low bits are not lines");
	test_expect(drv_ftdi_status_lines(0x00U) == 0U, "status none");
	test_expect(drv_ftdi_status_lines(0xffU) == all_lines, "status 0xff");

	/* Every value gives only input lines. */
	for (modem = 0U;
	     modem < 256U;
	     modem++)
		test_expect((drv_ftdi_status_lines((uint8_t)modem) & ~(unsigned)TTY_MODEM_INPUTS) == 0U, "status gives only inputs");

	/* A break on a last NUL: the last byte is BREAK, the first has no error. */
	test_byte_errors(0x10U, two, 2U, none_break, "BI, last NUL");

	/* A break whose last byte is not NUL is no break. */
	test_byte_errors(0x10U, two_reversed, 2U, none_none, "BI, last not NUL");

	/* Only the last byte of a longer packet can be the break. */
	test_byte_errors(0x10U, four, 4U, four_break, "BI, four bytes, NUL inside");

	/* A break with parity: the other bytes carry the parity. */
	test_byte_errors(0x14U, two, 2U, parity_break, "BI and PE");

	/* A framing error marks every byte. */
	test_byte_errors(0x08U, two, 2U, framing_framing, "FE");

	/* Parity wins over framing. */
	test_byte_errors(0x0cU, two, 2U, parity_parity, "PE and FE");

	/* An overrun marks the first byte only. */
	test_byte_errors(0x02U, two, 2U, overrun_none, "OE");

	/* The empty-transmitter bits are no error. */
	test_byte_errors(0x60U, two, 2U, none_none, "THRE and TEMT");

	/* Parity wins over an overrun on the first byte. */
	test_expect(drv_ftdi_byte_error(0x06U, 0U, 2U, 0x41U) == TTY_LINE_ERROR_PARITY, "PE and OE on the first byte");
	test_expect(drv_ftdi_byte_error(0x0aU, 0U, 2U, 0x41U) == TTY_LINE_ERROR_FRAMING, "FE and OE on the first byte");

	/* A break on the only byte of a packet. */
	test_expect(drv_ftdi_byte_error(0x10U, 0U, 1U, 0x00U) == TTY_LINE_ERROR_BREAK, "BI on a single NUL");
	test_expect(drv_ftdi_byte_error(0x10U, 0U, 1U, 0x01U) == TTY_LINE_ERROR_NONE, "BI on a single non-NUL");

	/* No bits, no error. */
	test_expect(drv_ftdi_byte_error(0x00U, 0U, 1U, 0x00U) == TTY_LINE_ERROR_NONE, "no bits");

	/* An index past the end, or a length of 0, has no error whatever the bits. */
	test_expect(drv_ftdi_byte_error(0xffU, 0U, 0U, 0x00U) == TTY_LINE_ERROR_NONE, "length 0");
	test_expect(drv_ftdi_byte_error(0xffU, 5U, 3U, 0x00U) == TTY_LINE_ERROR_NONE, "index past the end");
}

/* Checks which interfaces are JTAG ports. */
static void
test_excluded(void)
{
	/* A board whose manufacturer string is the one. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, "CALAO Systems", NULL) == 1, "CALAO");

	/* The three product strings. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "Arrow USB Blaster") == 1, "Arrow");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "BeagleBone/XDS100V2") == 1, "BeagleBone");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "SNAP Connect E10") == 1, "SNAP");

	/* A matching string among other ones. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, "Other", "Arrow USB Blaster") == 1, "Arrow with another manufacturer");

	/* The second interface is a serial port. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 1U, "CALAO Systems", "Arrow USB Blaster") == 0, "interface 1");

	/* Another product or vendor is not the chip. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6011U, 0U, "CALAO Systems", NULL) == 0, "product 0x6011");
	test_expect(drv_ftdi_interface_excluded(0x0404U, 0x6010U, 0U, "CALAO Systems", NULL) == 0, "vendor 0x0404");

	/* A string with a trailing space, a prefix, or a longer string is not the string. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, "CALAO Systems ", NULL) == 0, "CALAO with a trailing space");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, "CALAO", NULL) == 0, "CALAO prefix");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "Arrow USB Blaster 2") == 0, "Arrow longer");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "Arrow USB Blaste") == 0, "Arrow shorter");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "arrow usb blaster") == 0, "Arrow lower case");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "") == 0, "empty product");

	/* The strings are told apart by kind: a product string in the manufacturer place is no match. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, "Arrow USB Blaster", NULL) == 0, "product string as manufacturer");
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, "CALAO Systems") == 0, "manufacturer string as product");

	/* No strings read: no match. */
	test_expect(drv_ftdi_interface_excluded(0x0403U, 0x6010U, 0U, NULL, NULL) == 0, "both NULL");
}

/*
 * Asks for random speeds of every chip and channel and checks the
 * properties that hold for any answer: the error cases that are certain,
 * the tolerance, the top of the chip, and that the request decodes to the
 * speed reported.
 */
static void
test_baud_random(void)
{
	const struct drv_ftdi_type_info *info;
	enum drv_ftdi_type type;
	uint32_t baud;
	uint32_t actual;
	uint32_t decoded;
	uint32_t selector;
	uint64_t difference;
	unsigned channel;
	unsigned round;
	uint16_t value;
	uint16_t index;
	int error;
	int consistent;

	/* Draws speeds from a mix of ranges: all, low, around 1200, and around the tops. */
	for (round = 0U;
	     round < 100000U;
	     round++) {
		type = (enum drv_ftdi_type)(test_random() % DRV_FTDI_TYPES);
		channel = test_random() % 5U;
		selector = test_random() % 6U;
		if (selector == 0U) {
			baud = test_random() % 13000000U;
		} else if (selector == 1U) {
			baud = test_random() % 3000U;
		} else if (selector == 2U) {
			baud = 1150U + test_random() % 100U;
		} else if (selector == 3U) {
			baud = 2900000U + test_random() % 200000U;
		} else if (selector == 4U) {
			baud = 11000000U + test_random() % 1100000U;
		} else {
			baud = test_random() % 1000000U;
		}

		info = drv_ftdi_type_info(type);
		value = 0xa5a5U;
		index = 0x5a5aU;
		actual = 0xdeadbeefU;
		error = drv_ftdi_baud_request(type, channel, baud, &value, &index, &actual);

		/* A speed of 0 or above the chip's top is out of range; nothing else but the tolerance and the divisor are. */
		if (baud == 0U || baud > info->baud_max) {
			test_expect(error == ERANGE, "random: out of range");
			test_expect(value == 0xa5a5U && index == 0x5a5aU && actual == 0xdeadbeefU, "random: out of range writes nothing");
			continue;
		}

		/* The only answers are 0 and ERANGE, and ERANGE writes nothing. */
		test_expect(error == 0 || error == ERANGE, "random: answer is 0 or ERANGE");
		if (error != 0) {
			test_expect(value == 0xa5a5U && index == 0x5a5aU && actual == 0xdeadbeefU, "random: ERANGE writes nothing");
			continue;
		}

		/* The speed made is within 3% of the speed asked. */
		if (actual > baud)
			difference = actual - baud;
		else
			difference = baud - actual;
		test_expect(difference * 100U <= (uint64_t)baud * 3U, "random: within 3%");

		/* The speed made is no more than 3% above the chip's top. */
		test_expect((uint64_t)actual * 100U <= (uint64_t)info->baud_max * 103U, "random: not above the top");

		/* The request decodes to the speed reported, with the right clock and channel. */
		decoded = test_decode_speed(type, channel, value, index, baud, &consistent);
		test_expect(consistent != 0, "random: clock bit and channel");
		test_expect(decoded == actual, "random: decoded speed equals the speed made");
	}
}
