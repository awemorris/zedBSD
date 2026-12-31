/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's logarithms, exponentials, powers, roots and
 * factorial (calculator/function.c): cases worked out by hand, and answers
 * made with Python's decimal module, read from the file named as the argument.
 *
 *   calculator-function-host-test VECTORS
 */

#include "userland/desktop/calculator/function.h"
#include "userland/desktop/calculator/number-root.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest line of the vectors, and the longest number in one. */
#define TEST_LINE_ROOM		512
#define TEST_WORD_ROOM		128

/* The functions the vectors name. */
#define TEST_FUNCTIONS		8

/* The fewest vectors the comparison must have run. */
#define TEST_VECTORS_MIN	17001

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	20

/*
 * The functions of one value and of two that the table and the vectors name.
 */
typedef enum number_status (*test_one)(struct number *, const struct number *);
typedef enum number_status (*test_two)(struct number *, const struct number *, const struct number *);

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * The names of the functions of the vectors, and how many cases and how many
 * answers that differ each one had.
 */
static const char *test_names[TEST_FUNCTIONS] = {
	"ln", "log10", "log2", "cbrt", "exp", "power", "root", "factorial"
};
static long test_cases[TEST_FUNCTIONS];
static long test_differences[TEST_FUNCTIONS];

static void test_fail(const char *label, const char *found, const char *expected);
static void test_check_text(const char *label, const struct number *number, const char *expected);
static void test_check_form(const char *label, const struct number *number);
static void test_check_int(const char *label, int found, int expected);
static struct number test_value(const char *text);
static void test_check_one(const char *label, test_one function, const char *value, enum number_status status, const char *expected);
static void test_check_two(const char *label, test_two function, const char *left, const char *right, enum number_status status, const char *expected);
static void test_logarithms(void);
static void test_exponentials(void);
static void test_powers(void);
static void test_factorials(void);
static void test_constants(void);
static void test_steps(void);
static void test_same_struct(void);
static void test_vector_value(struct number *number, const char *text);
static int test_function_index(const char *name);
static void test_vector_line(const char *name, const char *left_text, const char *right_text, const char *expected_text);
static enum number_status test_vector_run(struct number *result, int index, const struct number *left, const struct number *right);
static long test_vectors(const char *path);

/*
 * Runs the hand cases and the vectors and reports the outcome.
 */
