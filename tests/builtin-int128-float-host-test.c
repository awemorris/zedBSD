/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the LLVM compiler-rt builtins that convert a 128-bit
 * integer to and from long double, double and float (BUG-841: a program
 * that converts an __int128 to a long double needs __floattixf, which the
 * C library did not carry).  The builtins that build/<dir>/libc puts in
 * libclang_rt.builtins.a are compiled here under other names, so that the
 * host's own conversions are the reference; the values are the boundaries
 * (zero, one, plus and minus 2^100, 2^127 - 1, the most negative value,
 * a rounding tie) and a run of pseudo-random operands.
 *
 * B=build/llvm-source/compiler-rt/lib/builtins
 * cc -O1 -std=gnu11 -Wall -Wextra -Werror -I$B \
 *    -D__floattixf=zb_floattixf -D__floatuntixf=zb_floatuntixf \
 *    -D__fixxfti=zb_fixxfti -D__fixunsxfti=zb_fixunsxfti \
 *    -D__floattidf=zb_floattidf -D__floatuntidf=zb_floatuntidf \
 *    -D__floattisf=zb_floattisf -D__floatuntisf=zb_floatuntisf \
 *    -D__fixdfti=zb_fixdfti -D__fixunsdfti=zb_fixunsdfti \
 *    -D__fixsfti=zb_fixsfti -D__fixunssfti=zb_fixunssfti \
 *    tests/builtin-int128-float-host-test.c \
 *    $B/floattixf.c $B/floatuntixf.c $B/fixxfti.c $B/fixunsxfti.c \
 *    $B/floattidf.c $B/floatuntidf.c $B/floattisf.c $B/floatuntisf.c \
 *    $B/fixdfti.c $B/fixunsdfti.c $B/fixsfti.c $B/fixunssfti.c \
 *    -o <out> && <out>
 *
 * The host must be x86_64 (a long double of 64 significant bits).
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef __int128 i128;
typedef unsigned __int128 u128;

long double zb_floattixf(i128 a);
long double zb_floatuntixf(u128 a);
i128 zb_fixxfti(long double a);
u128 zb_fixunsxfti(long double a);
double zb_floattidf(i128 a);
double zb_floatuntidf(u128 a);
float zb_floattisf(i128 a);
float zb_floatuntisf(u128 a);
i128 zb_fixdfti(double a);
u128 zb_fixunsdfti(double a);
i128 zb_fixsfti(float a);
u128 zb_fixunssfti(float a);

/* The pseudo-random operands each form is checked on. */
#define RANDOM_ROUNDS	200000U

static unsigned failures;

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

	check(zb_floattixf(sv) == (long double)sv, "floattixf", bits);
	check(zb_floatuntixf(uv) == (long double)uv, "floatuntixf", bits);
	check(zb_floattidf(sv) == (double)sv, "floattidf", bits);
	check(zb_floatuntidf(uv) == (double)uv, "floatuntidf", bits);
	check(zb_floattisf(sv) == (float)sv, "floattisf", bits);
	check(zb_floatuntisf(uv) == (float)uv, "floatuntisf", bits);
}

/* The checks of one long double operand (and the narrower ones made from it). */
static void
check_float(long double x)
{
	volatile long double vx = x;
	long double lx = vx;
	volatile double vd = (double)lx;
	double dx = vd;
	volatile float vf = (float)lx;
	float fx = vf;

	if (lx > -1.0e38L && lx < 1.0e38L) {
		check(zb_fixxfti(lx) == (i128)lx, "fixxfti", (u128)(i128)lx);
		check(zb_fixdfti(dx) == (i128)dx, "fixdfti", (u128)(i128)dx);
		check(zb_fixsfti(fx) == (i128)fx, "fixsfti", (u128)(i128)fx);
		if (lx >= 0) {
			check(zb_fixunsxfti(lx) == (u128)lx, "fixunsxfti", (u128)lx);
			check(zb_fixunsdfti(dx) == (u128)dx, "fixunsdfti", (u128)dx);
			check(zb_fixunssfti(fx) == (u128)fx, "fixunssfti", (u128)fx);
		}
	}
}

int
main(void)
{
	/* The constants the host compiler folds, against the builtins at run time. */
	const long double two100 = 0x1p100L;
	const long double two127 = 0x1p127L;
	volatile i128 pos = (i128)1 << 100;
	volatile i128 neg = -((i128)1 << 100);
	volatile i128 max = (i128)(((u128)1 << 127) - 1);
	volatile i128 min = (i128)((u128)1 << 127);
	volatile i128 zero = 0;
	volatile u128 umax = ~(u128)0;
	uint64_t state = 0x123456789abcdef0ULL;
	unsigned i;

	check(zb_floattixf(zero) == 0.0L, "zero", 0);
	check(zb_floattixf(pos) == two100, "2^100", (u128)pos);
	check(zb_floattixf(neg) == -two100, "-2^100", (u128)neg);
	check(zb_floattixf(max) == two127, "2^127-1", (u128)max);
	check(zb_floattixf(min) == -two127, "min", (u128)min);
	check(zb_floatuntixf(umax) == 0x1p128L, "umax", umax);
	check(zb_fixxfti(two100) == (i128)1 << 100, "fix 2^100", 0);
	check(zb_fixxfti(-two100) == -((i128)1 << 100), "fix -2^100", 0);
	check(zb_fixxfti(0.0L) == 0, "fix 0", 0);
	check(zb_fixunsxfti(two127) == (u128)1 << 127, "fixun 2^127", 0);
	/* the round trip of a value a long double holds exactly */
	check(zb_fixxfti(zb_floattixf(pos)) == pos, "roundtrip 2^100", 0);
	check(zb_fixxfti(zb_floattixf(neg)) == neg, "roundtrip -2^100", 0);
	check(zb_fixxfti(zb_floattixf(zero)) == 0, "roundtrip 0", 0);
	/* 2^64 + 1 does not fit in 64 significant bits only above 2^64; 2^65 + 1 is a rounding tie case. */
	check_integer(make(0, 1));
	check_integer(make(1, 1));
	check_integer(make(2, 1));
	check_integer(make(2, 0x400));
	check_integer(make(0x7fffffffffffffffULL, ~0ULL));
	check_integer(make(0x8000000000000000ULL, 0));
	check_integer(make(~0ULL, ~0ULL));
	check_integer(make(0, 0));
	check_integer(make(1ULL << 36, 0));
	check_integer(make(~0ULL, 0));

	check_float(0.0L);
	check_float(1.0L);
	check_float(-1.0L);
	check_float(two100);
	check_float(-two100);
	check_float(0x1.fffffffffffffffep126L);
	check_float(0.5L);
	check_float(-0.75L);
	check_float(1.5e30L);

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
		check_float((long double)(i128)(make(hi, lo) >> (shift + 1U)) / 3.0L);
	}

	if (failures != 0) {
		printf("builtin-int128-float-host-test: %u FAIL\n", failures);
		return 1;
	}
	printf("builtin-int128-float-host-test: PASS\n");
	return 0;
}
