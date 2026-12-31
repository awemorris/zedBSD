/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the decimal numbers of bc.  Without arguments it runs every
 * case and prints PASS; with -e operator scale base left right it writes
 * one calculation, which the comparison with the host's bc uses.
 */

#include "userland/base/bc/decimal.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many checks ran and how many of them failed. */
static int checks;
static int failures;

static void check_text(const char *name, const struct bc_decimal *number, unsigned base, const char *wanted);
static void check_true(const char *name, int condition);
static void read_number(struct bc_decimal *number, const char *text, unsigned base);
static void check_binary(const char *name, char operator, const char *left, const char *right, size_t scale, const char *wanted);
static int calculate(struct bc_decimal *result, char operator, const struct bc_decimal *left, const struct bc_decimal *right, size_t scale);
static void check_error(const char *name, char operator, const char *left, const char *right, int wanted_error);
static void check_parse_error(const char *name, const char *text);
static void check_parse(const char *text, unsigned base, const char *wanted);
static void check_output(const char *text, unsigned base, const char *wanted);
static void check_length(const char *text, size_t wanted);
static int run_one(char **arguments);
static void run_sums(void);
static void run_powers(void);
static void run_roots(void);
static void run_output(void);
static void run_input(void);
static void run_other(void);

int
main(
	int argc,
	char **argv)
{
	int status;

	/* One calculation for the comparison. */
	if (argc > 1) {
		status = run_one(argv + 1);
		return status;
	}

	/* Every group of cases. */
	run_sums();
	run_powers();
	run_roots();
	run_output();
	run_input();
	run_other();

	/* The result. */
	if (failures != 0) {
		printf("bc-decimal: FAIL (%d of %d checks)\n", failures, checks);
		return 1;
	}
	printf("bc-decimal: PASS (%d checks)\n", checks);
	return 0;
}

/* Checks the written form of a number. */
static void
check_text(
	const char *name,
	const struct bc_decimal *number,
	unsigned base,
	const char *wanted)
{
	char *text;
	int compare;

	/* The text must be the wanted one. */
	checks++;
	text = bc_decimal_format(number, base);
	if (text == NULL) {
		failures++;
		printf("DIFF %s: no text\n", name);
		return;
	}
	compare = strcmp(text, wanted);
	if (compare != 0) {
		failures++;
		printf("DIFF %s: want [%s] got [%s]\n", name, wanted, text);
	}
	free(text);
}

/* Checks a condition. */
static void
check_true(
	const char *name,
	int condition)
{
	/* A false condition is a failure. */
	checks++;
	if (!condition) {
		failures++;
		printf("DIFF %s\n", name);
	}
}

/* Reads a number written as the host writes it, with an optional minus. */
static void
read_number(
	struct bc_decimal *number,
	const char *text,
	unsigned base)
{
	int negative;
	int status;

	/* The sign is not part of a number's text. */
	negative = 0;
	if (text[0] == '-') {
		negative = 1;
		text++;
	}

	/* The digits, then the sign. */
	status = bc_decimal_parse(number, text, strlen(text), base);
	if (status != 0) {
		printf("cannot read %s\n", text);
		exit(1);
	}
	if (negative) {
		status = bc_decimal_negate(number, number);
		if (status != 0)
			exit(1);
	}
}

/* Calculates with one operator. */
static int
calculate(
	struct bc_decimal *result,
	char operator,
	const struct bc_decimal *left,
	const struct bc_decimal *right,
	size_t scale)
{
	int status;

	/* The function of the operator. */
	status = -1;
	switch (operator) {
	case '+':
		status = bc_decimal_add(result, left, right);
		break;
	case '-':
		status = bc_decimal_subtract(result, left, right);
		break;
	case '*':
		status = bc_decimal_multiply(result, left, right, scale);
		break;
	case '/':
		status = bc_decimal_divide(result, left, right, scale);
		break;
	case '%':
		status = bc_decimal_remainder(result, left, right, scale);
		break;
	case '^':
		status = bc_decimal_power(result, left, right, scale);
		break;
	default:
		break;
	}
	return status;
}

