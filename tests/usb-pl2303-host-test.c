/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the pure part of the PL2303 driver on the host: telling the chip
 * generation, coding a speed and the line, the flow control request, the
 * status byte, the error of a received byte, the startup steps and the
 * drain time.
 *
 * Every expected value is worked out by hand from the Linux 7.2 pl2303.c
 * formulas and tables (384000000 / baud with integer division, the table
 * of speeds sent as they are) and from the header's promises; nothing is
 * copied from the implementation's output.  The random check decodes the
 * four bytes of an encoded speed with its own reading of the byte layout
 * and checks the speed against the speed asked.
 *
 * Build and run from the top of the tree (or with the test runner):
 *   cc -std=gnu99 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Isrc -Iinclude \
 *      src/drivers/usb/usb-pl2303-proto.c tests/usb-pl2303-host-test.c \
 *      -o build/tmp/usb-pl2303-host-test
 *   build/tmp/usb-pl2303-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <drivers/usb/usb-pl2303.h>
#include <kern/tty.h>
#include <uapi/errno.h>

/* The number of checks that failed; main reports it and exits with failure when it is not 0. */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

/*
 * The bytes the tests fill outputs with, so that "not written" can be told
 * from "written the same".
 */
#define FILL		0xeeU

/* The clock the divisors are made from, 12 MHz times 32, from which the tests work their expected values. */
#define CLOCK		384000000ULL

/* Counts a check, naming the condition and the line when it does not hold. */
#define CHECK(condition) test_check((condition), #condition, __LINE__)

/*
 * One output buffer with guard bytes on both sides, to see that a function
 * writes inside its range and only when it should.
 */
struct guarded {
	uint8_t before[8];
	uint8_t bytes[8];
	uint8_t after[8];
};

/*
 * The speeds the chips other than G send as the number itself: the test's
 * own copy of the table of the Linux 7.2 driver.
 */
static const uint32_t direct_table[] = {
	75U, 150U, 300U, 600U, 1200U, 1800U, 2400U, 3600U, 4800U, 7200U,
	9600U, 14400U, 19200U, 28800U, 38400U, 57600U, 115200U, 230400U,
	460800U, 614400U, 921600U, 1228800U, 2457600U, 3000000U, 6000000U
};

/* The state of the random number generator (a fixed seed, so a failure repeats). */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

