/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The oracle against the arithmetic of the host.
 *
 * The other tests trust testlib.c, so it is compared here with results that
 * have nothing to do with it: the host's processor and C library in all four
 * directions, for float, double, the x87 long double and _Float128.  The
 * exceptions are compared too, where the host's library promises them.
 */

#define _GNU_SOURCE

#include <fenv.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "tests/libc-longdouble/testlib.h"

/* How many random operands each function is compared with, by format and direction. */
#define ROUNDS 4000

/* How many random values are printed: the longest texts have some 5000 digits. */
#define PRINT_ROUNDS 600

/* Room for every digit of a binary128 value. */
#define PRINT_SIZE 24000

/* The host's direction for each ZFP_ROUND_ value. */
static const int host_direction[ZFP_MODES] = { FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };

/* The operands of one host operation, filled for the format in use. */
struct host_value {
	float single;
	double real;
	long double extended;
	_Float128 quad;
};

/* What a host operation is. */
enum host_operation {
	HOST_FMA,
	HOST_SQRT,
	HOST_SUBTRACT,
	HOST_SCALE,
	HOST_INTEGRAL,
	HOST_ROUND,
	HOST_FMOD,
	HOST_REMQUO,
	HOST_TEXT
};

static struct host_value to_host(const struct zfp_format *format, struct zfp_bits bits);
static struct zfp_bits from_host(const struct zfp_format *format, struct host_value value);
static struct zfp_bits run_host(const struct zfp_format *format, enum host_operation operation, int mode, const struct zfp_bits *operand, int number, const char *text, int *quotient, unsigned int *status);
static void compare_random(const struct zfp_format *format, int mode);
static void compare_text(const struct zfp_format *format, int mode);
static void check_same(const struct zfp_format *format, int mode, const char *what, struct zfp_bits host, unsigned int host_status, struct oracle_value oracle, unsigned int status_mask);
static void compare_print(const struct zfp_format *format, int mode);
static void check_zeros(const struct zfp_format *format);

/*
 * Compares the oracle with the host in every format and direction.
 */
int
main(void)
{
	unsigned int format;
	int mode;

	/* Every format, with the few values whose sign is set by a rule. */
	test_start("oracle");
	for (format = 0U; format < 4U; format++) {
		for (mode = 0; mode < ZFP_MODES; mode++) {
			compare_random(all_formats[format], mode);
			compare_text(all_formats[format], mode);
			compare_print(all_formats[format], mode);
		}
		check_zeros(all_formats[format]);
	}

	/* The counts. */
	return test_finish();
}

/*
 * Copies an encoding into the host's type of the format.
 */
static struct host_value
to_host(
	const struct zfp_format *format,
	struct zfp_bits bits)
{
	struct host_value value;
	uint32_t word;

	/* Every member is set, so that a wrong use shows. */
	memset(&value, 0, sizeof(value));
	if (format->precision == 24U) {
		word = (uint32_t)bits.low;
		memcpy(&value.single, &word, sizeof(word));
	} else if (format->precision == 53U) {
		memcpy(&value.real, &bits.low, sizeof(bits.low));
	} else if (format->precision == 64U) {
		memcpy(&value.extended, &bits.low, 8U);
		memcpy((char *)&value.extended + 8, &bits.high, 2U);
	} else {
		memcpy(&value.quad, &bits.low, 8U);
		memcpy((char *)&value.quad + 8, &bits.high, 8U);
	}

	/* Succeeded: the host's value. */
	return value;
}

/*
 * Copies the host's value back into an encoding.
 */
static struct zfp_bits
from_host(
	const struct zfp_format *format,
	struct host_value value)
{
	struct zfp_bits bits;
	uint32_t word;

	/* The parts the format does not use stay 0. */
	bits.high = 0U;
	bits.low = 0U;
	if (format->precision == 24U) {
		memcpy(&word, &value.single, sizeof(word));
		bits.low = word;
	} else if (format->precision == 53U) {
		memcpy(&bits.low, &value.real, sizeof(bits.low));
	} else if (format->precision == 64U) {
		memcpy(&bits.low, &value.extended, 8U);
		memcpy(&bits.high, (char *)&value.extended + 8, 2U);
	} else {
		memcpy(&bits.low, &value.quad, 8U);
		memcpy(&bits.high, (char *)&value.quad + 8, 8U);
	}

	/* Succeeded: the encoding. */
	return bits;
}

