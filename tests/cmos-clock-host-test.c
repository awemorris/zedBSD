/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of src/drivers/platform/pcat/cmos-clock.c, which sets the PC's
 * CMOS clock.
 *
 * The CMOS is 128 bytes behind the two ports, and what the driver writes is
 * read back by the HAL's own reader, src/hal/x86/rtc.c.
 *
 * Run by tests/cmos-clock-host-test.sh.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <drivers/kapi/device-io.h>
#include <uapi/errno.h>

#include "drivers/platform/pcat/cmos-clock.h"
#include "hal/x86/rtc.h"

/* The registers of the CMOS clock. */
#define REGISTER_SECOND		0x00U
#define REGISTER_MINUTE		0x02U
#define REGISTER_HOUR		0x04U
#define REGISTER_DAY		0x07U
#define REGISTER_MONTH		0x08U
#define REGISTER_YEAR		0x09U
#define REGISTER_STATUS_A	0x0aU
#define REGISTER_STATUS_B	0x0bU

/* The bits of status B. */
#define STATUS_SET		0x80U
#define STATUS_BINARY		0x04U
#define STATUS_24_HOUR		0x02U

/* Status B bits the driver has no business with, which it must keep. */
#define STATUS_OTHERS		0x41U

/* A time of day and date, with its seconds since the epoch. */
struct moment {
	uint64_t seconds;
	const char *text;
};

/* The raw registers one time leaves in one format. */
struct raw_case {
	uint64_t seconds;
	uint8_t format;
	uint8_t second;
	uint8_t minute;
	uint8_t hour;
	uint8_t day;
	uint8_t month;
	uint8_t year;
};

/* The fake CMOS memory. */
static uint8_t cmos[128];

/* The value of the index port. */
static uint8_t selector;

/* The index port's value before the driver ran. */
static uint8_t selector_before;

/* The register that drops what is written to it, or -1 for none. */
static int stuck_register = -1;

/* The writes of the data port. */
static unsigned data_writes;

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static void check(bool ok, const char *what, const char *detail);
static bool is_time_register(unsigned index);
static void reset_cmos(uint8_t format, uint8_t index_port);
static uint8_t read_register(uint8_t index, void *context);
static void test_round_trips(void);
static void test_raw_registers(void);
static void test_refusals(void);