static void test_check(int condition, const char *what, int line);
static uint32_t next_random(void);
static void guard_fill(struct guarded *buffer);
static int guard_intact(const struct guarded *buffer);
static int bytes_equal(const uint8_t *actual, const uint8_t *expected, size_t count);
static int in_direct_table(uint32_t baud);
static uint32_t type_limit(enum drv_pl2303_type type);
static int type_form(enum drv_pl2303_type type);
static uint32_t decode_speed(enum drv_pl2303_type type, const uint8_t bytes[4]);
static uint32_t model_speed(enum drv_pl2303_type type, uint32_t baud);
static int near_enough(uint32_t actual, uint32_t wanted);
static void expect_encode(enum drv_pl2303_type type, uint32_t baud, uint32_t speed, const uint8_t *bytes);
static struct tty_line_settings make_line(unsigned char_bits, unsigned stop_bits, enum tty_line_parity parity, uint32_t baud, enum tty_line_flow flow);
static unsigned run_coding(enum drv_pl2303_type type, const struct tty_line_settings *current, const struct tty_line_settings *wanted, unsigned items, struct guarded *coding, struct tty_line_settings *result);
static void test_classify(void);
static void test_classify_one(unsigned device_class, unsigned packet_size, unsigned usb_release, unsigned device_release, int hx_status, int expected_error, enum drv_pl2303_type expected_type);
static void test_type_info(void);
static void test_encode(void);
static void test_line_coding(void);
static void test_flow(void);
static void test_status(void);
static void test_byte_error(void);
static void test_startup(void);
static void test_drain(void);
static void test_random(void);
static void test_random_encode(void);
static void test_random_coding(void);
static uint32_t random_speed(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks, in the order of the use cases. */
	test_classify();
	test_type_info();
	test_encode();
	test_line_coding();
	test_flow();
	test_status();
	test_byte_error();
	test_startup();
	test_drain();
	test_random();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("usb-pl2303: FAIL (%u of %u checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("usb-pl2303: PASS (%u checks)\n", test_checks);
	return 0;
}

/* Counts a check and names one that did not hold. */
static void
test_check(
	int condition,
	const char *what,
	int line)
{
	/* Counts the check. */
	test_checks++;

	/* Names a check that failed. */
	if (!condition) {
		test_failures++;
		printf("usb-pl2303: check failed at line %d: %s\n", line, what);
	}
}

/* Steps the random generator and reports 32 bits of it (xorshift64*). */
static uint32_t
next_random(void)
{
	/* Mixes the state. */
	random_state ^= random_state >> 12;
	random_state ^= random_state << 25;
	random_state ^= random_state >> 27;

	/* Reports the high half of the product. */
	return (uint32_t)((random_state * 0x2545f4914f6cdd1dULL) >> 32);
}

/* Fills a guarded buffer with the fill byte. */
static void
guard_fill(
	struct guarded *buffer)
{
	/* Fills all three parts. */
	memset(buffer, (int)FILL, sizeof(*buffer));
}

/* Tells whether the bytes around the buffer are still the fill byte. */
static int
guard_intact(
	const struct guarded *buffer)
{
	size_t i;

	/* Looks at every guard byte. */
	for (i = 0; i < sizeof(buffer->before); i++) {
		if (buffer->before[i] != FILL)
			return 0;
		if (buffer->after[i] != FILL)
			return 0;
	}

	/* The guards were not touched. */
	return 1;
}

/* Tells whether two byte strings are equal. */
static int
bytes_equal(
	const uint8_t *actual,
	const uint8_t *expected,
	size_t count)
{
	/* Compares the bytes. */
	if (memcmp(actual, expected, count) == 0)
		return 1;

	/* They differ. */
	return 0;
}

/* Tells whether a speed is in the table the chips other than G send as it is. */
static int
in_direct_table(
	uint32_t baud)
{
	size_t i;

	/* Looks for an exact match. */
	for (i = 0; i < sizeof(direct_table) / sizeof(direct_table[0]); i++) {
		if (direct_table[i] == baud)
			return 1;
	}

	/* Not in the table. */
	return 0;
}

/* Reports the highest speed of a type, from the Linux 7.2 table. */
static uint32_t
type_limit(
	enum drv_pl2303_type type)
{
	/* Picks by the type. */
	switch (type) {
	case DRV_PL2303_TYPE_H:
		return 1228800U;

	case DRV_PL2303_TYPE_HX:
	case DRV_PL2303_TYPE_TA:
		return 6000000U;

	default:
		break;
	}

	/* TB, HXD and G. */
	return 12000000U;
}

/* Reports the kind of divisor of a type: 0 none, 1 standard (H, HX, HXD), 2 alternate (TA, TB). */
static int
type_form(
	enum drv_pl2303_type type)
{
	/* Picks by the type. */
	switch (type) {
	case DRV_PL2303_TYPE_TA:
	case DRV_PL2303_TYPE_TB:
		return 2;

	case DRV_PL2303_TYPE_G:
		return 0;

	default:
		break;
	}

	/* H, HX and HXD. */
	return 1;
}

/*
 * Decodes the speed four bytes make, with this test's own reading of the
 * byte layout; 0 when the bytes make no speed.
 */
static uint32_t
decode_speed(
	enum drv_pl2303_type type,
	const uint8_t bytes[4])
{
	unsigned mantissa;
	unsigned exponent;
	int form;

	/* Reads the bytes as the speed itself when the divisor flag is clear. */
	if ((bytes[3] & 0x80U) == 0U) {
		return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
		    ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
	}

	/* G has no divisors. */
	form = type_form(type);
	if (form == 0)
		return 0;

	/* The standard form: a 9 bit mantissa and the exponent of 4. */
	if (form == 1) {
		mantissa = bytes[0] | ((bytes[1] & 1U) << 8);
		exponent = bytes[1] >> 1;
		if (mantissa == 0U)
			return 0;
		return (uint32_t)((CLOCK / mantissa) >> (2U * exponent));
	}

	/* The alternate form: an 11 bit mantissa and the exponent of 2. */
	mantissa = bytes[0] | ((bytes[1] & 7U) << 8);
	exponent = (bytes[1] >> 4) | bytes[2];
	if (mantissa == 0U)
		return 0;
	return (uint32_t)((CLOCK / mantissa) >> exponent);
}

/*
 * Works the speed a divisor makes out of the clock in a different way from
 * the driver (a single division by baud times the power, rather than
 * repeated shifts), and reports 0 when no exponent fits the mantissa.
 */
static uint32_t
model_speed(
	enum drv_pl2303_type type,
	uint32_t baud)
{
	uint64_t mantissa;
	unsigned exponent;
	unsigned limit;
	unsigned exponent_max;
	unsigned step;
	int form;

	/* The kind of divisor sets the mantissa limit and the step of the exponent. */
	form = type_form(type);
	if (form == 1) {
		limit = 512U;
		exponent_max = 7U;
		step = 2U;
	} else {
		limit = 2048U;
		exponent_max = 15U;
		step = 1U;
	}

	/* Takes the smallest exponent that brings the mantissa under the limit. */
	for (exponent = 0; exponent <= exponent_max; exponent++) {
		mantissa = CLOCK / ((uint64_t)baud << (step * exponent));
		if (mantissa < limit) {
			if (mantissa == 0U)
				return 0;
			return (uint32_t)((CLOCK / mantissa) >> (step * exponent));
		}
	}

	/* No exponent fits. */
	return 0;
}

/* Tells whether a speed is within 3% of the speed asked (exact, in 64 bits). */
static int
near_enough(
	uint32_t actual,
	uint32_t wanted)
{
	uint64_t difference;

	/* The absolute difference. */
	if (actual >= wanted)
		difference = (uint64_t)actual - wanted;
	else
		difference = (uint64_t)wanted - actual;

	/* At most 3 per 100 of the speed asked. */
	if (difference * 100U <= (uint64_t)wanted * 3U)
		return 1;

	/* Too far. */
	return 0;
}

/*
 * Checks one encode: the speed it reports and, for a speed other than 0,
 * the four bytes.  The output is filled first, and for a speed of 0 it must
 * be left alone.
 */
static void
expect_encode(
	enum drv_pl2303_type type,
	uint32_t baud,
	uint32_t speed,
	const uint8_t *bytes)
{
	struct guarded out;
	uint8_t blank[4] = { FILL, FILL, FILL, FILL };
	uint32_t made;

	/* Encodes into a filled buffer. */
	guard_fill(&out);
	made = drv_pl2303_encode_baud(type, baud, out.bytes);

	/* The speed made. */
	CHECK(made == speed);

	/* The guards are intact (only the first four bytes are the function's). */
	CHECK(guard_intact(&out));
	CHECK(out.bytes[4] == FILL);
	CHECK(out.bytes[5] == FILL);
	CHECK(out.bytes[6] == FILL);
	CHECK(out.bytes[7] == FILL);

	/* A speed of 0 leaves the bytes alone; a speed made writes them. */
	if (speed == 0U)
		CHECK(bytes_equal(out.bytes, blank, 4));
	else
		CHECK(bytes_equal(out.bytes, bytes, 4));
}

/* Makes a line setting. */
static struct tty_line_settings
make_line(
	unsigned char_bits,
	unsigned stop_bits,
	enum tty_line_parity parity,
	uint32_t baud,
	enum tty_line_flow flow)
{
	struct tty_line_settings line;

	/* Fills the fields. */
	line.char_bits = char_bits;
	line.stop_bits = stop_bits;
	line.parity = parity;
	line.baud = baud;
	line.flow = flow;

	/* Hands the line over. */
	return line;
}

/*
 * Runs the line coding with the output filled, and reports the items; the
 * coding is the buffer's seven bytes.
 */
static unsigned
run_coding(
	enum drv_pl2303_type type,
	const struct tty_line_settings *current,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct guarded *coding,
	struct tty_line_settings *result)
{
	unsigned taken;

	/* Fills the output. */
	guard_fill(coding);
	memset(result, 0x5a, sizeof(*result));

	/* Asks for the coding. */
	taken = drv_pl2303_line_coding(type, current, wanted, items, coding->bytes, result);

	/* The seven bytes are the function's: the guards and the eighth byte stay. */
	CHECK(guard_intact(coding));
	CHECK(coding->bytes[7] == FILL);

	/* Reports the items taken. */
	return taken;
}

/* Checks one classify: the error, and the type when it is 0 (the type is preset to HXD to see it unwritten). */
static void
test_classify_one(
	unsigned device_class,
	unsigned packet_size,
	unsigned usb_release,
	unsigned device_release,
	int hx_status,
	int expected_error,
	enum drv_pl2303_type expected_type)
{
	struct drv_pl2303_identity identity;
	enum drv_pl2303_type type;
	int error;

	/* Builds the descriptor fields. */
	identity.device_class = (uint8_t)device_class;
	identity.control_packet_size = (uint8_t)packet_size;
	identity.usb_release = (uint16_t)usb_release;
	identity.device_release = (uint16_t)device_release;

	/* Classifies with a preset type. */
	type = DRV_PL2303_TYPE_HXD;
	error = drv_pl2303_classify(&identity, hx_status, &type);

	/* The error. */
	CHECK(error == expected_error);

	/* The type: the answer on success, the preset on failure. */
	if (expected_error == 0)
		CHECK(type == expected_type);
	else
		CHECK(type == DRV_PL2303_TYPE_HXD);
}

/* Checks the telling of the types, branch by branch of the Linux 7.2 detection. */
static void
test_classify(void)
{
	static const unsigned usb200_g[] = {
		0x100U, 0x105U, 0x305U, 0x400U, 0x405U, 0x505U, 0x600U,
		0x605U, 0x700U, 0x705U, 0x905U, 0x1005U
	};
	struct drv_pl2303_identity identity;
	enum drv_pl2303_type type;
	size_t i;
	int hx;

	/* A device class of 0x02 is H, before anything else. */
	test_classify_one(0x02U, 0x40U, 0x200U, 0x300U, -1, 0, DRV_PL2303_TYPE_H);
	test_classify_one(0x02U, 0x40U, 0x110U, 0x400U, 1, 0, DRV_PL2303_TYPE_H);

	/* A control packet size other than 0x40 is H. */
	test_classify_one(0x00U, 0x08U, 0x110U, 0x300U, -1, 0, DRV_PL2303_TYPE_H);
	test_classify_one(0xffU, 0x20U, 0x200U, 0x100U, 1, 0, DRV_PL2303_TYPE_H);
	test_classify_one(0x00U, 0x41U, 0x200U, 0x500U, 1, 0, DRV_PL2303_TYPE_H);

	/* USB 1.1: 0x400 is HXD, anything else HX; 0x101 is read as 0x110. */
	test_classify_one(0x00U, 0x40U, 0x110U, 0x300U, -1, 0, DRV_PL2303_TYPE_HX);
	test_classify_one(0x00U, 0x40U, 0x110U, 0x400U, -1, 0, DRV_PL2303_TYPE_HXD);
	test_classify_one(0x00U, 0x40U, 0x110U, 0x202U, -1, 0, DRV_PL2303_TYPE_HX);
	test_classify_one(0x00U, 0x40U, 0x101U, 0x400U, -1, 0, DRV_PL2303_TYPE_HXD);
	test_classify_one(0x00U, 0x40U, 0x101U, 0x300U, 0, 0, DRV_PL2303_TYPE_HX);
	test_classify_one(0x00U, 0x40U, 0x101U, 0x000U, 1, 0, DRV_PL2303_TYPE_HX);

	/* USB 2.0, the releases that are G whatever the probe says. */
	for (i = 0; i < sizeof(usb200_g) / sizeof(usb200_g[0]); i++) {
		for (hx = -1; hx <= 1; hx++)
			test_classify_one(0x00U, 0x40U, 0x200U, usb200_g[i], hx, 0, DRV_PL2303_TYPE_G);
	}

	/* USB 2.0 release 0x300: the probe decides, and not asked is EAGAIN (the type is not written). */
	test_classify_one(0x00U, 0x40U, 0x200U, 0x300U, -1, EAGAIN, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x300U, 1, 0, DRV_PL2303_TYPE_TA);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x300U, 0, 0, DRV_PL2303_TYPE_G);

	/* Any other value of the probe is taken as not asked. */
	test_classify_one(0x00U, 0x40U, 0x200U, 0x300U, 2, EAGAIN, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x500U, -5, EAGAIN, DRV_PL2303_TYPE_G);

	/* USB 2.0 release 0x500: the same with TB. */
	test_classify_one(0x00U, 0x40U, 0x200U, 0x500U, -1, EAGAIN, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x500U, 1, 0, DRV_PL2303_TYPE_TB);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x500U, 0, 0, DRV_PL2303_TYPE_G);

	/* Releases of no known chip, and USB releases of no known chip. */
	test_classify_one(0x00U, 0x40U, 0x200U, 0x800U, 1, ENODEV, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x000U, 1, ENODEV, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x200U, 0x301U, 1, ENODEV, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x300U, 0x300U, 1, ENODEV, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x100U, 0x300U, 1, ENODEV, DRV_PL2303_TYPE_G);
	test_classify_one(0x00U, 0x40U, 0x000U, 0x000U, 1, ENODEV, DRV_PL2303_TYPE_G);

	/* A NULL pointer is EINVAL, and the type is not written. */
	identity.device_class = 0;
	identity.control_packet_size = 0x40U;
	identity.usb_release = 0x110U;
	identity.device_release = 0x300U;
	type = DRV_PL2303_TYPE_TB;
	CHECK(drv_pl2303_classify(NULL, 0, &type) == EINVAL);
	CHECK(type == DRV_PL2303_TYPE_TB);
	CHECK(drv_pl2303_classify(&identity, 0, NULL) == EINVAL);
}

