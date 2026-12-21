/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compiler runtime's trapping arithmetic functions.
 *
 * Code built to trap on signed overflow calls these instead of doing the
 * plain operation.  An overflow ends the program with abort().  They are in
 * a member of their own so that a program that never traps does not link the
 * abort call.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#include <stdint.h>
#include <stdlib.h>

#include "rt.h"

/* The sign bit of a 32-bit value. */
#define SIGN_BIT_32 UINT32_C(0x80000000)

/* The sign bit of a 64-bit value. */
#define SIGN_BIT_64 UINT64_C(0x8000000000000000)

/* The functions of this file as the compiler calls them. */
int32_t __addvsi3(int32_t left, int32_t right);
int32_t __subvsi3(int32_t left, int32_t right);
int32_t __mulvsi3(int32_t left, int32_t right);
int32_t __negvsi2(int32_t value);
int32_t __absvsi2(int32_t value);
int64_t __addvdi3(int64_t left, int64_t right);
int64_t __subvdi3(int64_t left, int64_t right);
int64_t __mulvdi3(int64_t left, int64_t right);
int64_t __negvdi2(int64_t value);
int64_t __absvdi2(int64_t value);
#if RT_BUILD_128
rt_ti __addvti3(rt_ti left, rt_ti right);
rt_ti __subvti3(rt_ti left, rt_ti right);
rt_ti __mulvti3(rt_ti left, rt_ti right);
rt_ti __negvti2(rt_ti value);
rt_ti __absvti2(rt_ti value);
#endif

/* The multiplying functions this file builds on, defined in the other members. */
int32_t __mulosi4(int32_t left, int32_t right, int *overflow);
int64_t __mulodi4(int64_t left, int64_t right, int *overflow);
#if RT_BUILD_128
rt_ti __muloti4(rt_ti left, rt_ti right, int *overflow);
#endif

/* Forward declarations. */
#if RT_BUILD_128
static struct rt_u128 split_signed(rt_ti value);
static rt_ti join_signed(struct rt_u128 value);
#endif

/*
 * Ends the program because a trapping arithmetic function overflowed.
 */
void
rt_abort_overflow(void)
{
	/* There is no way to report the overflow to the caller, so the program ends. */
	abort();
}

/*
 * Adds two signed 32-bit values and ends the program on overflow.
 */
int32_t
__addvsi3(
	int32_t left,
	int32_t right)
{
	uint32_t left_bits;
	uint32_t right_bits;
	uint32_t sum;

	/* Adds in unsigned arithmetic, where wrapping is defined. */
	left_bits = (uint32_t)left;
	right_bits = (uint32_t)right;
	sum = left_bits + right_bits;

	/* The sum overflowed when both operands have a sign different from the sum's. */
	if (((left_bits ^ sum) & (right_bits ^ sum) & SIGN_BIT_32) != 0)
		rt_abort_overflow();

	/* Reports the sum. */
	return (int32_t)sum;
}

/*
 * Subtracts one signed 32-bit value from another and ends the program on overflow.
 */
int32_t
__subvsi3(
	int32_t left,
	int32_t right)
{
	uint32_t left_bits;
	uint32_t right_bits;
	uint32_t difference;

	/* Subtracts in unsigned arithmetic, where wrapping is defined. */
	left_bits = (uint32_t)left;
	right_bits = (uint32_t)right;
	difference = left_bits - right_bits;

	/* The difference overflowed when the operands differ in sign and the result's sign is not the left's. */
	if (((left_bits ^ right_bits) & (left_bits ^ difference) & SIGN_BIT_32) != 0)
		rt_abort_overflow();

	/* Reports the difference. */
	return (int32_t)difference;
}

/*
 * Multiplies two signed 32-bit values and ends the program on overflow.
 */
int32_t
__mulvsi3(
	int32_t left,
	int32_t right)
{
	int32_t product;
	int overflowed;

	/* Multiplies and learns whether the product fitted. */
	product = __mulosi4(left, right, &overflowed);
	if (overflowed != 0)
		rt_abort_overflow();

	/* Reports the product. */
	return product;
}

