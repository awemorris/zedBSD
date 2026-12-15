/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ISO C23 checked integer arithmetic (7.20).
 *
 * ckd_add, ckd_sub and ckd_mul compute a + b, a - b or a * b on the
 * mathematical values of the operands, store the result wrapped around to
 * the width of *result, and give true when the stored value is not the
 * mathematical one (7.20.1p2, p5).
 *
 * clang has the builtins __builtin_add_overflow, __builtin_sub_overflow
 * and __builtin_mul_overflow for this.  For this compiler the header works
 * the result out itself: each operand becomes a sign and a 64-bit
 * magnitude, the operation gives a sign and a 128-bit magnitude, which no
 * sum, difference or product of two 64-bit values exceeds, and the store
 * compares that with the range of the type of *result.  _Generic picks the
 * conversion of each operand and the store for the result's type, and no
 * association is given for plain char, bool, the bit-precise types or an
 * enumerated type, so those are diagnosed (7.20.1p3, p4); an enumeration
 * constant has the type int and is taken.  Each argument is evaluated
 * once.  The functions need C11 (_Generic), so this compiler's earlier
 * modes see an empty header.
 */

#ifndef LIBC_STDCKDINT_H
#define LIBC_STDCKDINT_H

#if defined(__ZEDBSD_CC__)
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define __STDC_VERSION_STDCKDINT_H__ 202311L

/*
 * An operand of the operation: its sign and the magnitude of its value.
 * Every integer type the macros take fits, LLONG_MIN and ULLONG_MAX
 * included.
 */
struct __zcc_ckd_num {
	int neg;
	unsigned long long mag;
};

/*
 * The mathematical result of an operation: its sign and a magnitude of 128
 * bits in two halves.  Zero is never negative.
 */
struct __zcc_ckd_wide {
	int neg;
	unsigned long long hi;
	unsigned long long lo;
};

/* Takes a value of a signed integer type as an operand. */
static inline struct __zcc_ckd_num
__zcc_ckd_s(
	long long value)
{
	struct __zcc_ckd_num num;

	/* The magnitude of a negative value is taken in unsigned arithmetic, which holds that of LLONG_MIN. */
	num.neg = 0;
	num.mag = (unsigned long long)value;
	if (value < 0) {
		num.neg = 1;
		num.mag = 0ULL - (unsigned long long)value;
	}

	/* Succeeded: the operand. */
	return num;
}

/* Takes a value of an unsigned integer type as an operand. */
static inline struct __zcc_ckd_num
__zcc_ckd_u(
	unsigned long long value)
{
	struct __zcc_ckd_num num;

	/* An unsigned value is its own magnitude. */
	num.neg = 0;
	num.mag = value;

	/* Succeeded: the operand. */
	return num;
}

/* Adds two operands into a wide result. */
static inline struct __zcc_ckd_wide
__zcc_ckd_add(
	struct __zcc_ckd_num x,
	struct __zcc_ckd_num y)
{
	struct __zcc_ckd_wide wide;

	/*
	 * Operands of one sign add their magnitudes, and a carry out of the
	 * low half goes to the high half.  Operands of opposite signs subtract
	 * the smaller magnitude from the larger, whose sign the result takes.
	 */
	wide.hi = 0;
	if (x.neg == y.neg) {
		wide.neg = x.neg;
		wide.lo = x.mag + y.mag;
		if (wide.lo < x.mag)
			wide.hi = 1;
	} else if (x.mag >= y.mag) {
		wide.neg = x.neg;
		wide.lo = x.mag - y.mag;
	} else {
		wide.neg = y.neg;
		wide.lo = y.mag - x.mag;
	}

	/* A zero result is not negative. */
	if (wide.hi == 0 && wide.lo == 0)
		wide.neg = 0;

	/* Succeeded: the sum. */
	return wide;
}

