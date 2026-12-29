/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the library's floating-point environment functions
 * (src/libc/fenv.c, built with every public name changed to zed_<name>) on
 * the host's x86-64 CPU, which has both the SSE and the x87 unit.
 *
 * Every operation under test is on a volatile operand, so the compiler
 * cannot fold it or move it across a call into the library.  The expected
 * values come from IEEE 754 and C17 7.6, not from the library.
 *
 * This file includes the library's <fenv.h> by path and not the host's, and
 * does not include a <float.h> at all; the limits come from the compiler's
 * predefined macros.
 *
 * It prints the number of checks and failures and exits non-zero on a failure;
 * tests/libc-fenv-host-test.sh prints the verdict.
 */

#include <stdio.h>
#include <string.h>

#include "include/libc/fenv.h"

/* The function the library's <float.h> uses when the compiler has no builtin. */
int zed___flt_rounds(void);

/* The build with the directed rounding modes held back, for the one check of the gate. */
int zedg_fesetround(int);
int zedg_fegetround(void);

#define ALL_EXCEPT FE_ALL_EXCEPT

static int checks;
static int failed;

/* Records one check of an integer value. */
static void
check_int(
	long actual,
	long expected,
	const char *what)
{
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got 0x%lx, want 0x%lx\n", what, actual, expected);
	}
}

/* Records one check of a 64-bit pattern. */
static void
check_bits(
	unsigned long long actual,
	unsigned long long expected,
	const char *what)
{
	checks++;
	if (actual != expected) {
		failed++;
		printf("FAIL: %s: got 0x%llx, want 0x%llx\n", what, actual, expected);
	}
}

/* Returns the bit pattern of a double. */
static unsigned long long
double_bits(
	double value)
{
	unsigned long long bits;

	memcpy(&bits, &value, sizeof(bits));

	return bits;
}

/* Returns the bit pattern of a float. */
static unsigned int
float_bits(
	float value)
{
	unsigned int bits;

	memcpy(&bits, &value, sizeof(bits));

	return bits;
}

/* Lowers every flag and runs one operation, then returns the flags it raised. */
static int
flags_after_divide(
	volatile double numerator,
	volatile double denominator)
{
	volatile double quotient;

	zed_feclearexcept(ALL_EXCEPT);
	quotient = numerator / denominator;
	(void)quotient;

	return zed_fetestexcept(ALL_EXCEPT);
}

/* e1: the flags that arithmetic raises. */
static void
test_arithmetic_flags(void)
{
	volatile double zero = 0.0;
	volatile double one = 1.0;
	volatile double three = 3.0;
	volatile double big = __DBL_MAX__;
	volatile double tiny = __DBL_MIN__;
	volatile double denormal = 0x1p-1074;
	volatile double infinity = 1.0 / zero;
	volatile double product;
	volatile double difference;
	volatile float fone = 1.0f;
	volatile float fzero = 0.0f;
	volatile float fquotient;
	volatile long double lone = 1.0L;
	volatile long double lzero = 0.0L;
	volatile long double lquotient;

	/* A divide by zero raises only its own flag. */
	check_int(flags_after_divide(one, zero), FE_DIVBYZERO, "e1 1.0/0.0");

	/* An invalid operation raises only its own flag. */
	check_int(flags_after_divide(zero, zero), FE_INVALID, "e1 0.0/0.0");
	zed_feclearexcept(ALL_EXCEPT);
	difference = infinity - infinity;
	(void)difference;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_INVALID, "e1 inf-inf");

	/* An overflow is inexact too. */
	zed_feclearexcept(ALL_EXCEPT);
	product = big * 2.0;
	(void)product;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_OVERFLOW | FE_INEXACT, "e1 DBL_MAX*2");

	/* An underflow to zero is inexact too. */
	zed_feclearexcept(ALL_EXCEPT);
	product = tiny * tiny;
	(void)product;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_UNDERFLOW | FE_INEXACT, "e1 DBL_MIN*DBL_MIN");

	/* One third is not representable. */
	check_int(flags_after_divide(one, three), FE_INEXACT, "e1 1.0/3.0");

	/* A subnormal operand raises the x86 denormal flag, which has no C name. */
	zed_feclearexcept(ALL_EXCEPT);
	product = denormal * 1.0;
	(void)product;
	check_int(zed_fetestexcept(ALL_EXCEPT), 0, "e1 0x1p-1074*1.0");

	/* The SSE single-precision divide raises the same flag. */
	zed_feclearexcept(ALL_EXCEPT);
	fquotient = fone / fzero;
	(void)fquotient;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_DIVBYZERO, "e1 1.0f/0.0f");

	/* The x87 unit raises its own copy of the flag, and the library reads both. */
	zed_feclearexcept(ALL_EXCEPT);
	lquotient = lone / lzero;
	(void)lquotient;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_DIVBYZERO, "e1 1.0L/0.0L");
}