/*
 * Negates a signed 32-bit value and ends the program on overflow.
 */
int32_t
__negvsi2(
	int32_t value)
{
	uint32_t bits;

	/* The most negative value has no positive counterpart. */
	bits = (uint32_t)value;
	if (bits == SIGN_BIT_32)
		rt_abort_overflow();

	/* Negates in unsigned arithmetic. */
	bits = 0U - bits;

	/* Reports the negated value. */
	return (int32_t)bits;
}

/*
 * Reports the absolute value of a signed 32-bit value and ends the program on overflow.
 */
int32_t
__absvsi2(
	int32_t value)
{
	uint32_t bits;

	/* The most negative value has no positive counterpart. */
	bits = (uint32_t)value;
	if (bits == SIGN_BIT_32)
		rt_abort_overflow();

	/* Negates a negative value in unsigned arithmetic. */
	if (value < 0)
		bits = 0U - bits;

	/* Reports the absolute value. */
	return (int32_t)bits;
}

/*
 * Adds two signed 64-bit values and ends the program on overflow.
 */
int64_t
__addvdi3(
	int64_t left,
	int64_t right)
{
	uint64_t left_bits;
	uint64_t right_bits;
	uint64_t sum;

	/* Adds in unsigned arithmetic, where wrapping is defined. */
	left_bits = (uint64_t)left;
	right_bits = (uint64_t)right;
	sum = left_bits + right_bits;

	/* The sum overflowed when both operands have a sign different from the sum's. */
	if (((left_bits ^ sum) & (right_bits ^ sum) & SIGN_BIT_64) != 0)
		rt_abort_overflow();

	/* Reports the sum. */
	return (int64_t)sum;
}

/*
 * Subtracts one signed 64-bit value from another and ends the program on overflow.
 */
int64_t
__subvdi3(
	int64_t left,
	int64_t right)
{
	uint64_t left_bits;
	uint64_t right_bits;
	uint64_t difference;

	/* Subtracts in unsigned arithmetic, where wrapping is defined. */
	left_bits = (uint64_t)left;
	right_bits = (uint64_t)right;
	difference = left_bits - right_bits;

	/* The difference overflowed when the operands differ in sign and the result's sign is not the left's. */
	if (((left_bits ^ right_bits) & (left_bits ^ difference) & SIGN_BIT_64) != 0)
		rt_abort_overflow();

	/* Reports the difference. */
	return (int64_t)difference;
}

/*
 * Multiplies two signed 64-bit values and ends the program on overflow.
 */
int64_t
__mulvdi3(
	int64_t left,
	int64_t right)
{
	int64_t product;
	int overflowed;

	/* Multiplies and learns whether the product fitted. */
	product = __mulodi4(left, right, &overflowed);
	if (overflowed != 0)
		rt_abort_overflow();

	/* Reports the product. */
	return product;
}

/*
 * Negates a signed 64-bit value and ends the program on overflow.
 */
int64_t
__negvdi2(
	int64_t value)
{
	uint64_t bits;

	/* The most negative value has no positive counterpart. */
	bits = (uint64_t)value;
	if (bits == SIGN_BIT_64)
		rt_abort_overflow();

	/* Negates in unsigned arithmetic. */
	bits = (uint64_t)0 - bits;

	/* Reports the negated value. */
	return (int64_t)bits;
}

/*
 * Reports the absolute value of a signed 64-bit value and ends the program on overflow.
 */
int64_t
__absvdi2(
	int64_t value)
{
	uint64_t bits;

	/* The most negative value has no positive counterpart. */
	bits = (uint64_t)value;
	if (bits == SIGN_BIT_64)
		rt_abort_overflow();

	/* Negates a negative value in unsigned arithmetic. */
	if (value < 0)
		bits = (uint64_t)0 - bits;

	/* Reports the absolute value. */
	return (int64_t)bits;
}

#if RT_BUILD_128

/*
 * Adds two signed 128-bit values and ends the program on overflow.
 */
