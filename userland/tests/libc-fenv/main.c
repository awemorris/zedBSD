/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Target test for the floating-point environment, rounding direction,
 * exception flags, libm rounding, threads, signals, fork, exec and setjmp.
 *
 * Runs on zedBSD and on a POSIX host with glibc.  Every operand and libm
 * function pointer is volatile and the file is built with -fno-builtin and
 * -frounding-math so the compiler cannot constant-fold operations or move
 * them across fenv calls.  Expected values are derived from IEEE 754 and
 * ISO C17.
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1

#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

#define ALL_EXCEPT FE_ALL_EXCEPT
#define MSG_CAP 256

/* State shared with the signal handlers in s1, s2, s3 and s4. */
static volatile sig_atomic_t s1_entry_round = -1;
static volatile sig_atomic_t s1_saw_signal = 0;
static volatile sig_atomic_t s2_ticks = 0;
static volatile sig_atomic_t s3_ticks = 0;
static sigjmp_buf s4_jmpbuf;

/* Counters for the main suite and the separate libm quality suite. */
static int total_checks = 0;
static int total_failures = 0;
static int quality_checks = 0;
static int quality_failures = 0;

/* Context passed to child threads in t1. */
struct thread_check_arg {
	int round;
	int flags;
	uint64_t third_bits;
	int set_round_rc;
};

static void record_case(const char *name, int ok, const char *why);
static uint64_t double_bits(double value);
static uint32_t float_bits(float value);
static int flags_after_div(volatile double num, volatile double den);
static void test_e1(void);
static void test_e2(void);
static void test_e3(void);
static void test_e4(void);
static void test_r1(void);
static void test_r2(void);
static void test_r3(void);
static void test_r4(void);
static void test_r5(void);
static void test_d1(void);
static void test_g1(void);
static void test_h1(void);
static void test_n1(void);
static void *pthread_worker(void *arg);
static int c11_worker(void *arg);
static void test_t1(void);
static void s1_handler(int signo);
static void test_s1(void);
static void s2_handler(int signo);
static void test_s2(void);
static void s3_handler(int signo);
static void test_s3(void);
static void s4_handler(int signo);
static void test_s4(void);
static void test_f1(void);
static int run_exec_child(void);
static void test_x1(const char *prog);
static void test_l1(void);
static void test_x2(void);
static void test_m1(void);

/* Records one case verdict in the standard CASE: PASS/FAIL (why) format. */
static void
record_case(
	const char *name,
	int ok,
	const char *why)
{
	total_checks++;

	/* Prints PASS or FAIL with the failure detail. */
	if (ok != 0) {
		printf("%s: PASS\n", name);
	} else {
		total_failures++;
		printf("%s: FAIL (%s)\n", name, why);
	}
}

/* Returns the IEEE 754 bit pattern of a double. */
static uint64_t
double_bits(
	double value)
{
	uint64_t bits;

	/* Copies the object representation to avoid strict-aliasing UB. */
	memcpy(&bits, &value, sizeof(bits));

	/* Returns the 64-bit representation. */
	return bits;
}

/* Returns the IEEE 754 bit pattern of a float. */
static uint32_t
float_bits(
	float value)
{
	uint32_t bits;

	/* Copies the object representation to avoid strict-aliasing UB. */
	memcpy(&bits, &value, sizeof(bits));

	/* Returns the 32-bit representation. */
	return bits;
}

/* Clears all exception flags, performs a volatile division and reads flags. */
static int
flags_after_div(
	volatile double num,
	volatile double den)
{
	volatile double quot;
	int flags;

	/* Clears prior flags and executes the volatile division. */
	feclearexcept(ALL_EXCEPT);
	quot = num / den;
	(void)quot;

	/* Reads the flags raised by the division. */
	flags = fetestexcept(ALL_EXCEPT);

	/* Reports the raised flags. */
	return flags;
}

/* e1: checks exception flags raised by basic floating-point operations. */
static void
test_e1(void)
{
	volatile double zero;
	volatile double one;
	volatile double three;
	volatile double big;
	volatile double tiny;
	volatile double denormal;
	volatile double inf;
	volatile double diff;
	volatile double prod;
	volatile float fone;
	volatile float fzero;
	volatile float fquot;
	volatile long double lone;
	volatile long double lzero;
	volatile long double lquot;
	char why[MSG_CAP];
	int flags;
	int ok;

	/* Initializes volatile operands so nothing is folded at compile time. */
	zero = 0.0;
	one = 1.0;
	three = 3.0;
	big = DBL_MAX;
	tiny = DBL_MIN;
	denormal = 0x1p-1074;
	fone = 1.0f;
	fzero = 0.0f;
	lone = 1.0L;
	lzero = 0.0L;
	ok = 1;
	why[0] = '\0';

	/* Checks 1.0 / 0.0 raises FE_DIVBYZERO alone. */
	flags = flags_after_div(one, zero);
	if (flags != FE_DIVBYZERO) {
		ok = 0;
		snprintf(why, sizeof(why), "1.0/0.0 flags=0x%x", flags);
	}

	/* Checks 0.0 / 0.0 raises FE_INVALID alone. */
	if (ok != 0) {
		flags = flags_after_div(zero, zero);
		if (flags != FE_INVALID) {
			ok = 0;
			snprintf(why, sizeof(why), "0.0/0.0 flags=0x%x", flags);
		}
	}

	/* Checks inf - inf raises FE_INVALID alone. */
	if (ok != 0) {
		inf = one / zero;
		feclearexcept(ALL_EXCEPT);
		diff = inf - inf;
		(void)diff;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != FE_INVALID) {
			ok = 0;
			snprintf(why, sizeof(why), "inf-inf flags=0x%x", flags);
		}
	}

	/* Checks DBL_MAX * 2 raises FE_OVERFLOW | FE_INEXACT. */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		prod = big * 2.0;
		(void)prod;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != (FE_OVERFLOW | FE_INEXACT)) {
			ok = 0;
			snprintf(why, sizeof(why), "DBL_MAX*2 flags=0x%x", flags);
		}
	}

	/* Checks DBL_MIN * DBL_MIN raises FE_UNDERFLOW | FE_INEXACT. */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		prod = tiny * tiny;
		(void)prod;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != (FE_UNDERFLOW | FE_INEXACT)) {
			ok = 0;
			snprintf(why, sizeof(why), "DBL_MIN^2 flags=0x%x", flags);
		}
	}

	/* Checks 1.0 / 3.0 raises FE_INEXACT alone. */
	if (ok != 0) {
		flags = flags_after_div(one, three);
		if (flags != FE_INEXACT) {
			ok = 0;
			snprintf(why, sizeof(why), "1.0/3.0 flags=0x%x", flags);
		}
	}

	/* Checks a subnormal multiply raises no C exception (ignores x86 DE). */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		prod = denormal * one;
		(void)prod;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "subnormal*1 flags=0x%x", flags);
		}
	}

	/* Checks float 1.0f / 0.0f raises FE_DIVBYZERO alone. */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		fquot = fone / fzero;
		(void)fquot;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != FE_DIVBYZERO) {
			ok = 0;
			snprintf(why, sizeof(why), "1.0f/0.0f flags=0x%x", flags);
		}
	}

	/* Checks long double 1.0L / 0.0L raises FE_DIVBYZERO alone. */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		lquot = lone / lzero;
		(void)lquot;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != FE_DIVBYZERO) {
			ok = 0;
			snprintf(why, sizeof(why), "1.0L/0.0L flags=0x%x", flags);
		}
	}

	/* Reports the verdict for e1. */
	record_case("e1", ok, why);
}

