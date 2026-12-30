/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decimal numbers of the calculator: reading and writing them, comparing
 * them, adding, subtracting and multiplying them, and rounding them.
 *
 * The digits are decimal, one to a byte, so that a value a person typed stays
 * exactly that value and the same calculation gives the same answer on every
 * machine.  Every value is made by number_pack, which alone keeps the
 * invariants of struct number.  Nothing here allocates.
 */

#include "number.h"

#include <assert.h>
#include <string.h>

/* The places below its larger operand at which an inexact sum is only noise. */
#define NUMBER_NOISE_PLACES	31

/* The farthest below the larger operand the smaller one's digits are still laid out. */
#define NUMBER_ALIGN_MAX	(NUMBER_WORK_DIGITS + 2)

/* The digits of a text that are kept: those a function works with and two more. */
#define NUMBER_TEXT_KEPT	(NUMBER_WORK_DIGITS + 2)

/* The longest text number_from_text reads, so that its place counting stays in an int. */
#define NUMBER_TEXT_LENGTH_MAX	100000

/* The value past which the digits of a written exponent stop being added up. */
#define NUMBER_EXPONENT_CAP	1000000

/*
 * The digits and place read out of a text before they are rounded into a
 * value.  It lives only while number_from_text runs.
 */
struct number_scan {
	unsigned char digit[NUMBER_TEXT_KEPT + 1];	/* The kept digits, and one that stands for the rest. */
	int length;
	int place;		/* The power of ten of digit[0]. */
};

static void number_pack(struct number *number, const unsigned char *digits, int length, int exponent, int precision, int negative, int exact, int half_even);
static void number_sum(struct number *result, const struct number *left, const struct number *right, int right_negative, int precision);
static enum number_status number_sum_answer(struct number *result, const struct number *left, const struct number *right, int right_negative);
static int number_scan_digits(struct number_scan *scan, const char *text, size_t length, size_t *position);
static int number_scan_exponent(int *exponent, const char *text, size_t length, size_t *position);
static size_t number_put_exponent(char *text, int exponent);

/*
 * Sets the exact value 0.
 */
void
number_zero(
	struct number *number)
{
	/* Clears the digits, the count, the exponent and the sign. */
	memset(number, 0, sizeof(*number));

	/* Zero set this way lost nothing. */
	number->exact = 1;
}

/*
 * Sets the exact value of an integer.
 */
void
number_from_integer(
	struct number *number,
	long integer)
{
	unsigned char digits[NUMBER_DIGITS];
	unsigned long magnitude;
	int negative;
	int length;

	/* Takes the magnitude in an unsigned type, which holds that of the smallest long. */
	negative = 0;
	magnitude = (unsigned long)integer;
	if (integer < 0) {
		negative = 1;
		magnitude = 0UL - magnitude;
	}

	/* Takes the digits off from the last, filling the run from its end. */
	length = 0;
	while (magnitude != 0) {
		length++;
		digits[NUMBER_DIGITS - length] = (unsigned char)(magnitude % 10);
		magnitude /= 10;
	}

	/* Makes the value; the first digit stands for ten to the length less one. */
	number_make(number, digits + NUMBER_DIGITS - length, length, length - 1, NUMBER_DIGITS, negative, 1);
}

/*
 * Reads a number from all of a text.
 *
 * The number is rounded to 34 digits.  A leading "~" marks it as not exact.
 */