/* Runs every case and reports the count. */
int
main(void)
{
	/* The three groups of cases. */
	test_round_trips();
	test_raw_registers();
	test_refusals();

	/* Reports failure with the number of checks that failed. */
	if (failures != 0U) {
		printf("cmos-clock-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}

	/* Reports success. */
	printf("cmos-clock-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Reads a port of the fake machine. */
uint8_t
kern_io_in8(
	uint16_t port)
{
	/* The index port gives what it holds. */
	if (port == 0x70U)
		return selector;

	/* The data port gives the selected register. */
	if (port == 0x71U)
		return cmos[selector & 0x7fU];

	check(false, "read of another port", "");
	return 0xffU;
}

/* Writes a port of the fake machine, checking what the driver may do. */
void
kern_io_out8(
	uint16_t port,
	uint8_t value)
{
	unsigned index;

	/* The index port: bit 7 masks the NMI and stays as it was. */
	if (port == 0x70U) {
		check((value & 0x80U) == (selector_before & 0x80U), "NMI bit of the index port", "");
		selector = value;
		return;
	}

	/* Any other port is not the driver's. */
	if (port != 0x71U) {
		check(false, "write of another port", "");
		return;
	}

	data_writes++;
	index = selector & 0x7fU;

	/* Status B changes only in its SET bit. */
	if (index == REGISTER_STATUS_B) {
		check((value & (uint8_t)~STATUS_SET) == (cmos[index] & (uint8_t)~STATUS_SET), "status B bits kept", "");
		cmos[index] = value;
		return;
	}

	/* Only the six time registers may be written, and only while SET holds the clock. */
	check(is_time_register(index), "write of a register that is not the time", "");
	check((cmos[REGISTER_STATUS_B] & STATUS_SET) != 0U, "time written without SET", "");

	/* A stuck register keeps what it had. */
	if ((int)index == stuck_register)
		return;

	cmos[index] = value;
}

/* Counts one check, and names a failed one. */
static void
check(
	bool ok,
	const char *what,
	const char *detail)
{
	checks++;
	if (ok)
		return;

	failures++;
	printf("FAIL: %s %s\n", what, detail);
}

/* Whether a register holds a part of the time. */
static bool
is_time_register(
	unsigned index)
{
	if (index == REGISTER_SECOND)
		return true;
	if (index == REGISTER_MINUTE)
		return true;
	if (index == REGISTER_HOUR)
		return true;
	if (index == REGISTER_DAY)
		return true;
	if (index == REGISTER_MONTH)
		return true;
	if (index == REGISTER_YEAR)
		return true;

	return false;
}

/* Fills the CMOS with a pattern, a plausible old time and the given format. */
static void
reset_cmos(
	uint8_t format,
	uint8_t index_port)
{
	unsigned i;

	for (i = 0U; i < sizeof(cmos); i++)
		cmos[i] = (uint8_t)(i * 7U + 3U);

	/* 2001-01-01 01:01:01, which every format can hold. */
	cmos[REGISTER_SECOND] = 0x01U;
	cmos[REGISTER_MINUTE] = 0x01U;
	cmos[REGISTER_HOUR] = 0x01U;
	cmos[REGISTER_DAY] = 0x01U;
	cmos[REGISTER_MONTH] = 0x01U;
	cmos[REGISTER_YEAR] = 0x01U;
	cmos[REGISTER_STATUS_A] = 0x26U;
	cmos[REGISTER_STATUS_B] = (uint8_t)(format | STATUS_OTHERS);

	selector = index_port;
	selector_before = index_port;
	stuck_register = -1;
	data_writes = 0U;
}

/* Reads a register for the HAL's reader. */
static uint8_t
read_register(
	uint8_t index,
	void *context)
{
	(void)context;
	return cmos[index & 0x7fU];
}

/* Writes each moment in each format and reads it back with the HAL's reader. */
static void
test_round_trips(void)
{
	static const struct moment moments[] = {
		{ 946684800ULL, "2000-01-01 00:00:00" },
		{ 951825600ULL, "2000-02-29 12:00:00" },
		{ 1798635909ULL, "2026-12-30 13:05:09" },
		{ 1803859200ULL, "2027-03-01 00:00:00" },
		{ 1835481599ULL, "2028-02-29 23:59:59" },
		{ 4102444799ULL, "2099-12-31 23:59:59" }
	};
	static const uint8_t formats[] = {
		STATUS_24_HOUR, STATUS_24_HOUR | STATUS_BINARY, 0U, STATUS_BINARY
	};
	uint8_t before[sizeof(cmos)];
	uint64_t seconds;
	unsigned format;
	unsigned index_port;
	unsigned m;
	unsigned i;
	bool read;
	int error;

	for (m = 0U; m < sizeof(moments) / sizeof(moments[0]); m++) {
		for (format = 0U; format < sizeof(formats); format++) {
			/* Both values of the NMI bit, by turns. */
			index_port = 0x0dU;
			if ((m + format) % 2U != 0U)
				index_port = 0x8dU;

			reset_cmos(formats[format], (uint8_t)index_port);
			memcpy(before, cmos, sizeof(cmos));

			error = drv_pcat_cmos_clock_write(moments[m].seconds);
			check(error == 0, "write", moments[m].text);

			seconds = 0U;
			read = x86_cmos_rtc_read(read_register, NULL, &seconds);
			check(read, "read back", moments[m].text);
			check(seconds == moments[m].seconds, "time kept", moments[m].text);

			check(cmos[REGISTER_STATUS_B] == before[REGISTER_STATUS_B], "status B restored", moments[m].text);
			check(selector == index_port, "index port restored", moments[m].text);

			/* Every other register is as it was. */
			for (i = 0U; i < sizeof(cmos); i++) {
				if (is_time_register(i))
					continue;
				check(cmos[i] == before[i], "other register kept", moments[m].text);
			}
		}
	}
}

/*
 * Checks the bytes themselves, which the round trip cannot: the PM bit goes
 * on a BCD hour, midnight and noon are 12 on a 12-hour clock.
 */
static void
test_raw_registers(void)
{
	static const struct raw_case cases[] = {
		/* 2026-12-30 13:05:09 */
		{ 1798635909ULL, STATUS_24_HOUR, 0x09U, 0x05U, 0x13U, 0x30U, 0x12U, 0x26U },
		{ 1798635909ULL, STATUS_24_HOUR | STATUS_BINARY, 9U, 5U, 13U, 30U, 12U, 26U },
		{ 1798635909ULL, 0U, 0x09U, 0x05U, 0x81U, 0x30U, 0x12U, 0x26U },
		{ 1798635909ULL, STATUS_BINARY, 9U, 5U, 0x81U, 30U, 12U, 26U },
		/* 2000-01-01 00:00:00 */
		{ 946684800ULL, 0U, 0x00U, 0x00U, 0x12U, 0x01U, 0x01U, 0x00U },
		{ 946684800ULL, STATUS_BINARY, 0U, 0U, 12U, 1U, 1U, 0U },
		/* 2000-02-29 12:00:00 */
		{ 951825600ULL, 0U, 0x00U, 0x00U, 0x92U, 0x29U, 0x02U, 0x00U },
		{ 951825600ULL, STATUS_BINARY, 0U, 0U, 0x8cU, 29U, 2U, 0U },
		/* 2028-02-29 23:59:59 */
		{ 1835481599ULL, 0U, 0x59U, 0x59U, 0x91U, 0x29U, 0x02U, 0x28U }
	};
	unsigned c;
	int error;

	for (c = 0U; c < sizeof(cases) / sizeof(cases[0]); c++) {
		reset_cmos(cases[c].format, 0x00U);

		error = drv_pcat_cmos_clock_write(cases[c].seconds);
		check(error == 0, "raw write", "");

		check(cmos[REGISTER_SECOND] == cases[c].second, "raw second", "");
		check(cmos[REGISTER_MINUTE] == cases[c].minute, "raw minute", "");
		check(cmos[REGISTER_HOUR] == cases[c].hour, "raw hour", "");
		check(cmos[REGISTER_DAY] == cases[c].day, "raw day", "");
		check(cmos[REGISTER_MONTH] == cases[c].month, "raw month", "");
		check(cmos[REGISTER_YEAR] == cases[c].year, "raw year", "");
	}
}

/* Checks the times and machines the driver refuses. */
static void
test_refusals(void)
{
	int error;

	/* The second before 2000. */
	reset_cmos(STATUS_24_HOUR, 0x00U);
	error = drv_pcat_cmos_clock_write(946684799ULL);
	check(error == ERANGE, "before 2000", "");
	check(data_writes == 0U, "before 2000 writes nothing", "");

	/* The first second of 2100. */
	reset_cmos(STATUS_24_HOUR, 0x00U);
	error = drv_pcat_cmos_clock_write(4102444800ULL);
	check(error == ERANGE, "2100", "");
	check(data_writes == 0U, "2100 writes nothing", "");

	/* No clock: every register reads as 0xff. */
	reset_cmos(STATUS_24_HOUR, 0x8fU);
	memset(cmos, 0xff, sizeof(cmos));
	error = drv_pcat_cmos_clock_write(1798635909ULL);
	check(error == ENODEV, "no clock", "");
	check(data_writes == 0U, "no clock writes nothing", "");
	check(selector == 0x8fU, "no clock restores the index port", "");

	/* A register that does not keep what was written. */
	reset_cmos(STATUS_24_HOUR, 0x8fU);
	stuck_register = REGISTER_MINUTE;
	error = drv_pcat_cmos_clock_write(1798635909ULL);
	check(error == EIO, "stuck minute", "");
	check(cmos[REGISTER_STATUS_B] == (STATUS_24_HOUR | STATUS_OTHERS), "stuck minute releases SET", "");
	check(selector == 0x8fU, "stuck minute restores the index port", "");
}