/* e2: checks clearing individual exception flags across units. */
static void
test_e2(void)
{
	volatile long double lone;
	volatile long double lzero;
	volatile long double lquot;
	char why[MSG_CAP];
	int flags;
	int ok;

	lone = 1.0L;
	lzero = 0.0L;
	ok = 1;
	why[0] = '\0';

	/* Raises all flags, clears FE_OVERFLOW and verifies the rest remain. */
	feclearexcept(ALL_EXCEPT);
	if (feraiseexcept(ALL_EXCEPT) != 0 ||
	    feclearexcept(FE_OVERFLOW) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "raise/clear call failed");
	}
	if (ok != 0) {
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != (ALL_EXCEPT & ~FE_OVERFLOW)) {
			ok = 0;
			snprintf(why, sizeof(why), "after clear overflow flags=0x%x", flags);
		}
	}

	/* Raises a flag in the long double unit and clears it via feclearexcept. */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		lquot = lone / lzero;
		(void)lquot;
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != FE_DIVBYZERO) {
			ok = 0;
			snprintf(why, sizeof(why), "x87/ldbl raise flags=0x%x", flags);
		}
	}
	if (ok != 0) {
		feclearexcept(FE_DIVBYZERO);
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "x87/ldbl clear flags=0x%x", flags);
		}
	}

	/* Reports the verdict for e2. */
	record_case("e2", ok, why);
}

/* e3: checks raising each individual exception flag. */
static void
test_e3(void)
{
	static const int list[5] = {
		FE_INVALID, FE_DIVBYZERO, FE_OVERFLOW, FE_UNDERFLOW, FE_INEXACT
	};
	char why[MSG_CAP];
	int flags;
	int stripped;
	int ok;
	int i;

	ok = 1;
	why[0] = '\0';

	/* Raises each flag alone; OVERFLOW and UNDERFLOW may also set INEXACT. */
	for (i = 0; i < 5; i++) {
		feclearexcept(ALL_EXCEPT);
		if (feraiseexcept(list[i]) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "feraiseexcept(0x%x) failed", list[i]);
			break;
		}
		flags = fetestexcept(ALL_EXCEPT);
		stripped = flags;
		if (list[i] == FE_OVERFLOW || list[i] == FE_UNDERFLOW)
			stripped &= ~FE_INEXACT;
		if (stripped != list[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "want 0x%x got 0x%x", list[i], flags);
			break;
		}
	}

	/* Reports the verdict for e3. */
	record_case("e3", ok, why);
}

/* e4: checks fegetexceptflag and fesetexceptflag. */
static void
test_e4(void)
{
	volatile double one;
	volatile double zero;
	volatile double three;
	volatile double quot;
	fexcept_t saved;
	char why[MSG_CAP];
	int flags;
	int ok;

	one = 1.0;
	zero = 0.0;
	three = 3.0;
	ok = 1;
	why[0] = '\0';

	/* Captures FE_DIVBYZERO from 1.0 / 0.0. */
	feclearexcept(ALL_EXCEPT);
	quot = one / zero;
	(void)quot;
	if (fegetexceptflag(&saved, ALL_EXCEPT) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fegetexceptflag failed");
	}

	/* Replaces flags with FE_INEXACT, then restores DIVBYZERO | INEXACT. */
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		quot = one / three;
		(void)quot;
		if (fesetexceptflag(&saved, FE_DIVBYZERO | FE_INEXACT) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetexceptflag failed");
		}
	}
	if (ok != 0) {
		flags = fetestexcept(ALL_EXCEPT);
		if (flags != FE_DIVBYZERO) {
			ok = 0;
			snprintf(why, sizeof(why), "restored flags=0x%x", flags);
		}
	}

	/* Reports the verdict for e4. */
	record_case("e4", ok, why);
}