/* e2: lowering one flag among many, in both units. */
static void
test_clear(void)
{
	volatile long double lone = 1.0L;
	volatile long double lzero = 0.0L;
	volatile long double lquotient;

	/* Lowering the overflow flag leaves the other four. */
	zed_feclearexcept(ALL_EXCEPT);
	check_int(zed_feraiseexcept(ALL_EXCEPT), 0, "e2 raise all");
	check_int(zed_feclearexcept(FE_OVERFLOW), 0, "e2 clear overflow");
	check_int(zed_fetestexcept(ALL_EXCEPT), ALL_EXCEPT & ~FE_OVERFLOW, "e2 all but overflow");

	/* A flag raised by the x87 unit is lowered as well. */
	zed_feclearexcept(ALL_EXCEPT);
	lquotient = lone / lzero;
	(void)lquotient;
	check_int(zed_fetestexcept(FE_DIVBYZERO), FE_DIVBYZERO, "e2 x87 raised");
	zed_feclearexcept(FE_DIVBYZERO);
	check_int(zed_fetestexcept(ALL_EXCEPT), 0, "e2 x87 cleared");

	/* A bit that is not an exception is refused. */
	check_int(zed_feclearexcept(0x100), -1, "e2 clear bad bit");
	check_int(zed_feraiseexcept(0x100), -1, "e2 raise bad bit");
	check_int(zed_fetestexcept(0x100), 0, "e2 test bad bit");
}

/* e3: raising each flag by itself. */
static void
test_raise(void)
{
	int flag;
	int flags;

	/* Each flag raised alone is the only one seen, apart from inexact on overflow and underflow. */
	for (flag = FE_INVALID; flag <= FE_INEXACT; flag <<= 1) {
		zed_feclearexcept(ALL_EXCEPT);
		zed_feraiseexcept(flag);
		flags = zed_fetestexcept(ALL_EXCEPT);
		if (flag == FE_OVERFLOW || flag == FE_UNDERFLOW)
			flags &= ~FE_INEXACT;
		check_int(flags, flag, "e3 raise one flag");
	}
}

/* e4: saving and restoring selected flags. */
static void
test_exceptflag(void)
{
	volatile double one = 1.0;
	volatile double three = 3.0;
	volatile double zero = 0.0;
	volatile double quotient;
	fexcept_t saved;

	/* Saves the divide by zero. */
	zed_feclearexcept(ALL_EXCEPT);
	quotient = one / zero;
	(void)quotient;
	check_int(zed_fegetexceptflag(&saved, ALL_EXCEPT), 0, "e4 get");

	/* Replaces the state with an inexact result alone. */
	zed_feclearexcept(ALL_EXCEPT);
	quotient = one / three;
	(void)quotient;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_INEXACT, "e4 inexact alone");

	/* Restoring the divide by zero and the inexact flag leaves only the divide by zero. */
	check_int(zed_fesetexceptflag(&saved, FE_DIVBYZERO | FE_INEXACT), 0, "e4 set");
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_DIVBYZERO, "e4 only divbyzero");

	/* A missing destination and a bad bit are refused. */
	check_int(zed_fegetexceptflag(0, FE_INEXACT), -1, "e4 get null");
	check_int(zed_fegetexceptflag(&saved, 0x100), -1, "e4 get bad bit");
	check_int(zed_fesetexceptflag(0, FE_INEXACT), -1, "e4 set null");
	check_int(zed_fesetexceptflag(&saved, 0x100), -1, "e4 set bad bit");
}