/* Checks the table of what each type can do. */
static void
test_type_info(void)
{
	static const char *const names[DRV_PL2303_TYPES] = { "H", "HX", "TA", "TB", "HXD", "G" };
	static const uint32_t maxima[DRV_PL2303_TYPES] = { 1228800U, 6000000U, 6000000U, 12000000U, 12000000U, 12000000U };
	static const unsigned divisors[DRV_PL2303_TYPES] = {
		DRV_PL2303_DIVISORS_STANDARD, DRV_PL2303_DIVISORS_STANDARD,
		DRV_PL2303_DIVISORS_ALTERNATE, DRV_PL2303_DIVISORS_ALTERNATE,
		DRV_PL2303_DIVISORS_STANDARD, DRV_PL2303_DIVISORS_NONE
	};
	const struct drv_pl2303_type_info *info;
	unsigned i;

	/* Each of the six types. */
	for (i = 0; i < DRV_PL2303_TYPES; i++) {
		info = drv_pl2303_type_info((enum drv_pl2303_type)i);
		CHECK(info != NULL);
		if (info == NULL)
			continue;
		CHECK(strcmp(info->name, names[i]) == 0);
		CHECK(info->baud_max == maxima[i]);
		CHECK(info->divisors == divisors[i]);

		/* Only H is legacy, and only G has its own registers. */
		CHECK((info->legacy != 0U) == (i == (unsigned)DRV_PL2303_TYPE_H));
		CHECK((info->register_g != 0U) == (i == (unsigned)DRV_PL2303_TYPE_G));
	}

	/* A value outside the enum has no entry. */
	CHECK(drv_pl2303_type_info((enum drv_pl2303_type)6) == NULL);
	CHECK(drv_pl2303_type_info((enum drv_pl2303_type)255) == NULL);
}

