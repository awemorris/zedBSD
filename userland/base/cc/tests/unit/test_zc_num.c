/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the fixed-width integer arithmetic.
 */

#include <errno.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/* A 64-bit constant written from its two 32-bit halves (ISO C90 has no 64-bit constants). */
#define BITS64(high, low) ((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* A signed value as the 64-bit two's-complement bits the integer functions take. */
#define SIGNED64(value) ((uint64_t)(int64_t)(value))

/* All 64 bits set, which is -1 sign-extended. */
#define ALL_ONES (~(uint64_t)0)

/* The smallest 32-bit signed value, written so that it is an int in ISO C90. */
#define INT32_SMALLEST (-2147483647 - 1)

/*
 * The state of the tests' pseudo-random generator: xorshift64, with a fixed
 * seed so a run gives the same values on every host.
 */
static uint64_t test_random_state;

/* Starts the generator from its fixed seed. */
static void
random_seed(void)
{
	/* The seed 0x9e3779b97f4a7c15, built from halves for ISO C90. */
	test_random_state = BITS64(0x9e3779b9UL, 0x7f4a7c15UL);
}

/* Returns the next pseudo-random 64-bit value. */
static uint64_t
random_next(void)
{
	uint64_t value;

	/* One xorshift64 step with the shifts 13, 7 and 17. */
	value = test_random_state;
	value = value ^ (value << 13);
	value = value ^ (value >> 7);
	value = value ^ (value << 17);
	test_random_state = value;

	/* The new state is the value. */
	return value;
}

/* Wraps both raw operands at the width, runs the operation and returns its status. */
static enum zc_int_status
run(
	enum zc_int_op op,
	uint64_t left,
	uint64_t right,
	unsigned width,
	int is_signed,
	uint64_t *result)
{
	uint64_t wrapped_left;
	uint64_t wrapped_right;
	enum zc_int_status status;

	/* The functions under test want operands that are already wrapped. */
	wrapped_left = zc_int_wrap(left, width, is_signed);
	wrapped_right = zc_int_wrap(right, width, is_signed);

	/* Runs the operation. */
	status = zc_int_binary(op, wrapped_left, wrapped_right, width, is_signed, result);

	/* Succeeded: the status the operation reported. */
	return status;
}

/* Checks wrap. */
static void
test_wrap(void)
{
	/* 0x1ff keeps 8 bits: 0xff is -1 as signed and 255 as unsigned. */
	CHECK_U64(zc_int_wrap(0x1ff, 8, 1), ALL_ONES);
	CHECK_U64(zc_int_wrap(0x1ff, 8, 0), 0xff);

	/* 0x80 is the smallest 8-bit signed value: -128. */
	CHECK_U64(zc_int_wrap(0x80, 8, 1), SIGNED64(-128));
	CHECK_U64(zc_int_wrap(0x7f, 8, 1), 0x7f);
	CHECK_U64(zc_int_wrap(0x80, 8, 0), 0x80);

	/* At 64 bits the value is unchanged. */
	CHECK_U64(zc_int_wrap(BITS64(0x89abcdef, 0x01234567), 64, 1), BITS64(0x89abcdef, 0x01234567));
	CHECK_U64(zc_int_wrap(BITS64(0x89abcdef, 0x01234567), 64, 0), BITS64(0x89abcdef, 0x01234567));

	/* A width of one bit: the one bit is the sign when signed. */
	CHECK_U64(zc_int_wrap(1, 1, 1), ALL_ONES);
	CHECK_U64(zc_int_wrap(1, 1, 0), 1);
	CHECK_U64(zc_int_wrap(2, 1, 1), 0);

	/* A 63-bit width sign-extends from bit 62. */
	CHECK_U64(zc_int_wrap(BITS64(0x40000000, 0), 63, 1), BITS64(0xc0000000, 0));
	CHECK_U64(zc_int_wrap(BITS64(0xc0000000, 0), 64, 1), BITS64(0xc0000000, 0));

	/* A 32-bit value 0x80000000 is -2^31 as signed and itself as unsigned. */
	CHECK_U64(zc_int_wrap(0x80000000UL, 32, 1), SIGNED64(INT32_SMALLEST));
	CHECK_U64(zc_int_wrap(0x80000000UL, 32, 0), 0x80000000UL);
}

/* Checks add sub overflow. */
static void
test_add_sub_overflow(void)
{
	uint64_t result;
	enum zc_int_status status;

	/* 32-bit signed: 0x7fffffff + 1 wraps to -2^31 and is reported. */
	status = run(ZC_INT_ADD, 0x7fffffffUL, 1, 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));

	/* 32-bit unsigned: 0xffffffff + 1 wraps to 0, which is defined. */
	status = run(ZC_INT_ADD, 0xffffffffUL, 1, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0);

	/* 64-bit signed: INT64_MAX + 1 and INT64_MIN - 1 both leave the range. */
	status = run(ZC_INT_ADD, BITS64(0x7fffffff, 0xffffffffUL), 1, 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, BITS64(0x80000000, 0));
	status = run(ZC_INT_SUB, BITS64(0x80000000, 0), 1, 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, BITS64(0x7fffffff, 0xffffffffUL));

	/* -1 - INT64_MIN = INT64_MAX: operands of opposite sign that do fit. */
	status = run(ZC_INT_SUB, ALL_ONES, BITS64(0x80000000, 0), 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, BITS64(0x7fffffff, 0xffffffffUL));

	/* 0 - INT64_MIN would be 2^63, one too large. */
	status = run(ZC_INT_SUB, 0, BITS64(0x80000000, 0), 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, BITS64(0x80000000, 0));

	/* INT64_MIN + INT64_MAX = -1 fits. */
	status = run(ZC_INT_ADD, BITS64(0x80000000, 0), BITS64(0x7fffffff, 0xffffffffUL), 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, ALL_ONES);

	/* Two negatives that fit, and two that do not (8 bits). */
	status = run(ZC_INT_ADD, SIGNED64(-100), SIGNED64(-28), 8, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-128));
	status = run(ZC_INT_ADD, SIGNED64(-128), SIGNED64(-1), 8, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, 127);
	status = run(ZC_INT_ADD, 127, 1, 8, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(-128));
	status = run(ZC_INT_ADD, 100, 27, 8, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 127);

	/* Subtraction near the 32-bit limits. */
	status = run(ZC_INT_SUB, SIGNED64(INT32_SMALLEST), 1, 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, 0x7fffffffUL);
	status = run(ZC_INT_SUB, 5, 7, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-2));
	status = run(ZC_INT_SUB, 0, SIGNED64(INT32_SMALLEST), 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));

	/* Unsigned subtraction below zero wraps and is defined. */
	status = run(ZC_INT_SUB, 0, 1, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0xffffffffUL);
	status = run(ZC_INT_SUB, 0, 1, 64, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, ALL_ONES);
}