/* r1: results under each rounding direction, and FLT_ROUNDS. */
static void
test_rounding(void)
{
	static const int directions[4] = { FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO };
	static const int flt_rounds[4] = { 1, 2, 3, 0 };
	static const unsigned long long third[4] = {
		0x3FD5555555555555ULL, 0x3FD5555555555556ULL,
		0x3FD5555555555555ULL, 0x3FD5555555555555ULL };
	static const unsigned long long minus_third[4] = {
		0xBFD5555555555555ULL, 0xBFD5555555555555ULL,
		0xBFD5555555555556ULL, 0xBFD5555555555555ULL };
	static const unsigned int float_third[4] = {
		0x3EAAAAABU, 0x3EAAAAABU, 0x3EAAAAAAU, 0x3EAAAAAAU };
	static const unsigned long long over[4] = {
		0x7FF0000000000000ULL, 0x7FF0000000000000ULL,
		0x7FEFFFFFFFFFFFFFULL, 0x7FEFFFFFFFFFFFFFULL };
	static const unsigned long long under[4] = {
		0x0ULL, 0x1ULL, 0x0ULL, 0x0ULL };
	volatile double one = 1.0;
	volatile double three = 3.0;
	volatile double big = __DBL_MAX__;
	volatile double tiny = __DBL_MIN__;
	volatile float fone = 1.0f;
	volatile float fthree = 3.0f;
	volatile double result;
	volatile float fresult;
	volatile long double lone = 1.0L;
	volatile long double lthree = 3.0L;
	volatile long double lresult;
	long double long_third[4];
	int i;

	/* Runs the same operations in each direction. */
	for (i = 0; i < 4; i++) {
		check_int(zed_fesetround(directions[i]), 0, "r1 set");
		check_int(zed_fegetround(), directions[i], "r1 get");

		result = one / three;
		check_bits(double_bits(result), third[i], "r1 1/3");

		result = -one / three;
		check_bits(double_bits(result), minus_third[i], "r1 -1/3");

		fresult = fone / fthree;
		check_bits(float_bits(fresult), float_third[i], "r1 1.0f/3.0f");

		result = big * 2.0;
		check_bits(double_bits(result), over[i], "r1 DBL_MAX*2");

		result = tiny * tiny;
		check_bits(double_bits(result), under[i], "r1 DBL_MIN*DBL_MIN");

		/* FLT_ROUNDS from the library and from the compiler agree with the direction. */
		check_int(zed___flt_rounds(), flt_rounds[i], "r1 __flt_rounds");
#if defined(__has_builtin)
#if __has_builtin(__builtin_flt_rounds)
		check_int(__builtin_flt_rounds(), flt_rounds[i], "r1 __builtin_flt_rounds");
		check_int(zed___flt_rounds(), __builtin_flt_rounds(), "r1 __flt_rounds is the builtin");
#endif
#endif

		/* The x87 unit follows the same direction. */
		lresult = lone / lthree;
		long_third[i] = lresult;
	}

	/* One third of a long double: up is above down, toward zero is down, nearest is up. */
	check_int(long_third[1] > long_third[2], 1, "r3 up > down");
	check_int(long_third[3] == long_third[2], 1, "r3 toward zero == down");
	check_int(long_third[0] == long_third[1], 1, "r3 nearest == up (x87 64-bit significand)");

	/* Leaves the direction at nearest. */
	zed_fesetround(FE_TONEAREST);
}

