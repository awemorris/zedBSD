/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's trigonometric and hyperbolic functions
 * (calculator/angle.c and hyperbolic.c): cases worked out by hand, and answers
 * made with Python's decimal module, read from the file named as the
 * argument.
 *
 *   calculator-angle-host-test VECTORS
 */

#include "userland/desktop/calculator/angle.h"
#include "userland/desktop/calculator/function.h"
#include "userland/desktop/calculator/hyperbolic.h"
#include "userland/desktop/calculator/number-root.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest line of the vectors, and the longest number in one. */
#define TEST_LINE_ROOM		512
#define TEST_WORD_ROOM		128

/* The functions the vectors name. */
#define TEST_FUNCTIONS		12

/* The fewest vectors the comparison must have run. */
#define TEST_VECTORS_MIN	30000

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	20

/*
 * The functions of an angle and those of one value that the table and the
 * vectors name.
 */
typedef enum number_status (*test_angled)(struct number *, const struct number *, enum number_angle);
typedef enum number_status (*test_one)(struct number *, const struct number *);

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

/*
 * The names of the functions of the vectors, and how many cases and how many
 * answers that differ each one had.  The first six take a unit.
 */
static const char *test_names[TEST_FUNCTIONS] = {
	"sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "asinh", "acosh", "atanh"
};
static long test_cases[TEST_FUNCTIONS];
static long test_differences[TEST_FUNCTIONS];