int
main(
	int argc,
	char **argv)
{
	long vectors;
	int i;

	/* The vectors are the one argument. */
	if (argc != 2) {
		printf("usage: calculator-function-host-test VECTORS\n");
		return 2;
	}

	/* Runs the cases worked out by hand. */
	test_logarithms();
	test_exponentials();
	test_powers();
	test_factorials();
	test_constants();
	test_steps();
	test_same_struct();

	/* Compares with the answers of Python's decimal module. */
	vectors = test_vectors(argv[1]);
	for (i = 0; i < TEST_FUNCTIONS; i++)
		printf("%s: %ld cases, %ld differ in the last place\n", test_names[i], test_cases[i], test_differences[i]);

	/* Too few vectors mean that the file was cut short. */
	if (vectors < TEST_VECTORS_MIN)
		test_fail("vectors", "too few", "17001 or more");

	/* Reports the failures. */
	if (test_failures != 0) {
		printf("calculator-function-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case agreed. */
	printf("calculator-function-host-test: PASS\n");
	return 0;
}

/* Counts one failure and prints the first ones. */
static void
test_fail(
	const char *label,
	const char *found,
	const char *expected)
{
	/* Counts it. */
	test_failures++;

	/* Prints what differs while there is room for it. */
	if (test_failures <= TEST_PRINTED_MAX)
		printf("case %s: found %s, expected %s\n", label, found, expected);
}

/* Compares the text of a value with the expected one. */
static void
test_check_text(
	const char *label,
	const struct number *number,
	const char *expected)
{
	char text[NUMBER_TEXT_ROOM];
	int order;

	/* Writes the value and compares. */
	number_to_text(number, text, sizeof(text));
	order = strcmp(text, expected);
	if (order != 0)
		test_fail(label, text, expected);
}

/* Checks the invariants of a value's fields. */
static void
test_check_form(
	const char *label,
	const struct number *number)
{
	int i;

	/* A value that is not zero has no zero at either end. */
	if (number->count != 0) {
		if (number->digit[0] == 0 || number->digit[number->count - 1] == 0)
			test_fail(label, "a zero at an end", "none");
	}

	/* The digits past the count are zero. */
	for (i = number->count; i < NUMBER_WORK_DIGITS; i++) {
		if (number->digit[i] != 0)
			test_fail(label, "a digit past the count", "zero");
	}

	/* Zero has one form. */
	if (number->count == 0) {
		if (number->exponent != 0 || number->negative != 0)
			test_fail(label, "a zero with a sign or an exponent", "plain zero");
	}
}

/* Compares two integers. */
static void
test_check_int(
	const char *label,
	int found,
	int expected)
{
	char found_text[32];
	char expected_text[32];

	/* Writes both for the report when they differ. */
	if (found != expected) {
		sprintf(found_text, "%d", found);
		sprintf(expected_text, "%d", expected);
		test_fail(label, found_text, expected_text);
	}
}

/* Reads a text that must be a number. */
static struct number
test_value(
	const char *text)
{
	struct number number;
	enum number_status status;

	/* Starts from zero so a failed read is still a value. */
	number_zero(&number);

	/* Reads it, and counts a text that does not read. */
	status = number_from_text(&number, text, strlen(text));
	if (status != NUMBER_OK)
		test_fail(text, "not read", "a number");

	/* Gives the value. */
	return number;
}

/* Runs a function of one value and compares its status and answer. */
static void
test_check_one(
	const char *label,
	test_one function,
	const char *value,
	enum number_status status,
	const char *expected)
{
	struct number argument;
	struct number result;
	enum number_status found;

	/* Reads the argument and marks the result, which a failure leaves. */
	argument = test_value(value);
	number_from_integer(&result, 7L);

	/* Runs the function and compares. */
	found = function(&result, &argument);
	test_check_int(label, (int)found, (int)status);
	test_check_text(label, &result, expected);
	test_check_form(label, &result);
}

/* Runs a function of two values and compares its status and answer. */
static void
test_check_two(
	const char *label,
	test_two function,
	const char *left,
	const char *right,
	enum number_status status,
	const char *expected)
{
	struct number first;
	struct number second;
	struct number result;
	enum number_status found;

	/* Reads the arguments and marks the result, which a failure leaves. */
	first = test_value(left);
	second = test_value(right);
	number_from_integer(&result, 7L);

	/* Runs the function and compares. */
	found = function(&result, &first, &second);
	test_check_int(label, (int)found, (int)status);
	test_check_text(label, &result, expected);
	test_check_form(label, &result);
}

/* Runs the logarithms worked out by hand. */
static void
test_logarithms(void)
{
	/* The natural logarithm. */
	test_check_one("ln 1", number_ln, "1", NUMBER_OK, "0");
	test_check_one("ln of an inexact 1", number_ln, "~1", NUMBER_OK, "~0");
	test_check_one("ln 0", number_ln, "0", NUMBER_NOT_REAL, "7e0");
	test_check_one("ln -1", number_ln, "-1", NUMBER_NOT_REAL, "7e0");
	test_check_one("ln 10", number_ln, "10", NUMBER_OK, "~2.302585092994045684017991454684364e0");
	test_check_one("ln just below 1", number_ln, "0.9999999999999999999999999999999999", NUMBER_OK, "~-1e-34");

	/* The logarithms to 10 and 2. */
	test_check_one("log 1000", number_log10, "1000", NUMBER_OK, "3e0");
	test_check_one("log 0.001", number_log10, "0.001", NUMBER_OK, "-3e0");
	test_check_one("log 1", number_log10, "1", NUMBER_OK, "0");
	test_check_one("log of an inexact power", number_log10, "~100", NUMBER_OK, "~2e0");
	test_check_one("log 2", number_log10, "2", NUMBER_OK, "~3.01029995663981195213738894724493e-1");
	test_check_one("log 0", number_log10, "0", NUMBER_NOT_REAL, "7e0");
	test_check_one("log2 8", number_log2, "8", NUMBER_OK, "~3e0");
	test_check_one("log2 1", number_log2, "1", NUMBER_OK, "0");
	test_check_one("log2 -8", number_log2, "-8", NUMBER_NOT_REAL, "7e0");
}

/* Runs the exponentials and cube roots worked out by hand. */
static void
test_exponentials(void)
{
	struct number large;
	struct number result;
	enum number_status status;

	/* The exponential. */
	test_check_one("e to 0", number_exp, "0", NUMBER_OK, "1e0");
	test_check_one("e to 1", number_exp, "1", NUMBER_OK, "~2.718281828459045235360287471352662e0");
	test_check_one("e to -1", number_exp, "-1", NUMBER_OK, "~3.678794411714423215955237701614609e-1");
	test_check_one("e to 23030", number_exp, "23030", NUMBER_TOO_LARGE, "7e0");
	test_check_one("e to -23030", number_exp, "-23030", NUMBER_OK, "~0");
	test_check_one("e to a huge power", number_exp, "1e9999", NUMBER_TOO_LARGE, "7e0");
	test_check_one("e to a huge negative power", number_exp, "-1e9999", NUMBER_OK, "~0");
	test_check_one("e to 100000", number_exp, "1e5", NUMBER_TOO_LARGE, "7e0");

	/* The largest exponential that still has an exponent in range. */
	large = test_value("23025");
	status = number_exp(&result, &large);
	test_check_int("e to 23025", (int)status, (int)NUMBER_OK);
	test_check_int("e to 23025 exponent", result.exponent, 9999);

	/* The cube root. */
	test_check_one("cube root of 8", number_cube_root, "8", NUMBER_OK, "~2e0");
	test_check_one("cube root of -27", number_cube_root, "-27", NUMBER_OK, "~-3e0");
	test_check_one("cube root of 0", number_cube_root, "0", NUMBER_OK, "0");
}

/* Runs the powers and roots worked out by hand. */
static void
test_powers(void)
{
	/* Powers. */
	test_check_two("4 to a half", number_power, "4", "0.5", NUMBER_OK, "~2e0");
	test_check_two("2 to a half", number_power, "2", "0.5", NUMBER_OK, "~1.414213562373095048801688724209698e0");
	test_check_two("-8 to a half", number_power, "-8", "0.5", NUMBER_NOT_REAL, "7e0");
	test_check_two("0 to a half", number_power, "0", "0.5", NUMBER_OK, "0");
	test_check_two("0 to minus a half", number_power, "0", "-0.5", NUMBER_DIVIDE_BY_ZERO, "7e0");
	test_check_two("0 to 0", number_power, "0", "0", NUMBER_NOT_DEFINED, "7e0");
	test_check_two("2 to 10", number_power, "2", "10", NUMBER_OK, "1.024e3");
	test_check_two("near 1 to a million", number_power, "1.0000001", "1000000", NUMBER_OK, "~1.105170912549793416638382709346716e0");
	test_check_two("-1 to an odd million", number_power, "-1", "1000001", NUMBER_OK, "~-1e0");
	test_check_two("-1 to an even million", number_power, "-1", "1000000", NUMBER_OK, "~1e0");
	test_check_two("-1 to a huge even", number_power, "-1", "1e40", NUMBER_OK, "~1e0");
	test_check_two("2 to a huge power", number_power, "2", "1e40", NUMBER_TOO_LARGE, "7e0");
	test_check_two("2 to a huge negative power", number_power, "2", "-1e40", NUMBER_OK, "~0");
	test_check_two("2 to a large fraction", number_power, "2", "40000.5", NUMBER_TOO_LARGE, "7e0");

	/* Roots. */
	test_check_two("cube root of 8", number_root, "3", "8", NUMBER_OK, "~2e0");
	test_check_two("cube root of -8", number_root, "3", "-8", NUMBER_OK, "~-2e0");
	test_check_two("square root of -4", number_root, "2", "-4", NUMBER_NOT_REAL, "7e0");
	test_check_two("square root of 4", number_root, "2", "4", NUMBER_OK, "2e0");
	test_check_two("zeroth root", number_root, "0", "5", NUMBER_DIVIDE_BY_ZERO, "7e0");
	test_check_two("root of 0", number_root, "5", "0", NUMBER_OK, "0");
	test_check_two("negative root of 0", number_root, "-5", "0", NUMBER_DIVIDE_BY_ZERO, "7e0");
	test_check_two("even root of a negative", number_root, "4", "-16", NUMBER_NOT_REAL, "7e0");
	test_check_two("half root of a negative", number_root, "0.5", "-4", NUMBER_NOT_REAL, "7e0");
	test_check_two("minus first root", number_root, "-1", "-4", NUMBER_OK, "~-2.5e-1");
	test_check_two("a tiny root", number_root, "1e-9999", "2", NUMBER_TOO_LARGE, "7e0");
}

/* Runs the factorials worked out by hand. */
static void
test_factorials(void)
{
	struct number third;
	struct number three;
	struct number nine;
	struct number result;
	enum number_status status;

	/* Factorials. */
	test_check_one("0!", number_factorial, "0", NUMBER_OK, "1e0");
	test_check_one("5!", number_factorial, "5", NUMBER_OK, "1.2e2");
	test_check_one("20!", number_factorial, "20", NUMBER_OK, "2.43290200817664e18");
	test_check_one("3000!", number_factorial, "3000", NUMBER_OK, "~4.149359603437854085556867093086612e9130");
	test_check_one("3001!", number_factorial, "3001", NUMBER_TOO_LARGE, "7e0");
	test_check_one("a huge factorial", number_factorial, "1e40", NUMBER_TOO_LARGE, "7e0");
	test_check_one("2.5!", number_factorial, "2.5", NUMBER_NOT_DEFINED, "7e0");
	test_check_one("-1!", number_factorial, "-1", NUMBER_NOT_DEFINED, "7e0");

	/* A third of nine, which is not exact, is whole. */
	third = test_value("1");
	three = test_value("3");
	nine = test_value("9");
	status = number_divide(&result, &third, &three);
	test_check_int("third", (int)status, (int)NUMBER_OK);
	status = number_multiply(&result, &result, &nine);
	test_check_int("times nine", (int)status, (int)NUMBER_OK);
	status = number_factorial(&result, &result);
	test_check_int("factorial of a third of nine", (int)status, (int)NUMBER_OK);
	test_check_text("factorial of a third of nine", &result, "6e0");
}

/* Checks the constants. */
static void
test_constants(void)
{
	struct number value;

	/* The constants are rounded to the answer's digits and not exact. */
	number_pi(&value);
	test_check_text("pi", &value, "~3.141592653589793238462643383279503e0");
	number_euler(&value);
	test_check_text("e", &value, "~2.718281828459045235360287471352662e0");

	/* The working pi keeps all its digits. */
	number_pi_work(&value);
	test_check_int("working pi digits", value.count, 44);
}

/* Checks the steps the other functions are made of. */
static void
test_steps(void)
{
	struct number value;
	struct number result;
	enum number_status status;

	/* ln(1 + u) keeps the digits of a small u. */
	value = test_value("1e-40");
	number_ln_one_plus_work(&result, &value);
	status = number_finish(&result, &result);
	test_check_int("small ln status", (int)status, (int)NUMBER_OK);
	test_check_text("small ln", &result, "~1e-40");

	/* The same at the ends of the range of its series, and past it. */
	value = test_value("-0.5");
	number_ln_one_plus_work(&result, &value);
	status = number_finish(&result, &result);
	test_check_int("half ln status", (int)status, (int)NUMBER_OK);
	test_check_text("half ln", &result, "~-6.931471805599453094172321214581766e-1");
	value = test_value("10");
	number_ln_one_plus_work(&result, &value);
	status = number_finish(&result, &result);
	test_check_int("ln 11 status", (int)status, (int)NUMBER_OK);
	test_check_text("ln 11", &result, "~2.397895272798370544061943577965129e0");
	number_zero(&value);
	number_ln_one_plus_work(&result, &value);
	test_check_int("ln of 1 + 0", result.count, 0);

	/* The exponential of nothing is 1. */
	number_exp_work(&result, &value);
	test_check_int("working e to 0", result.count, 1);
	test_check_int("working e to 0 exponent", result.exponent, 0);
}

/* Runs functions whose result is one of the arguments. */
static void
test_same_struct(void)
{
	struct number first;
	struct number second;
	enum number_status status;

	/* The logarithm in the value itself. */
	first = test_value("100");
	status = number_log10(&first, &first);
	test_check_int("same log", (int)status, (int)NUMBER_OK);
	test_check_text("same log", &first, "2e0");

	/* The power of a value to itself. */
	first = test_value("3");
	status = number_power(&first, &first, &first);
	test_check_int("same power", (int)status, (int)NUMBER_OK);
	test_check_text("same power", &first, "2.7e1");

	/* A power that goes through the logarithm, in the exponent. */
	first = test_value("4");
	second = test_value("0.5");
	status = number_power(&second, &first, &second);
	test_check_int("power in the exponent", (int)status, (int)NUMBER_OK);
	test_check_text("power in the exponent", &second, "~2e0");

	/* A root in the index. */
	first = test_value("3");
	second = test_value("27");
	status = number_root(&first, &first, &second);
	test_check_int("root in the index", (int)status, (int)NUMBER_OK);
	test_check_text("root in the index", &first, "~3e0");

	/* A factorial in the value. */
	first = test_value("4");
	status = number_factorial(&first, &first);
	test_check_int("same factorial", (int)status, (int)NUMBER_OK);
	test_check_text("same factorial", &first, "2.4e1");
}

/* Makes a value of a number of the vectors, with up to 45 digits. */
static void
test_vector_value(
	struct number *number,
	const char *text)
{
	unsigned char digits[NUMBER_MAKE_MAX];
	int length;
	int negative;
	int order;

	/* The word for zero has no exponent. */
	order = strcmp(text, "0");
	if (order == 0) {
		number_zero(number);
		return;
	}

	/* Takes the sign, then the digits up to the exponent. */
	negative = 0;
	if (*text == '-') {
		negative = 1;
		text++;
	}

	/* The digits without the point. */
	length = 0;
	while (*text != 'e') {
		if (*text != '.') {
			digits[length] = (unsigned char)(*text - '0');
			length++;
		}

		/* Past the digit, or the point. */
		text++;
	}

	/* The exponent follows. */
	text++;
	number_make(number, digits, length, atoi(text), NUMBER_WORK_DIGITS, negative, 1);
}

/* Gives the index of a function named in the vectors, or -1. */
static int
test_function_index(
	const char *name)
{
	int order;
	int i;

	/* Looks for the name among the known ones. */
	for (i = 0; i < TEST_FUNCTIONS; i++) {
		order = strcmp(name, test_names[i]);
		if (order == 0)
			return i;
	}

	/* The name is not one of them. */
	return -1;
}

/* Runs the function of a vector line. */
static enum number_status
test_vector_run(
	struct number *result,
	int index,
	const struct number *left,
	const struct number *right)
{
	enum number_status status;

	/* Calls the function the index names. */
	switch (index) {
	case 0:
		status = number_ln(result, left);
		break;
	case 1:
		status = number_log10(result, left);
		break;
	case 2:
		status = number_log2(result, left);
		break;
	case 3:
		status = number_cube_root(result, left);
		break;
	case 4:
		status = number_exp(result, left);
		break;
	case 5:
		status = number_power(result, left, right);
		break;
	case 6:
		status = number_root(result, left, right);
		break;
	default:
		status = number_factorial(result, left);
		break;
	}

	/* Gives what the function reported. */
	return status;
}

/* Compares the answer of one vector line: it may differ by one in the 34th digit. */
static void
test_vector_line(
	const char *name,
	const char *left_text,
	const char *right_text,
	const char *expected_text)
{
	struct number left;
	struct number right;
	struct number expected;
	struct number result;
	struct number difference;
	struct number limit;
	unsigned char one;
	char label[TEST_WORD_ROOM * 2 + 16];
	char found[NUMBER_TEXT_ROOM];
	enum number_status status;
	int index;
	int order;

	/* Names the case. */
	sprintf(label, "%s %s %s", name, left_text, right_text);
	index = test_function_index(name);
	if (index < 0) {
		test_fail(label, "an unknown function", "a known one");
		return;
	}

	/* Counts the case. */
	test_cases[index]++;

	/* Reads the arguments and the answer. */
	test_vector_value(&left, left_text);
	test_vector_value(&right, right_text);
	test_vector_value(&expected, expected_text);

	/* Runs the function. */
	number_zero(&result);
	status = test_vector_run(&result, index, &left, &right);
	test_check_int(label, (int)status, (int)NUMBER_OK);
	test_check_form(label, &result);

	/* Nothing may differ from a zero. */
	if (expected.count == 0) {
		test_check_int(label, result.count, 0);
		return;
	}

	/* Looks at the difference from the answer. */
	number_subtract_at(&difference, &result, &expected, NUMBER_WORK_DIGITS);
	if (difference.count == 0)
		return;

	/* Counts the answer that differs. */
	test_differences[index]++;

	/* One in the 34th digit of the answer is the most allowed. */
	one = 1;
	number_make(&limit, &one, 1, expected.exponent - (NUMBER_DIGITS - 1), NUMBER_WORK_DIGITS, 0, 1);
	order = number_compare_magnitude(&difference, &limit);
	if (order > 0) {
		number_to_text(&result, found, sizeof(found));
		test_fail(label, found, expected_text);
	}
}

/* Runs every line of the vectors and counts them. */
static long
test_vectors(
	const char *path)
{
	FILE *file;
	char line[TEST_LINE_ROOM];
	char name[16];
	char left[TEST_WORD_ROOM];
	char right[TEST_WORD_ROOM];
	char expected[TEST_WORD_ROOM];
	char *read;
	long count;
	int fields;

	/* Opens the answers. */
	file = fopen(path, "r");
	if (file == NULL) {
		test_fail("vectors", "no file", path);
		return 0;
	}

	/* Checks each line. */
	count = 0;
	for (;;) {
		read = fgets(line, sizeof(line), file);
		if (read == NULL)
			break;

		/* A line holds the name, the arguments and the answer. */
		fields = sscanf(line, "%15s %127s %127s %127s", name, left, right, expected);
		if (fields != 4) {
			test_fail("vectors", line, "four fields");
			break;
		}

		/* Runs the line's case. */
		test_vector_line(name, left, right, expected);
		count++;
	}

	/* The file is done with. */
	fclose(file);

	/* Gives how many were checked. */
	return count;
}
