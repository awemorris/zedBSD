/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Fixed-width two's-complement integer arithmetic for constant folding.
 *
 * Values are held in uint64_t and wrapped to the operation's width.  Signed
 * overflow, division by zero and bad shift counts are reported as statuses
 * (they are undefined in C), with a wrapped result so the front end can
 * diagnose and continue.  No implementation-defined conversion of the host
 * is relied on: signed values are reinterpreted explicitly.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"

ZC_STUB_STATIC static int64_t to_signed(uint64_t value);
ZC_STUB_STATIC static uint64_t width_mask(unsigned width);
ZC_STUB_STATIC static int signed_add_overflows(uint64_t left, uint64_t right, unsigned width);
ZC_STUB_STATIC static int signed_mul_overflows(uint64_t left, uint64_t right, unsigned width);
ZC_STUB_STATIC static void unsigned_mul_128(uint64_t left, uint64_t right, uint64_t *high, uint64_t *low);
ZC_STUB_STATIC static int digit_value(int character);

/*
 * Truncates value to width bits, then sign- or zero-extends it to 64.
 */
uint64_t
zc_int_wrap(
	uint64_t value,
	unsigned width,
	int is_signed)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(width);
	ZC_UNUSED_PARAMETER(is_signed);

	ZC_STUB();
	return 0;
}

/*
 * Computes left op right at width bits and stores the wrapped result.
 */
enum zc_int_status
zc_int_binary(
	enum zc_int_op op,
	uint64_t left,
	uint64_t right,
	unsigned width,
	int is_signed,
	uint64_t *result)
{
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(width);
	ZC_UNUSED_PARAMETER(is_signed);
	ZC_UNUSED_PARAMETER(result);

	ZC_STUB();
	return ZC_INT_OK;
}

/*
 * Compares two 64-bit values as signed or unsigned: -1, 0 or 1.
 */
int
zc_int_compare(
	uint64_t left,
	uint64_t right,
	int is_signed)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(is_signed);

	ZC_STUB();
	return -1;
}

/*
 * Converts length digits in base 8, 10 or 16 (no prefix, no suffix).
 */
int
zc_int_parse(
	const char *digits,
	size_t length,
	unsigned base,
	uint64_t *value)
{
	ZC_UNUSED_PARAMETER(digits);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(base);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Two's-complement reinterpretation without implementation-defined conversion. */
ZC_STUB_STATIC static int64_t
to_signed(
	uint64_t value)
{
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/* Returns a mask of the low width bits. */
ZC_STUB_STATIC static uint64_t
width_mask(
	unsigned width)
{
	ZC_UNUSED_PARAMETER(width);

	ZC_STUB();
	return 0;
}

/* Tells whether a signed sum leaves the width. */
ZC_STUB_STATIC static int
signed_add_overflows(
	uint64_t left,
	uint64_t right,
	unsigned width)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(width);

	ZC_STUB();
	return 0;
}

/* Tells whether a signed product leaves the width. */
ZC_STUB_STATIC static int
signed_mul_overflows(
	uint64_t left,
	uint64_t right,
	unsigned width)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(width);

	ZC_STUB();
	return 0;
}

/* Full product by 32-bit halves. */
ZC_STUB_STATIC static void
unsigned_mul_128(
	uint64_t left,
	uint64_t right,
	uint64_t *high,
	uint64_t *low)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);
	ZC_UNUSED_PARAMETER(high);
	ZC_UNUSED_PARAMETER(low);

	ZC_STUB();
}

/* 0..15, or -1. */
ZC_STUB_STATIC static int
digit_value(
	int character)
{
	ZC_UNUSED_PARAMETER(character);

	ZC_STUB();
	return -1;
}