/* Checks mul overflow. */
static void
test_mul_overflow(void)
{
	uint64_t result;
	enum zc_int_status status;

	/* 32-bit: 65536 * 32768 = 2^31, one past INT32_MAX. */
	status = run(ZC_INT_MUL, 65536, 32768, 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));

	/* 65535 * 32768 = 2^31 - 32768 fits. */
	status = run(ZC_INT_MUL, 65535, 32768, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0x7fff8000UL);

	/* -65536 * 32768 = -2^31 is exactly INT32_MIN. */
	status = run(ZC_INT_MUL, SIGNED64(-65536), 32768, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));

	/* -65537 * 32768 is below INT32_MIN. */
	status = run(ZC_INT_MUL, SIGNED64(-65537), 32768, 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);

	/* -65536 * -32768 = 2^31 is too large. */
	status = run(ZC_INT_MUL, SIGNED64(-65536), SIGNED64(-32768), 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);

	/* 64-bit: 2^32 * 2^31 = 2^63 is out of range, -2^32 * 2^31 = -2^63 is in. */
	status = run(ZC_INT_MUL, BITS64(1, 0), 0x80000000UL, 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, BITS64(0x80000000, 0));
	status = run(ZC_INT_MUL, (uint64_t)0 - BITS64(1, 0), 0x80000000UL, 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, BITS64(0x80000000, 0));

	/* INT64_MIN * -1 is 2^63, out of range; INT64_MIN * 1 and 0 * INT64_MIN fit. */
	status = run(ZC_INT_MUL, BITS64(0x80000000, 0), ALL_ONES, 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, BITS64(0x80000000, 0));
	status = run(ZC_INT_MUL, BITS64(0x80000000, 0), 1, 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	status = run(ZC_INT_MUL, 0, BITS64(0x80000000, 0), 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0);

	/* 2^32 * 2^32 is 2^64: far out of the signed range, wraps to 0. */
	status = run(ZC_INT_MUL, BITS64(1, 0), BITS64(1, 0), 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, 0);

	/* The same in unsigned arithmetic wraps and is defined. */
	status = run(ZC_INT_MUL, BITS64(1, 0), BITS64(1, 0), 64, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0);

	/* -1 * -1 = 1; 8-bit: 16 * 8 = 128 overflows, -16 * 8 = -128 fits. */
	status = run(ZC_INT_MUL, ALL_ONES, ALL_ONES, 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 1);
	status = run(ZC_INT_MUL, 16, 8, 8, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(-128));
	status = run(ZC_INT_MUL, SIGNED64(-16), 8, 8, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-128));

	/* Unsigned 32-bit: 0xffff * 0x10001 = 0xffffffff; 0x10000 * 0x10000 wraps to 0. */
	status = run(ZC_INT_MUL, 0xffff, 0x10001, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0xffffffffUL);
	status = run(ZC_INT_MUL, 0x10000, 0x10000, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0);

	/* (2^64 - 1)^2 = 2^128 - 2^65 + 1, whose low 64 bits are 1. */
	status = run(ZC_INT_MUL, ALL_ONES, ALL_ONES, 64, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 1);
}

/* Checks div rem. */
static void
test_div_rem(void)
{
	uint64_t result;
	enum zc_int_status status;

	/* The quotient truncates toward zero; the remainder satisfies a == (a / b) * b + a % b. */
	status = run(ZC_INT_DIV, 7, SIGNED64(-2), 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-3));
	status = run(ZC_INT_REM, 7, SIGNED64(-2), 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 1);
	status = run(ZC_INT_DIV, SIGNED64(-7), 2, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-3));
	status = run(ZC_INT_REM, SIGNED64(-7), 2, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-1));
	status = run(ZC_INT_DIV, SIGNED64(-7), SIGNED64(-2), 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 3);
	status = run(ZC_INT_REM, SIGNED64(-7), SIGNED64(-2), 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-1));

	/* Division by zero reports itself and yields 0. */
	status = run(ZC_INT_DIV, 5, 0, 32, 1, &result);
	CHECK(status == ZC_INT_DIVIDE_BY_ZERO);
	CHECK_U64(result, 0);
	status = run(ZC_INT_REM, 5, 0, 32, 0, &result);
	CHECK(status == ZC_INT_DIVIDE_BY_ZERO);
	CHECK_U64(result, 0);

	/* The smallest value over -1 overflows: the quotient wraps to itself, the remainder is 0. */
	status = run(ZC_INT_DIV, SIGNED64(INT32_SMALLEST), ALL_ONES, 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));
	status = run(ZC_INT_REM, SIGNED64(INT32_SMALLEST), ALL_ONES, 32, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, 0);
	status = run(ZC_INT_DIV, BITS64(0x80000000, 0), ALL_ONES, 64, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	status = run(ZC_INT_DIV, SIGNED64(-128), ALL_ONES, 8, 1, &result);
	CHECK(status == ZC_INT_OVERFLOW);
	CHECK_U64(result, SIGNED64(-128));

	/* Unsigned: 0xffffffff / 2 = 0x7fffffff remainder 1. */
	status = run(ZC_INT_DIV, 0xffffffffUL, 2, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0x7fffffffUL);
	status = run(ZC_INT_REM, 0xffffffffUL, 2, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 1);

	/* 8-bit: 100 / 7 = 14 r 2 and -100 / 7 = -14 r -2. */
	status = run(ZC_INT_DIV, 100, 7, 8, 1, &result);
	CHECK_U64(result, 14);
	status = run(ZC_INT_REM, 100, 7, 8, 1, &result);
	CHECK_U64(result, 2);
	status = run(ZC_INT_DIV, SIGNED64(-100), 7, 8, 1, &result);
	CHECK_U64(result, SIGNED64(-14));
	status = run(ZC_INT_REM, SIGNED64(-100), 7, 8, 1, &result);
	CHECK_U64(result, SIGNED64(-2));

	/*
	 * INT64_MIN = -9223372036854775808 = -3 * 3074457345618258602 - 2, and
	 * 3074457345618258602 = 0x2aaaaaaaaaaaaaaa (times 3 is 0x7ffffffffffffffe).
	 */
	status = run(ZC_INT_DIV, BITS64(0x80000000, 0), 3, 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, (uint64_t)0 - BITS64(0x2aaaaaaa, 0xaaaaaaaaUL));
	status = run(ZC_INT_REM, BITS64(0x80000000, 0), 3, 64, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-2));

	/* Unsigned 64-bit: the all-ones value over 3 is 0x5555555555555555. */
	status = run(ZC_INT_DIV, ALL_ONES, 3, 64, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, BITS64(0x55555555, 0x55555555UL));
}