enum number_status
number_from_text(
	struct number *number,
	const char *text,
	size_t length)
{
	struct number_scan scan;
	struct number parsed;
	enum number_status status;
	size_t position;
	int negative;
	int exact;
	int exponent;
	int seen;

	/* Refuses a text long enough to overflow the place counting. */
	if (length > NUMBER_TEXT_LENGTH_MAX)
		return NUMBER_BAD_TEXT;

	/* Takes the mark of a value that is not exact. */
	position = 0;
	exact = 1;
	if (position < length && text[position] == '~') {
		exact = 0;
		position++;
	}

	/* Takes the sign. */
	negative = 0;
	if (position < length && text[position] == '-') {
		negative = 1;
		position++;
	}

	/* Takes the digits, of which there must be at least one. */
	seen = number_scan_digits(&scan, text, length, &position);
	if (seen == 0)
		return NUMBER_BAD_TEXT;

	/* Takes the exponent, when the text has one. */
	exponent = 0;
	if (position < length && (text[position] == 'e' || text[position] == 'E')) {
		position++;
		seen = number_scan_exponent(&exponent, text, length, &position);
		if (seen == 0)
			return NUMBER_BAD_TEXT;
	}

	/* Refuses anything left over. */
	if (position != length)
		return NUMBER_BAD_TEXT;

	/* Rounds the digits read into a value. */
	number_make(&parsed, scan.digit, scan.length, scan.place + exponent, NUMBER_DIGITS, negative, exact);

	/* Puts it in range. */
	status = number_finish(number, &parsed);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the number holds the value of the text. */
	return NUMBER_OK;
}

/*
 * Writes a number as the text number_from_text reads back.
 */
size_t
number_to_text(
	const struct number *number,
	char *text,
	size_t size)
{
	size_t used;
	size_t written;
	int i;

	/* The room must hold the longest text. */
	assert(size >= NUMBER_TEXT_ROOM);

	/* Marks a value that is not exact. */
	used = 0;
	if (number->exact == 0) {
		text[used] = '~';
		used++;
	}

	/* Zero is a single digit, with no sign and no exponent. */
	if (number->count == 0) {
		text[used] = '0';
		used++;
		text[used] = '\0';

		/* Succeeded: reports the length of the zero. */
		return used;
	}

	/* Writes the sign. */
	if (number->negative != 0) {
		text[used] = '-';
		used++;
	}

	/* Writes the first digit. */
	text[used] = (char)('0' + number->digit[0]);
	used++;

	/* Writes the other digits after a point. */
	if (number->count > 1) {
		text[used] = '.';
		used++;
		for (i = 1; i < number->count; i++) {
			text[used] = (char)('0' + number->digit[i]);
			used++;
		}
	}

	/* Writes the exponent. */
	text[used] = 'e';
	used++;
	written = number_put_exponent(text + used, number->exponent);
	used += written;
	text[used] = '\0';

	/* Succeeded: reports the length of the text. */
	return used;
}

/*
 * Compares the values of two numbers.
 */
int
number_compare(
	const struct number *left,
	const struct number *right)
{
	int order;

	/* A negative value is below any that is not negative. */
	if (left->negative != right->negative) {
		if (left->negative != 0)
			return -1;

		/* Succeeded: only the right one is negative. */
		return 1;
	}

	/* Values of one sign are ordered by magnitude, the other way round when negative. */
	order = number_compare_magnitude(left, right);
	if (left->negative != 0)
		return -order;

	/* Succeeded: the magnitudes order the values. */
	return order;
}

/*
 * Compares the magnitudes of two numbers.
 */
int
number_compare_magnitude(
	const struct number *left,
	const struct number *right)
{
	int i;

	/* Two zeros are equal. */
	if (left->count == 0 && right->count == 0)
		return 0;

	/* Zero is below every other magnitude. */
	if (left->count == 0)
		return -1;

	/* Every other magnitude is above zero. */
	if (right->count == 0)
		return 1;

	/* The higher first digit is the larger magnitude. */
	if (left->exponent < right->exponent)
		return -1;

	/* A lower first digit is the smaller magnitude. */
	if (left->exponent > right->exponent)
		return 1;

	/* Compares the digits from the first; those past a count are zero. */
	for (i = 0; i < NUMBER_WORK_DIGITS; i++) {
		if (left->digit[i] < right->digit[i])
			return -1;

		/* The first digit that differs decides. */
		if (left->digit[i] > right->digit[i])
			return 1;
	}

	/* Succeeded: the magnitudes are equal. */
	return 0;
}

/*
 * Turns the sign of a number round.
 */
void
number_negate(
	struct number *number)
{
	/* Zero has no sign. */
	if (number->count == 0)
		return;