/* d1: the default environment. */
static void
test_default(void)
{
	zed_fesetround(FE_UPWARD);
	zed_feraiseexcept(ALL_EXCEPT);
	check_int(zed_fesetenv(FE_DFL_ENV), 0, "d1 fesetenv");
	check_int(zed_fegetround(), FE_TONEAREST, "d1 round");
	check_int(zed_fetestexcept(ALL_EXCEPT), 0, "d1 flags");
	check_int(zed___flt_rounds(), 1, "d1 FLT_ROUNDS");
}

/* g1: saving and restoring the whole environment. */
static void
test_environment(void)
{
	fenv_t saved;

	zed_fesetenv(FE_DFL_ENV);
	zed_fesetround(FE_UPWARD);
	zed_feraiseexcept(FE_OVERFLOW);
	check_int(zed_fegetenv(&saved), 0, "g1 fegetenv");
	zed_fesetenv(FE_DFL_ENV);
	check_int(zed_fegetround(), FE_TONEAREST, "g1 default round");
	check_int(zed_fesetenv(&saved), 0, "g1 fesetenv");
	check_int(zed_fegetround(), FE_UPWARD, "g1 restored round");
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_OVERFLOW, "g1 restored flags");
	zed_fesetenv(FE_DFL_ENV);

	/* A missing environment is refused. */
	check_int(zed_fegetenv(0), -1, "g1 fegetenv null");
	check_int(zed_fesetenv(0), -1, "g1 fesetenv null");
}

/* h1: holding the exceptions and updating the environment. */
static void
test_hold(void)
{
	volatile double one = 1.0;
	volatile double three = 3.0;
	volatile double quotient;
	fenv_t held;

	zed_fesetenv(FE_DFL_ENV);
	zed_fesetround(FE_UPWARD);
	zed_feraiseexcept(FE_DIVBYZERO);
	check_int(zed_feholdexcept(&held), 0, "h1 feholdexcept");
	check_int(zed_fetestexcept(ALL_EXCEPT), 0, "h1 flags held");
	check_int(zed_fegetround(), FE_UPWARD, "h1 round kept");

	/* An inexact result is raised while the flags are held. */
	quotient = one / three;
	(void)quotient;
	check_int(zed_feupdateenv(&held), 0, "h1 feupdateenv");
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_DIVBYZERO | FE_INEXACT, "h1 merged flags");
	check_int(zed_fegetround(), FE_UPWARD, "h1 round restored");
	zed_fesetenv(FE_DFL_ENV);

	/* A missing environment is refused. */
	check_int(zed_feholdexcept(0), -1, "h1 feholdexcept null");
	check_int(zed_feupdateenv(0), -1, "h1 feupdateenv null");
}