/* Checks shift. */
static void
test_shift(void)
{
	uint64_t result;
	enum zc_int_status status;

	/* 32-bit signed: 1 << 31 sets the sign bit and is reported as defined here. */
	status = run(ZC_INT_SHL, 1, 31, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));

	/* A count equal to the width is a bad shift. */
	status = run(ZC_INT_SHL, 1, 32, 32, 1, &result);
	CHECK(status == ZC_INT_BAD_SHIFT);
	status = run(ZC_INT_SHR, 1, 32, 32, 0, &result);
	CHECK(status == ZC_INT_BAD_SHIFT);

	/* A negative count (signed) is a bad shift. */
	status = run(ZC_INT_SHL, 1, SIGNED64(-1), 32, 1, &result);
	CHECK(status == ZC_INT_BAD_SHIFT);

	/* Signed right shift is arithmetic: -8 >> 1 = -4, -1 >> 5 = -1, 5 >> 1 = 2. */
	status = run(ZC_INT_SHR, SIGNED64(-8), 1, 32, 1, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, SIGNED64(-4));
	status = run(ZC_INT_SHR, ALL_ONES, 5, 32, 1, &result);
	CHECK_U64(result, ALL_ONES);
	status = run(ZC_INT_SHR, 5, 1, 32, 1, &result);
	CHECK_U64(result, 2);

	/* Unsigned right shift is logical: 0xfffffff8 >> 1 = 0x7ffffffc. */
	status = run(ZC_INT_SHR, 0xfffffff8UL, 1, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0x7ffffffcUL);

	/* Left shifts drop what leaves the width: 0xc0000000 << 1 = 0x80000000 unsigned. */
	status = run(ZC_INT_SHL, 0xc0000000UL, 1, 32, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0x80000000UL);
	status = run(ZC_INT_SHL, 0x40000000UL, 1, 32, 1, &result);
	CHECK_U64(result, SIGNED64(INT32_SMALLEST));

	/* 8-bit: 1 << 7 is -128 signed and 128 unsigned; 0x80 >> 7 is 1 unsigned and -1 signed. */
	status = run(ZC_INT_SHL, 1, 7, 8, 1, &result);
	CHECK_U64(result, SIGNED64(-128));
	status = run(ZC_INT_SHL, 1, 7, 8, 0, &result);
	CHECK_U64(result, 128);
	status = run(ZC_INT_SHR, 0x80, 7, 8, 0, &result);
	CHECK_U64(result, 1);
	status = run(ZC_INT_SHR, 0x80, 7, 8, 1, &result);
	CHECK_U64(result, ALL_ONES);

	/* 64-bit: shifts by 63 work, by 64 do not. */
	status = run(ZC_INT_SHL, 1, 63, 64, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, BITS64(0x80000000, 0));
	status = run(ZC_INT_SHR, BITS64(0x80000000, 0), 63, 64, 0, &result);
	CHECK_U64(result, 1);
	status = run(ZC_INT_SHR, BITS64(0x80000000, 0), 63, 64, 1, &result);
	CHECK_U64(result, ALL_ONES);
	status = run(ZC_INT_SHL, 1, 64, 64, 0, &result);
	CHECK(status == ZC_INT_BAD_SHIFT);

	/* A shift by 0 changes nothing. */
	status = run(ZC_INT_SHL, 0x1234, 0, 16, 0, &result);
	CHECK(status == ZC_INT_OK);
	CHECK_U64(result, 0x1234);

	/* The bit operations on sign-extended values. */
	status = run(ZC_INT_AND, SIGNED64(-1), 0x0f, 8, 1, &result);
	CHECK_U64(result, 0x0f);
	status = run(ZC_INT_OR, SIGNED64(-128), 0x7f, 8, 1, &result);
	CHECK_U64(result, ALL_ONES);
	status = run(ZC_INT_XOR, 0xaa, 0xff, 8, 0, &result);
	CHECK_U64(result, 0x55);
	status = run(ZC_INT_XOR, SIGNED64(-86), 0xff, 8, 1, &result);
	CHECK_U64(result, 0x55);
}

/* Checks compare. */
static void
test_compare(void)
{
	/* -1 (all ones) is below 1 as signed and above it as unsigned. */
	CHECK(zc_int_compare(ALL_ONES, 1, 1) == -1);
	CHECK(zc_int_compare(ALL_ONES, 1, 0) == 1);
	CHECK(zc_int_compare(1, ALL_ONES, 1) == 1);
	CHECK(zc_int_compare(1, ALL_ONES, 0) == -1);

	/* Equal values compare equal either way. */
	CHECK(zc_int_compare(BITS64(0x80000000, 0), BITS64(0x80000000, 0), 1) == 0);
	CHECK(zc_int_compare(BITS64(0x80000000, 0), BITS64(0x80000000, 0), 0) == 0);

	/* INT64_MIN against INT64_MAX: the order flips with the interpretation. */
	CHECK(zc_int_compare(BITS64(0x80000000, 0), BITS64(0x7fffffff, 0xffffffffUL), 1) == -1);
	CHECK(zc_int_compare(BITS64(0x80000000, 0), BITS64(0x7fffffff, 0xffffffffUL), 0) == 1);

	/* Two negatives order by value: -2 < -1. */
	CHECK(zc_int_compare(SIGNED64(-2), SIGNED64(-1), 1) == -1);
	CHECK(zc_int_compare(SIGNED64(-1), SIGNED64(-2), 1) == 1);
	CHECK(zc_int_compare(0, 0, 1) == 0);
}