rt_ti
__addvti3(
	rt_ti left,
	rt_ti right)
{
	struct rt_u128 left_bits;
	struct rt_u128 right_bits;
	struct rt_u128 sum;
	rt_ti result;

	/* Adds in unsigned arithmetic, where wrapping is defined. */
	left_bits = split_signed(left);
	right_bits = split_signed(right);
	sum = rt_u128_add(left_bits, right_bits);

	/* The sum overflowed when both operands have a sign different from the sum's. */
	if (((left_bits.high ^ sum.high) & (right_bits.high ^ sum.high) & SIGN_BIT_64) != 0)
		rt_abort_overflow();
	result = join_signed(sum);

	/* Reports the sum. */
	return result;
}

/*
 * Subtracts one signed 128-bit value from another and ends the program on overflow.
 */
rt_ti
__subvti3(
	rt_ti left,
	rt_ti right)
{
	struct rt_u128 left_bits;
	struct rt_u128 right_bits;
	struct rt_u128 difference;
	rt_ti result;

	/* Subtracts in unsigned arithmetic, where wrapping is defined. */
	left_bits = split_signed(left);
	right_bits = split_signed(right);
	difference = rt_u128_sub(left_bits, right_bits);

	/* The difference overflowed when the operands differ in sign and the result's sign is not the left's. */
	if (((left_bits.high ^ right_bits.high) & (left_bits.high ^ difference.high) & SIGN_BIT_64) != 0)
		rt_abort_overflow();
	result = join_signed(difference);

	/* Reports the difference. */
	return result;
}

/*
 * Multiplies two signed 128-bit values and ends the program on overflow.
 */
rt_ti
__mulvti3(
	rt_ti left,
	rt_ti right)
{
	rt_ti product;
	int overflowed;

	/* Multiplies and learns whether the product fitted. */
	product = __muloti4(left, right, &overflowed);
	if (overflowed != 0)
		rt_abort_overflow();

	/* Reports the product. */
	return product;
}

/*
 * Negates a signed 128-bit value and ends the program on overflow.
 */
rt_ti
__negvti2(
	rt_ti value)
{
	struct rt_u128 bits;
	struct rt_u128 negated;
	rt_ti result;

	/* The most negative value has no positive counterpart. */
	bits = split_signed(value);
	if (bits.high == SIGN_BIT_64) {
		if (bits.low == 0)
			rt_abort_overflow();
	}

	/* Negates in unsigned arithmetic. */
	negated = rt_u128_neg(bits);
	result = join_signed(negated);

	/* Reports the negated value. */
	return result;
}

/*
 * Reports the absolute value of a signed 128-bit value and ends the program on overflow.
 */
rt_ti
__absvti2(
	rt_ti value)
{
	struct rt_u128 bits;
	struct rt_u128 magnitude;
	rt_ti result;

	/* The most negative value has no positive counterpart. */
	bits = split_signed(value);
	if (bits.high == SIGN_BIT_64) {
		if (bits.low == 0)
			rt_abort_overflow();
	}

	/* Negates a negative value in unsigned arithmetic. */
	magnitude = bits;
	if ((bits.high & SIGN_BIT_64) != 0)
		magnitude = rt_u128_neg(bits);
	result = join_signed(magnitude);

	/* Reports the absolute value. */
	return result;
}

/*
 * Splits a signed 128-bit value into halves, keeping its bit pattern.
 */
static struct rt_u128
split_signed(
	rt_ti value)
{
	struct rt_u128 halves;

#if RT_HAS_INT128
	/* Reinterprets the bit pattern as unsigned and splits it. */
	halves = rt_u128_from_tu((rt_tu)value);
#else
	/* The two-half type carries the bit pattern already. */
	halves = value;
#endif

	/* Reports the halves. */
	return halves;
}

/*
 * Joins halves into a signed 128-bit value, keeping their bit pattern.
 */
static rt_ti
join_signed(
	struct rt_u128 value)
{
	rt_ti joined;

#if RT_HAS_INT128
	/* Joins the halves as unsigned and reinterprets the bit pattern. */
	joined = (rt_ti)rt_tu_from_u128(value);
#else
	/* The two-half type carries the bit pattern already. */
	joined = value;
#endif

	/* Reports the joined value. */
	return joined;
}

#endif
