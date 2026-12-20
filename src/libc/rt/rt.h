/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Internal declarations shared by the compiler runtime's integer files.
 */

#ifndef RT_H
#define RT_H

#include <stdint.h>

/*
 * The helpers below are ordinary external functions, so their object symbols
 * are renamed into the reserved namespace.  A program that defines a function
 * with one of the plain names can never collide with the runtime.
 */
#define rt_u128_from_tu __zedbsd_rt_u128_from_tu
#define rt_tu_from_u128 __zedbsd_rt_tu_from_u128
#define rt_u128_add __zedbsd_rt_u128_add
#define rt_u128_sub __zedbsd_rt_u128_sub
#define rt_u128_neg __zedbsd_rt_u128_neg
#define rt_u128_mul __zedbsd_rt_u128_mul
#define rt_u128_shl __zedbsd_rt_u128_shl
#define rt_u128_lshr __zedbsd_rt_u128_lshr
#define rt_u128_ashr __zedbsd_rt_u128_ashr
#define rt_u128_cmp __zedbsd_rt_u128_cmp
#define rt_s128_cmp __zedbsd_rt_s128_cmp
#define rt_u128_divmod __zedbsd_rt_u128_divmod
#define rt_u64_mul_high __zedbsd_rt_u64_mul_high
#define rt_u64_mul_low __zedbsd_rt_u64_mul_low
#define rt_u64_divmod __zedbsd_rt_u64_divmod
#define rt_abort_overflow __zedbsd_rt_abort_overflow

/*
 * A 128-bit integer as two 64-bit halves.
 *
 * The 128-bit arithmetic is written on this type so that it never needs a
 * 128-bit operation from the compiler.  An instance is a plain value that
 * the caller owns.
 */
struct rt_u128 {
	uint64_t low;
	uint64_t high;
};

/*
 * The entry points take and return the compiler's 128-bit types when it has
 * them.  Without them (or when RT_FORCE_PAIR is defined) the two-half type
 * stands in, which uses the same registers for a first-argument value.
 */
#if defined(__SIZEOF_INT128__) && !defined(RT_FORCE_PAIR)
typedef unsigned __int128 rt_tu;
typedef __int128 rt_ti;
#define RT_HAS_INT128 1
#else
typedef struct rt_u128 rt_tu;
typedef struct rt_u128 rt_ti;
#define RT_HAS_INT128 0
#endif

struct rt_u128 rt_u128_from_tu(rt_tu value);
rt_tu rt_tu_from_u128(struct rt_u128 value);
struct rt_u128 rt_u128_add(struct rt_u128 a, struct rt_u128 b);
struct rt_u128 rt_u128_sub(struct rt_u128 a, struct rt_u128 b);
struct rt_u128 rt_u128_neg(struct rt_u128 a);
struct rt_u128 rt_u128_mul(struct rt_u128 a, struct rt_u128 b);	/* low 128 bits */
struct rt_u128 rt_u128_shl(struct rt_u128 a, unsigned count);	/* count 0..127 */
struct rt_u128 rt_u128_lshr(struct rt_u128 a, unsigned count);
struct rt_u128 rt_u128_ashr(struct rt_u128 a, unsigned count);
int rt_u128_cmp(struct rt_u128 a, struct rt_u128 b);		/* unsigned: -1, 0, 1 */
int rt_s128_cmp(struct rt_u128 a, struct rt_u128 b);		/* signed */
struct rt_u128 rt_u128_divmod(struct rt_u128 n, struct rt_u128 d, struct rt_u128 *remainder);	/* d == 0: all ones, remainder n */
uint64_t rt_u64_mul_high(uint64_t a, uint64_t b);			/* the high 64 bits of a*b, from 32-bit halves */
uint64_t rt_u64_mul_low(uint64_t a, uint64_t b);			/* the low 64 bits of a*b, from 32-bit halves */
uint64_t rt_u64_divmod(uint64_t n, uint64_t d, uint64_t *remainder);	/* d == 0: UINT64_MAX, remainder n; uses no 64-bit division */
void rt_abort_overflow(void);	/* calls abort(); in rt-trapv.c */

#endif