/* Checks parse. */
static void
test_parse(void)
{
	uint64_t value;
	int error;

	/* Octal: 777 is 511. */
	value = 0;
	error = zc_int_parse("777", 3, 8, &value);
	CHECK(error == 0);
	CHECK_U64(value, 511);

	/* Hexadecimal of either case, up to UINT64_MAX. */
	error = zc_int_parse("ffffffffffffffff", 16, 16, &value);
	CHECK(error == 0);
	CHECK_U64(value, ALL_ONES);
	error = zc_int_parse("FfA0", 4, 16, &value);
	CHECK(error == 0);
	CHECK_U64(value, 0xffa0);

	/* Decimal at and just past UINT64_MAX. */
	error = zc_int_parse("18446744073709551615", 20, 10, &value);
	CHECK(error == 0);
	CHECK_U64(value, ALL_ONES);
	error = zc_int_parse("18446744073709551616", 20, 10, &value);
	CHECK(error == ERANGE);
	error = zc_int_parse("99999999999999999999", 20, 10, &value);
	CHECK(error == ERANGE);

	/* Hexadecimal and octal past 64 bits. */
	error = zc_int_parse("10000000000000000", 17, 16, &value);
	CHECK(error == ERANGE);
	error = zc_int_parse("1777777777777777777777", 22, 8, &value);
	CHECK(error == 0);
	CHECK_U64(value, ALL_ONES);
	error = zc_int_parse("2000000000000000000000", 22, 8, &value);
	CHECK(error == ERANGE);

	/* A digit outside the base is invalid. */
	error = zc_int_parse("19", 2, 8, &value);
	CHECK(error == EINVAL);
	error = zc_int_parse("8", 1, 8, &value);
	CHECK(error == EINVAL);
	error = zc_int_parse("a", 1, 10, &value);
	CHECK(error == EINVAL);
	error = zc_int_parse("g", 1, 16, &value);
	CHECK(error == EINVAL);
	error = zc_int_parse("1 ", 2, 10, &value);
	CHECK(error == EINVAL);

	/* A bad character after an overflowing prefix is still invalid. */
	error = zc_int_parse("99999999999999999999x", 21, 10, &value);
	CHECK(error == EINVAL);

	/* An empty string is invalid. */
	error = zc_int_parse("", 0, 10, &value);
	CHECK(error == EINVAL);

	/* Only length characters are read: the string continues past them. */
	error = zc_int_parse("12z", 2, 10, &value);
	CHECK(error == 0);
	CHECK_U64(value, 12);

	/* Zero, with leading zeros. */
	error = zc_int_parse("000", 3, 10, &value);
	CHECK(error == 0);
	CHECK_U64(value, 0);
}

/* Returns x modulo modulus (modulus > 0) in [0, modulus), whatever the sign convention of %. */
static int64_t
floor_modulo(
	int64_t x,
	int64_t modulus)
{
	int64_t remainder;

	/* Takes the remainder, then moves a negative one up by the modulus. */
	remainder = x % modulus;
	if (remainder < 0)
		remainder = remainder + modulus;

	/* Succeeded: the nonnegative remainder. */
	return remainder;
}

/* Returns the value a width-bit operation stores for an exact result x: x mod 2^width, signed or not. */
static int64_t
expected_wrap(
	int64_t x,
	unsigned width,
	int is_signed)
{
	int64_t modulus;
	int64_t reduced;

	/* Reduces into [0, 2^width). */
	modulus = (int64_t)1 << width;
	reduced = floor_modulo(x, modulus);

	/* A signed value in the upper half stands for a negative number. */
	if (is_signed && reduced >= modulus / 2)
		reduced = reduced - modulus;

	/* Succeeded: the stored value. */
	return reduced;
}

/* Returns floor(x / 2^count) for any x, using only nonnegative division. */
static int64_t
floor_shift_right(
	int64_t x,
	unsigned count)
{
	int64_t divisor;
	int64_t quotient;

	/* A nonnegative value divides directly. */
	divisor = (int64_t)1 << count;
	if (x >= 0)
		return x / divisor;

	/* floor(x / d) for negative x is -ceil(-x / d) = -((-x + d - 1) / d). */
	quotient = (-x + divisor - 1) / divisor;

	/* Succeeded: the negated ceiling. */
	return -quotient;
}