/* Checks the coding of a speed on the values worked out by hand. */
static void
test_encode(void)
{
	static const uint8_t hx_115200[4] = { 0x00, 0xc2, 0x01, 0x00 };
	static const uint8_t hx_250000[4] = { 0x80, 0x03, 0x00, 0x80 };
	static const uint8_t ta_250000[4] = { 0x00, 0x06, 0x00, 0x80 };
	static const uint8_t g_250000[4] = { 0x90, 0xd0, 0x03, 0x00 };
	static const uint8_t hx_3500000[4] = { 0x6d, 0x00, 0x00, 0x80 };
	static const uint8_t h_1228800[4] = { 0x00, 0xc0, 0x12, 0x00 };
	static const uint8_t tb_11700000[4] = { 0x20, 0x00, 0x00, 0x80 };
	static const uint8_t hx_300[4] = { 0x2c, 0x01, 0x00, 0x00 };
	static const uint8_t hx_110[4] = { 0xd5, 0x0e, 0x00, 0x80 };
	static const uint8_t hx_6000000[4] = { 0x80, 0x8d, 0x5b, 0x00 };
	static const uint8_t g_100[4] = { 0x64, 0x00, 0x00, 0x00 };
	static const uint8_t g_75[4] = { 0x4b, 0x00, 0x00, 0x00 };
	static const uint8_t g_12000000[4] = { 0x00, 0x1b, 0xb7, 0x00 };
	static const uint8_t ta_75[4] = { 0x4b, 0x00, 0x00, 0x00 };
	static const uint8_t ta_100[4] = { 0x53, 0xa7, 0x01, 0x80 };
	static const uint8_t hx_76[4] = { 0x34, 0x0f, 0x00, 0x80 };
	static const uint8_t ta_76[4] = { 0xd1, 0xc4, 0x00, 0x80 };
	static const uint8_t hx_5900000[4] = { 0x41, 0x00, 0x00, 0x80 };
	static const uint8_t h_1000000[4] = { 0x80, 0x01, 0x00, 0x80 };
	static const uint8_t hxd_11000000[4] = { 0x22, 0x00, 0x00, 0x80 };
	static const uint8_t hxd_11650486[4] = { 0x20, 0x00, 0x00, 0x80 };
	uint8_t scratch[4];

	/* The rows of the table of expected values (HX, TA, G, H). */
	expect_encode(DRV_PL2303_TYPE_HX, 115200U, 115200U, hx_115200);
	expect_encode(DRV_PL2303_TYPE_HX, 250000U, 250000U, hx_250000);
	expect_encode(DRV_PL2303_TYPE_TA, 250000U, 250000U, ta_250000);
	expect_encode(DRV_PL2303_TYPE_G, 250000U, 250000U, g_250000);

	/* 384e6 / 3.5e6 = 109 (0x6d); 384e6 / 109 = 3522935, 0.66% off, so taken. */
	expect_encode(DRV_PL2303_TYPE_HX, 3500000U, 3522935U, hx_3500000);

	/* Below the lowest speed and above the type's highest: not sent. */
	expect_encode(DRV_PL2303_TYPE_HX, 50U, 0U, NULL);
	expect_encode(DRV_PL2303_TYPE_HX, 7000000U, 0U, NULL);

	/* H: the highest speed itself is sent as it is; one more is not sent. */
	expect_encode(DRV_PL2303_TYPE_H, 1228800U, 1228800U, h_1228800);
	expect_encode(DRV_PL2303_TYPE_H, 1228801U, 0U, NULL);

	/* TB 11640000: the mantissa is 32 (32.99 floored), making 12000000, 3.09% off: not sent. */
	expect_encode(DRV_PL2303_TYPE_TB, 11640000U, 0U, NULL);

	/* TB and HXD 11700000: the mantissa is 32, making 12000000, 2.56% off: sent. */
	expect_encode(DRV_PL2303_TYPE_TB, 11700000U, 12000000U, tb_11700000);
	expect_encode(DRV_PL2303_TYPE_HXD, 11700000U, 12000000U, tb_11700000);
	expect_encode(DRV_PL2303_TYPE_HXD, 11640000U, 0U, NULL);

	/*
	 * The 3% boundary with a mantissa of 32 making 12000000: the speed
	 * must be at least 12000000 / 1.03 = 11650485.4, so 11650485 is not
	 * sent and 11650486 is.
	 */
	expect_encode(DRV_PL2303_TYPE_TB, 11650485U, 0U, NULL);
	expect_encode(DRV_PL2303_TYPE_TB, 11650486U, 12000000U, hxd_11650486);
	expect_encode(DRV_PL2303_TYPE_HXD, 11650485U, 0U, NULL);
	expect_encode(DRV_PL2303_TYPE_HXD, 11650486U, 12000000U, hxd_11650486);

	/* A mantissa of 34 (34.9 floored) makes 11294117, 2.67% off 11000000: sent. */
	expect_encode(DRV_PL2303_TYPE_HXD, 11000000U, 11294117U, hxd_11000000);

	/* A table speed and a speed in the middle of the HX range. */
	expect_encode(DRV_PL2303_TYPE_HX, 300U, 300U, hx_300);
	expect_encode(DRV_PL2303_TYPE_HX, 6000000U, 6000000U, hx_6000000);

	/* 384e6 / 5.9e6 = 65 (0x41); 384e6 / 65 = 5907692, 0.13% off. */
	expect_encode(DRV_PL2303_TYPE_HX, 5900000U, 5907692U, hx_5900000);

	/*
	 * HX 110: 384e6 / 110 = 3490909, divided by 4 seven times is 213
	 * (0xd5), exponent 7; 384e6 / 213 = 1802816, shifted right by 14 is 110.
	 */
	expect_encode(DRV_PL2303_TYPE_HX, 110U, 110U, hx_110);

	/* HX 76: the mantissa 308 (0x134) has a bit above the low byte: 0x34, (7 << 1) | 1. */
	expect_encode(DRV_PL2303_TYPE_HX, 76U, 76U, hx_76);

	/* H 1000000: 384e6 / 1e6 = 384 (0x180): 0x80, 1. */
	expect_encode(DRV_PL2303_TYPE_H, 1000000U, 1000000U, h_1000000);

	/* G sends every speed from 75 to 12000000 itself and nothing else. */
	expect_encode(DRV_PL2303_TYPE_G, 100U, 100U, g_100);
	expect_encode(DRV_PL2303_TYPE_G, 75U, 75U, g_75);
	expect_encode(DRV_PL2303_TYPE_G, 74U, 0U, NULL);
	expect_encode(DRV_PL2303_TYPE_G, 0U, 0U, NULL);
	expect_encode(DRV_PL2303_TYPE_G, 12000000U, 12000000U, g_12000000);
	expect_encode(DRV_PL2303_TYPE_G, 12000001U, 0U, NULL);
	expect_encode(DRV_PL2303_TYPE_G, 0xffffffffU, 0U, NULL);

	/* TA: a table speed is sent as it is. */
	expect_encode(DRV_PL2303_TYPE_TA, 75U, 75U, ta_75);

	/*
	 * TA 100: 384e6 / 100 = 3840000, halved 11 times is 1875 (0x753):
	 * 0x53, ((11 & ~1) << 4) | 7 = 0xa7, 11 & 1 = 1; 384e6 / 1875 = 204800,
	 * shifted right by 11 is 100.
	 */
	expect_encode(DRV_PL2303_TYPE_TA, 100U, 100U, ta_100);

	/*
	 * TA 76: 5052631 halved 12 times is 1233 (0x4d1): 0xd1,
	 * (12 << 4) | 4 = 0xc4, 0; 384e6 / 1233 = 311435, shifted right by 12
	 * is 76.
	 */
	expect_encode(DRV_PL2303_TYPE_TA, 76U, 76U, ta_76);

	/* A type outside the enum sends nothing, and the output is left alone. */
	expect_encode((enum drv_pl2303_type)6, 9600U, 0U, NULL);
	expect_encode((enum drv_pl2303_type)200, 115200U, 0U, NULL);

	/* The bytes beyond a divisor's form: a table speed has the flag clear. */
	CHECK(drv_pl2303_encode_baud(DRV_PL2303_TYPE_TB, 12000000U, scratch) == 12000000U);
	CHECK(scratch[0] == 0x20U);
	CHECK(scratch[1] == 0x00U);
	CHECK(scratch[2] == 0x00U);
	CHECK(scratch[3] == 0x80U);
}