/* Checks one calculation written in base 10. */
static void
check_binary(
	const char *name,
	char operator,
	const char *left,
	const char *right,
	size_t scale,
	const char *wanted)
{
	struct bc_decimal a;
	struct bc_decimal b;
	struct bc_decimal result;
	int status;

	/* The operands. */
	bc_decimal_init(&a);
	bc_decimal_init(&b);
	bc_decimal_init(&result);
	read_number(&a, left, 10);
	read_number(&b, right, 10);

	/* The answer. */
	status = calculate(&result, operator, &a, &b, scale);
	check_true(name, status == 0);
	check_text(name, &result, 10, wanted);

	/* The same with the result in the left operand. */
	status = calculate(&a, operator, &a, &b, scale);
	check_true(name, status == 0);
	check_text(name, &a, 10, wanted);

	bc_decimal_free(&a);
	bc_decimal_free(&b);
	bc_decimal_free(&result);
}

/* Checks that a calculation fails and keeps the result as it was. */
static void
check_error(
	const char *name,
	char operator,
	const char *left,
	const char *right,
	int wanted_error)
{
	struct bc_decimal a;
	struct bc_decimal b;
	struct bc_decimal result;
	int status;

	/* A result with a value of its own. */
	bc_decimal_init(&a);
	bc_decimal_init(&b);
	bc_decimal_init(&result);
	read_number(&a, left, 10);
	read_number(&b, right, 10);
	read_number(&result, "42", 10);

	/* The failure, its errno, and the result untouched. */
	errno = 0;
	status = calculate(&result, operator, &a, &b, 2);
	check_true(name, status == -1);
	check_true(name, errno == wanted_error);
	check_text(name, &result, 10, "42");

	bc_decimal_free(&a);
	bc_decimal_free(&b);
	bc_decimal_free(&result);
}

/* Checks that text is refused. */
static void
check_parse_error(
	const char *name,
	const char *text)
{
	struct bc_decimal number;
	int status;

	/* The number keeps its value. */
	bc_decimal_init(&number);
	read_number(&number, "42", 10);
	errno = 0;
	status = bc_decimal_parse(&number, text, strlen(text), 10);
	check_true(name, status == -1);
	check_true(name, errno == EINVAL);
	check_text(name, &number, 10, "42");
	bc_decimal_free(&number);
}

/* Checks what a number read in a base is in base 10. */
static void
check_parse(
	const char *text,
	unsigned base,
	const char *wanted)
{
	struct bc_decimal number;

	/* Read it, then write it. */
	bc_decimal_init(&number);
	read_number(&number, text, base);
	check_text(text, &number, 10, wanted);
	bc_decimal_free(&number);
}

/* Checks how a number read in base 10 is written in a base. */
static void
check_output(
	const char *text,
	unsigned base,
	const char *wanted)
{
	struct bc_decimal number;

	/* Read it, then write it. */
	bc_decimal_init(&number);
	read_number(&number, text, 10);
	check_text(text, &number, base, wanted);
	bc_decimal_free(&number);
}

/* Checks the number of significant digits. */
static void
check_length(
	const char *text,
	size_t wanted)
{
	struct bc_decimal number;
	size_t length;
	int status;

	/* The length of the number. */
	bc_decimal_init(&number);
	read_number(&number, text, 10);
	length = 0;
	status = bc_decimal_length(&number, &length);
	check_true(text, status == 0);
	check_true(text, length == wanted);
	bc_decimal_free(&number);
}

/* Writes one calculation: operator scale base left right. */
static int
run_one(
	char **arguments)
{
	struct bc_decimal a;
	struct bc_decimal b;
	struct bc_decimal result;
	size_t scale;
	unsigned base;
	char *text;
	int status;

	/* The arguments. */
	if (strcmp(arguments[0], "-e") != 0)
		return 2;
	scale = (size_t)strtoul(arguments[2], NULL, 10);
	base = (unsigned)strtoul(arguments[3], NULL, 10);
	bc_decimal_init(&a);
	bc_decimal_init(&b);
	bc_decimal_init(&result);
	read_number(&a, arguments[4], 10);
	read_number(&b, arguments[5], 10);

	/* The answer in the base. */
	status = calculate(&result, arguments[1][0], &a, &b, scale);
	if (status != 0)
		return 1;
	text = bc_decimal_format(&result, base);
	if (text == NULL)
		return 1;
	puts(text);
	free(text);
	bc_decimal_free(&a);
	bc_decimal_free(&b);
	bc_decimal_free(&result);
	return 0;
}