/* n1: what is refused. */
static void
test_refusals(void)
{
	volatile double one = 1.0;
	volatile double three = 3.0;
	volatile double quotient;
	fenv_t environment;
	fenv_t current;
	fenv_t after;

	zed_fesetenv(FE_DFL_ENV);
	zed_fesetround(FE_DOWNWARD);

	/* A rounding direction that does not exist is refused and changes nothing. */
	check_int(zed_fesetround(12345) != 0, 1, "n1 fesetround 12345");
	check_int(zed_fegetround(), FE_DOWNWARD, "n1 round after 12345");
	check_int(zed_fesetround(-1) != 0, 1, "n1 fesetround -1");
	check_int(zed_fegetround(), FE_DOWNWARD, "n1 round after -1");

	/* An environment with a bit the CPU cannot take is refused and changes nothing. */
	zed_fegetenv(&current);
	environment = current;
	environment.__mxcsr = 0x10000U | 0x1f80U;
	check_int(zed_fesetenv(&environment), -1, "n1 MXCSR bit 16");
	environment = current;
	environment.__status_word = 0x100U;
	check_int(zed_fesetenv(&environment), -1, "n1 status word bit 8");
	environment = current;
	environment.__status_word = 0x40U;
	check_int(zed_fesetenv(&environment), -1, "n1 status word SF");
	zed_fegetenv(&after);
	check_int(memcmp(&current, &after, sizeof(current)) == 0, 1, "n1 environment unchanged");
	check_int(zed_fegetround(), FE_DOWNWARD, "n1 round after bad environments");

	/* A zero-filled environment is refused without enabling traps or changing the environment. */
	memset(&environment, 0, sizeof(environment));
	check_int(zed_fesetenv(&environment) != 0, 1, "n1 zero env refused");
	zed_fegetenv(&after);
	check_int(memcmp(&current, &after, sizeof(current)) == 0, 1, "n1 environment unchanged after zero env");
	check_int(zed_fegetround(), FE_DOWNWARD, "n1 round unchanged after zero env");
	zed_feclearexcept(ALL_EXCEPT);
	quotient = one / three;
	(void)quotient;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_INEXACT, "n1 1.0/3.0 after zero env does not trap");

	zed_fesetenv(FE_DFL_ENV);

	/* The default environment is what the C library starts a program with. */
	zed_fegetenv(&current);
	check_int(current.__control_word, 0x037f, "n1 default control word");
	check_int(current.__status_word, 0, "n1 default status word");
	check_int(current.__mxcsr, 0x1f80, "n1 default MXCSR");
}

/* Reads the x87 control word directly from the hardware. */
static unsigned int
read_x87_control(void)
{
	unsigned short control;

	__asm__ volatile("fnstcw %0" : "=m"(control) : : "memory");

	return (unsigned int)control;
}

/* Reads the x87 status word directly from the hardware. */
static unsigned int
read_x87_status(void)
{
	unsigned short status;

	__asm__ volatile("fnstsw %0" : "=a"(status) : : "memory");

	return (unsigned int)status;
}

/* Reads the SSE MXCSR directly from the hardware. */
static unsigned int
read_sse_mxcsr(void)
{
	unsigned int mxcsr;

	__asm__ volatile("stmxcsr %0" : "=m"(mxcsr) : : "memory");

	return mxcsr;
}