/*
 * Runs one operation of the host in a direction and reports its exceptions.
 */
static struct zfp_bits
run_host(
	const struct zfp_format *format,
	enum host_operation operation,
	int mode,
	const struct zfp_bits *operand,
	int number,
	const char *text,
	int *quotient,
	unsigned int *status)
{
	struct host_value x;
	struct host_value y;
	struct host_value z;
	volatile struct host_value result;
	struct host_value copy;
	int raised;

	/* The operands. */
	x = to_host(format, operand[0]);
	y = to_host(format, operand[1]);
	z = to_host(format, operand[2]);
	memset(&copy, 0, sizeof(copy));
	result = copy;

	/* The direction and no exceptions around the operation. */
	(void)fesetround(host_direction[mode]);
	(void)feclearexcept(FE_ALL_EXCEPT);
	if (format->precision == 24U) {
		if (operation == HOST_FMA)
			result.single = fmaf(x.single, y.single, z.single);
		else if (operation == HOST_SQRT)
			result.single = sqrtf(x.single);
		else if (operation == HOST_SUBTRACT)
			result.single = x.single - y.single;
		else if (operation == HOST_SCALE)
			result.single = scalbnf(x.single, number);
		else if (operation == HOST_INTEGRAL)
			result.single = rintf(x.single);
		else if (operation == HOST_ROUND)
			result.single = roundf(x.single);
		else if (operation == HOST_FMOD)
			result.single = fmodf(x.single, y.single);
		else if (operation == HOST_REMQUO)
			result.single = remquof(x.single, y.single, quotient);
		else
			result.single = strtof(text, NULL);
	} else if (format->precision == 53U) {
		if (operation == HOST_FMA)
			result.real = fma(x.real, y.real, z.real);
		else if (operation == HOST_SQRT)
			result.real = sqrt(x.real);
		else if (operation == HOST_SUBTRACT)
			result.real = x.real - y.real;
		else if (operation == HOST_SCALE)
			result.real = scalbn(x.real, number);
		else if (operation == HOST_INTEGRAL)
			result.real = rint(x.real);
		else if (operation == HOST_ROUND)
			result.real = round(x.real);
		else if (operation == HOST_FMOD)
			result.real = fmod(x.real, y.real);
		else if (operation == HOST_REMQUO)
			result.real = remquo(x.real, y.real, quotient);
		else
			result.real = strtod(text, NULL);
	} else if (format->precision == 64U) {
		if (operation == HOST_FMA)
			result.extended = fmal(x.extended, y.extended, z.extended);
		else if (operation == HOST_SQRT)
			result.extended = sqrtl(x.extended);
		else if (operation == HOST_SUBTRACT)
			result.extended = x.extended - y.extended;
		else if (operation == HOST_SCALE)
			result.extended = scalbnl(x.extended, number);
		else if (operation == HOST_INTEGRAL)
			result.extended = rintl(x.extended);
		else if (operation == HOST_ROUND)
			result.extended = roundl(x.extended);
		else if (operation == HOST_FMOD)
			result.extended = fmodl(x.extended, y.extended);
		else if (operation == HOST_REMQUO)
			result.extended = remquol(x.extended, y.extended, quotient);
		else
			result.extended = strtold(text, NULL);
	} else {
		if (operation == HOST_FMA)
			result.quad = fmaf128(x.quad, y.quad, z.quad);
		else if (operation == HOST_SQRT)
			result.quad = sqrtf128(x.quad);
		else if (operation == HOST_SUBTRACT)
			result.quad = x.quad - y.quad;
		else if (operation == HOST_SCALE)
			result.quad = scalbnf128(x.quad, number);
		else if (operation == HOST_INTEGRAL)
			result.quad = rintf128(x.quad);
		else if (operation == HOST_ROUND)
			result.quad = roundf128(x.quad);
		else if (operation == HOST_FMOD)
			result.quad = fmodf128(x.quad, y.quad);
		else if (operation == HOST_REMQUO)
			result.quad = remquof128(x.quad, y.quad, quotient);
		else
			result.quad = strtof128(text, NULL);
	}
	copy = result;
	raised = fetestexcept(FE_ALL_EXCEPT);
	(void)fesetround(FE_TONEAREST);

	/* The three exceptions a rounding can raise. */
	*status = 0U;
	if ((raised & FE_INEXACT) != 0)
		*status |= ZFP_INEXACT;
	if ((raised & FE_OVERFLOW) != 0)
		*status |= ZFP_OVERFLOW;
	if ((raised & FE_UNDERFLOW) != 0)
		*status |= ZFP_UNDERFLOW;

	/* Succeeded: the encoding of the result. */
	return from_host(format, copy);
}