/* Checks the line coding on the values worked out by hand. */
static void
test_line_coding(void)
{
	static const uint8_t line_9600_8n1[7] = { 0x80, 0x25, 0x00, 0x00, 0x00, 0x00, 0x08 };
	static const uint8_t line_115200_7e2[7] = { 0x00, 0xc2, 0x01, 0x00, 0x02, 0x02, 0x07 };
	static const uint8_t line_9600_5_15[7] = { 0x80, 0x25, 0x00, 0x00, 0x01, 0x00, 0x05 };
	static const uint8_t line_9600_8o1[7] = { 0x80, 0x25, 0x00, 0x00, 0x00, 0x01, 0x08 };
	static const uint8_t line_9600_8n2[7] = { 0x80, 0x25, 0x00, 0x00, 0x02, 0x00, 0x08 };
	static const uint8_t line_3500000[7] = { 0x6d, 0x00, 0x00, 0x80, 0x00, 0x00, 0x08 };
	static const uint8_t line_tb_11700000[7] = { 0x20, 0x00, 0x00, 0x80, 0x00, 0x00, 0x08 };
	static const uint8_t line_g_250000[7] = { 0x90, 0xd0, 0x03, 0x00, 0x00, 0x00, 0x08 };
	static const uint8_t line_g_12000000[7] = { 0x00, 0x1b, 0xb7, 0x00, 0x00, 0x00, 0x08 };
	struct tty_line_settings current;
	struct tty_line_settings wanted;
	struct tty_line_settings result;
	struct tty_line_settings alias;
	struct guarded coding;
	unsigned taken;

	/* The current line: 9600, 8 bits, 1 stop bit, no parity, no flow. */
	current = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);

	/* HX: every item of 115200 7E2 is taken, and the line is coded. */
	wanted = make_line(7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_RTSCTS);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted,
	    TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY | TTY_LINE_ITEM_BAUD,
	    &coding, &result);
	CHECK(taken == (TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY | TTY_LINE_ITEM_BAUD));
	CHECK(bytes_equal(coding.bytes, line_115200_7e2, 7));
	CHECK(result.char_bits == 7U);
	CHECK(result.stop_bits == 2U);
	CHECK(result.parity == TTY_LINE_PARITY_EVEN);
	CHECK(result.baud == 115200U);
	CHECK(result.flow == TTY_LINE_FLOW_NONE);

	/* 5 data bits with 2 stop bits: the chip's 1.5 stop bits, byte 4 is 1. */
	wanted = make_line(5U, 2U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted,
	    TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS, &coding, &result);
	CHECK(taken == (TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS));
	CHECK(bytes_equal(coding.bytes, line_9600_5_15, 7));
	CHECK(result.char_bits == 5U);
	CHECK(result.stop_bits == 2U);
	CHECK(result.baud == 9600U);

	/* Only the 8 bits of the current line: it is coded as it is, nothing is taken. */
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, 0U, &coding, &result);
	CHECK(taken == 0U);
	CHECK(bytes_equal(coding.bytes, line_9600_8n1, 7));
	CHECK(result.char_bits == 8U);
	CHECK(result.stop_bits == 1U);

	/* Odd parity is 1 in byte 5 (the terminal's enum has even first); 2 stop bits with 8 data bits is 2. */
	wanted = make_line(8U, 1U, TTY_LINE_PARITY_ODD, 9600U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_PARITY, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_PARITY);
	CHECK(bytes_equal(coding.bytes, line_9600_8o1, 7));
	wanted = make_line(8U, 2U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_STOP_BITS, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_STOP_BITS);
	CHECK(bytes_equal(coding.bytes, line_9600_8n2, 7));

	/* A character size of 9 or 4 is not taken, one of 5 and one of 8 are. */
	wanted = make_line(9U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_CHAR_BITS, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.char_bits == 8U);
	CHECK(coding.bytes[6] == 8U);
	wanted.char_bits = 4U;
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_CHAR_BITS, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.char_bits == 8U);
	wanted.char_bits = 0xffffffffU;
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_CHAR_BITS, &coding, &result);
	CHECK(taken == 0U);
	wanted.char_bits = 6U;
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_CHAR_BITS, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_CHAR_BITS);
	CHECK(coding.bytes[6] == 6U);

	/* Stop bits of 3 or 0 are not taken. */
	wanted = make_line(8U, 3U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_STOP_BITS, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.stop_bits == 1U);
	wanted.stop_bits = 0U;
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_STOP_BITS, &coding, &result);
	CHECK(taken == 0U);

	/* A parity outside the enum is not taken. */
	wanted = make_line(8U, 1U, (enum tty_line_parity)3, 9600U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_PARITY, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.parity == TTY_LINE_PARITY_NONE);
	CHECK(coding.bytes[5] == 0U);

	/* HX 7000000 is above its highest: not taken, coded at the current 9600. */
	wanted = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 7000000U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.baud == 9600U);
	CHECK(bytes_equal(coding.bytes, line_9600_8n1, 7));

	/* HX 3500000 is taken as asked, though the chip makes 3522935. */
	wanted.baud = 3500000U;
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(result.baud == 3500000U);
	CHECK(bytes_equal(coding.bytes, line_3500000, 7));

	/* TB 11640000 is more than 3% off: not taken.  TB 11700000 is taken, the speed asked is reported. */
	wanted.baud = 11640000U;
	taken = run_coding(DRV_PL2303_TYPE_TB, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.baud == 9600U);
	CHECK(bytes_equal(coding.bytes, line_9600_8n1, 7));
	wanted.baud = 11700000U;
	taken = run_coding(DRV_PL2303_TYPE_TB, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(result.baud == 11700000U);
	CHECK(bytes_equal(coding.bytes, line_tb_11700000, 7));
	taken = run_coding(DRV_PL2303_TYPE_HXD, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(result.baud == 11700000U);
	CHECK(bytes_equal(coding.bytes, line_tb_11700000, 7));
	wanted.baud = 11640000U;
	taken = run_coding(DRV_PL2303_TYPE_HXD, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == 0U);

	/* The flow item is never taken, and the flow of the result is the current one. */
	wanted = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_RTSCTS);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, TTY_LINE_ITEM_FLOW, &coding, &result);
	CHECK(taken == 0U);
	CHECK(bytes_equal(coding.bytes, line_9600_8n1, 7));
	CHECK(result.flow == TTY_LINE_FLOW_NONE);
	alias = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_RTSCTS);
	wanted.flow = TTY_LINE_FLOW_NONE;
	taken = run_coding(DRV_PL2303_TYPE_HX, &alias, &wanted, TTY_LINE_ITEM_FLOW, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.flow == TTY_LINE_FLOW_RTSCTS);

	/* Bits of items that are not items are ignored. */
	wanted = make_line(7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &current, &wanted, 0xffffffe0U, &coding, &result);
	CHECK(taken == 0U);
	CHECK(bytes_equal(coding.bytes, line_9600_8n1, 7));

	/* A current speed of 0 is coded at 9600 and the speed is reported as changed. */
	alias = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 0U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &alias, &wanted, 0U, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(result.baud == 9600U);
	CHECK(bytes_equal(coding.bytes, line_9600_8n1, 7));

	/* A current speed above the type's highest is the same. */
	alias = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 7000000U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &alias, &wanted, 0U, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(result.baud == 9600U);

	/* A current speed the chip can make is coded as it is, and nothing is reported. */
	alias = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 3500000U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_HX, &alias, &wanted, 0U, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.baud == 3500000U);
	CHECK(bytes_equal(coding.bytes, line_3500000, 7));

	/* The result may be the current line itself. */
	alias = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	guard_fill(&coding);
	taken = drv_pl2303_line_coding(DRV_PL2303_TYPE_HX, &alias, &wanted,
	    TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_STOP_BITS | TTY_LINE_ITEM_PARITY | TTY_LINE_ITEM_BAUD,
	    coding.bytes, &alias);
	CHECK(taken == 0xfU);
	CHECK(bytes_equal(coding.bytes, line_115200_7e2, 7));
	CHECK(alias.baud == 115200U);
	CHECK(alias.char_bits == 7U);

	/* G takes 250000 and 12000000 as they are, and not 74. */
	wanted = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 250000U, TTY_LINE_FLOW_NONE);
	taken = run_coding(DRV_PL2303_TYPE_G, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(bytes_equal(coding.bytes, line_g_250000, 7));
	wanted.baud = 12000000U;
	taken = run_coding(DRV_PL2303_TYPE_G, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == TTY_LINE_ITEM_BAUD);
	CHECK(bytes_equal(coding.bytes, line_g_12000000, 7));
	wanted.baud = 74U;
	taken = run_coding(DRV_PL2303_TYPE_G, &current, &wanted, TTY_LINE_ITEM_BAUD, &coding, &result);
	CHECK(taken == 0U);
	CHECK(result.baud == 9600U);

	/* A type outside the enum takes nothing and writes nothing. */
	guard_fill(&coding);
	memset(&result, 0x5a, sizeof(result));
	taken = drv_pl2303_line_coding((enum drv_pl2303_type)6, &current, &wanted, 0xfU, coding.bytes, &result);
	CHECK(taken == 0U);
	CHECK(coding.bytes[0] == FILL);
	CHECK(coding.bytes[6] == FILL);
	CHECK(result.baud == 0x5a5a5a5aU);
}

/* Checks the flow control request. */
static void
test_flow(void)
{
	uint16_t reg;
	uint8_t mask;
	uint8_t value;

	/* G keeps it in register 0x0a: mask 0x1c, 0x1c for none and 0x18 for RTS/CTS. */
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_G, TTY_LINE_FLOW_NONE, &reg, &mask, &value) == 0);
	CHECK(reg == 0x0aU);
	CHECK(mask == 0x1cU);
	CHECK(value == 0x1cU);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_G, TTY_LINE_FLOW_RTSCTS, &reg, &mask, &value) == 0);
	CHECK(reg == 0x0aU);
	CHECK(mask == 0x1cU);
	CHECK(value == 0x18U);

	/* HX: register 0, mask 0xf0, 0x60 for RTS/CTS and 0 for none. */
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HX, TTY_LINE_FLOW_RTSCTS, &reg, &mask, &value) == 0);
	CHECK(reg == 0x00U);
	CHECK(mask == 0xf0U);
	CHECK(value == 0x60U);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HX, TTY_LINE_FLOW_NONE, &reg, &mask, &value) == 0);
	CHECK(reg == 0x00U);
	CHECK(mask == 0xf0U);
	CHECK(value == 0x00U);

	/* H: 0x40 for RTS/CTS; the others of the HX class: 0x60. */
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_H, TTY_LINE_FLOW_RTSCTS, &reg, &mask, &value) == 0);
	CHECK(reg == 0x00U);
	CHECK(mask == 0xf0U);
	CHECK(value == 0x40U);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_H, TTY_LINE_FLOW_NONE, &reg, &mask, &value) == 0);
	CHECK(value == 0x00U);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_TA, TTY_LINE_FLOW_RTSCTS, &reg, &mask, &value) == 0);
	CHECK(value == 0x60U);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_TB, TTY_LINE_FLOW_RTSCTS, &reg, &mask, &value) == 0);
	CHECK(value == 0x60U);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HXD, TTY_LINE_FLOW_RTSCTS, &reg, &mask, &value) == 0);
	CHECK(value == 0x60U);

	/* A flow or a type outside its enum is EINVAL and nothing is written. */
	reg = 0x1234U;
	mask = 0x56U;
	value = 0x78U;
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HX, (enum tty_line_flow)2, &reg, &mask, &value) == EINVAL);
	CHECK(drv_pl2303_flow_request((enum drv_pl2303_type)6, TTY_LINE_FLOW_NONE, &reg, &mask, &value) == EINVAL);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_G, (enum tty_line_flow)7, &reg, &mask, &value) == EINVAL);
	CHECK(reg == 0x1234U);
	CHECK(mask == 0x56U);
	CHECK(value == 0x78U);

	/* A NULL pointer is EINVAL. */
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HX, TTY_LINE_FLOW_NONE, NULL, &mask, &value) == EINVAL);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HX, TTY_LINE_FLOW_NONE, &reg, NULL, &value) == EINVAL);
	CHECK(drv_pl2303_flow_request(DRV_PL2303_TYPE_HX, TTY_LINE_FLOW_NONE, &reg, &mask, NULL) == EINVAL);
}