/* Checks random against wide. */
static void
test_random_against_wide(void)
{
	static const unsigned widths[3] = { 8, 16, 32 };
	static const enum zc_int_op operations[10] = {
		ZC_INT_ADD, ZC_INT_SUB, ZC_INT_MUL, ZC_INT_DIV, ZC_INT_REM,
		ZC_INT_AND, ZC_INT_OR, ZC_INT_XOR, ZC_INT_SHL, ZC_INT_SHR
	};
	unsigned long iteration;
	unsigned width;
	int is_signed;
	enum zc_int_op op;
	int64_t left;
	int64_t right;
	int64_t half;
	int64_t span;
	int64_t exact;
	int64_t quotient;
	int64_t magnitude_left;
	int64_t magnitude_right;
	uint64_t pick;
	uint64_t result;
	enum zc_int_status status;
	enum zc_int_status expected_status;
	int64_t expected;

	/* Runs 100000 random operations, each judged against 64-bit arithmetic that is exact for widths up to 32. */
	random_seed();
	for (iteration = 0; iteration < 100000; iteration++) {
		pick = random_next();
		width = widths[pick % 3];
		is_signed = (int)((pick >> 8) & 1);
		op = operations[(pick >> 16) % 10];

		/* The operands: random values reduced into the width. */
		half = (int64_t)1 << (width - 1);
		span = (int64_t)1 << width;
		left = expected_wrap((int64_t)(random_next() % (uint64_t)span), width, is_signed);
		right = expected_wrap((int64_t)(random_next() % (uint64_t)span), width, is_signed);

		/* Small and special right operands, to make shift counts, zero divisors and -1 likely. */
		pick = random_next();
		if ((pick & 3) == 0)
			right = expected_wrap((int64_t)((pick >> 4) % 70), width, is_signed);
		if ((pick & 15) == 1)
			right = 0;
		if ((pick & 15) == 2 && is_signed)
			right = -1;
		if ((pick & 15) == 3 && is_signed)
			left = -half;
		if ((pick & 15) == 4 && is_signed) {
			left = -half;
			right = -1;
		}

		/* The exact result and the status the design calls for. */
		expected_status = ZC_INT_OK;
		exact = 0;
		switch (op) {
		case ZC_INT_ADD:
			exact = left + right;
			break;
		case ZC_INT_SUB:
			exact = left - right;
			break;
		case ZC_INT_MUL:
			/* A signed product of two 32-bit values fits 64 bits; an unsigned one may not, so it is taken modulo 2^64 and then 2^width. */
			if (is_signed)
				exact = left * right;
			else
				exact = (int64_t)(((uint64_t)left * (uint64_t)right) & (uint64_t)(span - 1));
			break;
		case ZC_INT_DIV:
		case ZC_INT_REM:
			/* Divides the magnitudes and applies the signs by hand: the sign of % in ISO C90 is the implementation's. */
			if (right == 0) {
				expected_status = ZC_INT_DIVIDE_BY_ZERO;
				break;
			}
			magnitude_left = left;
			if (magnitude_left < 0)
				magnitude_left = -magnitude_left;
			magnitude_right = right;
			if (magnitude_right < 0)
				magnitude_right = -magnitude_right;
			quotient = magnitude_left / magnitude_right;
			if ((left < 0) != (right < 0))
				quotient = -quotient;
			if (op == ZC_INT_DIV)
				exact = quotient;
			else
				exact = left - quotient * right;
			break;
		case ZC_INT_AND:
			exact = expected_wrap(left, width, 0) & expected_wrap(right, width, 0);
			exact = expected_wrap(exact, width, is_signed);
			break;
		case ZC_INT_OR:
			exact = expected_wrap(left, width, 0) | expected_wrap(right, width, 0);
			exact = expected_wrap(exact, width, is_signed);
			break;
		case ZC_INT_XOR:
			exact = expected_wrap(left, width, 0) ^ expected_wrap(right, width, 0);
			exact = expected_wrap(exact, width, is_signed);
			break;
		case ZC_INT_SHL:
		case ZC_INT_SHR:
			/* A count below zero or not below the width is undefined; otherwise multiply or floor-divide by a power of two. */
			if (right < 0 || right >= (int64_t)width) {
				expected_status = ZC_INT_BAD_SHIFT;
			} else if (op == ZC_INT_SHL) {
				exact = left * ((int64_t)1 << right);
			} else {
				exact = floor_shift_right(left, (unsigned)right);
			}
			break;
		}

		/* Signed arithmetic and division are undefined when the exact result leaves the width; unsigned arithmetic wraps. */
		if (expected_status == ZC_INT_OK && is_signed) {
			if (op == ZC_INT_ADD || op == ZC_INT_SUB || op == ZC_INT_MUL || op == ZC_INT_DIV) {
				if (exact < -half || exact >= half)
					expected_status = ZC_INT_OVERFLOW;
			}
			if (op == ZC_INT_REM && left == -half && right == -1)
				expected_status = ZC_INT_OVERFLOW;
		}

		/* The stored value: 0 when there is no result, otherwise the exact result wrapped into the width. */
		if (expected_status == ZC_INT_BAD_SHIFT || expected_status == ZC_INT_DIVIDE_BY_ZERO)
			expected = 0;
		else if (op == ZC_INT_REM && expected_status == ZC_INT_OVERFLOW)
			expected = 0;
		else
			expected = expected_wrap(exact, width, is_signed);

		/* Runs the function under test and compares status and value. */
		status = run(op, (uint64_t)left, (uint64_t)right, width, is_signed, &result);
		if (status != expected_status || result != (uint64_t)expected) {
			printf("random case %lu: op %d width %u signed %d left %ld right %ld -> status %d result %ld, expected status %d result %ld\n",
			       iteration, (int)op, width, is_signed, (long)left, (long)right, (int)status, (long)(int64_t)result, (int)expected_status, (long)expected);
		}
		CHECK(status == expected_status);
		CHECK_U64(result, (uint64_t)expected);
	}
}

/* Builds a 128-bit value from its halves. */
static struct zc_int128
wide(
	uint64_t high,
	uint64_t low)
{
	struct zc_int128 value;

	/* Fills both halves. */
	value.high = high;
	value.low = low;

	/* The assembled value. */
	return value;
}

/* Runs one 128-bit operation on operands the caller wrote already wrapped, and checks the status and both halves of the result. */
static void
check_wide(
	enum zc_int_op op,
	struct zc_int128 left,
	struct zc_int128 right,
	unsigned width,
	int is_signed,
	enum zc_int_status expected_status,
	uint64_t expected_high,
	uint64_t expected_low)
{
	struct zc_int128 result;
	enum zc_int_status status;

	/* Runs the operation. */
	status = zc_int128_binary(op, left, right, width, is_signed, &result);

	/* The status and the two halves are what the hand-worked answer says. */
	CHECK(status == expected_status);
	CHECK_U64(result.high, expected_high);
	CHECK_U64(result.low, expected_low);
}

/* Checks the wrap of 128-bit values at several widths. */
static void
test_wide_wrap(void)
{
	struct zc_int128 value;

	/* 0xff at 8 bits signed is -1: both halves are ones. */
	value = wide(0, 0xff);
	zc_int128_wrap(&value, 8, 1);
	CHECK_U64(value.high, ALL_ONES);
	CHECK_U64(value.low, ALL_ONES);

	/* 0xff at 8 bits unsigned stays 255. */
	value = wide(0, 0xff);
	zc_int128_wrap(&value, 8, 0);
	CHECK_U64(value.high, 0);
	CHECK_U64(value.low, 0xff);

	/* All ones at 100 bits unsigned keeps 100 ones: 36 ones in the high half. */
	value = wide(ALL_ONES, ALL_ONES);
	zc_int128_wrap(&value, 100, 0);
	CHECK_U64(value.high, BITS64(0xfUL, 0xffffffffUL));
	CHECK_U64(value.low, ALL_ONES);

	/* Bit 99 set at 100 bits signed makes the value negative: the high half fills with ones above bit 35. */
	value = wide(BITS64(0x8UL, 0), 0);
	zc_int128_wrap(&value, 100, 1);
	CHECK_U64(value.high, BITS64(0xfffffff8UL, 0));
	CHECK_U64(value.low, 0);

	/* A width of 128 leaves the value alone. */
	value = wide(BITS64(0x80000000UL, 1), 2);
	zc_int128_wrap(&value, 128, 1);
	CHECK_U64(value.high, BITS64(0x80000000UL, 1));
	CHECK_U64(value.low, 2);
}

