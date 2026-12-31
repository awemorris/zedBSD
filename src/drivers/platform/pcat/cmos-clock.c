/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC's CMOS clock, which runs while the machine is off.
 *
 * The HAL reads it (src/hal/x86/rtc.c); this driver sets it, in UTC, when
 * the kernel's realtime clock is set.  The format the firmware chose (BCD
 * or binary, 12 or 24 hours) is kept, and the SET bit holds the clock while
 * the fields are written, so it never counts from a half-written time.  The
 * day of the week and the century register are left as they are.  The
 * caller keeps everyone else off the two ports and has interrupts disabled.
 */

#include <stdint.h>

#include <uapi/errno.h>

#include "drivers/kapi/device-io.h"

#include "cmos-clock.h"

/*
 * The ports and registers of the clock.
 *
 * Values referenced: Motorola MC146818A data sheet, the register map and
 * the bits of registers A and B; the IBM PC/AT puts the clock's index port
 * at 0x70, its bit 7 masking the NMI, and the data port at 0x71.
 */
#define CMOS_INDEX_PORT		0x70U
#define CMOS_DATA_PORT		0x71U
#define CMOS_NMI_MASK		0x80U
#define CMOS_SECOND		0x00U
#define CMOS_MINUTE		0x02U
#define CMOS_HOUR		0x04U
#define CMOS_DAY		0x07U
#define CMOS_MONTH		0x08U
#define CMOS_YEAR		0x09U
#define CMOS_STATUS_A		0x0aU
#define CMOS_STATUS_B		0x0bU
#define CMOS_SET		0x80U
#define CMOS_BINARY		0x04U
#define CMOS_24_HOUR		0x02U
#define CMOS_PM			0x80U

/* What a register of an absent clock reads as. */
#define CMOS_ABSENT		0xffU

/* The years the two-digit year register stands for, as the HAL reads it. */
#define CMOS_FIRST_YEAR_SECONDS	946684800ULL
#define CMOS_END_SECONDS	4102444800ULL

#define SECONDS_PER_DAY		86400U

/* The fields of the time, in the order of cmos_field_registers. */
#define CMOS_FIELDS		6U
#define FIELD_SECOND		0U
#define FIELD_MINUTE		1U
#define FIELD_HOUR		2U
#define FIELD_DAY		3U
#define FIELD_MONTH		4U
#define FIELD_YEAR		5U

/* The register that holds each field of the time. */
static const uint8_t cmos_field_registers[CMOS_FIELDS] = {
	CMOS_SECOND, CMOS_MINUTE, CMOS_HOUR, CMOS_DAY, CMOS_MONTH, CMOS_YEAR
};

static void split_time(uint32_t elapsed, uint8_t fields[CMOS_FIELDS]);
static void encode_fields(uint8_t fields[CMOS_FIELDS], uint8_t status_b);
static uint8_t cmos_read(uint8_t selector, uint8_t index);
static void cmos_write(uint8_t selector, uint8_t index, uint8_t value);

/*
 * Sets the PC's CMOS clock to whole seconds since the epoch, in UTC.
 *
 * Returns 0, ERANGE for a year outside 2000 to 2099, ENODEV without the
 * clock, or EIO when it does not keep what was written.
 */