/*
 * Checks that the host and the oracle agree on a value and its exceptions.
 */
static void
check_same(
	const struct zfp_format *format,
	int mode,
	const char *what,
	struct zfp_bits host,
	unsigned int host_status,
	struct oracle_value oracle,
	unsigned int status_mask)
{
	/* The bits, and the exceptions that both sides define. */
	check_bits(oracle.bits, host, "%s %s %s", format_name(format), mode_name(mode), what);
	check((oracle.status & status_mask) == (host_status & status_mask),
	    "%s %s %s: status %u, host %u", format_name(format), mode_name(mode), what, oracle.status, host_status);
}

/*
 * Compares every operation on random operands.
 */
static void
compare_random(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits operand[3];
	struct zfp_bits host;
	struct oracle_value oracle;
	unsigned int status;
	unsigned int all;
	int quotient;
	int host_quotient;
	int number;
	int round;

	/* The exceptions compared for the operations that round. */
	all = ZFP_INEXACT | ZFP_OVERFLOW | ZFP_UNDERFLOW;
	for (round = 0; round < ROUNDS; round++) {
		/* The multiply-add, with operands of any size. */
		operand[0] = random_any(format);
		operand[1] = random_any(format);
		operand[2] = random_any(format);
		host = run_host(format, HOST_FMA, mode, operand, 0, NULL, NULL, &status);
		oracle = oracle_fma(format, mode, operand[0], operand[1], operand[2]);
		check_same(format, mode, "fma", host, status, oracle, all);

		/* The difference, and the scaling around both ends of the range. */
		host = run_host(format, HOST_SUBTRACT, mode, operand, 0, NULL, NULL, &status);
		oracle = oracle_subtract(format, mode, operand[0], operand[1]);
		check_same(format, mode, "subtract", host, status, oracle, all);
		number = (int)random_below(2U * (uint64_t)format->max_exponent) - format->max_exponent;
		host = run_host(format, HOST_SCALE, mode, operand, number, NULL, NULL, &status);
		oracle = oracle_scale(format, mode, operand[0], number);
		check_same(format, mode, "scale", host, status, oracle, all);

		/* The integral values; the direction has no part in round. */
		host = run_host(format, HOST_INTEGRAL, mode, operand, 0, NULL, NULL, &status);
		oracle = oracle_integral(format, mode, operand[0]);
		check_same(format, mode, "rint", host, status, oracle, ZFP_INEXACT);
		host = run_host(format, HOST_ROUND, mode, operand, 0, NULL, NULL, &status);
		oracle = oracle_integral(format, ZFP_ROUND_NEAREST_AWAY, operand[0]);
		check_same(format, mode, "round", host, status, oracle, 0U);

		/* The remainders; the C standard promises three bits of the quotient. */
		host = run_host(format, HOST_FMOD, mode, operand, 0, NULL, NULL, &status);
		oracle = oracle_fmod(format, operand[0], operand[1]);
		check_same(format, mode, "fmod", host, status, oracle, all);
		host = run_host(format, HOST_REMQUO, mode, operand, 0, NULL, &host_quotient, &status);
		oracle = oracle_remquo(format, operand[0], operand[1], &quotient);
		check_same(format, mode, "remquo", host, status, oracle, all);
		check((abs(quotient) & 7) == (abs(host_quotient) & 7), "%s remquo quotient %d, host %d",
		    format_name(format), quotient, host_quotient);

		/* The root of a value that is not negative. */
		operand[0] = random_any(format);
		oracle = oracle_scale(format, ZFP_ROUND_NEAREST, operand[0], 0);
		if (oracle_compare(format, operand[0], make_zero(format, 0U)) < 0)
			operand[0] = oracle_subtract(format, ZFP_ROUND_NEAREST, make_zero(format, 0U), oracle.bits).bits;
		host = run_host(format, HOST_SQRT, mode, operand, 0, NULL, NULL, &status);
		oracle = oracle_sqrt(format, mode, operand[0]);
		check_same(format, mode, "sqrt", host, status, oracle, all);
	}
}