/* Checks the 128-bit arithmetic against answers worked out by hand. */
static void
test_wide_arithmetic(void)
{
	struct zc_int128 maximum;
	struct zc_int128 minimum;
	struct zc_int128 ones;
	struct zc_int128 one;
	struct zc_int128 zero;
	struct zc_int128 two_64;

	maximum = wide(BITS64(0x7fffffffUL, 0xffffffffUL), ALL_ONES);
	minimum = wide(BITS64(0x80000000UL, 0), 0);
	ones = wide(ALL_ONES, ALL_ONES);
	one = wide(0, 1);
	zero = wide(0, 0);
	two_64 = wide(1, 0);

	/* A carry out of the low half: (2^64 - 1) + 1 = 2^64. */
	check_wide(ZC_INT_ADD, wide(0, ALL_ONES), one, 128, 0, ZC_INT_OK, 1, 0);

	/* Unsigned addition wraps: (2^128 - 1) + 1 = 0. */
	check_wide(ZC_INT_ADD, ones, one, 128, 0, ZC_INT_OK, 0, 0);

	/* The largest signed value plus 1 overflows to the smallest. */
	check_wide(ZC_INT_ADD, maximum, one, 128, 1, ZC_INT_OVERFLOW, BITS64(0x80000000UL, 0), 0);

	/* The smallest signed value minus 1 overflows to the largest. */
	check_wide(ZC_INT_SUB, minimum, one, 128, 1, ZC_INT_OVERFLOW, BITS64(0x7fffffffUL, 0xffffffffUL), ALL_ONES);

	/* A borrow from the high half: 2^64 - 1 = 2^64 - 1 in the low half. */
	check_wide(ZC_INT_SUB, two_64, one, 128, 0, ZC_INT_OK, 0, ALL_ONES);

	/* Unsigned 0 - 1 wraps to all ones. */
	check_wide(ZC_INT_SUB, zero, one, 128, 0, ZC_INT_OK, ALL_ONES, ALL_ONES);

	/* (2^64 - 1)^2 = 2^128 - 2^65 + 1: high 2^64 - 2, low 1. */
	check_wide(ZC_INT_MUL, wide(0, ALL_ONES), wide(0, ALL_ONES), 128, 0, ZC_INT_OK, ALL_ONES - 1, 1);

	/* 2^64 * 2^64 = 2^128 wraps to 0 without a status. */
	check_wide(ZC_INT_MUL, two_64, two_64, 128, 0, ZC_INT_OK, 0, 0);

	/* (-1) * (-1) = 1 signed. */
	check_wide(ZC_INT_MUL, ones, ones, 128, 1, ZC_INT_OK, 0, 1);

	/* The smallest value times -1 overflows and wraps to itself. */
	check_wide(ZC_INT_MUL, minimum, ones, 128, 1, ZC_INT_OVERFLOW, BITS64(0x80000000UL, 0), 0);

	/* 2^64 * 2^63 = 2^127 is one past the largest signed value. */
	check_wide(ZC_INT_MUL, two_64, wide(0, (uint64_t)1 << 63), 128, 1, ZC_INT_OVERFLOW, BITS64(0x80000000UL, 0), 0);

	/* 2^64 * 2^62 = 2^126 fits. */
	check_wide(ZC_INT_MUL, two_64, wide(0, (uint64_t)1 << 62), 128, 1, ZC_INT_OK, (uint64_t)1 << 62, 0);

	/* (2^64 + 1) * (2^64 + 1) = 2^128 + 2^65 + 1 wraps to 2^65 + 1. */
	check_wide(ZC_INT_MUL, wide(1, 1), wide(1, 1), 128, 0, ZC_INT_OK, 2, 1);

	/* (2^128 - 1) / (2^64 + 1) = 2^64 - 1, since (2^64 - 1)(2^64 + 1) = 2^128 - 1. */
	check_wide(ZC_INT_DIV, ones, wide(1, 1), 128, 0, ZC_INT_OK, 0, ALL_ONES);
	check_wide(ZC_INT_REM, ones, wide(1, 1), 128, 0, ZC_INT_OK, 0, 0);

	/* (2^128 - 1) / (2^64 - 1) = 2^64 + 1. */
	check_wide(ZC_INT_DIV, ones, wide(0, ALL_ONES), 128, 0, ZC_INT_OK, 1, 1);

	/* (2^100 + 5) / 2^50 = 2^50 remainder 5. */
	check_wide(ZC_INT_DIV, wide((uint64_t)1 << 36, 5), wide(0, (uint64_t)1 << 50), 128, 0, ZC_INT_OK, 0, (uint64_t)1 << 50);
	check_wide(ZC_INT_REM, wide((uint64_t)1 << 36, 5), wide(0, (uint64_t)1 << 50), 128, 0, ZC_INT_OK, 0, 5);

	/* -7 / 2 = -3 and -7 % 2 = -1 in signed arithmetic. */
	check_wide(ZC_INT_DIV, wide(ALL_ONES, ALL_ONES - 6), wide(0, 2), 128, 1, ZC_INT_OK, ALL_ONES, ALL_ONES - 2);
	check_wide(ZC_INT_REM, wide(ALL_ONES, ALL_ONES - 6), wide(0, 2), 128, 1, ZC_INT_OK, ALL_ONES, ALL_ONES);

	/* The smallest value divided by -1 overflows: the quotient is the value, the remainder 0. */
	check_wide(ZC_INT_DIV, minimum, ones, 128, 1, ZC_INT_OVERFLOW, BITS64(0x80000000UL, 0), 0);
	check_wide(ZC_INT_REM, minimum, ones, 128, 1, ZC_INT_OVERFLOW, 0, 0);

	/* Division by zero reports itself with a zero result. */
	check_wide(ZC_INT_DIV, one, zero, 128, 0, ZC_INT_DIVIDE_BY_ZERO, 0, 0);
	check_wide(ZC_INT_REM, one, zero, 128, 1, ZC_INT_DIVIDE_BY_ZERO, 0, 0);

	/* The bit operations work half by half. */
	check_wide(ZC_INT_AND, wide(0xf0f0, 0xff00), wide(0x0ff0, 0x0ff0), 128, 0, ZC_INT_OK, 0x00f0, 0x0f00);
	check_wide(ZC_INT_OR, wide(0xf0f0, 0xff00), wide(0x0ff0, 0x0ff0), 128, 0, ZC_INT_OK, 0xfff0, 0xfff0);
	check_wide(ZC_INT_XOR, wide(0xf0f0, 0xff00), wide(0x0ff0, 0x0ff0), 128, 0, ZC_INT_OK, 0xff00, 0xf0f0);

	/* Narrower widths: 100-bit unsigned addition wraps at 2^100. */
	check_wide(ZC_INT_ADD, wide(BITS64(0xfUL, 0xffffffffUL), ALL_ONES), one, 100, 0, ZC_INT_OK, 0, 0);

	/* 100-bit signed: the largest value plus 1 overflows to the smallest, -2^99. */
	check_wide(ZC_INT_ADD, wide(BITS64(0x7UL, 0xffffffffUL), ALL_ONES), one, 100, 1, ZC_INT_OVERFLOW, BITS64(0xfffffff8UL, 0), 0);

	/* A 32-bit signed addition is the 64-bit one, extended: 0x7fffffff + 1 overflows to -2^31. */
	check_wide(ZC_INT_ADD, wide(0, 0x7fffffffUL), one, 32, 1, ZC_INT_OVERFLOW, ALL_ONES, BITS64(0xffffffffUL, 0x80000000UL));
}