int
drv_pcat_cmos_clock_write(
	uint64_t unix_seconds)
{
	uint8_t fields[CMOS_FIELDS];
	uint8_t selector;
	uint8_t status_a;
	uint8_t status_b;
	uint8_t kept;
	unsigned i;
	int error;

	/* Refuses a time the clock cannot say, or that the HAL would not read back. */
	if (unix_seconds < CMOS_FIRST_YEAR_SECONDS)
		return ERANGE;
	if (unix_seconds >= CMOS_END_SECONDS)
		return ERANGE;

	/* The time since 2000 fits in 32 bits, which spares a 64-bit division. */
	split_time((uint32_t)(unix_seconds - CMOS_FIRST_YEAR_SECONDS), fields);

	/* Keeps the index port's value, with its NMI mask, to put back. */
	selector = kern_io_in8(CMOS_INDEX_PORT);

	/* A machine without the clock reads all ones. */
	status_a = cmos_read(selector, CMOS_STATUS_A);
	status_b = cmos_read(selector, CMOS_STATUS_B);
	if (status_a == CMOS_ABSENT && status_b == CMOS_ABSENT) {
		kern_io_out8(CMOS_INDEX_PORT, selector);
		return ENODEV;
	}

	/* The fields in the format the clock is in. */
	encode_fields(fields, status_b);

	/* Holds the clock while its fields are written. */
	cmos_write(selector, CMOS_STATUS_B, (uint8_t)(status_b | CMOS_SET));
	for (i = 0U; i < CMOS_FIELDS; i++)
		cmos_write(selector, cmos_field_registers[i], fields[i]);

	/* Reads the fields back; the held clock does not count meanwhile. */
	error = 0;
	for (i = 0U; i < CMOS_FIELDS; i++) {
		kept = cmos_read(selector, cmos_field_registers[i]);
		if (kept != fields[i])
			error = EIO;
	}

	/* Lets the clock run again, whether or not it kept the time. */
	cmos_write(selector, CMOS_STATUS_B, (uint8_t)(status_b & ~CMOS_SET));
	kern_io_out8(CMOS_INDEX_PORT, selector);

	/* Reports a time the clock did not keep. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Splits the seconds since 2000 into the fields of the time, as numbers. */
static void
split_time(
	uint32_t elapsed,
	uint8_t fields[CMOS_FIELDS])
{
	static const uint8_t month_days[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	uint32_t days;
	uint32_t rest;
	unsigned year;
	unsigned month;
	unsigned length;

	/* The time of day. */
	days = elapsed / SECONDS_PER_DAY;
	rest = elapsed % SECONDS_PER_DAY;
	fields[FIELD_HOUR] = (uint8_t)(rest / 3600U);
	fields[FIELD_MINUTE] = (uint8_t)(rest % 3600U / 60U);
	fields[FIELD_SECOND] = (uint8_t)(rest % 60U);

	/* Takes off whole years; from 2000 to 2099 every fourth one is a leap year. */
	for (year = 0U; ; year++) {
		length = 365U;
		if (year % 4U == 0U)
			length = 366U;
		if (days < length)
			break;
		days -= length;
	}

	/* Takes off whole months of that year. */
	for (month = 0U; month < 11U; month++) {
		length = month_days[month];
		if (month == 1U && year % 4U == 0U)
			length = 29U;
		if (days < length)
			break;
		days -= length;
	}

	/* The date, the month and day counted from 1. */
	fields[FIELD_DAY] = (uint8_t)(days + 1U);
	fields[FIELD_MONTH] = (uint8_t)(month + 1U);
	fields[FIELD_YEAR] = (uint8_t)year;
}

/* Turns the numbers into the clock's format, which status B gives. */
static void
encode_fields(
	uint8_t fields[CMOS_FIELDS],
	uint8_t status_b)
{
	uint8_t pm;
	unsigned i;

	/* A 12-hour clock says midnight and noon as 12 and marks the afternoon. */
	pm = 0U;
	if ((status_b & CMOS_24_HOUR) == 0U) {
		if (fields[FIELD_HOUR] >= 12U)
			pm = CMOS_PM;
		fields[FIELD_HOUR] %= 12U;
		if (fields[FIELD_HOUR] == 0U)
			fields[FIELD_HOUR] = 12U;
	}

	/* A BCD clock keeps each decimal digit in half a byte. */
	if ((status_b & CMOS_BINARY) == 0U) {
		for (i = 0U; i < CMOS_FIELDS; i++)
			fields[i] = (uint8_t)((fields[i] / 10U) << 4 | (fields[i] % 10U));
	}

	/* The afternoon's mark goes on top of the encoded hour. */
	fields[FIELD_HOUR] |= pm;
}

/* Reads a register of the clock, keeping the NMI mask as it was. */
static uint8_t
cmos_read(
	uint8_t selector,
	uint8_t index)
{
	uint8_t value;

	/* Selects the register, then reads it. */
	kern_io_out8(CMOS_INDEX_PORT, (uint8_t)((selector & CMOS_NMI_MASK) | index));
	value = kern_io_in8(CMOS_DATA_PORT);

	/* The register's byte. */
	return value;
}

/* Writes a register of the clock, keeping the NMI mask as it was. */
static void
cmos_write(
	uint8_t selector,
	uint8_t index,
	uint8_t value)
{
	/* Selects the register, then writes it. */
	kern_io_out8(CMOS_INDEX_PORT, (uint8_t)((selector & CMOS_NMI_MASK) | index));
	kern_io_out8(CMOS_DATA_PORT, value);
}