/* Checks the finding of the status byte and its lines. */
static void
test_status(void)
{
	uint8_t data[10];
	uint8_t status;
	size_t i;

	/* A transfer of 10 bytes with 0x8b at index 8: the status of the normal adapters. */
	for (i = 0; i < sizeof(data); i++)
		data[i] = (uint8_t)(0x10U + i);
	data[8] = 0x8bU;
	status = FILL;
	CHECK(drv_pl2303_status_byte(0U, data, 10, &status) == 0);
	CHECK(status == 0x8bU);

	/* The quirks that do not move the byte are ignored. */
	status = FILL;
	CHECK(drv_pl2303_status_byte(DRV_PL2303_QUIRK_SPLIT_INTERRUPT | DRV_PL2303_QUIRK_NO_BREAK, data, 10, &status) == 0);
	CHECK(status == 0x8bU);

	/* A transfer of 9 bytes just reaches it. */
	status = FILL;
	CHECK(drv_pl2303_status_byte(0U, data, 9, &status) == 0);
	CHECK(status == 0x8bU);

	/* A transfer of 8 bytes does not: EINVAL, and the status is not written. */
	status = FILL;
	CHECK(drv_pl2303_status_byte(0U, data, 8, &status) == EINVAL);
	CHECK(status == FILL);
	CHECK(drv_pl2303_status_byte(0U, data, 0, &status) == EINVAL);
	CHECK(status == FILL);

	/* The status-first adapters: byte 0, and one byte is enough. */
	data[0] = 0x80U;
	status = FILL;
	CHECK(drv_pl2303_status_byte(DRV_PL2303_QUIRK_STATUS_FIRST, data, 1, &status) == 0);
	CHECK(status == 0x80U);
	CHECK(drv_pl2303_status_byte(DRV_PL2303_QUIRK_STATUS_FIRST | DRV_PL2303_QUIRK_NO_BREAK, data, 10, &status) == 0);
	CHECK(status == 0x80U);
	status = FILL;
	CHECK(drv_pl2303_status_byte(DRV_PL2303_QUIRK_STATUS_FIRST, data, 0, &status) == EINVAL);
	CHECK(status == FILL);

	/* A NULL data or status is EINVAL, even for a length of 0. */
	CHECK(drv_pl2303_status_byte(0U, NULL, 0, &status) == EINVAL);
	CHECK(drv_pl2303_status_byte(0U, NULL, 10, &status) == EINVAL);
	CHECK(drv_pl2303_status_byte(0U, data, 10, NULL) == EINVAL);
	CHECK(status == FILL);

	/* The lines: 0x8b is DCD, DSR, RI and CTS, which is 0x040 | 0x100 | 0x080 | 0x020 = 0x1e0. */
	CHECK(drv_pl2303_status_lines(0x8bU) == 0x1e0U);
	CHECK(drv_pl2303_status_lines(0x8bU) == (TTY_MODEM_DCD | TTY_MODEM_DSR | TTY_MODEM_RI | TTY_MODEM_CTS));

	/* 0x74 holds only the error bits (and 0x04, 0x10, 0x20, 0x40): no line. */
	CHECK(drv_pl2303_status_lines(0x74U) == 0U);
	CHECK(drv_pl2303_status_lines(0x00U) == 0U);

	/* One bit each. */
	CHECK(drv_pl2303_status_lines(0x01U) == TTY_MODEM_DCD);
	CHECK(drv_pl2303_status_lines(0x02U) == TTY_MODEM_DSR);
	CHECK(drv_pl2303_status_lines(0x08U) == TTY_MODEM_RI);
	CHECK(drv_pl2303_status_lines(0x80U) == TTY_MODEM_CTS);
	CHECK(drv_pl2303_status_lines(0xffU) == 0x1e0U);
}

/* Checks the error of each received byte. */
static void
test_byte_error(void)
{
	static const uint8_t break_data[2] = { 0x41, 0x00 };
	static const uint8_t plain_data[2] = { 0x41, 0x42 };
	static const uint8_t nul_data[2] = { 0x00, 0x00 };
	size_t i;

	/* A break marks a last NUL byte only. */
	CHECK(drv_pl2303_byte_error(0x04U, 0, 2, break_data[0]) == TTY_LINE_ERROR_NONE);
	CHECK(drv_pl2303_byte_error(0x04U, 1, 2, break_data[1]) == TTY_LINE_ERROR_BREAK);

	/* A break with a last byte that is not NUL is dropped. */
	CHECK(drv_pl2303_byte_error(0x04U, 0, 2, plain_data[0]) == TTY_LINE_ERROR_NONE);
	CHECK(drv_pl2303_byte_error(0x04U, 1, 2, plain_data[1]) == TTY_LINE_ERROR_NONE);

	/* A NUL in the middle is not the break's byte. */
	CHECK(drv_pl2303_byte_error(0x04U, 0, 2, nul_data[0]) == TTY_LINE_ERROR_NONE);
	CHECK(drv_pl2303_byte_error(0x04U, 1, 2, nul_data[1]) == TTY_LINE_ERROR_BREAK);

	/* A parity error marks every byte. */
	for (i = 0; i < 3; i++)
		CHECK(drv_pl2303_byte_error(0x20U, i, 3, (uint8_t)(0x30U + i)) == TTY_LINE_ERROR_PARITY);

	/* A framing error marks every byte. */
	for (i = 0; i < 3; i++)
		CHECK(drv_pl2303_byte_error(0x10U, i, 3, (uint8_t)(0x30U + i)) == TTY_LINE_ERROR_FRAMING);

	/* An overrun marks the first byte only. */
	CHECK(drv_pl2303_byte_error(0x40U, 0, 2, 0x41U) == TTY_LINE_ERROR_OVERRUN);
	CHECK(drv_pl2303_byte_error(0x40U, 1, 2, 0x42U) == TTY_LINE_ERROR_NONE);

	/* Parity wins over framing. */
	CHECK(drv_pl2303_byte_error(0x30U, 0, 2, 0x41U) == TTY_LINE_ERROR_PARITY);
	CHECK(drv_pl2303_byte_error(0x30U, 1, 2, 0x42U) == TTY_LINE_ERROR_PARITY);

	/* Parity wins over an overrun, and framing over an overrun. */
	CHECK(drv_pl2303_byte_error(0x60U, 0, 2, 0x41U) == TTY_LINE_ERROR_PARITY);
	CHECK(drv_pl2303_byte_error(0x50U, 0, 2, 0x41U) == TTY_LINE_ERROR_FRAMING);

	/* A break with an overrun: a last NUL is the break, and any other byte is judged by the rest. */
	CHECK(drv_pl2303_byte_error(0x44U, 0, 1, 0x00U) == TTY_LINE_ERROR_BREAK);
	CHECK(drv_pl2303_byte_error(0x44U, 0, 1, 0x41U) == TTY_LINE_ERROR_OVERRUN);
	CHECK(drv_pl2303_byte_error(0x44U, 0, 2, 0x00U) == TTY_LINE_ERROR_OVERRUN);
	CHECK(drv_pl2303_byte_error(0x44U, 1, 2, 0x00U) == TTY_LINE_ERROR_BREAK);
	CHECK(drv_pl2303_byte_error(0x44U, 1, 2, 0x41U) == TTY_LINE_ERROR_NONE);

	/* A break with a framing error (a break shows as one): the bytes that are not the break's are framing errors. */
	CHECK(drv_pl2303_byte_error(0x14U, 0, 2, 0x41U) == TTY_LINE_ERROR_FRAMING);
	CHECK(drv_pl2303_byte_error(0x14U, 1, 2, 0x00U) == TTY_LINE_ERROR_BREAK);

	/* Bits that are not line errors give nothing. */
	CHECK(drv_pl2303_byte_error(0x00U, 0, 1, 0x00U) == TTY_LINE_ERROR_NONE);
	CHECK(drv_pl2303_byte_error(0x8bU, 0, 1, 0x00U) == TTY_LINE_ERROR_NONE);

	/* An index of length or more gives nothing, whatever the errors. */
	CHECK(drv_pl2303_byte_error(0x7cU, 2, 2, 0x00U) == TTY_LINE_ERROR_NONE);
	CHECK(drv_pl2303_byte_error(0x7cU, 5, 2, 0x00U) == TTY_LINE_ERROR_NONE);
	CHECK(drv_pl2303_byte_error(0x7cU, 0, 0, 0x00U) == TTY_LINE_ERROR_NONE);
}