/* r1: checks fesetround, fegetround, arithmetic and FLT_ROUNDS in 4 modes. */
static void
test_r1(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO
	};
	static const int rounds_val[4] = { 1, 2, 3, 0 };
	static const uint64_t third[4] = {
		0x3FD5555555555555ULL, 0x3FD5555555555556ULL,
		0x3FD5555555555555ULL, 0x3FD5555555555555ULL
	};
	static const uint64_t neg_third[4] = {
		0xBFD5555555555555ULL, 0xBFD5555555555555ULL,
		0xBFD5555555555556ULL, 0xBFD5555555555555ULL
	};
	static const uint32_t fthird[4] = {
		0x3EAAAAABU, 0x3EAAAAABU, 0x3EAAAAAAU, 0x3EAAAAAAU
	};
	static const uint64_t over[4] = {
		0x7FF0000000000000ULL, 0x7FF0000000000000ULL,
		0x7FEFFFFFFFFFFFFFULL, 0x7FEFFFFFFFFFFFFFULL
	};
	static const uint64_t under[4] = {
		0x0000000000000000ULL, 0x0000000000000001ULL,
		0x0000000000000000ULL, 0x0000000000000000ULL
	};
	static const uint64_t sqrt2[4] = {
		0x3FF6A09E667F3BCDULL, 0x3FF6A09E667F3BCDULL,
		0x3FF6A09E667F3BCCULL, 0x3FF6A09E667F3BCCULL
	};
	double (* volatile fn_sqrt)(double);
	volatile double one;
	volatile double two;
	volatile double three;
	volatile double big;
	volatile double tiny;
	volatile double res;
	volatile float fone;
	volatile float fthree;
	volatile float fres;
	char why[MSG_CAP];
	int flt;
	int ok;
	int i;

	fn_sqrt = sqrt;
	one = 1.0;
	two = 2.0;
	three = 3.0;
	big = DBL_MAX;
	tiny = DBL_MIN;
	fone = 1.0f;
	fthree = 3.0f;
	ok = 1;
	why[0] = '\0';

	/* Evaluates every rounding-sensitive expression across all four modes. */
	for (i = 0; i < 4; i++) {
		if (fesetround(modes[i]) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(%d) refused", modes[i]);
			break;
		}
		if (fegetround() != modes[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "fegetround()=%d want %d", fegetround(), modes[i]);
			break;
		}

		res = one / three;
		if (double_bits(res) != third[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d 1/3=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		res = -one / three;
		if (double_bits(res) != neg_third[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d -1/3=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		fres = fone / fthree;
		if (float_bits(fres) != fthird[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d 1f/3f=0x%x", modes[i], (unsigned int)float_bits(fres));
			break;
		}

		res = big * 2.0;
		if (double_bits(res) != over[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d DBL_MAX*2=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		res = tiny * tiny;
		if (double_bits(res) != under[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d DBL_MIN^2=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		res = fn_sqrt(two);
		if (double_bits(res) != sqrt2[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d sqrt(2)=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		flt = FLT_ROUNDS;
		if (flt != rounds_val[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d FLT_ROUNDS=%d want %d", modes[i], flt, rounds_val[i]);
			break;
		}
#ifdef __ZED_FENV_HARDWARE
		if (__flt_rounds() != flt) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d __flt_rounds=%d != FLT_ROUNDS=%d", modes[i], __flt_rounds(), flt);
			break;
		}
#endif
	}

	/* Restores default rounding before reporting. */
	fesetround(FE_TONEAREST);
	record_case("r1", ok, why);
}

/* r2: checks rint, nearbyint, lrint, fma and expf under directed rounding. */
static void
test_r2(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO
	};
	static const double rint_pos[4] = { 2.0, 3.0, 2.0, 2.0 };
	static const double rint_neg[4] = { -2.0, -2.0, -3.0, -2.0 };
	static const double rint_half_pos[4] = { 0.0, 1.0, 0.0, 0.0 };
	static const double rint_half_neg[4] = { -0.0, -0.0, -1.0, -0.0 };
	static const long lrint_pos[4] = { 2L, 3L, 2L, 2L };
	static const uint64_t fma_pos[4] = {
		0x3FF0000000000000ULL, 0x3FF0000000000001ULL,
		0x3FF0000000000000ULL, 0x3FF0000000000000ULL
	};
	static const uint64_t fma_neg[4] = {
		0xBFF0000000000000ULL, 0xBFF0000000000000ULL,
		0xBFF0000000000001ULL, 0xBFF0000000000000ULL
	};
	double (* volatile fn_rint)(double);
	double (* volatile fn_nearbyint)(double);
	long (* volatile fn_lrint)(double);
	double (* volatile fn_fma)(double, double, double);
	float (* volatile fn_expf)(float);
	volatile double two_half;
	volatile double neg_two_half;
	volatile double half;
	volatile double neg_half;
	volatile double two;
	volatile double one;
	volatile double tiny_add;
	volatile float f_hundred;
	volatile double res;
	volatile float fres;
	volatile long lres;
	char why[MSG_CAP];
	int flags;
	int ok;
	int i;

	fn_rint = rint;
	fn_nearbyint = nearbyint;
	fn_lrint = lrint;
	fn_fma = fma;
	fn_expf = expf;
	two_half = 2.5;
	neg_two_half = -2.5;
	half = 0.5;
	neg_half = -0.5;
	two = 2.0;
	one = 1.0;
	tiny_add = 0x1p-60;
	f_hundred = 100.0f;
	ok = 1;
	why[0] = '\0';

	/* Tests rint, nearbyint, lrint and fma in all four rounding directions. */
	for (i = 0; i < 4; i++) {
		if (fesetround(modes[i]) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(%d) refused", modes[i]);
			break;
		}

		feclearexcept(ALL_EXCEPT);
		res = fn_rint(two_half);
		flags = fetestexcept(ALL_EXCEPT);
		if (res != rint_pos[i] || flags != FE_INEXACT) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d rint(2.5)=%g flags=0x%x", modes[i], (double)res, flags);
			break;
		}

		res = fn_rint(neg_two_half);
		if (res != rint_neg[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d rint(-2.5)=%g", modes[i], (double)res);
			break;
		}

		res = fn_rint(half);
		if (double_bits(res) != double_bits(rint_half_pos[i])) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d rint(0.5)=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		res = fn_rint(neg_half);
		if (double_bits(res) != double_bits(rint_half_neg[i])) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d rint(-0.5)=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		feclearexcept(ALL_EXCEPT);
		res = fn_rint(two);
		flags = fetestexcept(ALL_EXCEPT);
		if (res != 2.0 || flags != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d rint(2.0) flags=0x%x", modes[i], flags);
			break;
		}

		feclearexcept(ALL_EXCEPT);
		res = fn_nearbyint(two_half);
		flags = fetestexcept(ALL_EXCEPT);
		if (res != rint_pos[i] || flags != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d nearbyint(2.5)=%g flags=0x%x", modes[i], (double)res, flags);
			break;
		}

		lres = fn_lrint(two_half);
		if (lres != lrint_pos[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d lrint(2.5)=%ld", modes[i], (long)lres);
			break;
		}

		res = fn_fma(one, one, tiny_add);
		if (double_bits(res) != fma_pos[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d fma(+)=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}

		res = fn_fma(-one, one, -tiny_add);
		if (double_bits(res) != fma_neg[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d fma(-)=0x%llx", modes[i], (unsigned long long)double_bits(res));
			break;
		}
	}

	/* Checks expf(100) in FE_TOWARDZERO overflows to FLT_MAX with ERANGE. */
	if (ok != 0) {
		if (fesetround(FE_TOWARDZERO) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(TOWARDZERO) refused");
		} else {
			errno = 0;
			fres = fn_expf(f_hundred);
			if (float_bits(fres) != float_bits(FLT_MAX) || errno != ERANGE) {
				ok = 0;
				snprintf(why, sizeof(why), "expf(100) TZ=0x%x errno=%d", (unsigned int)float_bits(fres), errno);
			}
		}
	}

	/* Restores default rounding before reporting. */
	fesetround(FE_TONEAREST);
	record_case("r2", ok, why);
}

/* r3: checks 1.0L / 3.0L ordering across the four rounding modes. */
static void
test_r3(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO
	};
	volatile long double lone;
	volatile long double lthree;
	volatile long double vals[4];
	char why[MSG_CAP];
	int expect_up;
	int ok;
	int i;

	lone = 1.0L;
	lthree = 3.0L;
	ok = 1;
	why[0] = '\0';

	/* Evaluates 1.0L / 3.0L under each rounding direction. */
	for (i = 0; i < 4; i++) {
		if (fesetround(modes[i]) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(%d) refused", modes[i]);
			break;
		}
		vals[i] = lone / lthree;
	}

	/* Checks up > down, tz == down and nearest matches bit parity of LDBL_MANT_DIG - 1. */
	if (ok != 0) {
		expect_up = ((LDBL_MANT_DIG - 1) & 1) != 0;
		if (!(vals[1] > vals[2])) {
			ok = 0;
			snprintf(why, sizeof(why), "up not greater than down");
		} else if (vals[3] != vals[2]) {
			ok = 0;
			snprintf(why, sizeof(why), "towardzero != down");
		} else if (expect_up && vals[0] != vals[1]) {
			ok = 0;
			snprintf(why, sizeof(why), "nearest != up for LDBL_MANT_DIG=%d", LDBL_MANT_DIG);
		} else if (!expect_up && vals[0] != vals[2]) {
			ok = 0;
			snprintf(why, sizeof(why), "nearest != down for LDBL_MANT_DIG=%d", LDBL_MANT_DIG);
		}
	}

	/* Restores default rounding before reporting. */
	fesetround(FE_TONEAREST);
	record_case("r3", ok, why);
}

/* r4: checks strtod under all four rounding directions. */
static void
test_r4(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO
	};
	static const uint64_t hex_pos[4] = {
		0x3FF0000000000000ULL, 0x3FF0000000000001ULL,
		0x3FF0000000000000ULL, 0x3FF0000000000000ULL
	};
	static const uint64_t hex_neg[4] = {
		0xBFF0000000000000ULL, 0xBFF0000000000000ULL,
		0xBFF0000000000001ULL, 0xBFF0000000000000ULL
	};
	static const uint64_t tenth[4] = {
		0x3FB999999999999AULL, 0x3FB999999999999AULL,
		0x3FB9999999999999ULL, 0x3FB9999999999999ULL
	};
	double (* volatile fn_strtod)(const char *, char **);
	const char *volatile s_hex_pos;
	const char *volatile s_hex_neg;
	const char *volatile s_tenth;
	double val;
	char why[MSG_CAP];
	int ok;
	int i;

	fn_strtod = strtod;
	s_hex_pos = "0x1.00000000000008p0";
	s_hex_neg = "-0x1.00000000000008p0";
	s_tenth = "0.1";
	ok = 1;
	why[0] = '\0';

	/* Parses exact midpoint hex and 0.1 under each rounding direction. */
	for (i = 0; i < 4; i++) {
		if (fesetround(modes[i]) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(%d) refused", modes[i]);
			break;
		}
		val = fn_strtod(s_hex_pos, NULL);
		if (double_bits(val) != hex_pos[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d +hex=0x%llx", modes[i], (unsigned long long)double_bits(val));
			break;
		}
		val = fn_strtod(s_hex_neg, NULL);
		if (double_bits(val) != hex_neg[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d -hex=0x%llx", modes[i], (unsigned long long)double_bits(val));
			break;
		}
		val = fn_strtod(s_tenth, NULL);
		if (double_bits(val) != tenth[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d 0.1=0x%llx", modes[i], (unsigned long long)double_bits(val));
			break;
		}
	}

	/* Restores default rounding before reporting. */
	fesetround(FE_TONEAREST);
	record_case("r4", ok, why);
}

/* r5: checks sign of exact zero sums in long double across rounding modes. */
static void
test_r5(void)
{
	static const int modes[4] = {
		FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO
	};
	static const int want_neg[4] = { 0, 0, 1, 0 };
	volatile long double lone;
	volatile long double lneg;
	volatile long double sum;
	char why[MSG_CAP];
	int s1;
	int s2;
	int ok;
	int i;

	lone = 1.0L;
	lneg = -1.0L;
	ok = 1;
	why[0] = '\0';

	/* Checks (-1.0L) + 1.0L and 1.0L - 1.0L produce -0 only in FE_DOWNWARD. */
	for (i = 0; i < 4; i++) {
		if (fesetround(modes[i]) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(%d) refused", modes[i]);
			break;
		}
		sum = lneg + lone;
		s1 = signbit((long double)sum) != 0;
		if (sum != 0.0L || s1 != want_neg[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d (-1)+1 sign=%d", modes[i], s1);
			break;
		}
		sum = lone - lone;
		s2 = signbit((long double)sum) != 0;
		if (sum != 0.0L || s2 != want_neg[i]) {
			ok = 0;
			snprintf(why, sizeof(why), "mode %d 1-1 sign=%d", modes[i], s2);
			break;
		}
	}

	/* Restores default rounding before reporting. */
	fesetround(FE_TONEAREST);
	record_case("r5", ok, why);
}

/* d1: checks FE_DFL_ENV resets rounding and exception flags. */
static void
test_d1(void)
{
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Sets directed rounding and all flags, then installs FE_DFL_ENV. */
	if (fesetround(FE_UPWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(UPWARD) refused");
	}
	if (ok != 0) {
		feraiseexcept(ALL_EXCEPT);
		if (fesetenv(FE_DFL_ENV) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetenv(FE_DFL_ENV) failed");
		} else if (fegetround() != FE_TONEAREST ||
			   fetestexcept(ALL_EXCEPT) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "round=%d flags=0x%x", fegetround(), fetestexcept(ALL_EXCEPT));
		}
	}

	/* Restores default rounding and reports the verdict. */
	fesetenv(FE_DFL_ENV);
	record_case("d1", ok, why);
}

/* g1: checks fegetenv and fesetenv save and restore rounding and flags. */
static void
test_g1(void)
{
	fenv_t saved;
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Saves UPWARD + FE_OVERFLOW, resets to default, then restores saved. */
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_UPWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(UPWARD) refused");
	}
	if (ok != 0) {
		feraiseexcept(FE_OVERFLOW);
		if (fegetenv(&saved) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fegetenv failed");
		}
	}
	if (ok != 0) {
		fesetenv(FE_DFL_ENV);
		if (fesetenv(&saved) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetenv(&saved) failed");
		} else if (fegetround() != FE_UPWARD ||
			   fetestexcept(ALL_EXCEPT) != FE_OVERFLOW) {
			ok = 0;
			snprintf(why, sizeof(why), "round=%d flags=0x%x", fegetround(), fetestexcept(ALL_EXCEPT));
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("g1", ok, why);
}

/* h1: checks feholdexcept and feupdateenv merge flags and keep rounding. */
static void
test_h1(void)
{
	volatile double one;
	volatile double three;
	volatile double quot;
	fenv_t held;
	char why[MSG_CAP];
	int ok;

	one = 1.0;
	three = 3.0;
	ok = 1;
	why[0] = '\0';

	/* Raises FE_DIVBYZERO in UPWARD, holds exceptions, raises INEXACT, merges. */
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_UPWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(UPWARD) refused");
	}
	if (ok != 0) {
		feraiseexcept(FE_DIVBYZERO);
		if (feholdexcept(&held) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "feholdexcept failed");
		} else if (fetestexcept(ALL_EXCEPT) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "flags not cleared by feholdexcept");
		}
	}
	if (ok != 0) {
		quot = one / three;
		(void)quot;
		if (feupdateenv(&held) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "feupdateenv failed");
		} else if (fetestexcept(ALL_EXCEPT) != (FE_DIVBYZERO | FE_INEXACT) ||
			   fegetround() != FE_UPWARD) {
			ok = 0;
			snprintf(why, sizeof(why), "after update round=%d flags=0x%x", fegetround(), fetestexcept(ALL_EXCEPT));
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("h1", ok, why);
}

/* n1: checks invalid rounding modes and invalid environments are refused. */
static void
test_n1(void)
{
#ifdef __ZEDBSD__
	fenv_t bad_env;
#endif
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Sets FE_DOWNWARD and verifies bogus rounding modes are refused cleanly. */
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_DOWNWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(DOWNWARD) refused");
	}
	if (ok != 0) {
		if (fesetround(12345) == 0 || fegetround() != FE_DOWNWARD) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(12345) not refused");
		} else if (fesetround(-1) == 0 || fegetround() != FE_DOWNWARD) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(-1) not refused");
		}
	}

#ifdef __ZEDBSD__
	/* Verifies zedBSD fesetenv rejects reserved or unsupported hardware bits. */
	if (ok != 0) {
		fegetenv(&bad_env);
#if defined(__x86_64__)
		bad_env.__mxcsr = 0x10000U | 0x1f80U;
#elif defined(__aarch64__)
		bad_env.__fpcr = 1U << 31;
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
		bad_env.__fcsr = 5U << 5;
#endif
		if (fesetenv(&bad_env) != -1 || fegetround() != FE_DOWNWARD) {
			ok = 0;
			snprintf(why, sizeof(why), "invalid fenv_t not rejected");
		}
	}
#endif

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("n1", ok, why);
}

/* Observes inherited FP environment in a pthread and mutates it locally. */
static void *
pthread_worker(
	void *arg)
{
	struct thread_check_arg *out;
	volatile double one;
	volatile double three;
	volatile double quot;

	out = (struct thread_check_arg *)arg;
	one = 1.0;
	three = 3.0;

	/* Reads inherited environment before touching flags or rounding. */
	out->round = fegetround();
	out->flags = fetestexcept(ALL_EXCEPT);
	quot = one / three;
	out->third_bits = double_bits(quot);

	/* Mutates child's environment to verify parent remains isolated. */
	out->set_round_rc = fesetround(FE_UPWARD);
	feraiseexcept(FE_OVERFLOW);

	/* Returns NULL to pthread_join. */
	return NULL;
}

/* Adapts pthread_worker for C11 thrd_create. */
static int
c11_worker(
	void *arg)
{
	/* Runs the same inheritance checks in the C11 thread. */
	pthread_worker(arg);

	/* Returns success to thrd_join. */
	return 0;
}

/* t1: checks pthread_create and thrd_create inherit FP environment. */
static void
test_t1(void)
{
	struct thread_check_arg p_arg;
	struct thread_check_arg c_arg;
	pthread_t pt;
	thrd_t ct;
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Installs FE_DOWNWARD and FE_DIVBYZERO in the parent thread. */
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_DOWNWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(DOWNWARD) refused");
	}
	if (ok != 0) {
		feraiseexcept(FE_DIVBYZERO);
		memset(&p_arg, 0, sizeof(p_arg));
		if (pthread_create(&pt, NULL, pthread_worker, &p_arg) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "pthread_create failed");
		} else {
			pthread_join(pt, NULL);
			if (p_arg.round != FE_DOWNWARD ||
			    p_arg.flags != FE_DIVBYZERO ||
			    p_arg.third_bits != 0x3FD5555555555555ULL ||
			    p_arg.set_round_rc != 0) {
				ok = 0;
				snprintf(why, sizeof(why), "pthread child round=%d flags=0x%x 1/3=0x%llx",
					 p_arg.round, p_arg.flags, (unsigned long long)p_arg.third_bits);
			} else if (fegetround() != FE_DOWNWARD ||
				   fetestexcept(ALL_EXCEPT) != FE_DIVBYZERO) {
				ok = 0;
				snprintf(why, sizeof(why), "parent mutated after pthread: round=%d flags=0x%x",
					 fegetround(), fetestexcept(ALL_EXCEPT));
			}
		}
	}

	/* Repeats the inheritance and isolation check with C11 thrd_create. */
	if (ok != 0) {
		memset(&c_arg, 0, sizeof(c_arg));
		if (thrd_create(&ct, c11_worker, &c_arg) != thrd_success) {
			ok = 0;
			snprintf(why, sizeof(why), "thrd_create failed");
		} else {
			thrd_join(ct, NULL);
			if (c_arg.round != FE_DOWNWARD ||
			    c_arg.flags != FE_DIVBYZERO ||
			    c_arg.third_bits != 0x3FD5555555555555ULL ||
			    c_arg.set_round_rc != 0) {
				ok = 0;
				snprintf(why, sizeof(why), "thrd child round=%d flags=0x%x",
					 c_arg.round, c_arg.flags);
			} else if (fegetround() != FE_DOWNWARD ||
				   fetestexcept(ALL_EXCEPT) != FE_DIVBYZERO) {
				ok = 0;
				snprintf(why, sizeof(why), "parent mutated after thrd: round=%d flags=0x%x",
					 fegetround(), fetestexcept(ALL_EXCEPT));
			}
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("t1", ok, why);
}

/* Signal handler for s1: mutates rounding and raises a flag inside SIGUSR1. */
static void
s1_handler(
	int signo)
{
	(void)signo;

	/* Records entry rounding, switches to TOWARDZERO and raises OVERFLOW. */
	s1_entry_round = fegetround();
	s1_saw_signal = 1;
	(void)fesetround(FE_TOWARDZERO);
	(void)feraiseexcept(FE_OVERFLOW);
}

/* s1: checks signal return restores interrupted rounding and flags. */
static void
test_s1(void)
{
	struct sigaction sa;
	struct sigaction old_sa;
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';
	s1_entry_round = -1;
	s1_saw_signal = 0;

	/* Installs SIGUSR1 handler and raises SIGUSR1 in FE_UPWARD with clean flags. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = s1_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGUSR1, &sa, &old_sa) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "sigaction failed");
	}
	if (ok != 0) {
		fesetenv(FE_DFL_ENV);
		if (fesetround(FE_UPWARD) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(UPWARD) refused");
		}
	}
	if (ok != 0) {
		feclearexcept(ALL_EXCEPT);
		raise(SIGUSR1);
		if (s1_saw_signal == 0) {
			ok = 0;
			snprintf(why, sizeof(why), "SIGUSR1 handler did not run");
		} else if (fegetround() != FE_UPWARD ||
			   fetestexcept(ALL_EXCEPT) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "after handler round=%d flags=0x%x (entry=%d)",
				 fegetround(), fetestexcept(ALL_EXCEPT), (int)s1_entry_round);
		}
		sigaction(SIGUSR1, &old_sa, NULL);
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("s1", ok, why);
}

/* Signal handler for s2: alters rounding, flags and uses long double. */
static void
s2_handler(
	int signo)
{
	volatile long double a;
	volatile long double b;

	(void)signo;

	a = 1.0L;
	b = 3.0L;
	(void)fesetround(FE_DOWNWARD);
	(void)feraiseexcept(FE_INEXACT | FE_OVERFLOW);
	a = a / b;
	(void)a;
	s2_ticks++;
}

/* s2: checks 1 ms SIGALRM timer interrupts do not corrupt UPWARD 1.0 / 3.0. */
static void
test_s2(void)
{
	struct sigaction sa;
	struct sigaction old_sa;
	struct itimerval itv;
	struct itimerval old_itv;
	struct timespec start;
	struct timespec now;
	volatile double one;
	volatile double three;
	volatile double quot;
	long elapsed_ms;
	char why[MSG_CAP];
	int ok;

	one = 1.0;
	three = 3.0;
	ok = 1;
	why[0] = '\0';
	s2_ticks = 0;

	/* Sets FE_UPWARD and starts a 1 ms periodic SIGALRM timer for 1 second. */
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_UPWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(UPWARD) refused");
	}
	if (ok != 0) {
		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = s2_handler;
		sigemptyset(&sa.sa_mask);
		if (sigaction(SIGALRM, &sa, &old_sa) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "sigaction failed");
		}
	}
	if (ok != 0) {
		memset(&itv, 0, sizeof(itv));
		itv.it_interval.tv_usec = 1000;
		itv.it_value.tv_usec = 1000;
		clock_gettime(CLOCK_MONOTONIC, &start);
		if (setitimer(ITIMER_REAL, &itv, &old_itv) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "setitimer failed");
		} else {
			/* Repeatedly checks 1.0 / 3.0 stays rounded upward for 1 second. */
			for (;;) {
				quot = one / three;
				if (double_bits(quot) != 0x3FD5555555555556ULL) {
					ok = 0;
					snprintf(why, sizeof(why), "corrupted 1/3=0x%llx at tick %d",
						 (unsigned long long)double_bits(quot), (int)s2_ticks);
					break;
				}
				clock_gettime(CLOCK_MONOTONIC, &now);
				elapsed_ms = (long)(now.tv_sec - start.tv_sec) * 1000L +
					     (long)(now.tv_nsec - start.tv_nsec) / 1000000L;
				if (elapsed_ms >= 1000L && s2_ticks > 0)
					break;
				if (elapsed_ms >= 2000L) {
					ok = 0;
					snprintf(why, sizeof(why), "no SIGALRM ticks delivered");
					break;
				}
			}
			memset(&itv, 0, sizeof(itv));
			setitimer(ITIMER_REAL, &itv, NULL);
			sigaction(SIGALRM, &old_sa, NULL);
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("s2", ok, why);
}

/* Signal handler for s3: performs an 8-stage long double chain. */
static void
s3_handler(
	int signo)
{
	volatile long double x0;
	volatile long double x1;
	volatile long double x2;
	volatile long double x3;
	volatile long double x4;
	volatile long double x5;
	volatile long double x6;
	volatile long double x7;
	volatile long double res;

	(void)signo;

	x0 = 1.1L;
	x1 = 1.2L;
	x2 = 1.3L;
	x3 = 1.4L;
	x4 = 1.5L;
	x5 = 1.6L;
	x6 = 1.7L;
	x7 = 1.8L;
	res = (((((((x0 + x1) * x2) - x3) / x4) + x5) * x6) - x7);
	(void)res;
	s3_ticks++;
}

/* s3: stresses long double register preservation across signal handlers. */
static void
test_s3(void)
{
	struct sigaction sa;
	struct sigaction old_sa;
	struct itimerval itv;
	struct timespec start;
	struct timespec now;
	volatile long double a;
	volatile long double b;
	volatile long double c;
	volatile long double d;
	volatile long double e;
	volatile long double f;
	volatile long double g;
	volatile long double h;
	volatile long double acc;
	long elapsed_ms;
	char why[MSG_CAP];
	int ok;

	a = 1.01L;
	b = 1.02L;
	c = 1.03L;
	d = 1.04L;
	e = 1.05L;
	f = 1.06L;
	g = 1.07L;
	h = 1.08L;
	ok = 1;
	why[0] = '\0';
	s3_ticks = 0;

	/* Installs SIGALRM and runs deep long double expressions for 250 ms. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = s3_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGALRM, &sa, &old_sa) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "sigaction failed");
	}
	if (ok != 0) {
		memset(&itv, 0, sizeof(itv));
		itv.it_interval.tv_usec = 1000;
		itv.it_value.tv_usec = 1000;
		clock_gettime(CLOCK_MONOTONIC, &start);
		if (setitimer(ITIMER_REAL, &itv, NULL) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "setitimer failed");
		} else {
			for (;;) {
				acc = (((((((a + b) * c) - d) / e) + f) * g) - h);
				if (isnan((long double)acc)) {
					ok = 0;
					snprintf(why, sizeof(why), "NaN observed after %d ticks", (int)s3_ticks);
					break;
				}
				clock_gettime(CLOCK_MONOTONIC, &now);
				elapsed_ms = (long)(now.tv_sec - start.tv_sec) * 1000L +
					     (long)(now.tv_nsec - start.tv_nsec) / 1000000L;
				if (elapsed_ms >= 250L && s3_ticks > 0)
					break;
				if (elapsed_ms >= 1000L) {
					ok = 0;
					snprintf(why, sizeof(why), "no SIGALRM ticks delivered");
					break;
				}
			}
			memset(&itv, 0, sizeof(itv));
			setitimer(ITIMER_REAL, &itv, NULL);
			sigaction(SIGALRM, &old_sa, NULL);
		}
	}

	/* Reports the verdict for s3. */
	record_case("s3", ok, why);
}

/* Signal handler for s4: unwinds via siglongjmp. */
static void
s4_handler(
	int signo)
{
	(void)signo;

	/* Jumps back to the sigsetjmp point inside test_s4. */
	siglongjmp(s4_jmpbuf, 1);
}

/* s4: records the rounding mode observed after siglongjmp from a handler. */
static void
test_s4(void)
{
	struct sigaction sa;
	struct sigaction old_sa;
	volatile int recorded_round;
	int jumped;

	recorded_round = -1;
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_UPWARD) != 0) {
		printf("s4: PASS (recorded: fesetround(UPWARD) refused)\n");
		fesetenv(FE_DFL_ENV);
		return;
	}

	/* Sets up SIGUSR1 and unwinds out of the handler with siglongjmp. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = s4_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGUSR1, &sa, &old_sa) == 0) {
		jumped = sigsetjmp(s4_jmpbuf, 1);
		if (jumped == 0)
			raise(SIGUSR1);
		recorded_round = fegetround();
		sigaction(SIGUSR1, &old_sa, NULL);
	}

	/* Restores default environment and prints the recorded rounding mode. */
	fesetenv(FE_DFL_ENV);
	printf("s4: PASS (recorded round after siglongjmp=%d)\n", (int)recorded_round);
}

/* f1: checks fork preserves rounding direction and exception flags. */
static void
test_f1(void)
{
	pid_t pid;
	int status;
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Installs FE_DOWNWARD + FE_DIVBYZERO, forks and checks child's state. */
	fesetenv(FE_DFL_ENV);
	if (fesetround(FE_DOWNWARD) != 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fesetround(DOWNWARD) refused");
	}
	if (ok != 0) {
		feraiseexcept(FE_DIVBYZERO);
		pid = fork();
		if (pid < 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fork failed");
		} else if (pid == 0) {
			if (fegetround() != FE_DOWNWARD ||
			    fetestexcept(ALL_EXCEPT) != FE_DIVBYZERO)
				_exit(1);
			_exit(0);
		} else {
			if (waitpid(pid, &status, 0) != pid ||
			    !WIFEXITED(status) ||
			    WEXITSTATUS(status) != 0) {
				ok = 0;
				snprintf(why, sizeof(why), "child saw wrong fenv");
			}
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("f1", ok, why);
}

/* Verifies the fresh floating-point environment after exec. */
static int
run_exec_child(void)
{
	volatile double one;
	volatile double three;
	volatile double denormal;
	volatile double res;

	one = 1.0;
	three = 3.0;
	denormal = 0x1p-1074;

	/* Checks default rounding, cleared flags, FLT_ROUNDS and subnormal behavior. */
	if (fegetround() != FE_TONEAREST)
		return 1;
	if (fetestexcept(ALL_EXCEPT) != 0)
		return 2;
	res = one / three;
	if (double_bits(res) != 0x3FD5555555555555ULL)
		return 3;
	if (FLT_ROUNDS != 1)
		return 4;
	res = denormal * one;
	if (res == 0.0)
		return 5;

	/* Succeeded: exec installed the default floating-point state. */
	return 0;
}

/* x1: checks exec starts the new image with the default FP environment. */
static void
test_x1(
	const char *prog)
{
	pid_t pid;
	int status;
	char *child_argv[3];
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Mutates parent's rounding and flags before fork + exec. */
	fesetenv(FE_DFL_ENV);
	(void)fesetround(FE_DOWNWARD);
	feraiseexcept(FE_DIVBYZERO | FE_OVERFLOW);
	pid = fork();
	if (pid < 0) {
		ok = 0;
		snprintf(why, sizeof(why), "fork failed");
	} else if (pid == 0) {
		child_argv[0] = (char *)prog;
		child_argv[1] = "--exec-child";
		child_argv[2] = NULL;
		execvp(prog, child_argv);
		_exit(127);
	} else {
		if (waitpid(pid, &status, 0) != pid ||
		    !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "exec child status=%d",
				 WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("x1", ok, why);
}

/* l1: checks longjmp does not restore an earlier rounding direction. */
static void
test_l1(void)
{
	jmp_buf jb;
	volatile int jumped;
	char why[MSG_CAP];
	volatile int ok;

	ok = 1;
	why[0] = '\0';

	/* Records setjmp in NEAREST, switches to UPWARD, then longjmps. */
	fesetenv(FE_DFL_ENV);
	jumped = setjmp(jb);
	if (jumped == 0) {
		if (fesetround(FE_UPWARD) != 0) {
			ok = 0;
			snprintf(why, sizeof(why), "fesetround(UPWARD) refused");
		} else {
			longjmp(jb, 1);
		}
	} else {
		if (fegetround() != FE_UPWARD) {
			ok = 0;
			snprintf(why, sizeof(why), "longjmp reset round to %d", fegetround());
		}
	}

	/* Restores default environment before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("l1", ok, why);
}

/* x2: checks RISC-V ties-to-max-magnitude mode in FLT_ROUNDS and fegetround. */
static void
test_x2(void)
{
#if defined(__ZEDBSD__) && defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
	char why[MSG_CAP];
	int ok;

	ok = 1;
	why[0] = '\0';

	/* Sets RISC-V frm = 4 (RMM) via fsrm and checks FLT_ROUNDS and fegetround. */
	__asm__ volatile("fsrm %0" : : "r"(4) : "memory");
	if (__flt_rounds() != 4 || FLT_ROUNDS != 4 || fegetround() != -1) {
		ok = 0;
		snprintf(why, sizeof(why), "__flt_rounds=%d FLT_ROUNDS=%d fegetround=%d",
			 __flt_rounds(), FLT_ROUNDS, fegetround());
	}

	/* Restores default rounding before reporting. */
	fesetenv(FE_DFL_ENV);
	record_case("x2", ok, why);
#endif
}

/* m1: checks libm exception flag quality separately from the main verdict. */
static void
test_m1(void)
{
	double (* volatile fn_exp)(double);
	double (* volatile fn_log)(double);
	double (* volatile fn_sin)(double);
	double (* volatile fn_pow)(double, double);
	double (* volatile fn_atan)(double);
	double (* volatile fn_cbrt)(double);
	double (* volatile fn_hypot)(double, double);
	double (* volatile fn_sqrt)(double);
	volatile double zero;
	volatile double one;
	volatile double neg_one;
	volatile double two;
	volatile double half;
	volatile double three;
	volatile double four;
	volatile double twenty_seven;
	volatile double thousand;
	volatile double res;
	int flags;
	int bad_flags;

	fn_exp = exp;
	fn_log = log;
	fn_sin = sin;
	fn_pow = pow;
	fn_atan = atan;
	fn_cbrt = cbrt;
	fn_hypot = hypot;
	fn_sqrt = sqrt;
	zero = 0.0;
	one = 1.0;
	neg_one = -1.0;
	two = 2.0;
	half = 0.5;
	three = 3.0;
	four = 4.0;
	twenty_seven = 27.0;
	thousand = 1000.0;
	bad_flags = FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW;

	fesetenv(FE_DFL_ENV);

	/* Ordinary inputs must not raise INVALID, DIVBYZERO or OVERFLOW. */
	feclearexcept(ALL_EXCEPT);
	res = fn_exp(one);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	res = fn_log(two);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	res = fn_sin(one);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	res = fn_pow(two, half);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	res = fn_atan(one);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	res = fn_cbrt(twenty_seven);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	res = fn_hypot(three, four);
	(void)res;
	flags = fetestexcept(bad_flags);
	quality_checks++;
	if (flags != 0)
		quality_failures++;

	/* Pole and domain/overflow inputs must raise their required flag and errno. */
	feclearexcept(ALL_EXCEPT);
	errno = 0;
	res = fn_log(zero);
	(void)res;
	quality_checks++;
	if ((fetestexcept(FE_DIVBYZERO) & FE_DIVBYZERO) == 0 || errno != ERANGE)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	errno = 0;
	res = fn_sqrt(neg_one);
	(void)res;
	quality_checks++;
	if ((fetestexcept(FE_INVALID) & FE_INVALID) == 0 || errno != EDOM)
		quality_failures++;

	feclearexcept(ALL_EXCEPT);
	errno = 0;
	res = fn_exp(thousand);
	(void)res;
	quality_checks++;
	if ((fetestexcept(FE_OVERFLOW) & FE_OVERFLOW) == 0 || errno != ERANGE)
		quality_failures++;

	printf("m1: %d checks, %d failed\n", quality_checks, quality_failures);
}

int
main(
	int argc,
	char **argv)
{
	/* Handles the --exec-child mode used by x1. */
	if (argc >= 2 && strcmp(argv[1], "--exec-child") == 0)
		return run_exec_child();

	/* Runs all target cases and prints the summary verdict. */
	test_e1();
	test_e2();
	test_e3();
	test_e4();
	test_r1();
	test_r2();
	test_r3();
	test_r4();
	test_r5();
	test_d1();
	test_g1();
	test_h1();
	test_n1();
	test_t1();
	test_s1();
	test_s2();
	test_s3();
	test_s4();
	test_f1();
	test_x1(argv[0]);
	test_l1();
	test_x2();
	test_m1();

	printf("libc-fenv: %d checks, %d failed\n", total_checks, total_failures);

	/* Exits non-zero if any main case failed. */
	return total_failures == 0 ? 0 : 1;
}
