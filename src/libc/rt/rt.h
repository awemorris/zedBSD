/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Internal declarations shared by the compiler runtime's integer files.
 *
 * This file is a member of libzedbsd-builtins.a, which the system's C
 * compiler and the zedBSD compiler both build and link.
 */

#ifndef RT_H
#define RT_H

#include <stddef.h>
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
#define rt_u64_mul_wide __zedbsd_rt_u64_mul_wide
#define rt_u64_divmod __zedbsd_rt_u64_divmod
#define rt_abort_overflow __zedbsd_rt_abort_overflow
#define rt_pack_binary32 __zedbsd_rt_pack_binary32
#define rt_pack_binary64 __zedbsd_rt_pack_binary64
#define rt_pack_x87 __zedbsd_rt_pack_x87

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
 * stands in.
 *
 * Procedure referenced: System V AMD64 psABI 3.2.3 (a 128-bit integer and a
 * two-eightbyte INTEGER aggregate go in the same two registers); AAPCS64 6.8.2
 * (a composite of two 64-bit integers and a 128-bit integer are both passed
 * in a register pair and returned in x0 and x1); RISC-V psABI integer calling
 * convention (a register pair for both).
 *
 * That agreement holds for the little-endian x86_64, aarch64 and riscv64, and
 * only where each 128-bit parameter starts on an even register, which is true
 * of every entry point below.  A big-endian target orders the halves the
 * other way, so there the two-half type is not an equal stand-in.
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

/*
 * Whether the 128-bit entry points are built: only for 64-bit registers, and
 * only when they can take the compiler's 128-bit type or the two-half type
 * agrees with it.  A 64-bit target that is not known to be little-endian
 * (including a compiler that does not say) gets no 128-bit functions, the
 * same as a target with 32-bit registers.
 */
#if (defined(__LP64__) || defined(_LP64)) && \
    (RT_HAS_INT128 || \
     (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
      __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__))
#define RT_BUILD_128 1
#else
#define RT_BUILD_128 0
#endif

/*
 * The floating-point type that has the IEEE 754 binary128 format, for the files that convert to it or compute with it.
 *
 * On a target whose long double is binary128 (arm64 and riscv64) it is long double.  A host test that has no such target
 * names another type of that format with RT_TF_TYPE, so that the algorithms can be run there.  RT_TF_COMPLEX spells the
 * complex type of the same format, which a typedef name cannot do.  Where neither exists the files that need the type are
 * left out.
 */
#if defined(RT_TF_TYPE)
typedef RT_TF_TYPE rt_tf;
#define RT_TF_COMPLEX RT_TF_TYPE _Complex
#define RT_HAS_TF 1
#elif defined(__aarch64__) || (defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64)
#if defined(__LDBL_MANT_DIG__) && __LDBL_MANT_DIG__ != 113
#error "long double must be the IEEE 754 binary128 format on this target"
#endif
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the binary128 files take the bytes in little-endian order"
#endif
typedef long double rt_tf;
#define RT_TF_COMPLEX long double _Complex
#define RT_HAS_TF 1
#else
#define RT_HAS_TF 0
#endif

/*
 * The helpers are shared between the files of the runtime only.  Hiding them keeps their names out of the dynamic symbol
 * table of a shared object that links the runtime in; the entry points of the compiler's interface stay visible.
 */
#if defined(__GNUC__) || defined(__clang__)
#define RT_HELPER __attribute__((visibility("hidden")))
#else
#define RT_HELPER
#endif

RT_HELPER struct rt_u128 rt_u128_from_tu(rt_tu value);
RT_HELPER rt_tu rt_tu_from_u128(struct rt_u128 value);
RT_HELPER struct rt_u128 rt_u128_add(struct rt_u128 a, struct rt_u128 b);
RT_HELPER struct rt_u128 rt_u128_sub(struct rt_u128 a, struct rt_u128 b);
RT_HELPER struct rt_u128 rt_u128_neg(struct rt_u128 a);
RT_HELPER struct rt_u128 rt_u128_mul(struct rt_u128 a, struct rt_u128 b);	/* low 128 bits */
RT_HELPER struct rt_u128 rt_u128_shl(struct rt_u128 a, unsigned count);	/* count 0..127 */
RT_HELPER struct rt_u128 rt_u128_lshr(struct rt_u128 a, unsigned count);
RT_HELPER struct rt_u128 rt_u128_ashr(struct rt_u128 a, unsigned count);
RT_HELPER int rt_u128_cmp(struct rt_u128 a, struct rt_u128 b);		/* unsigned: -1, 0, 1 */
RT_HELPER int rt_s128_cmp(struct rt_u128 a, struct rt_u128 b);		/* signed */
RT_HELPER struct rt_u128 rt_u128_divmod(struct rt_u128 n, struct rt_u128 d, struct rt_u128 *remainder);	/* d == 0: all ones, remainder n */
RT_HELPER uint64_t rt_u64_mul_high(uint64_t a, uint64_t b);			/* the high 64 bits of a*b, from 32-bit halves */
RT_HELPER uint64_t rt_u64_mul_low(uint64_t a, uint64_t b);			/* the low 64 bits of a*b, from 32-bit halves */
RT_HELPER uint64_t rt_u64_mul_wide(uint64_t a, uint64_t b, uint64_t *high);	/* the low 64 bits of a*b; the high 64 bits through the pointer */
RT_HELPER uint64_t rt_u64_divmod(uint64_t n, uint64_t d, uint64_t *remainder);	/* d == 0: UINT64_MAX, remainder n; uses no 64-bit division */
RT_HELPER void rt_abort_overflow(void);	/* calls abort(); in rt-trapv.c */

/*
 * Build the bit pattern of a floating-point number from the sign and the magnitude of an
 * integer, in rt-conv-helpers.c.  The result is the nearest representable value, a tie going
 * to the one whose last bit is even.  A zero magnitude gives positive zero whatever the sign.
 * Nothing here uses a floating-point operation, so the caller turns the bits into a floating
 * type by copying them.
 */
RT_HELPER uint32_t rt_pack_binary32(int negative, struct rt_u128 magnitude);	/* IEEE 754 binary32; a magnitude that is too large gives infinity */
RT_HELPER uint64_t rt_pack_binary64(int negative, struct rt_u128 magnitude);	/* IEEE 754 binary64 */
RT_HELPER void rt_pack_x87(int negative, struct rt_u128 magnitude, unsigned char out[10]);	/* x87 extended precision, little-endian, 10 bytes */

#endif