static void test_fail(const char *label, const char *found, const char *expected);
static void test_check_text(const char *label, const struct number *number, const char *expected);
static void test_check_form(const char *label, const struct number *number);
static void test_check_int(const char *label, int found, int expected);
static struct number test_value(const char *text);
static void test_check_angled(const char *label, test_angled function, const char *value, enum number_angle unit, enum number_status status, const char *expected);
static void test_check_one(const char *label, test_one function, const char *value, enum number_status status, const char *expected);
static void test_degrees(void);
static void test_radians(void);
static void test_inverses(void);
static void test_hyperbolics(void);
static void test_same_struct(void);
static void test_vector_value(struct number *number, const char *text);
static int test_function_index(const char *name);
static enum number_status test_vector_run(struct number *result, int index, const struct number *argument, enum number_angle unit);
static void test_vector_line(const char *name, const char *unit_text, const char *argument_text, const char *expected_text);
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
		printf("usage: calculator-angle-host-test VECTORS\n");
		return 2;
	}

	/* Runs the cases worked out by hand. */
	test_degrees();
	test_radians();
	test_inverses();
	test_hyperbolics();
	test_same_struct();

	/* Compares with the answers of Python's decimal module. */
	vectors = test_vectors(argv[1]);
	for (i = 0; i < TEST_FUNCTIONS; i++)
		printf("%s: %ld cases, %ld differ in the last place\n", test_names[i], test_cases[i], test_differences[i]);

	/* Too few vectors mean that the file was cut short. */
	if (vectors < TEST_VECTORS_MIN)
		test_fail("vectors", "too few", "30000 or more");

	/* Reports the failures. */
	if (test_failures != 0) {
		printf("calculator-angle-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case agreed. */
	printf("calculator-angle-host-test: PASS\n");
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

/* Runs a function of an angle and compares its status and answer. */
static void
test_check_angled(
	const char *label,
	test_angled function,
	const char *value,
	enum number_angle unit,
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
	found = function(&result, &argument, unit);
	test_check_int(label, (int)found, (int)status);
	test_check_text(label, &result, expected);
	test_check_form(label, &result);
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

/* Runs the angles in degrees worked out by hand. */
static void
test_degrees(void)
{
	/* The sines of the special angles are exact. */
	test_check_angled("sin 0", number_sin, "0", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("sin 30", number_sin, "30", NUMBER_DEGREES, NUMBER_OK, "5e-1");
	test_check_angled("sin 90", number_sin, "90", NUMBER_DEGREES, NUMBER_OK, "1e0");
	test_check_angled("sin 150", number_sin, "150", NUMBER_DEGREES, NUMBER_OK, "5e-1");
	test_check_angled("sin 180", number_sin, "180", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("sin 210", number_sin, "210", NUMBER_DEGREES, NUMBER_OK, "-5e-1");
	test_check_angled("sin 270", number_sin, "270", NUMBER_DEGREES, NUMBER_OK, "-1e0");
	test_check_angled("sin 330", number_sin, "330", NUMBER_DEGREES, NUMBER_OK, "-5e-1");
	test_check_angled("sin 360", number_sin, "360", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("sin -30", number_sin, "-30", NUMBER_DEGREES, NUMBER_OK, "-5e-1");

	/* The cosines. */
	test_check_angled("cos 0", number_cos, "0", NUMBER_DEGREES, NUMBER_OK, "1e0");
	test_check_angled("cos 60", number_cos, "60", NUMBER_DEGREES, NUMBER_OK, "5e-1");
	test_check_angled("cos -60", number_cos, "-60", NUMBER_DEGREES, NUMBER_OK, "5e-1");
	test_check_angled("cos 90", number_cos, "90", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("cos 120", number_cos, "120", NUMBER_DEGREES, NUMBER_OK, "-5e-1");
	test_check_angled("cos 180", number_cos, "180", NUMBER_DEGREES, NUMBER_OK, "-1e0");

	/* The tangents, which have no answer at a quarter turn. */
	test_check_angled("tan 0", number_tan, "0", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("tan 45", number_tan, "45", NUMBER_DEGREES, NUMBER_OK, "1e0");
	test_check_angled("tan 135", number_tan, "135", NUMBER_DEGREES, NUMBER_OK, "-1e0");
	test_check_angled("tan 180", number_tan, "180", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("tan 90", number_tan, "90", NUMBER_DEGREES, NUMBER_NOT_DEFINED, "7e0");
	test_check_angled("tan 270", number_tan, "270", NUMBER_DEGREES, NUMBER_NOT_DEFINED, "7e0");
	test_check_angled("tan -45", number_tan, "-45", NUMBER_DEGREES, NUMBER_OK, "-1e0");

	/* Angles that are not special, large ones and ones that are not exact. */
	test_check_angled("sin 45", number_sin, "45", NUMBER_DEGREES, NUMBER_OK, "~7.07106781186547524400844362104849e-1");
	test_check_angled("sin 1e100", number_sin, "1e100", NUMBER_DEGREES, NUMBER_OK, "~-9.84807753012208059366743024589523e-1");
	test_check_angled("sin of nearly 180", number_sin, "~179.9999999999999999999999999999999", NUMBER_DEGREES, NUMBER_OK, "~0");
	test_check_angled("sin of an inexact 30", number_sin, "~30", NUMBER_DEGREES, NUMBER_OK, "~5e-1");
	test_check_angled("cos of an inexact 90", number_cos, "~90", NUMBER_DEGREES, NUMBER_OK, "~0");
}

/* Runs the angles in radians worked out by hand. */
static void
test_radians(void)
{
	struct number pi;
	struct number two;
	struct number half;
	struct number result;
	enum number_status status;

	/* Turns of pi, which is not exact, lie on an axis. */
	number_pi(&pi);
	status = number_sin(&result, &pi, NUMBER_RADIANS);
	test_check_int("sin pi status", (int)status, (int)NUMBER_OK);
	test_check_text("sin pi", &result, "~0");
	status = number_tan(&result, &pi, NUMBER_RADIANS);
	test_check_int("tan pi status", (int)status, (int)NUMBER_OK);
	test_check_text("tan pi", &result, "~0");

	/* Half of pi: the cosine is 0 and the tangent has no answer. */
	number_from_integer(&two, 2L);
	status = number_divide(&half, &pi, &two);
	test_check_int("half pi", (int)status, (int)NUMBER_OK);
	status = number_cos(&result, &half, NUMBER_RADIANS);
	test_check_int("cos half pi status", (int)status, (int)NUMBER_OK);
	test_check_text("cos half pi", &result, "~0");
	status = number_sin(&result, &half, NUMBER_RADIANS);
	test_check_int("sin half pi status", (int)status, (int)NUMBER_OK);
	test_check_text("sin half pi", &result, "~1e0");
	number_from_integer(&result, 7L);
	status = number_tan(&result, &half, NUMBER_RADIANS);
	test_check_int("tan half pi status", (int)status, (int)NUMBER_NOT_DEFINED);
	test_check_text("tan half pi", &result, "7e0");

	/* An exact nought, and the limit of the angles that can be told. */
	test_check_angled("sin of nought", number_sin, "0", NUMBER_RADIANS, NUMBER_OK, "~0");
	test_check_angled("cos of nought", number_cos, "0", NUMBER_RADIANS, NUMBER_OK, "~1e0");
	test_check_angled("sin of 1e15", number_sin, "1e15", NUMBER_RADIANS, NUMBER_TOO_LARGE, "7e0");
	test_check_angled("cos of -1e15", number_cos, "-1e15", NUMBER_RADIANS, NUMBER_TOO_LARGE, "7e0");
	test_check_angled("tan of 1e9999", number_tan, "1e9999", NUMBER_RADIANS, NUMBER_TOO_LARGE, "7e0");
}

/* Runs the inverse functions worked out by hand. */
static void
test_inverses(void)
{
	/* In degrees. */
	test_check_angled("asin 0.5", number_arcsin, "0.5", NUMBER_DEGREES, NUMBER_OK, "~3e1");
	test_check_angled("asin 1", number_arcsin, "1", NUMBER_DEGREES, NUMBER_OK, "~9e1");
	test_check_angled("asin -1", number_arcsin, "-1", NUMBER_DEGREES, NUMBER_OK, "~-9e1");
	test_check_angled("asin 0", number_arcsin, "0", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("asin 1.1", number_arcsin, "1.1", NUMBER_DEGREES, NUMBER_NOT_REAL, "7e0");
	test_check_angled("acos 1", number_arccos, "1", NUMBER_DEGREES, NUMBER_OK, "0");
	test_check_angled("acos -1", number_arccos, "-1", NUMBER_DEGREES, NUMBER_OK, "~1.8e2");
	test_check_angled("acos 0", number_arccos, "0", NUMBER_DEGREES, NUMBER_OK, "~9e1");
	test_check_angled("acos -2", number_arccos, "-2", NUMBER_DEGREES, NUMBER_NOT_REAL, "7e0");
	test_check_angled("atan 1", number_arctan, "1", NUMBER_DEGREES, NUMBER_OK, "~4.5e1");
	test_check_angled("atan 1e9999", number_arctan, "1e9999", NUMBER_DEGREES, NUMBER_OK, "~9e1");
	test_check_angled("atan 0", number_arctan, "0", NUMBER_DEGREES, NUMBER_OK, "0");

	/* In radians. */
	test_check_angled("asin 1 rad", number_arcsin, "1", NUMBER_RADIANS, NUMBER_OK, "~1.570796326794896619231321691639751e0");
	test_check_angled("atan 1 rad", number_arctan, "1", NUMBER_RADIANS, NUMBER_OK, "~7.853981633974483096156608458198757e-1");
}

/* Runs the hyperbolic functions worked out by hand. */
static void
test_hyperbolics(void)
{
	/* At nought, and the values at one. */
	test_check_one("sinh 0", number_sinh, "0", NUMBER_OK, "0");
	test_check_one("cosh 0", number_cosh, "0", NUMBER_OK, "1e0");
	test_check_one("tanh 0", number_tanh, "0", NUMBER_OK, "0");
	test_check_one("sinh 1", number_sinh, "1", NUMBER_OK, "~1.175201193643801456882381850595601e0");
	test_check_one("cosh 1", number_cosh, "1", NUMBER_OK, "~1.543080634815243778477905620757062e0");
	test_check_one("tanh 0.5", number_tanh, "0.5", NUMBER_OK, "~4.621171572600097585023184836436725e-1");

	/* Large values. */
	test_check_one("tanh 1000", number_tanh, "1000", NUMBER_OK, "~1e0");
	test_check_one("tanh -1000", number_tanh, "-1000", NUMBER_OK, "~-1e0");
	test_check_one("tanh 1e9999", number_tanh, "1e9999", NUMBER_OK, "~1e0");
	test_check_one("sinh 23100", number_sinh, "23100", NUMBER_TOO_LARGE, "7e0");
	test_check_one("cosh -23100", number_cosh, "-23100", NUMBER_TOO_LARGE, "7e0");
	test_check_one("sinh 1e9999", number_sinh, "1e9999", NUMBER_TOO_LARGE, "7e0");
	test_check_one("cosh -1e9999", number_cosh, "-1e9999", NUMBER_TOO_LARGE, "7e0");

	/* The inverses. */
	test_check_one("asinh 0", number_arsinh, "0", NUMBER_OK, "0");
	test_check_one("asinh 1", number_arsinh, "1", NUMBER_OK, "~8.813735870195430252326093249797923e-1");
	test_check_one("asinh -10", number_arsinh, "-10", NUMBER_OK, "~-2.998222950297969738846595537596453e0");
	test_check_one("acosh 1", number_arcosh, "1", NUMBER_OK, "0");
	test_check_one("acosh 2", number_arcosh, "2", NUMBER_OK, "~1.316957896924816708625046347307968e0");
	test_check_one("acosh 0.5", number_arcosh, "0.5", NUMBER_NOT_REAL, "7e0");
	test_check_one("acosh -2", number_arcosh, "-2", NUMBER_NOT_REAL, "7e0");
	test_check_one("atanh 0", number_artanh, "0", NUMBER_OK, "0");
	test_check_one("atanh 0.5", number_artanh, "0.5", NUMBER_OK, "~5.493061443340548456976226184612629e-1");
	test_check_one("atanh -0.5", number_artanh, "-0.5", NUMBER_OK, "~-5.493061443340548456976226184612629e-1");
	test_check_one("atanh 1", number_artanh, "1", NUMBER_NOT_DEFINED, "7e0");
	test_check_one("atanh -1", number_artanh, "-1", NUMBER_NOT_DEFINED, "7e0");
	test_check_one("atanh 2", number_artanh, "2", NUMBER_NOT_REAL, "7e0");
}

/* Runs functions whose result is the argument. */
static void
test_same_struct(void)
{
	struct number value;
	enum number_status status;

	/* A sine, an inverse and a hyperbolic in the value itself. */
	value = test_value("30");
	status = number_sin(&value, &value, NUMBER_DEGREES);
	test_check_int("same sin", (int)status, (int)NUMBER_OK);
	test_check_text("same sin", &value, "5e-1");
	value = test_value("1");
	status = number_arctan(&value, &value, NUMBER_DEGREES);
	test_check_int("same atan", (int)status, (int)NUMBER_OK);
	test_check_text("same atan", &value, "~4.5e1");
	value = test_value("0");
	status = number_cosh(&value, &value);
	test_check_int("same cosh", (int)status, (int)NUMBER_OK);
	test_check_text("same cosh", &value, "1e0");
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
	const struct number *argument,
	enum number_angle unit)
{
	enum number_status status;

	/* Calls the function the index names. */
	switch (index) {
	case 0:
		status = number_sin(result, argument, unit);
		break;
	case 1:
		status = number_cos(result, argument, unit);
		break;
	case 2:
		status = number_tan(result, argument, unit);
		break;
	case 3:
		status = number_arcsin(result, argument, unit);
		break;
	case 4:
		status = number_arccos(result, argument, unit);
		break;
	case 5:
		status = number_arctan(result, argument, unit);
		break;
	case 6:
		status = number_sinh(result, argument);
		break;
	case 7:
		status = number_cosh(result, argument);
		break;
	case 8:
		status = number_tanh(result, argument);
		break;
	case 9:
		status = number_arsinh(result, argument);
		break;
	case 10:
		status = number_arcosh(result, argument);
		break;
	default:
		status = number_artanh(result, argument);
		break;
	}

	/* Gives what the function reported. */
	return status;
}

/* Compares the answer of one vector line: it may differ by one in the 34th digit. */
static void
test_vector_line(
	const char *name,
	const char *unit_text,
	const char *argument_text,
	const char *expected_text)
{
	struct number argument;
	struct number expected;
	struct number result;
	struct number difference;
	struct number limit;
	unsigned char one;
	char label[TEST_WORD_ROOM * 2 + 16];
	char found[NUMBER_TEXT_ROOM];
	enum number_status status;
	enum number_angle unit;
	int index;
	int order;

	/* Names the case. */
	sprintf(label, "%s %s %s", name, unit_text, argument_text);
	index = test_function_index(name);
	if (index < 0) {
		test_fail(label, "an unknown function", "a known one");
		return;
	}

	/* Counts the case. */
	test_cases[index]++;

	/* Reads the unit, the argument and the answer. */
	unit = NUMBER_RADIANS;
	if (unit_text[0] == 'd')
		unit = NUMBER_DEGREES;

	/* The argument and the answer as numbers. */
	test_vector_value(&argument, argument_text);
	test_vector_value(&expected, expected_text);

	/* Runs the function. */
	number_zero(&result);
	status = test_vector_run(&result, index, &argument, unit);
	test_check_int(label, (int)status, (int)NUMBER_OK);
	test_check_form(label, &result);

	/* Nothing may differ from a zero. */
	if (expected.count == 0) {
		if (result.count != 0) {
			number_to_text(&result, found, sizeof(found));
			test_fail(label, found, expected_text);
		}

		/* The status was the answer; there is no number to compare. */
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
	char unit[8];
	char argument[TEST_WORD_ROOM];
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

		/* A line holds the name, the unit, the argument and the answer. */
		fields = sscanf(line, "%15s %7s %127s %127s", name, unit, argument, expected);
		if (fields != 4) {
			test_fail("vectors", line, "four fields");
			break;
		}

		/* Runs the line's case. */
		test_vector_line(name, unit, argument, expected);
		count++;
	}

	/* The file is done with. */
	fclose(file);

	/* Gives how many were checked. */
	return count;
}