/* Sums, products, quotients and remainders. */
static void
run_sums(
	void)
{
	/* The larger scale. */
	check_binary("add", '+', "1.5", "2.25", 0, "3.75");
	check_binary("add-negative", '+', "-1.5", "1.25", 0, "-.25");
	check_binary("subtract", '-', "1", "2.50", 0, "-1.50");
	check_binary("subtract-to-zero", '-', "1.5", "1.50", 0, "0");

	/* The product keeps min(sa+sb, max(S, sa, sb)) digits. */
	check_binary("multiply-truncate", '*', "1.5", "2.25", 0, "3.37");
	check_binary("multiply-scale", '*', "1.55", "1.55", 1, "2.40");
	check_binary("multiply-negative", '*', "-1.5", "2.25", 0, "-3.37");
	check_binary("multiply-all-digits", '*', "1.5", "2.25", 5, "3.375");

	/* The quotient has S digits, truncated toward zero. */
	check_binary("divide", '/', "1", "3", 5, ".33333");
	check_binary("divide-negative", '/', "-1", "3", 3, "-.333");
	check_binary("divide-integer", '/', "7", "2", 0, "3");
	check_binary("divide-keeps-digits", '/', "1.23456", ".1", 0, "12");
	check_binary("divide-small-scale", '/', ".12345", "5", 2, ".02");

	/* The remainder is a - (a/b)*b. */
	check_binary("remainder", '%', "7", "3", 0, "1");
	check_binary("remainder-negative", '%', "-7", "3", 0, "-1");
	check_binary("remainder-scale", '%', "7", "3", 2, ".01");

	/* Failures. */
	check_error("divide-by-zero", '/', "1", "0", EDOM);
	check_error("remainder-by-zero", '%', "1", "0.00", EDOM);
}

/* Powers. */
static void
run_powers(
	void)
{
	/* The exponent is its integer part. */
	check_binary("power-truncate", '^', "1.25", "3", 0, "1.95");
	check_binary("power-negative", '^', "1.25", "-2", 2, ".64");
	check_binary("power-zero-zero", '^', "0", "0", 0, "1");
	check_binary("power-zero", '^', "1.25", "0", 5, "1");
	check_binary("power-fraction-exponent", '^', "2", "3.9", 0, "8");
	check_binary("power-scale", '^', "1.25", "3", 5, "1.95312");
	check_binary("power-negative-base", '^', "-2", "3", 0, "-8");
	check_binary("power-large", '^', "2", "100", 0, "1267650600228229401496703205376");

	/* Failures. */
	check_error("power-zero-negative", '^', "0", "-1", EDOM);
}

/* Square roots. */
static void
run_roots(
	void)
{
	static const struct {
		const char *source;
		size_t scale;
		const char *wanted;
	} cases[] = {
		{ "2", 0, "1" },
		{ "4.00", 10, "2.0000000000" },
		{ "2", 20, "1.41421356237309504880" },
		{ "0", 5, "0" },
		{ ".04", 0, ".20" },
		{ "1000000", 0, "1000" }
	};
	struct bc_decimal source;
	struct bc_decimal result;
	size_t index;
	int status;

	/* The scale is the larger of S and the argument's. */
	bc_decimal_init(&source);
	bc_decimal_init(&result);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		read_number(&source, cases[index].source, 10);
		status = bc_decimal_sqrt(&result, &source, cases[index].scale);
		check_true(cases[index].source, status == 0);
		check_text(cases[index].source, &result, 10, cases[index].wanted);
	}

	/* A negative number has no root. */
	read_number(&source, "-1", 10);
	read_number(&result, "42", 10);
	errno = 0;
	status = bc_decimal_sqrt(&result, &source, 0);
	check_true("sqrt-negative", status == -1);
	check_true("sqrt-negative", errno == EDOM);
	check_text("sqrt-negative", &result, 10, "42");
	bc_decimal_free(&source);
	bc_decimal_free(&result);
}