/* Subtracts the second operand from the first into a wide result. */
static inline struct __zcc_ckd_wide
__zcc_ckd_sub(
	struct __zcc_ckd_num x,
	struct __zcc_ckd_num y)
{
	struct __zcc_ckd_wide wide;

	/* x - y is x + (-y); the sum makes a zero result not negative. */
	y.neg = !y.neg;
	wide = __zcc_ckd_add(x, y);

	/* Succeeded: the difference. */
	return wide;
}

/* Multiplies two operands into a wide result. */
static inline struct __zcc_ckd_wide
__zcc_ckd_mul(
	struct __zcc_ckd_num x,
	struct __zcc_ckd_num y)
{
	struct __zcc_ckd_wide wide;
	unsigned long long x_low;
	unsigned long long x_high;
	unsigned long long y_low;
	unsigned long long y_high;
	unsigned long long low_low;
	unsigned long long low_high;
	unsigned long long high_low;
	unsigned long long middle;

	/* Splits each magnitude into 32-bit halves, whose products fit 64 bits. */
	x_low = x.mag & 0xffffffffULL;
	x_high = x.mag >> 32;
	y_low = y.mag & 0xffffffffULL;
	y_high = y.mag >> 32;

	/* Forms the four partial products. */
	low_low = x_low * y_low;
	low_high = x_low * y_high;
	high_low = x_high * y_low;
	wide.hi = x_high * y_high;

	/*
	 * Adds the bits 32 to 63 of the partial products: three values below
	 * 2^32 each, so the sum fits, and its bits above 32 carry into the
	 * high half.
	 */
	middle = (low_low >> 32) + (low_high & 0xffffffffULL) + (high_low & 0xffffffffULL);
	wide.lo = (middle << 32) | (low_low & 0xffffffffULL);
	wide.hi += (low_high >> 32) + (high_low >> 32) + (middle >> 32);

	/* The product is negative when the signs differ and it is not zero. */
	wide.neg = 0;
	if (x.neg != y.neg && (wide.hi != 0 || wide.lo != 0))
		wide.neg = 1;

	/* Succeeded: the product. */
	return wide;
}

/* Reports the low 64 bits of a wide result in two's complement, the value every result type wraps around from. */
static inline unsigned long long
__zcc_ckd_bits(
	struct __zcc_ckd_wide wide)
{
	/* A negative result is the magnitude negated modulo 2^64. */
	if (wide.neg)
		return 0ULL - wide.lo;

	/* A result that is not negative is its low half. */
	return wide.lo;
}

/* Reports whether a wide result is outside a signed type whose largest value is max. */
static inline _Bool
__zcc_ckd_over_signed(
	struct __zcc_ckd_wide wide,
	unsigned long long max)
{
	/* A magnitude of more than 64 bits fits no type. */
	if (wide.hi != 0)
		return 1;

	/* A negative result fits down to -(max + 1), a positive one up to max. */
	if (wide.neg)
		return wide.lo > max + 1;

	/* Reports whether the positive result is above the largest value. */
	return wide.lo > max;
}

/* Reports whether a wide result is outside an unsigned type whose largest value is max. */
static inline _Bool
__zcc_ckd_over_unsigned(
	struct __zcc_ckd_wide wide,
	unsigned long long max)
{
	/* A magnitude of more than 64 bits fits no type. */
	if (wide.hi != 0)
		return 1;

	/* No negative value fits an unsigned type; zero is never negative. */
	if (wide.neg)
		return 1;

	/* Reports whether the result is above the largest value. */
	return wide.lo > max;
}

/*
 * The stores, one for each result type the macros take.  Each stores the
 * result wrapped around to the width of the type (the conversion to a
 * signed type keeps the low bits, as this compiler converts) and reports
 * whether the stored value differs from the mathematical one.
 */