/* Checks the 128-bit shifts and comparisons. */
static void
test_wide_shift_compare(void)
{
	struct zc_int128 minimum;
	struct zc_int128 maximum;
	struct zc_int128 ones;
	struct zc_int128 one;

	minimum = wide(BITS64(0x80000000UL, 0), 0);
	maximum = wide(BITS64(0x7fffffffUL, 0xffffffffUL), ALL_ONES);
	ones = wide(ALL_ONES, ALL_ONES);
	one = wide(0, 1);

	/* 1 << 127 puts the bit at the top. */
	check_wide(ZC_INT_SHL, one, wide(0, 127), 128, 0, ZC_INT_OK, (uint64_t)1 << 63, 0);

	/* 1 << 64 moves the bit into the high half. */
	check_wide(ZC_INT_SHL, one, wide(0, 64), 128, 0, ZC_INT_OK, 1, 0);

	/* 1 << 63 stays in the low half. */
	check_wide(ZC_INT_SHL, one, wide(0, 63), 128, 0, ZC_INT_OK, 0, (uint64_t)1 << 63);

	/* A shift by 0 changes nothing. */
	check_wide(ZC_INT_SHL, maximum, wide(0, 0), 128, 1, ZC_INT_OK, BITS64(0x7fffffffUL, 0xffffffffUL), ALL_ONES);

	/* A shift by 128 is undefined, and so is a count whose high half is not zero. */
	check_wide(ZC_INT_SHL, one, wide(0, 128), 128, 0, ZC_INT_BAD_SHIFT, 0, 0);
	check_wide(ZC_INT_SHR, one, wide(1, 0), 128, 0, ZC_INT_BAD_SHIFT, 0, 0);

	/* A signed shift left drops the bits that leave the width: 1 << 127 is the smallest value. */
	check_wide(ZC_INT_SHL, one, wide(0, 127), 128, 1, ZC_INT_OK, BITS64(0x80000000UL, 0), 0);

	/* A logical right shift of all ones by 127 leaves a single 1. */
	check_wide(ZC_INT_SHR, ones, wide(0, 127), 128, 0, ZC_INT_OK, 0, 1);

	/* 2^64 >> 1 = 2^63. */
	check_wide(ZC_INT_SHR, wide(1, 0), one, 128, 0, ZC_INT_OK, 0, (uint64_t)1 << 63);

	/* The smallest value shifted right by 127, arithmetically, is -1. */
	check_wide(ZC_INT_SHR, minimum, wide(0, 127), 128, 1, ZC_INT_OK, ALL_ONES, ALL_ONES);

	/* A negative value shifted right by 5 stays -1. */
	check_wide(ZC_INT_SHR, ones, wide(0, 5), 128, 1, ZC_INT_OK, ALL_ONES, ALL_ONES);

	/* The smallest value shifted right by 64 is -2^63: the high half is ones and the low half has only its top bit clear of the extension. */
	check_wide(ZC_INT_SHR, minimum, wide(0, 64), 128, 1, ZC_INT_OK, ALL_ONES, BITS64(0x80000000UL, 0));

	/* All ones compare below 0 as signed and above as unsigned. */
	CHECK(zc_int128_compare(ones, wide(0, 0), 1) == -1);
	CHECK(zc_int128_compare(ones, wide(0, 0), 0) == 1);

	/* 2^64 is above 2^64 - 1 either way. */
	CHECK(zc_int128_compare(wide(1, 0), wide(0, ALL_ONES), 1) == 1);
	CHECK(zc_int128_compare(wide(1, 0), wide(0, ALL_ONES), 0) == 1);

	/* Equal values compare equal. */
	CHECK(zc_int128_compare(maximum, maximum, 1) == 0);

	/* The smallest signed value is below the largest, and above it as unsigned. */
	CHECK(zc_int128_compare(minimum, maximum, 1) == -1);
	CHECK(zc_int128_compare(minimum, maximum, 0) == 1);
}