/*
 * Compares the reading of decimal and hexadecimal numbers.
 */
static void
compare_text(
	const struct zfp_format *format,
	int mode)
{
	struct zfp_bits operand[3];
	struct zfp_bits host;
	struct oracle_value oracle;
	char text[96];
	unsigned int status;
	int range;
	int round;

	/* No operand but the text. */
	operand[0] = make_zero(format, 0U);
	operand[1] = operand[0];
	operand[2] = operand[0];
	range = format->max_exponent / 3 + 60;
	for (round = 0; round < ROUNDS; round++) {
		/* Exponents to both sides of the range, in both bases. */
		if ((round & 1) == 0) {
			(void)snprintf(text, sizeof(text), "%s%llu.%llue%d", (round & 2) != 0 ? "-" : "",
			    (unsigned long long)random_64(), (unsigned long long)random_64(),
			    (int)random_below(2U * (uint64_t)range) - range);
		} else {
			(void)snprintf(text, sizeof(text), "%s0x%llx.%llxp%d", (round & 2) != 0 ? "-" : "",
			    (unsigned long long)random_64(), (unsigned long long)random_64(),
			    (int)random_below(2U * (uint64_t)format->max_exponent + 200U) - format->max_exponent - 150);
		}
		host = run_host(format, HOST_TEXT, mode, operand, 0, text, NULL, &status);
		oracle = oracle_text(format, mode, text);
		check_same(format, mode, text, host, status, oracle, ZFP_INEXACT | ZFP_OVERFLOW | ZFP_UNDERFLOW);
	}
}

/*
 * Compares the writing of numbers.
 */
static void
compare_print(
	const struct zfp_format *format,
	int mode)
{
	static char host[PRINT_SIZE];
	static char oracle[PRINT_SIZE];
	struct host_value value;
	struct zfp_bits bits;
	char style[16];
	char conversion;
	int precision;
	int round;

	/* The three styles, with few digits and with many. */
	for (round = 0; round < PRINT_ROUNDS; round++) {
		bits = random_any(format);
		conversion = "efg"[round % 3];
		precision = (int)random_below(40U);
		if (round % 10 == 0)
			precision = (int)random_below(17000U);

		/* The host's library, in the direction. */
		value = to_host(format, bits);
		(void)fesetround(host_direction[mode]);
		if (format->precision == 113U) {
			(void)snprintf(style, sizeof(style), "%%.%d%c", precision, conversion);
			(void)strfromf128(host, sizeof(host), style, value.quad);
		} else if (format->precision == 64U) {
			(void)snprintf(style, sizeof(style), "%%.%dL%c", precision, conversion);
			(void)snprintf(host, sizeof(host), style, value.extended);
		} else {
			(void)snprintf(style, sizeof(style), "%%.%d%c", precision, conversion);
			(void)snprintf(host, sizeof(host), style, format->precision == 24U ? (double)value.single : value.real);
		}
		(void)fesetround(FE_TONEAREST);

		/* The oracle's text. */
		(void)oracle_print(oracle, sizeof(oracle), format, mode, bits, conversion, precision);
		check(strcmp(oracle, host) == 0, "%s %s %%.%d%c: %.60s, host %.60s",
		    format_name(format), mode_name(mode), precision, conversion, oracle, host);
	}
}

/*
 * Checks results written down from the standards.
 */
static void
check_zeros(
	const struct zfp_format *format)
{
	struct zfp_bits one;
	struct zfp_bits minus_one;
	struct oracle_value oracle;
	unsigned int want_sign;
	int mode;

	/* 1 * 1 - 1 is a zero with the sign of the direction (IEEE 754-2019 6.3). */
	one = make_integer(format, 1);
	minus_one = make_integer(format, -1);
	for (mode = 0; mode < ZFP_MODES; mode++) {
		want_sign = 0U;
		if (mode == ZFP_ROUND_DOWNWARD)
			want_sign = 1U;
		oracle = oracle_fma(format, mode, one, one, minus_one);
		check_bits(oracle.bits, make_zero(format, want_sign), "%s %s 1 * 1 - 1", format_name(format), mode_name(mode));
		oracle = oracle_fma(format, mode, make_zero(format, 1U), one, make_zero(format, 1U));
		check_bits(oracle.bits, make_zero(format, 1U), "%s %s -0 * 1 - 0", format_name(format), mode_name(mode));
	}
}