/* Checks the startup steps of the types. */
static void
test_startup(void)
{
	static const struct drv_pl2303_vendor_step expected[11] = {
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
	const struct drv_pl2303_vendor_step *steps;
	enum drv_pl2303_type type;
	unsigned count;
	unsigned i;
	unsigned last_index;

	/* Every type but G has 11 steps in the order of the Linux 7.2 startup. */
	for (type = DRV_PL2303_TYPE_H; type <= DRV_PL2303_TYPE_G; type++) {
		count = 99U;
		steps = drv_pl2303_startup_steps(type, &count);
		if (type == DRV_PL2303_TYPE_G) {
			/* G has none. */
			CHECK(steps == NULL);
			CHECK(count == 0U);
			continue;
		}
		CHECK(steps != NULL);
		CHECK(count == 11U);
		if (steps == NULL || count != 11U)
			continue;

		/* The first ten steps are the same for all of them. */
		for (i = 0; i < 10U; i++) {
			CHECK(steps[i].write == expected[i].write);
			CHECK(steps[i].value == expected[i].value);
			CHECK(steps[i].index == expected[i].index);
		}

		/* The last writes 0x24 on H and 0x44 on the rest. */
		last_index = 0x44U;
		if (type == DRV_PL2303_TYPE_H)
			last_index = 0x24U;
		CHECK(steps[10].write == 1U);
		CHECK(steps[10].value == 0x0002U);
		CHECK(steps[10].index == last_index);

		/* A count that is NULL is allowed. */
		CHECK(drv_pl2303_startup_steps(type, NULL) == steps);
	}

	/* A type outside the enum has none, and the count is 0. */
	count = 99U;
	CHECK(drv_pl2303_startup_steps((enum drv_pl2303_type)6, &count) == NULL);
	CHECK(count == 0U);
	CHECK(drv_pl2303_startup_steps((enum drv_pl2303_type)6, NULL) == NULL);
	CHECK(drv_pl2303_startup_steps(DRV_PL2303_TYPE_G, NULL) == NULL);
}

/* Checks the drain time on values worked out by hand. */
static void
test_drain(void)
{
	struct tty_line_settings line;

	/* 9600 8N1: frame 10 bits, 256 * 10 * 1000 / 9600 = 266.67, rounded up to 267. */
	line = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 9600U, TTY_LINE_FLOW_NONE);
	CHECK(drv_pl2303_drain_ms(&line) == 267U);

	/* 115200 7E2: frame 11 bits, 256 * 11 * 1000 / 115200 = 24.44, rounded up to 25. */
	line = make_line(7U, 2U, TTY_LINE_PARITY_EVEN, 115200U, TTY_LINE_FLOW_NONE);
	CHECK(drv_pl2303_drain_ms(&line) == 25U);

	/* Odd parity counts the same bit as even. */
	line.parity = TTY_LINE_PARITY_ODD;
	CHECK(drv_pl2303_drain_ms(&line) == 25U);

	/* A speed of 0 has no time. */
	line.baud = 0U;
	CHECK(drv_pl2303_drain_ms(&line) == 0U);

	/* 75 8N1: 256 * 10 * 1000 / 75 = 34133.33, rounded up to 34134. */
	line = make_line(8U, 1U, TTY_LINE_PARITY_NONE, 75U, TTY_LINE_FLOW_NONE);
	CHECK(drv_pl2303_drain_ms(&line) == 34134U);

	/* An exact division is not rounded up: 2560000 / 2560000 = 1; one more is still 1; one less is 2. */
	line.baud = 2560000U;
	CHECK(drv_pl2303_drain_ms(&line) == 1U);
	line.baud = 2560001U;
	CHECK(drv_pl2303_drain_ms(&line) == 1U);
	line.baud = 2559999U;
	CHECK(drv_pl2303_drain_ms(&line) == 2U);

	/* A time that does not fit an unsigned is the largest unsigned, with no overflow on the way. */
	line = make_line(0xffffffffU, 0xffffffffU, TTY_LINE_PARITY_EVEN, 1U, TTY_LINE_FLOW_NONE);
	CHECK(drv_pl2303_drain_ms(&line) == ~0U);
	line.baud = 0xffffffffU;
	CHECK(drv_pl2303_drain_ms(&line) != 0U);
}

/* Runs the random checks. */
static void
test_random(void)
{
	/* The speed coding and the line coding, each on a fixed random sequence. */
	test_random_encode();
	test_random_coding();
}

/* Chooses a speed of a mix that covers the ranges that matter. */
static uint32_t
random_speed(void)
{
	unsigned kind;
	uint32_t value;

	/* Picks a kind of speed. */
	kind = next_random() % 8U;
	value = next_random();
	if (kind == 0U)
		return value;
	if (kind == 1U)
		return value % 13000000U;
	if (kind == 2U)
		return value % 200000U;
	if (kind == 3U)
		return value >> (next_random() % 32U);
	if (kind == 4U)
		return direct_table[value % (sizeof(direct_table) / sizeof(direct_table[0]))] + (next_random() % 5U) - 2U;
	if (kind == 5U)
		return 11000000U + value % 1100000U;
	if (kind == 6U)
		return 60U + value % 40U;

	/* The edges of the ranges. */
	return type_limit((enum drv_pl2303_type)(value % 6U)) + (next_random() % 5U) - 2U;
}

/*
 * Encodes random speeds on every type, decodes the four bytes with the
 * test's own reading of the layout, and checks the speed against the
 * speed asked and against the model.
 */
