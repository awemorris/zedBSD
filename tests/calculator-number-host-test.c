/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the calculator's decimal numbers (calculator/number.c): cases
 * worked out by hand, and answers made with Python's decimal module, read from
 * the file named as the argument.
 *
 *   calculator-number-host-test VECTORS
 */

#include "userland/desktop/calculator/number.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest line of the vectors, and the longest number in one. */
#define TEST_LINE_ROOM		256
#define TEST_WORD_ROOM		128

/* The fewest vectors the comparison must have run. */
#define TEST_VECTORS_MIN	30000

/* The failures printed; more are only counted. */
#define TEST_PRINTED_MAX	20

/*
 * One of the three operations the tables and the vectors name.
 */
typedef enum number_status (*test_operation)(struct number *, const struct number *, const struct number *);

/*
 * The failures counted so far; the run fails when it is not zero.
 */
static int test_failures;

static void test_fail(const char *label, const char *found, const char *expected);
static void test_check_text(const char *label, const struct number *number, const char *expected);
static void test_check_form(const char *label, const struct number *number);
static void test_check_int(const char *label, int found, int expected);
static struct number test_value(const char *text);
static void test_check_operation(const char *label, test_operation operation, const char *left, const char *right, const char *expected);
static void test_check_status(const char *label, test_operation operation, const char *left, const char *right, enum number_status expected);
static void test_check_bad_text(const char *text);
static void test_check_read(const char *text, const char *expected);
static void test_check_read_status(const char *text, enum number_status expected);
static void test_check_shown(const char *text, int digits, const char *expected);
static void test_check_order(const char *left, const char *right, int expected);
static void test_table(void);
static void test_long_text(void);
static void test_same_struct(void);
static void test_integers(void);
static void test_vector_value(struct number *number, const char *text);
static void test_vector_line(const char *operation, int precision, const char *left_text, const char *right_text, const char *expected, int exact);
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

	/* The vectors are the one argument. */
	if (argc != 2) {
		printf("usage: calculator-number-host-test VECTORS\n");
		return 2;
	}

	/* Runs the cases worked out by hand. */
	test_table();
	test_long_text();
	test_same_struct();
	test_integers();

	/* Compares with the answers of Python's decimal module. */
	vectors = test_vectors(argv[1]);
	printf("vectors checked: %ld\n", vectors);
	if (vectors < TEST_VECTORS_MIN)
		test_fail("vectors", "too few", "30000 or more");

	/* Reports the failures. */
	if (test_failures != 0) {
		printf("calculator-number-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every case agreed. */
	printf("calculator-number-host-test: PASS\n");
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

/* Checks the invariants of a value's fields and that its text reads back to them. */
static void
test_check_form(
	const char *label,
	const struct number *number)
{
	struct number again;
	char text[NUMBER_TEXT_ROOM];
	enum number_status status;
	size_t length;
	int order;
	int i;

	/* A value that is not zero has no zero at either end. */
	if (number->count != 0) {
		if (number->digit[0] == 0)
			test_fail(label, "a leading zero", "none");
		if (number->digit[number->count - 1] == 0)
			test_fail(label, "a trailing zero", "none");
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

	/* Only a value of at most 34 digits reads back to the same fields. */
	if (number->count > NUMBER_DIGITS)
		return;

	/* Reads the written text back. */
	length = number_to_text(number, text, sizeof(text));
	status = number_from_text(&again, text, length);
	if (status != NUMBER_OK) {
		test_fail(label, "text not read back", text);
		return;
	}

	/* Every field must come back. */
	order = memcmp(again.digit, number->digit, sizeof(again.digit));
	if (order != 0 ||
	    again.count != number->count ||
	    again.exponent != number->exponent ||
	    again.negative != number->negative ||
	    again.exact != number->exact)
		test_fail(label, "a changed value after the round trip", text);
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

/* Runs one operation on two texts and compares the answer's text. */
static void
test_check_operation(
	const char *label,
	test_operation operation,
	const char *left,
	const char *right,
	const char *expected)
{
	struct number first;
	struct number second;
	struct number result;
	enum number_status status;

	/* Reads the operands. */
	first = test_value(left);
	second = test_value(right);
	number_from_integer(&result, 7);

	/* Runs the operation and compares. */
	status = operation(&result, &first, &second);
	if (status != NUMBER_OK) {
		test_fail(label, "a failed status", expected);
		return;
	}

	test_check_text(label, &result, expected);
	test_check_form(label, &result);
}

/* Runs one operation that must fail and leave the result as it was. */
static void
test_check_status(
	const char *label,
	test_operation operation,
	const char *left,
	const char *right,
	enum number_status expected)
{
	struct number first;
	struct number second;
	struct number result;
	enum number_status status;

	/* Reads the operands and marks the result. */
	first = test_value(left);
	second = test_value(right);
	number_from_integer(&result, 7);

	/* Runs the operation. */
	status = operation(&result, &first, &second);
	test_check_int(label, (int)status, (int)expected);

	/* The mark must still be there. */
	test_check_text(label, &result, "7e0");
}

/* Reads a text that must not be a number. */
static void
test_check_bad_text(
	const char *text)
{
	struct number number;
	enum number_status status;

	/* Marks the value, then reads. */
	number_from_integer(&number, 7);
	status = number_from_text(&number, text, strlen(text));
	test_check_int(text, (int)status, (int)NUMBER_BAD_TEXT);

	/* The mark must still be there. */
	test_check_text(text, &number, "7e0");
}

/* Reads a text and compares what it came to. */
static void
test_check_read(
	const char *text,
	const char *expected)
{
	struct number number;

	/* Reads and compares. */
	number = test_value(text);
	test_check_text(text, &number, expected);
	test_check_form(text, &number);
}

/* Reads a text that must report a status and leave the value as it was. */
static void
test_check_read_status(
	const char *text,
	enum number_status expected)
{
	struct number number;
	enum number_status status;

	/* Marks the value, then reads. */
	number_from_integer(&number, 7);
	status = number_from_text(&number, text, strlen(text));
	test_check_int(text, (int)status, (int)expected);
	test_check_text(text, &number, "7e0");
}

/* Rounds a value to the digits shown and compares. */
static void
test_check_shown(
	const char *text,
	int digits,
	const char *expected)
{
	struct number number;
	struct number shown;

	/* Rounds into a second value. */
	number = test_value(text);
	number_round_shown(&shown, &number, digits);
	test_check_text(text, &shown, expected);
	test_check_form(text, &shown);

	/* Rounding in place gives the same. */
	number_round_shown(&number, &number, digits);
	test_check_text(text, &number, expected);
}

/* Compares two values and their sign of order. */
static void
test_check_order(
	const char *left,
	const char *right,
	int expected)
{
	struct number first;
	struct number second;
	int order;

	/* Reads and compares. */
	first = test_value(left);
	second = test_value(right);
	order = number_compare(&first, &second);
	if (order < 0)
		order = -1;
	if (order > 0)
		order = 1;
	test_check_int(left, order, expected);

	/* The other way round gives the other answer. */
	order = number_compare(&second, &first);
	if (order < 0)
		order = -1;
	if (order > 0)
		order = 1;
	test_check_int(right, order, -expected);
}

/* Runs the table of cases worked out by hand. */
static void
test_table(void)
{
	/* Sums, differences and products with known answers. */
	test_check_operation("point one and two", number_add, "0.1", "0.2", "3e-1");
	test_check_operation("tiny times huge", number_multiply, "1e-30", "1e30", "1e0");
	test_check_status("too large product", number_multiply, "9e9999", "2", NUMBER_TOO_LARGE);
	test_check_status("too large sum", number_add, "9.999999999999999999999999999999999e9999", "1e9966", NUMBER_TOO_LARGE);
	test_check_operation("too small product", number_multiply, "1e-9999", "0.1", "~0");
	test_check_operation("a tiny part lost", number_add, "1", "1e-40", "~1e0");
	test_check_operation("thirty-four nines", number_subtract, "1", "0.9999999999999999999999999999999999", "1e-34");
	test_check_operation("noise is zero", number_subtract, "~1.000000000000000000000000000000001", "1", "~0");
	test_check_operation("exact small difference", number_subtract, "1.000000000000000000000000000000001", "1", "1e-33");
	test_check_operation("five less five", number_subtract, "5", "5", "0");
	test_check_operation("zero and a value", number_add, "0", "-2.5", "-2.5e0");
	test_check_operation("a value and zero", number_subtract, "2.5", "0", "2.5e0");
	test_check_operation("zero less a value", number_subtract, "0", "2.5", "-2.5e0");
	test_check_operation("zero times a value", number_multiply, "0", "-3", "0");
	test_check_operation("signs of a product", number_multiply, "-3", "4", "-1.2e1");
	test_check_operation("opposite signs", number_add, "3", "-4", "-1e0");
	test_check_operation("a far smaller subtrahend", number_subtract, "1", "1e-60", "~1e0");

	/* Halves go to the even digit. */
	test_check_read("10000000000000000000000000000000005", "~1e34");
	test_check_read("10000000000000000000000000000000015", "~1.000000000000000000000000000000002e34");

	/* Texts that are not numbers. */
	test_check_bad_text("");
	test_check_bad_text("-");
	test_check_bad_text(".");
	test_check_bad_text("1.2.3");
	test_check_bad_text("1e");
	test_check_bad_text(" 1");
	test_check_bad_text("1x");
	test_check_bad_text("~");
	test_check_bad_text("1e+");
	test_check_bad_text("--1");

	/* Texts that are numbers. */
	test_check_read(".5", "5e-1");
	test_check_read("5.", "5e0");
	test_check_read("-0", "0");
	test_check_read("007", "7e0");
	test_check_read("1E+3", "1e3");
	test_check_read("~2.5e-3", "~2.5e-3");
	test_check_read("0.00120", "1.2e-3");
	test_check_read_status("1e99999999999999", NUMBER_TOO_LARGE);
	test_check_read("1e-99999999999999", "~0");
	test_check_read("0e99999999999999", "0");
	test_check_read_status("9.9999999999999999999999999999999999e9999", NUMBER_TOO_LARGE);
	test_check_read("9.999999999999999999999999999999999e9999", "9.999999999999999999999999999999999e9999");
	test_check_read("1e-9999", "1e-9999");
	test_check_read("1e-10000", "~0");

	/* Rounding to the digits shown. */
	test_check_shown("2.5", 1, "~3e0");
	test_check_shown("-2.5", 1, "~-3e0");
	test_check_shown("0.9999999999999995", 15, "~1e0");
	test_check_shown("0.3333333333333333333333333333333333", 15, "~3.33333333333333e-1");
	test_check_shown("1.25", 3, "1.25e0");
	test_check_shown("0", 15, "0");

	/* Order by sign, place and digits. */
	test_check_order("-1", "1", -1);
	test_check_order("-1", "0", -1);
	test_check_order("0", "1", -1);
	test_check_order("9e1", "1e2", -1);
	test_check_order("-9e1", "-1e2", 1);
	test_check_order("1.2", "1.21", -1);
	test_check_order("-1.2", "-1.21", 1);
	test_check_order("5", "5", 0);
	test_check_order("0", "0", 0);
}

/* Reads a text of 500 digits and a text cut short by its length. */
static void
test_long_text(void)
{
	char text[512];
	struct number number;
	enum number_status status;
	int i;

	/* Writes 1234567890 fifty times. */
	for (i = 0; i < 500; i++)
		text[i] = (char)('0' + (i + 1) % 10);
	text[500] = '\0';

	/* The thirty-fifth digit is a five with more after it, so the last kept one goes up. */
	test_check_read(text, "~1.234567890123456789012345678901235e499");

	/* Only the given length is read. */
	number_from_integer(&number, 7);
	status = number_from_text(&number, "12x", 2);
	test_check_int("length", (int)status, (int)NUMBER_OK);
	test_check_text("length", &number, "1.2e1");
}

/* Runs operations whose result is one of the operands. */
static void
test_same_struct(void)
{
	struct number first;
	struct number second;
	enum number_status status;

	/* The sum of a value with itself, in that value. */
	first = test_value("1.5");
	status = number_add(&first, &first, &first);
	test_check_int("same add", (int)status, (int)NUMBER_OK);
	test_check_text("same add", &first, "3e0");

	/* The product of a value with itself. */
	status = number_multiply(&first, &first, &first);
	test_check_int("same multiply", (int)status, (int)NUMBER_OK);
	test_check_text("same multiply", &first, "9e0");

	/* A value less itself. */
	status = number_subtract(&first, &first, &first);
	test_check_int("same subtract", (int)status, (int)NUMBER_OK);
	test_check_text("same subtract", &first, "0");

	/* The result in the right operand. */
	first = test_value("10");
	second = test_value("3");
	status = number_subtract(&second, &first, &second);
	test_check_int("right operand", (int)status, (int)NUMBER_OK);
	test_check_text("right operand", &second, "7e0");

	/* The step functions too. */
	first = test_value("1.5");
	number_add_at(&first, &first, &first, 45);
	test_check_text("same add at", &first, "3e0");
	number_multiply_at(&first, &first, &first, 45);
	test_check_text("same multiply at", &first, "9e0");
	number_subtract_at(&first, &first, &first, 45);
	test_check_text("same subtract at", &first, "0");

	/* Negating turns the sign round and leaves zero alone. */
	first = test_value("2");
	number_negate(&first);
	test_check_text("negate", &first, "-2e0");
	number_negate(&first);
	test_check_text("negate back", &first, "2e0");
	number_zero(&first);
	number_negate(&first);
	test_check_text("negate zero", &first, "0");
	test_check_form("negate zero", &first);
}

/* Makes values of integers. */
static void
test_integers(void)
{
	struct number number;

	/* Zero and a negative integer. */
	number_from_integer(&number, 0);
	test_check_text("integer zero", &number, "0");
	test_check_form("integer zero", &number);
	number_from_integer(&number, -7);
	test_check_text("integer negative", &number, "-7e0");
	test_check_form("integer negative", &number);
	number_from_integer(&number, 1000);
	test_check_text("integer thousand", &number, "1e3");

	/* The smallest long, whose magnitude no long holds. */
	number_from_integer(&number, LONG_MIN);
#if LONG_MAX > 2147483647L
	test_check_text("integer smallest", &number, "-9.223372036854775808e18");
#else
	test_check_text("integer smallest", &number, "-2.147483648e9");
#endif
	test_check_form("integer smallest", &number);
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

	length = 0;
	while (*text != 'e') {
		if (*text != '.') {
			digits[length] = (unsigned char)(*text - '0');
			length++;
		}

		text++;
	}

	/* The exponent follows. */
	text++;
	number_make(number, digits, length, atoi(text), NUMBER_WORK_DIGITS, negative, 1);
}

/* Compares the operation of one vector line with its answer. */
static void
test_vector_line(
	const char *operation,
	int precision,
	const char *left_text,
	const char *right_text,
	const char *expected,
	int exact)
{
	struct number left;
	struct number right;
	struct number result;
	char text[NUMBER_TEXT_ROOM];
	char label[TEST_WORD_ROOM * 2 + 16];
	const char *found;
	test_operation answer;
	enum number_status status;
	int not_add;
	int not_subtract;
	int order;

	/* Reads the operands and names the case. */
	test_vector_value(&left, left_text);
	test_vector_value(&right, right_text);
	sprintf(label, "%s %d %s %s", operation, precision, left_text, right_text);

	/* Picks the step function and the answering one. */
	not_add = strcmp(operation, "add");
	not_subtract = strcmp(operation, "sub");
	number_zero(&result);
	if (not_add == 0) {
		number_add_at(&result, &left, &right, precision);
		answer = number_add;
	} else if (not_subtract == 0) {
		number_subtract_at(&result, &left, &right, precision);
		answer = number_subtract;
	} else {
		number_multiply_at(&result, &left, &right, precision);
		answer = number_multiply;
	}

	/* Compares the digits without the mark, then the mark. */
	number_to_text(&result, text, sizeof(text));
	found = text;
	if (*found == '~')
		found++;
	order = strcmp(found, expected);
	if (order != 0)
		test_fail(label, found, expected);
	test_check_int(label, result.exact, exact);
	test_check_form(label, &result);

	/* A 34-digit line also gives the same answer from the full operation, whose operands are exact. */
	if (precision != NUMBER_DIGITS)
		return;

	status = answer(&result, &left, &right);
	test_check_int(label, (int)status, (int)NUMBER_OK);
	number_to_text(&result, text, sizeof(text));
	found = text;
	if (*found == '~')
		found++;
	order = strcmp(found, expected);
	if (order != 0)
		test_fail(label, found, expected);
	test_check_int(label, result.exact, exact);
	test_check_form(label, &result);
}

/* Runs every line of the vectors and counts them. */
static long
test_vectors(
	const char *path)
{
	FILE *file;
	char line[TEST_LINE_ROOM];
	char operation[8];
	char left[TEST_WORD_ROOM];
	char right[TEST_WORD_ROOM];
	char expected[TEST_WORD_ROOM];
	char *read;
	long count;
	int precision;
	int exact;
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

		fields = sscanf(line, "%7s %d %127s %127s %127s %d", operation, &precision, left, right, expected, &exact);
		if (fields != 6) {
			test_fail("vectors", line, "six fields");
			break;
		}

		test_vector_line(operation, precision, left, right, expected, exact);
		count++;
	}

	fclose(file);

	/* Gives how many were checked. */
	return count;
}