/* x87: clearing, saving, restoring and holding x87 flags and trap masks. */
static void
test_x87_environment(void)
{
	volatile long double lone = 1.0L;
	volatile long double lzero = 0.0L;
	volatile long double lthree = 3.0L;
	volatile long double lquotient;
	fenv_t saved;
	fenv_t held;
	fenv_t unmasked;
	unsigned int fsw;
	unsigned int fcw;
	unsigned int mxcsr;

	/* Raises divide-by-zero and inexact on the x87 unit alone. */
	zed_fesetenv(FE_DFL_ENV);
	lquotient = lone / lzero;
	(void)lquotient;
	lquotient = lone / lthree;
	(void)lquotient;
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_DIVBYZERO | FE_INEXACT, "x87 two flags raised");

	/* Lowering one flag on x87 clears only that flag and keeps the other. */
	check_int(zed_feclearexcept(FE_DIVBYZERO), 0, "x87 clear divbyzero");
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_INEXACT, "x87 inexact remains after clear");
	fsw = read_x87_status();
	check_int((long)(fsw & 0x3fU), 0x20, "x87 status word keeps only PE");

	/* Saves both x87 flags, clears with FE_DFL_ENV, and restores both x87 flags. */
	zed_fesetenv(FE_DFL_ENV);
	lquotient = lone / lzero;
	(void)lquotient;
	lquotient = lone / lthree;
	(void)lquotient;
	check_int(zed_fegetenv(&saved), 0, "x87 fegetenv");
	check_int((long)(saved.__status_word & 0x3fU), 0x24, "x87 saved status word has ZE and PE");
	check_int(zed_fesetenv(FE_DFL_ENV), 0, "x87 reset to default");
	check_int(zed_fetestexcept(ALL_EXCEPT), 0, "x87 flags zero after default");
	fsw = read_x87_status();
	check_int((long)(fsw & 0x3fU), 0, "x87 status word zero after default");
	check_int(zed_fesetenv(&saved), 0, "x87 fesetenv saved");
	check_int(zed_fetestexcept(ALL_EXCEPT), FE_DIVBYZERO | FE_INEXACT, "x87 both flags restored");
	fsw = read_x87_status();
	check_int((long)(fsw & 0x3fU), 0x24, "x87 status word restored with ZE and PE");

	/* feholdexcept lowers the x87 status word flags as well as SSE flags. */
	zed_fesetenv(FE_DFL_ENV);
	lquotient = lone / lzero;
	(void)lquotient;
	lquotient = lone / lthree;
	(void)lquotient;
	check_int(zed_feholdexcept(&held), 0, "x87 feholdexcept");
	check_int(zed_fetestexcept(ALL_EXCEPT), 0, "x87 flags zero after hold");
	fsw = read_x87_status();
	check_int((long)(fsw & 0x3fU), 0, "x87 status word zero after hold");
	check_int((long)(held.__status_word & 0x3fU), 0x24, "x87 held saved ZE and PE");

	/* feholdexcept masks every trap in both MXCSR and FCW without triggering one. */
	zed_fesetenv(FE_DFL_ENV);
	check_int(zed_fegetenv(&unmasked), 0, "x87 get default for trap test");
	unmasked.__control_word &= ~0x0001U;
	unmasked.__mxcsr &= ~0x0080U;
	check_int(zed_fesetenv(&unmasked), 0, "x87 install unmasked control words");
	fcw = read_x87_control();
	mxcsr = read_sse_mxcsr();
	check_int((long)(fcw & 0x3fU), 0x3e, "x87 IM trap unmasked before hold");
	check_int((long)(mxcsr & 0x1f80U), 0x1f00, "x87 MXCSR IM trap unmasked before hold");
	check_int(zed_feholdexcept(&held), 0, "x87 feholdexcept masks traps");
	fcw = read_x87_control();
	mxcsr = read_sse_mxcsr();
	check_int((long)(fcw & 0x3fU), 0x3f, "x87 FCW traps all masked after hold");
	check_int((long)(mxcsr & 0x1f80U), 0x1f80, "x87 MXCSR traps all masked after hold");

	/* Leaves the hardware in the default environment. */
	check_int(zed_fesetenv(FE_DFL_ENV), 0, "x87 restore default after trap test");
}

/* The gate: a build that holds back the directed modes accepts only nearest. */
static void
test_gate(void)
{
	check_int(zedg_fesetround(FE_UPWARD) != 0, 1, "gate refuses upward");
	check_int(zedg_fesetround(FE_DOWNWARD) != 0, 1, "gate refuses downward");
	check_int(zedg_fesetround(FE_TOWARDZERO) != 0, 1, "gate refuses toward zero");
	check_int(zedg_fesetround(FE_TONEAREST), 0, "gate accepts nearest");
	check_int(zedg_fegetround(), FE_TONEAREST, "gate leaves nearest");
}

int
main(void)
{
	check_int((long)sizeof(fenv_t), 8, "sizeof(fenv_t)");

	zed_fesetenv(FE_DFL_ENV);
	test_arithmetic_flags();
	test_clear();
	test_raise();
	test_exceptflag();
	test_rounding();
	test_default();
	test_environment();
	test_hold();
	test_refusals();
	test_x87_environment();
	test_gate();

	printf("checks: %d, failures: %d\n", checks, failed);

	return failed == 0 ? 0 : 1;
}