/* Checks the conversions between 128-bit integers and binary64 and binary128. */
static void
test_wide_float(void)
{
	struct zc_fp value;
	struct zc_int128 integer;
	unsigned char bytes[16];
	unsigned status;
	unsigned char encoded[16];
	unsigned index;

	/* 2^100 to binary64 is exact: exponent 1023 + 100 = 0x463, fraction 0. */
	status = zc_fp_from_int128(wide((uint64_t)1 << 36, 0), 0, ZC_FP_BINARY64, &value);
	CHECK(status == ZC_FP_EXACT);
	zc_fp_encode(&value, ZC_FP_BINARY64, bytes);
	CHECK(bytes[7] == 0x46);
	CHECK(bytes[6] == 0x30);
	for (index = 0; index < 6; index++)
		CHECK(bytes[index] == 0);

	/* 2^127 as unsigned to binary64: exponent 0x47e. */
	status = zc_fp_from_int128(wide((uint64_t)1 << 63, 0), 0, ZC_FP_BINARY64, &value);
	CHECK(status == ZC_FP_EXACT);
	zc_fp_encode(&value, ZC_FP_BINARY64, bytes);
	CHECK(bytes[7] == 0x47);
	CHECK(bytes[6] == 0xe0);

	/* The same bits as signed are -2^127: the sign bit comes on. */
	status = zc_fp_from_int128(wide((uint64_t)1 << 63, 0), 1, ZC_FP_BINARY64, &value);
	CHECK(status == ZC_FP_EXACT);
	zc_fp_encode(&value, ZC_FP_BINARY64, bytes);
	CHECK(bytes[7] == 0xc7);
	CHECK(bytes[6] == 0xe0);

	/* 2^100 + 1 does not fit 53 bits: it rounds to 2^100 and is inexact. */
	status = zc_fp_from_int128(wide((uint64_t)1 << 36, 1), 0, ZC_FP_BINARY64, &value);
	CHECK(status == ZC_FP_INEXACT);
	zc_fp_encode(&value, ZC_FP_BINARY64, bytes);
	CHECK(bytes[7] == 0x46);
	CHECK(bytes[6] == 0x30);

	/* 2^128 - 1 rounds up to 2^128: exponent 0x47f. */
	status = zc_fp_from_int128(wide(ALL_ONES, ALL_ONES), 0, ZC_FP_BINARY64, &value);
	CHECK(status == ZC_FP_INEXACT);
	zc_fp_encode(&value, ZC_FP_BINARY64, bytes);
	CHECK(bytes[7] == 0x47);
	CHECK(bytes[6] == 0xf0);

	/* Zero converts to +0 exactly. */
	status = zc_fp_from_int128(wide(0, 0), 1, ZC_FP_BINARY64, &value);
	CHECK(status == ZC_FP_EXACT);
	CHECK(value.kind == ZC_FP_ZERO);

	/* A value of 113 bits or fewer is exact in binary128: 2^112 + 1. */
	status = zc_fp_from_int128(wide((uint64_t)1 << 48, 1), 0, ZC_FP_BINARY128, &value);
	CHECK(status == ZC_FP_EXACT);

	/* The conversion back: binary64 2^100 (0x4630000000000000, little-endian) is high 2^36, low 0. */
	memset(encoded, 0, sizeof(encoded));
	encoded[7] = 0x46;
	encoded[6] = 0x30;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 128, 0, &integer);
	CHECK(status == ZC_FP_EXACT);
	CHECK_U64(integer.high, (uint64_t)1 << 36);
	CHECK_U64(integer.low, 0);

	/* 2^127 does not fit a signed 128-bit integer, and fits an unsigned one. */
	memset(encoded, 0, sizeof(encoded));
	encoded[7] = 0x47;
	encoded[6] = 0xe0;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 128, 1, &integer);
	CHECK(status == ZC_FP_INVALID);
	status = zc_fp_to_int128(&value, 128, 0, &integer);
	CHECK(status == ZC_FP_EXACT);
	CHECK_U64(integer.high, (uint64_t)1 << 63);
	CHECK_U64(integer.low, 0);

	/* -2^127 is the smallest signed value and fits exactly. */
	encoded[7] = 0xc7;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 128, 1, &integer);
	CHECK(status == ZC_FP_EXACT);
	CHECK_U64(integer.high, (uint64_t)1 << 63);
	CHECK_U64(integer.low, 0);

	/* A negative value has no unsigned integer value. */
	status = zc_fp_to_int128(&value, 128, 0, &integer);
	CHECK(status == ZC_FP_INVALID);

	/* 1.5 (0x3ff8000000000000) truncates to 1 and drops a fraction. */
	memset(encoded, 0, sizeof(encoded));
	encoded[7] = 0x3f;
	encoded[6] = 0xf8;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 128, 1, &integer);
	CHECK(status == ZC_FP_INEXACT);
	CHECK_U64(integer.high, 0);
	CHECK_U64(integer.low, 1);

	/* -3.0 (0xc008000000000000) is -3, sign-extended across both halves. */
	memset(encoded, 0, sizeof(encoded));
	encoded[7] = 0xc0;
	encoded[6] = 0x08;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 128, 1, &integer);
	CHECK(status == ZC_FP_EXACT);
	CHECK_U64(integer.high, ALL_ONES);
	CHECK_U64(integer.low, ALL_ONES - 2);

	/* 2^100 does not fit 100 bits signed (the limit is 2^99 - 1) and fits 101 bits. */
	memset(encoded, 0, sizeof(encoded));
	encoded[7] = 0x46;
	encoded[6] = 0x30;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 100, 1, &integer);
	CHECK(status == ZC_FP_INVALID);
	status = zc_fp_to_int128(&value, 102, 1, &integer);
	CHECK(status == ZC_FP_EXACT);

	/* A width of 64 or less gives the 64-bit conversion, extended: -3.0 at 32 bits is -3. */
	memset(encoded, 0, sizeof(encoded));
	encoded[7] = 0xc0;
	encoded[6] = 0x08;
	zc_fp_decode(encoded, ZC_FP_BINARY64, &value);
	status = zc_fp_to_int128(&value, 32, 1, &integer);
	CHECK(status == ZC_FP_EXACT);
	CHECK_U64(integer.high, ALL_ONES);
	CHECK_U64(integer.low, ALL_ONES - 2);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_wrap();
	test_add_sub_overflow();
	test_mul_overflow();
	test_div_rem();
	test_shift();
	test_compare();
	test_parse();
	test_random_against_wide();
	test_wide_wrap();
	test_wide_arithmetic();
	test_wide_shift_compare();
	test_wide_float();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_num");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