/* The written forms in each base. */
static void
run_output(
	void)
{
	/* Zero is 0, whatever its scale. */
	check_output("0.00", 10, "0");
	check_output("-0.0", 10, "0");
	check_output("0.00", 16, "0");

	/* No zero before the point. */
	check_output(".10", 10, ".10");
	check_output("-.5", 10, "-.5");
	check_output("-12.50", 10, "-12.50");

	/* One character a digit to base 16. */
	check_output("255", 16, "FF");
	check_output("-255", 16, "-FF");
	check_output("5", 2, "101");

	/* Two decimal digits and a space past base 16. */
	check_output("12345", 100, " 01 23 45");
	check_output("1.5", 100, " 01.50");
	check_output("-1", 100, "- 01");
	check_output(".5", 100, ".50");

	/* The fraction digits of another base: while t < 10^scale. */
	check_output(".333", 16, ".553");
	check_output(".5", 2, ".1000");
	check_output("100.25", 8, "144.200");
}

/* The numbers read in each base. */
static void
run_input(
	void)
{
	/* One digit is its value whatever ibase is. */
	check_parse("A", 10, "10");
	check_parse("F", 10, "15");
	check_parse("A.", 10, "10");
	check_parse("9", 2, "9");

	/* In a longer number a digit past ibase is ibase-1. */
	check_parse("1A", 10, "19");
	check_parse("FF", 10, "99");
	check_parse("19", 2, "3");
	check_parse(".A", 10, ".9");
	check_parse("FF", 16, "255");
	check_parse("101", 2, "5");

	/* The fraction keeps as many digits as were written. */
	check_parse(".8", 16, ".5");
	check_parse("1.8", 16, "1.5");
	check_parse(".11", 2, ".75");
	check_parse("3.14159", 10, "3.14159");
	check_parse("007", 10, "7");

	/* Refused text. */
	check_parse_error("empty", "");
	check_parse_error("point", ".");
	check_parse_error("two-points", "1.2.3");
	check_parse_error("lower-case", "a");
	check_parse_error("unknown", "1x");
}

/* Length, comparison, the long value and the sign. */
static void
run_other(
	void)
{
	struct bc_decimal a;
	struct bc_decimal b;
	long value;
	int order;
	int status;

	/* Significant digits. */
	check_length("123.45", 5);
	check_length(".001", 3);
	check_length("0", 1);
	check_length("0.00", 2);
	check_length("100", 3);
	check_length(".5", 1);
	check_length("1.20", 3);
	check_length("-12", 2);

	/* Comparison looks past the scale. */
	bc_decimal_init(&a);
	bc_decimal_init(&b);
	read_number(&a, "1.50", 10);
	read_number(&b, "1.5", 10);
	status = bc_decimal_compare(&a, &b, &order);
	check_true("compare-equal", status == 0 && order == 0);
	read_number(&b, "-2", 10);
	status = bc_decimal_compare(&a, &b, &order);
	check_true("compare-greater", status == 0 && order > 0);
	status = bc_decimal_compare(&b, &a, &order);
	check_true("compare-less", status == 0 && order < 0);
	check_true("is-zero-no", !bc_decimal_is_zero(&a));
	read_number(&a, "0.0", 10);
	check_true("is-zero", bc_decimal_is_zero(&a));

	/* The integer part as a long. */
	read_number(&a, "-3.9", 10);
	status = bc_decimal_to_long(&a, &value);
	check_true("to-long", status == 0 && value == -3);
	status = bc_decimal_from_long(&a, LONG_MIN);
	check_true("from-long", status == 0);
	status = bc_decimal_to_long(&a, &value);
	check_true("to-long-minimum", status == 0 && value == LONG_MIN);
	read_number(&a, "100000000000000000000", 10);
	errno = 0;
	value = 7;
	status = bc_decimal_to_long(&a, &value);
	check_true("to-long-too-large", status == -1 && errno == ERANGE && value == 7);

	/* A copy is its own number. */
	read_number(&a, "12.5", 10);
	status = bc_decimal_copy(&b, &a);
	check_true("copy", status == 0);
	status = bc_decimal_negate(&a, &a);
	check_true("negate", status == 0);
	check_text("negate", &a, 10, "-12.5");
	check_text("copy", &b, 10, "12.5");
	bc_decimal_free(&a);
	bc_decimal_free(&b);
}