/* Stores a result in a signed char. */
static inline _Bool
__zcc_ckd_put_schar(
	signed char *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (signed char)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_signed(wide, (unsigned char)-1 >> 1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in a short. */
static inline _Bool
__zcc_ckd_put_short(
	short *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (short)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_signed(wide, (unsigned short)-1 >> 1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in an int. */
static inline _Bool
__zcc_ckd_put_int(
	int *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (int)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_signed(wide, ~0U >> 1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in a long. */
static inline _Bool
__zcc_ckd_put_long(
	long *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (long)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_signed(wide, ~0UL >> 1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in a long long. */
static inline _Bool
__zcc_ckd_put_llong(
	long long *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (long long)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_signed(wide, ~0ULL >> 1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in an unsigned char. */
static inline _Bool
__zcc_ckd_put_uchar(
	unsigned char *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (unsigned char)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_unsigned(wide, (unsigned char)-1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in an unsigned short. */
static inline _Bool
__zcc_ckd_put_ushort(
	unsigned short *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (unsigned short)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_unsigned(wide, (unsigned short)-1);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in an unsigned int. */
static inline _Bool
__zcc_ckd_put_uint(
	unsigned int *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (unsigned int)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_unsigned(wide, ~0U);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in an unsigned long. */
static inline _Bool
__zcc_ckd_put_ulong(
	unsigned long *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = (unsigned long)__zcc_ckd_bits(wide);
	over = __zcc_ckd_over_unsigned(wide, ~0UL);

	/* Reports the overflow. */
	return over;
}

/* Stores a result in an unsigned long long. */
static inline _Bool
__zcc_ckd_put_ullong(
	unsigned long long *result,
	struct __zcc_ckd_wide wide)
{
	_Bool over;

	/* Stores the wrapped value and tells whether it is the whole result. */
	*result = __zcc_ckd_bits(wide);
	over = __zcc_ckd_over_unsigned(wide, ~0ULL);

	/* Reports the overflow. */
	return over;
}

/* Converts an operand of any integer type the macros take; other types have no association. */
#define __zcc_ckd_num_of(a) _Generic((a), \
	signed char: __zcc_ckd_s, \
	short: __zcc_ckd_s, \
	int: __zcc_ckd_s, \
	long: __zcc_ckd_s, \
	long long: __zcc_ckd_s, \
	unsigned char: __zcc_ckd_u, \
	unsigned short: __zcc_ckd_u, \
	unsigned int: __zcc_ckd_u, \
	unsigned long: __zcc_ckd_u, \
	unsigned long long: __zcc_ckd_u)(a)

/* Picks the store for the type of *r; *r itself is not evaluated. */
#define __zcc_ckd_put_of(r) _Generic(*(r), \
	signed char: __zcc_ckd_put_schar, \
	short: __zcc_ckd_put_short, \
	int: __zcc_ckd_put_int, \
	long: __zcc_ckd_put_long, \
	long long: __zcc_ckd_put_llong, \
	unsigned char: __zcc_ckd_put_uchar, \
	unsigned short: __zcc_ckd_put_ushort, \
	unsigned int: __zcc_ckd_put_uint, \
	unsigned long: __zcc_ckd_put_ulong, \
	unsigned long long: __zcc_ckd_put_ullong)

#define ckd_add(r, a, b) __zcc_ckd_put_of(r)((r), __zcc_ckd_add(__zcc_ckd_num_of(a), __zcc_ckd_num_of(b)))
#define ckd_sub(r, a, b) __zcc_ckd_put_of(r)((r), __zcc_ckd_sub(__zcc_ckd_num_of(a), __zcc_ckd_num_of(b)))
#define ckd_mul(r, a, b) __zcc_ckd_put_of(r)((r), __zcc_ckd_mul(__zcc_ckd_num_of(a), __zcc_ckd_num_of(b)))
#endif
#else
#define __STDC_VERSION_STDCKDINT_H__ 202311L

#define ckd_add(r, a, b) __builtin_add_overflow((a), (b), (r))
#define ckd_sub(r, a, b) __builtin_sub_overflow((a), (b), (r))
#define ckd_mul(r, a, b) __builtin_mul_overflow((a), (b), (r))
#endif

#endif