static void
test_random_encode(void)
{
	struct guarded out;
	uint32_t baud;
	uint32_t made;
	uint32_t decoded;
	uint32_t limit;
	uint32_t model;
	unsigned iteration;
	unsigned type_number;
	enum drv_pl2303_type type;
	unsigned ok;
	unsigned zero_ok;
	int divisor;
	int form;

	/* Runs the iterations; every one tries every type. */
	for (iteration = 0; iteration < 100000U; iteration++) {
		baud = random_speed();
		for (type_number = 0; type_number < DRV_PL2303_TYPES; type_number++) {
			type = (enum drv_pl2303_type)type_number;
			limit = type_limit(type);
			form = type_form(type);

			/* Encodes into a guarded buffer. */
			guard_fill(&out);
			made = drv_pl2303_encode_baud(type, baud, out.bytes);
			ok = 1U;
			if (!guard_intact(&out))
				ok = 0U;
			if (out.bytes[4] != FILL)
				ok = 0U;

			if (made == 0U) {
				/* Nothing is written for a speed of 0. */
				if (out.bytes[0] != FILL || out.bytes[1] != FILL ||
				    out.bytes[2] != FILL || out.bytes[3] != FILL)
					ok = 0U;

				/*
				 * A 0 is right only for a speed out of the range, or
				 * (for a type with divisors, a speed not in the table)
				 * a divisor that is more than 3% off.
				 */
				zero_ok = 0U;
				if (baud < 75U || baud > limit)
					zero_ok = 1U;
				if (form != 0 && !in_direct_table(baud) && baud >= 75U && baud <= limit) {
					model = model_speed(type, baud);
					if (!near_enough(model, baud))
						zero_ok = 1U;
				}
				if (!zero_ok)
					ok = 0U;
			} else {
				/* A speed is made only inside the range. */
				if (baud < 75U || baud > limit)
					ok = 0U;

				/* The four bytes decode to the speed made. */
				decoded = decode_speed(type, out.bytes);
				if (decoded != made)
					ok = 0U;

				/* The speed made is within 3% of the speed asked. */
				if (!near_enough(made, baud))
					ok = 0U;

				/* A byte 3 with its top bit set is a divisor, and then the type has divisors. */
				divisor = (out.bytes[3] & 0x80U) != 0U;
				if (divisor && form == 0)
					ok = 0U;
				if (divisor && out.bytes[3] != 0x80U)
					ok = 0U;
				if (divisor && in_direct_table(baud))
					ok = 0U;

				/* A direct speed is the speed asked, and for a type with divisors it is in the table. */
				if (!divisor) {
					if (made != baud)
						ok = 0U;
					if (form != 0 && !in_direct_table(baud))
						ok = 0U;
				}

				/* A speed of the table is always direct for a type with divisors. */
				if (form != 0 && in_direct_table(baud) && divisor)
					ok = 0U;

				/* A divisor makes the speed the model works out. */
				if (divisor) {
					model = model_speed(type, baud);
					if (model != made)
						ok = 0U;
				}
			}

			/* Counts the iteration once; a failure names the case. */
			if (!ok) {
				printf("usb-pl2303: random encode failed: type %u baud %u made %u\n", type_number, (unsigned)baud, (unsigned)made);
			}
			CHECK(ok != 0U);
		}
	}
}

/*
 * Codes random lines on every type and checks the seven bytes against the
 * line returned, with the test's own reading of the layout.
 */
static void
test_random_coding(void)
{
	struct tty_line_settings current;
	struct tty_line_settings wanted;
	struct tty_line_settings result;
	struct guarded coding;
	enum drv_pl2303_type type;
	unsigned iteration;
	unsigned items;
	unsigned taken;
	unsigned ok;
	unsigned expected_stop;
	unsigned expected_parity;
	uint32_t speed;
	uint8_t scratch[4];

	/* Runs the iterations. */
	for (iteration = 0; iteration < 100000U; iteration++) {
		type = (enum drv_pl2303_type)(next_random() % DRV_PL2303_TYPES);

		/* A current line of valid shape and any speed. */
		current = make_line(5U + next_random() % 4U, 1U + next_random() % 2U,
		    (enum tty_line_parity)(next_random() % 3U), random_speed(),
		    (enum tty_line_flow)(next_random() % 2U));

		/* A wanted line of any values, the parity possibly outside the enum. */
		wanted.char_bits = next_random() % 12U;
		wanted.stop_bits = next_random() % 5U;
		wanted.parity = (enum tty_line_parity)(next_random() % 5U);
		wanted.baud = random_speed();
		wanted.flow = (enum tty_line_flow)(next_random() % 2U);
		items = next_random() % 64U;

		/* Asks for the coding. */
		taken = run_coding(type, &current, &wanted, items, &coding, &result);
		ok = 1U;

		/* Only items of the four kinds that were asked for are taken, but for the speed's fallback. */
		if ((taken & ~0xfU) != 0U)
			ok = 0U;
		if ((taken & ~items & ~(unsigned)TTY_LINE_ITEM_BAUD) != 0U)
			ok = 0U;

		/* The flow stays the current one. */
		if (result.flow != current.flow)
			ok = 0U;

		/* An item not taken keeps the current value, and one taken has the wanted value. */
		if ((taken & TTY_LINE_ITEM_CHAR_BITS) != 0U) {
			if (result.char_bits != wanted.char_bits || wanted.char_bits < 5U || wanted.char_bits > 8U)
				ok = 0U;
		} else if (result.char_bits != current.char_bits) {
			ok = 0U;
		}
		if ((taken & TTY_LINE_ITEM_STOP_BITS) != 0U) {
			if (result.stop_bits != wanted.stop_bits || wanted.stop_bits < 1U || wanted.stop_bits > 2U)
				ok = 0U;
		} else if (result.stop_bits != current.stop_bits) {
			ok = 0U;
		}
		if ((taken & TTY_LINE_ITEM_PARITY) != 0U) {
			if (result.parity != wanted.parity || (unsigned)wanted.parity > 2U)
				ok = 0U;
		} else if (result.parity != current.parity) {
			ok = 0U;
		}

		/* The items asked for and valid are always taken. */
		if ((items & TTY_LINE_ITEM_CHAR_BITS) != 0U && wanted.char_bits >= 5U && wanted.char_bits <= 8U &&
		    (taken & TTY_LINE_ITEM_CHAR_BITS) == 0U)
			ok = 0U;
		if ((items & TTY_LINE_ITEM_STOP_BITS) != 0U && wanted.stop_bits >= 1U && wanted.stop_bits <= 2U &&
		    (taken & TTY_LINE_ITEM_STOP_BITS) == 0U)
			ok = 0U;
		if ((items & TTY_LINE_ITEM_PARITY) != 0U && (unsigned)wanted.parity <= 2U &&
		    (taken & TTY_LINE_ITEM_PARITY) == 0U)
			ok = 0U;

		/* A speed asked for that the chip can make is always taken. */
		if ((items & TTY_LINE_ITEM_BAUD) != 0U && drv_pl2303_encode_baud(type, wanted.baud, scratch) != 0U &&
		    (taken & TTY_LINE_ITEM_BAUD) == 0U)
			ok = 0U;

		/* The speed: the result is a speed the type can make within 3%; the seven bytes decode to such a speed. */
		speed = decode_speed(type, coding.bytes);
		if (speed == 0U || !near_enough(speed, result.baud))
			ok = 0U;
		if (result.baud < 75U || result.baud > type_limit(type))
			ok = 0U;
		if ((taken & TTY_LINE_ITEM_BAUD) != 0U && result.baud != wanted.baud && result.baud != 9600U)
			ok = 0U;
		if ((taken & TTY_LINE_ITEM_BAUD) == 0U && result.baud != current.baud)
			ok = 0U;

		/* The other bytes: stop bits, parity, character size. */
		expected_stop = 0U;
		if (result.stop_bits == 2U)
			expected_stop = (result.char_bits == 5U) ? 1U : 2U;
		expected_parity = 0U;
		if (result.parity == TTY_LINE_PARITY_ODD)
			expected_parity = 1U;
		if (result.parity == TTY_LINE_PARITY_EVEN)
			expected_parity = 2U;
		if (coding.bytes[4] != expected_stop)
			ok = 0U;
		if (coding.bytes[5] != expected_parity)
			ok = 0U;
		if (coding.bytes[6] != result.char_bits)
			ok = 0U;

		/* Counts the iteration once; a failure names the case. */
		if (!ok) {
			printf("usb-pl2303: random coding failed: type %u items %u taken %u\n", (unsigned)type, items, taken);
		}
		CHECK(ok != 0U);
	}
}
