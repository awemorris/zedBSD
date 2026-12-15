/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the LLVM compiler-rt builtins that convert a 128-bit
 * integer to and from the IEEE binary128 type (BUG-841: the arm64 and
 * riscv64 libraries had no __floattitf, __floatuntitf, __fixtfti and
 * __fixunstfti; their long double is a binary128).  The builtins that
 * build/<dir>/libc puts in libclang_rt.builtins.a are compiled here under
 * other names, with the host's __float128 for the type, so that the host's
 * own conversions are the reference; the values are the boundaries (zero,
 * plus and minus 2^100, 2^127 - 1, the most negative value) and a run of
 * pseudo-random operands.  The binary128 holds 113 significant bits, so
 * the conversions of a large operand round.
 *
 * B=build/llvm-source/compiler-rt/lib/builtins
 * cc -O1 -std=gnu11 -Wall -Wextra -Werror -I$B \
 *    -D__floattitf=zb_floattitf -D__floatuntitf=zb_floatuntitf \
 *    -D__fixtfti=zb_fixtfti -D__fixunstfti=zb_fixunstfti \
 *    tests/builtin-int128-tf-host-test.c \
 *    $B/floattitf.c $B/floatuntitf.c $B/fixtfti.c $B/fixunstfti.c \
 *    -o <out> && <out>
 *
 * The host must be x86_64 or another one with __float128.
 */

#include <stdint.h>
#include <stdio.h>

typedef __int128 i128;
typedef unsigned __int128 u128;
typedef __float128 f128;

f128 zb_floattitf(i128 a);
f128 zb_floatuntitf(u128 a);
i128 zb_fixtfti(f128 a);
u128 zb_fixunstfti(f128 a);

/* The pseudo-random operands each form is checked on. */
#define RANDOM_ROUNDS	200000U

static unsigned failures;

/* 2^127 and 2^128 as binary128 values, set by main. */
static f128 limit_signed;
static f128 limit_unsigned;

static void
check(int ok, const char *what, u128 operand)
{
	if (!ok) {
		failures++;
		if (failures <= 20)
			printf("FAIL %s operand %016llx%016llx\n", what,
			    (unsigned long long)(operand >> 64),
			    (unsigned long long)operand);
	}
}

static u128
make(uint64_t high, uint64_t low)
{
	return ((u128)high << 64) | low;
}

/* The checks of one 128-bit operand, read through volatile so that the host compiler converts at run time. */
static void
check_integer(u128 bits)
{
	volatile i128 s = (i128)bits;
	volatile u128 u = bits;
	i128 sv = s;
	u128 uv = u;
	f128 fs = (f128)sv;
	f128 fu = (f128)uv;

	check(zb_floattitf(sv) == fs, "floattitf", bits);
	check(zb_floatuntitf(uv) == fu, "floatuntitf", bits);
	/* A value out of the range of the integer is not defined by the language: left out. */
	if (fs < limit_signed)
		check(zb_fixtfti(fs) == (i128)fs, "fixtfti", bits);
	if (fu < limit_unsigned)
		check(zb_fixunstfti(fu) == (u128)fu, "fixunstfti", bits);
}

int
main(void)
{
	volatile i128 pos = (i128)1 << 100;
	volatile i128 neg = -((i128)1 << 100);
	volatile i128 max = (i128)(((u128)1 << 127) - 1);
	volatile i128 min = (i128)((u128)1 << 127);
	volatile i128 zero = 0;
	volatile u128 umax = ~(u128)0;
	uint64_t state = 0x123456789abcdef0ULL;
	f128 two100 = 1;
	f128 two127;
	unsigned i;

	for (i = 0; i < 100; i++)
		two100 *= 2;
	two127 = two100 * 134217728;	/* 2^27 */
	limit_signed = two127;
	limit_unsigned = two127 * 2;
	check(zb_floattitf(zero) == 0, "zero", 0);
	check(zb_floattitf(pos) == two100, "2^100", (u128)pos);
	check(zb_floattitf(neg) == -two100, "-2^100", (u128)neg);
	check_integer(make(0, 0));
	check_integer(make(0, 1));
	check_integer(make(1, 1));
	check_integer(make(1ULL << 36, 0));
	check_integer((u128)pos);
	check_integer((u128)neg);
	check_integer((u128)max);
	check_integer((u128)min);
	check_integer(umax);
	/* the exact round trips */
	check(zb_fixtfti(zb_floattitf(pos)) == pos, "roundtrip 2^100", 0);
	check(zb_fixtfti(zb_floattitf(neg)) == neg, "roundtrip -2^100", 0);
	check(zb_fixtfti(zb_floattitf(zero)) == 0, "roundtrip 0", 0);
	check(zb_fixtfti(zb_floattitf(min)) == min, "roundtrip min", 0);
	check(zb_floattitf(max) == two127, "2^127-1", (u128)max);
	check(zb_floattitf(min) == -two127, "min", (u128)min);

	for (i = 0; i < RANDOM_ROUNDS; i++) {
		uint64_t hi, lo;
		unsigned shift;

		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		hi = state;
		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		lo = state;
		state = state * 6364136223846793005ULL + 1442695040888963407ULL;
		shift = (unsigned)(state >> 58) * 2U;	/* 0..126 */
		check_integer(make(hi, lo) >> shift);
	}

	if (failures != 0) {
		printf("builtin-int128-tf-host-test: %u FAIL\n", failures);
		return 1;
	}
	printf("builtin-int128-tf-host-test: PASS\n");
	return 0;
}