	/* Turns the sign of any other value. */
	if (number->negative != 0)
		number->negative = 0;
	else
		number->negative = 1;
}

/*
 * Adds two numbers, correctly rounded to 34 digits.
 */
enum number_status
number_add(
	struct number *result,
	const struct number *left,
	const struct number *right)
{
	enum number_status status;

	/* Adds the right operand with its own sign. */
	status = number_sum_answer(result, left, right, right->negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the sum. */
	return NUMBER_OK;
}

/*
 * Subtracts one number from another, correctly rounded to 34 digits.
 */
enum number_status
number_subtract(
	struct number *result,
	const struct number *left,
	const struct number *right)
{
	enum number_status status;
	int negative;

	/* Turns the sign of the right operand round. */
	negative = 1;
	if (right->negative != 0)
		negative = 0;

	/* Adds it. */
	status = number_sum_answer(result, left, right, negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the difference. */
	return NUMBER_OK;
}

/*
 * Multiplies two numbers, correctly rounded to 34 digits.
 */
enum number_status
number_multiply(
	struct number *result,
	const struct number *left,
	const struct number *right)
{
	struct number product;
	enum number_status status;

	/* Rounds the exact product once, straight to the answer's digits. */
	number_multiply_at(&product, left, right, NUMBER_DIGITS);

	/* Puts it in range. */
	status = number_finish(result, &product);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the product. */
	return NUMBER_OK;
}

/*
 * Adds two numbers, correctly rounded to a number of digits.
 */
void
number_add_at(
	struct number *result,
	const struct number *left,
	const struct number *right,
	int precision)
{
	/* Adds the right operand with its own sign. */
	number_sum(result, left, right, right->negative, precision);
}

/*
 * Subtracts one number from another, correctly rounded to a number of digits.
 */
void
number_subtract_at(
	struct number *result,
	const struct number *left,
	const struct number *right,
	int precision)
{
	int negative;

	/* Turns the sign of the right operand round. */
	negative = 1;
	if (right->negative != 0)
		negative = 0;

	/* Adds it. */
	number_sum(result, left, right, negative, precision);
}

/*
 * Multiplies two numbers, correctly rounded to a number of digits.
 */
void
number_multiply_at(
	struct number *result,
	const struct number *left,
	const struct number *right,
	int precision)
{
	struct number answer;
	unsigned int column[2 * NUMBER_WORK_DIGITS];
	unsigned char digits[2 * NUMBER_WORK_DIGITS];
	unsigned int total;
	unsigned int carry;
	int exact;
	int negative;
	int i;
	int j;

	/* The product is exact when both operands are and no digit is dropped. */
	exact = 0;
	if (left->exact != 0 && right->exact != 0)
		exact = 1;

	/* Anything times zero is zero. */
	if (left->count == 0 || right->count == 0) {
		number_zero(&answer);
		answer.exact = exact;
		*result = answer;
		return;
	}

	/* Adds every product of two digits into the column of its place. */
	memset(column, 0, sizeof(column));
	for (i = 0; i < left->count; i++) {
		for (j = 0; j < right->count; j++)
			column[i + j + 1] += (unsigned int)left->digit[i] * right->digit[j];
	}

	/* Carries the columns from the last into decimal digits. */
	carry = 0;
	for (i = 2 * NUMBER_WORK_DIGITS - 1; i >= 0; i--) {
		total = column[i] + carry;
		digits[i] = (unsigned char)(total % 10);
		carry = total / 10;
	}

	/* Signs that differ make a negative product. */
	negative = 0;
	if (left->negative != right->negative)
		negative = 1;

	/* Rounds the digits; the first stands one place above the product of the first digits. */
	number_make(&answer, digits, 2 * NUMBER_WORK_DIGITS, left->exponent + right->exponent + 1, precision, negative, exact);
	*result = answer;
}

/*
 * Makes a value of a run of digits, rounded half to even.
 */
void
number_make(
	struct number *number,
	const unsigned char *digits,
	int length,
	int exponent,
	int precision,
	int negative,
	int exact)
{
	assert(length >= 0);
	assert(length <= NUMBER_MAKE_MAX);

	/* Rounds the run as every computed value is rounded. */
	number_pack(number, digits, length, exponent, precision, negative, exact, 1);
}

/*
 * Gives a worked-out value as an answer of 34 digits within the range of
 * exponents.
 */
enum number_status
number_finish(
	struct number *result,
	const struct number *value)
{
	struct number answer;

	/* Rounds to the digits an answer keeps. */
	number_make(&answer, value->digit, value->count, value->exponent, NUMBER_DIGITS, value->negative, value->exact);

	/* Refuses a value past the largest exponent; the exponent of zero is 0. */
	if (answer.exponent > NUMBER_EXPONENT_MAX)
		return NUMBER_TOO_LARGE;

	/* A value below the smallest exponent is 0, which is not exact. */
	if (answer.exponent < -NUMBER_EXPONENT_MAX) {
		number_zero(&answer);
		answer.exact = 0;
	}

	/* Gives the answer. */
	*result = answer;

	/* Succeeded: the result holds the answer. */
	return NUMBER_OK;
}

/*
 * Rounds a value to the digits shown, a half going away from zero.
 */
void
number_round_shown(
	struct number *result,
	const struct number *value,
	int digits)
{
	struct number answer;

	assert(digits >= 1);
	assert(digits <= NUMBER_DIGITS);

	/* Rounds into a local value, since the result may be the value itself. */
	number_pack(&answer, value->digit, value->count, value->exponent, digits, value->negative, value->exact, 0);
	*result = answer;
}

/* Makes a value of a run of digits, rounded to a precision, and sets every field. */
static void
number_pack(
	struct number *number,
	const unsigned char *digits,
	int length,
	int exponent,
	int precision,
	int negative,
	int exact,
	int half_even)
{
	unsigned char kept[NUMBER_WORK_DIGITS];
	int count;
	int tail_first;
	int tail_more;
	int up;
	int i;

	assert(precision >= 1);
	assert(precision <= NUMBER_WORK_DIGITS);

	/* Passes over the leading zeros, each of which lowers the first digit's place. */
	while (length > 0 && digits[0] == 0) {
		digits++;
		length--;
		exponent--;
	}

	/* A run of zeros is the value 0, as exact as the run was. */
	if (length <= 0) {
		number_zero(number);
		number->exact = exact;
		return;
	}

	/* Keeps the digits the precision holds. */
	count = length;
	if (count > precision)
		count = precision;

	/* Copies them over a run of zeros, so that every digit past them is zero. */
	memset(kept, 0, sizeof(kept));
	memcpy(kept, digits, (size_t)count);

	/* Looks at the digits past the kept ones: the first, and whether any other is not zero. */
	tail_first = 0;
	if (length > count)
		tail_first = digits[count];

	/* Any digit after the first dropped one decides whether a half is only a half. */
	tail_more = 0;
	for (i = count + 1; i < length; i++) {
		if (digits[i] != 0)
			tail_more = 1;
	}

	/* A dropped digit that is not zero leaves the value not exact. */
	if (tail_first != 0 || tail_more != 0)
		exact = 0;

	/* Decides whether the tail rounds the kept digits up. */
	up = 0;
	if (tail_first > 5) {
		up = 1;
	} else if (tail_first == 5) {
		/* A half goes up when something follows it, when halves go up, or to make the last digit even. */
		if (tail_more != 0)
			up = 1;
		else if (half_even == 0)
			up = 1;
		else if (kept[count - 1] % 2 != 0)
			up = 1;
	}

	/* Adds one in the last place. */
	if (up != 0) {
		/* Carries the one back over the nines. */
		for (i = count - 1; i >= 0; i--) {
			if (kept[i] != 9)
				break;

			/* This nine turns to zero and the one carries on. */
			kept[i] = 0;
		}

		/* All nines become a one, one place higher. */
		if (i < 0) {
			kept[0] = 1;
			exponent++;
		} else {
			kept[i]++;
		}
	}

	/* Drops the trailing zeros; the first digit is not zero. */
	while (kept[count - 1] == 0)
		count--;

	/* Writes every field, leaving the digits past the count zero. */
	memset(number->digit, 0, sizeof(number->digit));
	memcpy(number->digit, kept, (size_t)count);
	number->count = count;
	number->exponent = exponent;
	number->negative = negative;
	number->exact = exact;
}

/* Adds two numbers, the right one taking the given sign, rounded to a precision. */
static void
number_sum(
	struct number *result,
	const struct number *left,
	const struct number *right,
	int right_negative,
	int precision)
{
	struct number answer;
	const struct number *large;
	const struct number *small;
	unsigned char sum[NUMBER_MAKE_MAX];
	unsigned char addend[NUMBER_MAKE_MAX];
	int large_negative;
	int small_negative;
	int exact;
	int order;
	int gap;
	int digit;
	int carry;
	int i;

	/* The sum is exact when both operands are and no digit is dropped. */
	exact = 0;
	if (left->exact != 0 && right->exact != 0)
		exact = 1;

	/* A zero leaves the other operand, rounded to the precision. */
	if (left->count == 0) {
		number_make(&answer, right->digit, right->count, right->exponent, precision, right_negative, exact);
		*result = answer;
		return;
	}

	/* The same when the right operand is the zero. */
	if (right->count == 0) {
		number_make(&answer, left->digit, left->count, left->exponent, precision, left->negative, exact);
		*result = answer;
		return;
	}

	/* Orders the operands by magnitude, each with its sign. */
	order = number_compare_magnitude(left, right);
	if (order >= 0) {
		large = left;
		large_negative = left->negative;
		small = right;
		small_negative = right_negative;
	} else {
		large = right;
		large_negative = right_negative;
		small = left;
		small_negative = left->negative;
	}

	/* Lays the larger one out after a place for the carry. */
	memset(sum, 0, sizeof(sum));
	memset(addend, 0, sizeof(addend));
	memcpy(sum + 1, large->digit, (size_t)large->count);

	/*
	 * Lays the smaller one out below it by the difference of their places.
	 * One that lies wholly past the digits of any precision only decides
	 * which way the sum rounds, so a single one stands for it.
	 */
	gap = large->exponent - small->exponent;
	if (gap <= NUMBER_ALIGN_MAX)
		memcpy(addend + 1 + gap, small->digit, (size_t)small->count);
	else
		addend[1 + NUMBER_ALIGN_MAX] = 1;

	/* Adds the magnitudes when the signs agree, else takes the smaller from the larger. */
	carry = 0;
	if (large_negative == small_negative) {
		for (i = NUMBER_MAKE_MAX - 1; i >= 0; i--) {
			digit = sum[i] + addend[i] + carry;
			sum[i] = (unsigned char)(digit % 10);
			carry = digit / 10;
		}
	} else {
		/* The larger magnitude leaves no borrow at the end. */
		for (i = NUMBER_MAKE_MAX - 1; i >= 0; i--) {
			digit = sum[i] - addend[i] - carry;
			carry = 0;
			if (digit < 0) {
				digit += 10;
				carry = 1;
			}

			/* Keeps the digit of this place. */
			sum[i] = (unsigned char)digit;
		}
	}

	/* Rounds the digits; the sum takes the sign of the larger operand. */
	number_make(&answer, sum, NUMBER_MAKE_MAX, large->exponent + 1, precision, large_negative, exact);
	*result = answer;
}

/* Adds two numbers, the right one taking the given sign, into a 34-digit answer. */
static enum number_status
number_sum_answer(
	struct number *result,
	const struct number *left,
	const struct number *right,
	int right_negative)
{
	struct number sum;
	struct number noise;
	enum number_status status;
	int order;

	/* Rounds the sum once, straight to the answer's digits. */
	number_sum(&sum, left, right, right_negative, NUMBER_DIGITS);

	/*
	 * A sum far below operands that are not both exact is only what their
	 * rounding left, and is taken for 0.
	 */
	if (sum.count != 0 &&
	    (left->exact == 0 ||
	     right->exact == 0)) {
		/* Takes the larger operand, lowered to the edge of the noise. */
		order = number_compare_magnitude(left, right);
		if (order >= 0)
			noise = *left;
		else
			noise = *right;

		/* Lowers it by the places below which a sum is noise. */
		noise.exponent -= NUMBER_NOISE_PLACES;

		/* Drops a sum below that edge. */
		order = number_compare_magnitude(&sum, &noise);
		if (order < 0) {
			number_zero(&sum);
			sum.exact = 0;
		}
	}

	/* Puts it in range. */
	status = number_finish(result, &sum);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the sum. */
	return NUMBER_OK;
}

/* Reads the digits and the point of a text, and reports whether there was a digit. */
static int
number_scan_digits(
	struct number_scan *scan,
	const char *text,
	size_t length,
	size_t *position)
{
	size_t i;
	int seen;
	int point;
	int rest;
	int digit;

	/* Starts with no digit, placed just below the units. */
	scan->length = 0;
	scan->place = -1;
	seen = 0;
	point = 0;
	rest = 0;

	/* Takes digits and at most one point. */
	for (i = *position; i < length; i++) {
		/* The one point divides the integer part from the fraction. */
		if (text[i] == '.' && point == 0) {
			point = 1;
			continue;
		}

		/* Anything else ends the digits. */
		if (text[i] < '0' || text[i] > '9')
			break;

		/* Takes the digit's value. */
		digit = text[i] - '0';
		seen = 1;

		/* A zero before the first significant digit only places it, and only after the point. */
		if (scan->length == 0 && digit == 0) {
			if (point != 0)
				scan->place--;

			/* A leading zero is not kept. */
			continue;
		}

		/* Each integer digit from the first significant one raises its place. */
		if (point == 0)
			scan->place++;

		/* Keeps the digit, or notes that one other than zero went past the kept ones. */
		if (scan->length < NUMBER_TEXT_KEPT) {
			scan->digit[scan->length] = (unsigned char)digit;
			scan->length++;
		} else if (digit != 0) {
			rest = 1;
		}
	}

	/* A one past the kept digits rounds as the dropped ones would. */
	if (rest != 0) {
		scan->digit[scan->length] = 1;
		scan->length++;
	}

	/* Gives where the digits ended. */
	*position = i;

	/* Succeeded: reports whether the text had a digit. */
	return seen;
}

/* Reads the sign and digits of an exponent, and reports whether there was a digit. */
static int
number_scan_exponent(
	int *exponent,
	const char *text,
	size_t length,
	size_t *position)
{
	size_t i;
	int negative;
	int value;
	int seen;

	/* Takes the sign. */
	i = *position;
	negative = 0;
	if (i < length && (text[i] == '+' || text[i] == '-')) {
		if (text[i] == '-')
			negative = 1;

		/* Passes the sign. */
		i++;
	}

	/* Adds up the digits until the exponent is far out of range, and reads the rest. */
	value = 0;
	seen = 0;
	while (i < length && text[i] >= '0' && text[i] <= '9') {
		seen = 1;
		if (value <= NUMBER_EXPONENT_CAP)
			value = value * 10 + (text[i] - '0');

		/* Passes the digit. */
		i++;
	}

	/* Gives the signed exponent and where it ended. */
	if (negative != 0)
		value = -value;

	/* Gives the value. */
	*exponent = value;
	*position = i;

	/* Succeeded: reports whether the exponent had a digit. */
	return seen;
}

/* Writes a signed exponent in decimal and reports how many characters it took. */
static size_t
number_put_exponent(
	char *text,
	int exponent)
{
	char reversed[16];
	size_t used;
	int places;

	/* Writes the sign. */
	used = 0;
	if (exponent < 0) {
		text[used] = '-';
		used++;
		exponent = -exponent;
	}

	/* Collects the digits from the last. */
	places = 0;
	do {
		reversed[places] = (char)('0' + exponent % 10);
		places++;
		exponent /= 10;
	} while (exponent != 0);

	/* Writes them from the first. */
	while (places > 0) {
		places--;
		text[used] = reversed[places];
		used++;
	}

	/* Succeeded: reports the characters written. */
	return used;
}
