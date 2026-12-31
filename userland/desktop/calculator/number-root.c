/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Division, square roots, whole powers and whole numbers of the calculator's
 * decimal numbers.
 *
 * Quotients and roots are worked out digit by digit, so that the remainder
 * says whether anything is left over and the single rounding at the end is
 * the correct one.  The working arrays hold one decimal digit to a byte, the
 * most significant first.  Nothing here allocates.
 */

#include "number-root.h"

#include <assert.h>
#include <string.h>

/* The room of a remainder and a divisor: a digit for the shift and those of a number. */
#define NUMBER_DIVIDE_ROOM	(NUMBER_WORK_DIGITS + 1)

/* The room of the quotient and of the root: the precision, two more digits and the mark of the rest. */
#define NUMBER_QUOTIENT_ROOM	(NUMBER_WORK_DIGITS + 3)

/* The room of the remainder and the trial divisor of a square root, right aligned. */
#define NUMBER_ROOT_ROOM	52

/* The exponent past which a step of a power is out of reach of any answer. */
#define NUMBER_POWER_REACH	200000

/* The digits at which a value that is not exact is looked at to be whole. */
#define NUMBER_WHOLE_DIGITS	31

static int digits_compare(const unsigned char *left, const unsigned char *right, int length);
static void digits_subtract(unsigned char *left, const unsigned char *right, int length);
static void digits_add_two(unsigned char *digits, int length);
static int number_digit_at(const struct number *value, int index);
static int number_reach(const struct number *value);
static int number_multiply_out(struct number *product, const struct number *base, long magnitude);

/*
 * Divides one number by another, correctly rounded to 34 digits.
 */
enum number_status
number_divide(
	struct number *result,
	const struct number *left,
	const struct number *right)
{
	struct number quotient;
	enum number_status status;

	/* Refuses a division by zero. */
	if (right->count == 0)
		return NUMBER_DIVIDE_BY_ZERO;

	/* Rounds the quotient once, straight to the answer's digits. */
	number_divide_at(&quotient, left, right, NUMBER_DIGITS);

	/* Puts it in range. */
	status = number_finish(result, &quotient);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the quotient. */
	return NUMBER_OK;
}

/*
 * Takes the square root of a number, correctly rounded to 34 digits.
 */
enum number_status
number_square_root(
	struct number *result,
	const struct number *value)
{
	struct number root;
	enum number_status status;

	/* A negative number has no real root; zero has no sign. */
	if (value->negative != 0)
		return NUMBER_NOT_REAL;

	/* Rounds the root once, straight to the answer's digits. */
	number_square_root_at(&root, value, NUMBER_DIGITS);

	/* Puts it in range. */
	status = number_finish(result, &root);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the root. */
	return NUMBER_OK;
}

/*
 * Divides one number by another, correctly rounded to a number of digits.
 *
 * The divisor is not zero.
 */
void
number_divide_at(
	struct number *result,
	const struct number *left,
	const struct number *right,
	int precision)
{
	struct number answer;
	unsigned char remainder[NUMBER_DIVIDE_ROOM];
	unsigned char divisor[NUMBER_DIVIDE_ROOM];
	unsigned char quotient[NUMBER_QUOTIENT_ROOM];
	int exact;
	int negative;
	int rest;
	int count;
	int order;
	int i;
	int k;

	assert(right->count != 0);
	assert(precision >= 1);
	assert(precision <= NUMBER_WORK_DIGITS);

	/* The quotient is exact when both operands are and nothing is left over. */
	exact = 0;
	if (left->exact != 0 && right->exact != 0)
		exact = 1;

	/* Zero divided is zero. */
	if (left->count == 0) {
		number_zero(&answer);
		answer.exact = exact;
		*result = answer;
		return;
	}

	/* Lays both out as integers after a digit for the shift; the digits past a count are zero. */
	memset(remainder, 0, sizeof(remainder));
	memset(divisor, 0, sizeof(divisor));
	memcpy(remainder + 1, left->digit, NUMBER_WORK_DIGITS);
	memcpy(divisor + 1, right->digit, NUMBER_WORK_DIGITS);

	/* Long division: each digit is how often the divisor goes into the remainder. */
	for (k = 0; k < precision + 2; k++) {
		/* Takes the divisor away as often as it goes. */
		count = 0;
		for (;;) {
			order = digits_compare(remainder, divisor, NUMBER_DIVIDE_ROOM);
			if (order < 0)
				break;

			/* Takes it away once more, which the digit counts. */
			digits_subtract(remainder, divisor, NUMBER_DIVIDE_ROOM);
			count++;
		}

		/* The count is this place's digit of the quotient. */
		quotient[k] = (unsigned char)count;

		/* Moves to the next place; the first digit is zero after the subtractions. */
		memmove(remainder, remainder + 1, NUMBER_DIVIDE_ROOM - 1);
		remainder[NUMBER_DIVIDE_ROOM - 1] = 0;
	}

	/* A remainder that is not zero is marked after the digits, for the rounding. */
	rest = 0;
	for (i = 0; i < NUMBER_DIVIDE_ROOM; i++) {
		if (remainder[i] != 0)
			rest = 1;
	}

	/* The mark after the digits tells the rounding that something was left. */
	quotient[precision + 2] = (unsigned char)rest;

	/* Signs that differ make a negative quotient. */
	negative = 0;
	if (left->negative != right->negative)
		negative = 1;

	/* Rounds the digits; the first stands at the difference of the exponents. */
	number_make(&answer, quotient, precision + 3, left->exponent - right->exponent, precision, negative, exact);
	*result = answer;
}

/*
 * Takes the square root of a number, correctly rounded to a number of digits.
 *
 * The number is not negative.
 */
void
number_square_root_at(
	struct number *result,
	const struct number *value,
	int precision)
{
	struct number answer;
	unsigned char remainder[NUMBER_ROOT_ROOM];
	unsigned char trial[NUMBER_ROOT_ROOM];
	unsigned char root[NUMBER_QUOTIENT_ROOM];
	int lead;
	int exponent;
	int position;
	int digit;
	int rest;
	int order;
	int i;
	int k;

	assert(value->negative == 0);
	assert(precision >= 1);
	assert(precision <= NUMBER_WORK_DIGITS);

	/* The root of zero is zero. */
	if (value->count == 0) {
		answer = *value;
		*result = answer;
		return;
	}

	/*
	 * The digits are taken in pairs from a place with an even power of ten:
	 * an even exponent leads with a zero, so that half the power is the
	 * root's exponent.
	 */
	lead = 0;
	if (value->exponent % 2 == 0)
		lead = 1;

	/* Halves the even power of ten, which is the place of the root's first digit. */
	exponent = (value->exponent - 1 + lead) / 2;

	/* The trial divisor is twenty times the root found plus an odd number. */
	memset(remainder, 0, sizeof(remainder));
	memset(trial, 0, sizeof(trial));
	trial[NUMBER_ROOT_ROOM - 1] = 1;

	/* Takes one digit of the root from each pair of digits. */
	position = 0;
	for (k = 0; k < precision + 2; k++) {
		/* Brings down the next pair at the right end of the remainder. */
		memmove(remainder, remainder + 2, NUMBER_ROOT_ROOM - 2);
		remainder[NUMBER_ROOT_ROOM - 2] = (unsigned char)number_digit_at(value, position - lead);
		remainder[NUMBER_ROOT_ROOM - 1] = (unsigned char)number_digit_at(value, position + 1 - lead);
		position += 2;

		/* Takes successive odd numbers away: as many as go is the digit. */
		digit = 0;
		for (;;) {
			order = digits_compare(remainder, trial, NUMBER_ROOT_ROOM);
			if (order < 0)
				break;

			/* Takes this odd number away and moves to the next one. */
			digits_subtract(remainder, trial, NUMBER_ROOT_ROOM);
			digits_add_two(trial, NUMBER_ROOT_ROOM);
			digit++;
		}

		/* The count is this place's digit of the root. */
		root[k] = (unsigned char)digit;

		/* Makes the trial for the next digit; its last digit is odd, so taking one away borrows nothing. */
		trial[NUMBER_ROOT_ROOM - 1]--;
		memmove(trial, trial + 1, NUMBER_ROOT_ROOM - 1);
		trial[NUMBER_ROOT_ROOM - 1] = 1;
	}

	/* A remainder, or digits of the value not yet taken, are marked after the digits. */
	rest = 0;
	for (i = 0; i < NUMBER_ROOT_ROOM; i++) {
		if (remainder[i] != 0)
			rest = 1;
	}

	/* The last digit of a value is not zero, so any digit past the ones taken is left over. */
	if (value->count > position - lead)
		rest = 1;

	/* The mark after the digits tells the rounding that something was left. */
	root[precision + 2] = (unsigned char)rest;

	/* Rounds the digits of the root. */
	number_make(&answer, root, precision + 3, exponent, precision, 0, value->exact);
	*result = answer;
}

/*
 * Raises a number to a whole power, rounded to 34 digits.
 */
enum number_status
number_power_whole(
	struct number *result,
	const struct number *base,
	long exponent)
{
	struct number one;
	struct number product;
	struct number power;
	enum number_status status;
	long magnitude;
	int reach;

	assert(exponent >= -NUMBER_POWER_WHOLE_MAX);
	assert(exponent <= NUMBER_POWER_WHOLE_MAX);

	/* The power 0 is 1 for any base but 0. */
	if (exponent == 0) {
		if (base->count == 0)
			return NUMBER_NOT_DEFINED;

		/* Makes the answer 1, as exact as the base was. */
		number_from_integer(&one, 1L);
		one.exact = base->exact;
		*result = one;

		/* Succeeded: any other base to the power 0 is 1. */
		return NUMBER_OK;
	}

	/* 0 to a positive power is 0, to a negative one a division by 0. */
	if (base->count == 0) {
		if (exponent < 0)
			return NUMBER_DIVIDE_BY_ZERO;

		/* Gives the zero base back. */
		power = *base;
		*result = power;

		/* Succeeded: 0 to a positive power. */
		return NUMBER_OK;
	}

	/* Multiplies the base out as often as the magnitude of the exponent. */
	magnitude = exponent;
	if (magnitude < 0)
		magnitude = -magnitude;

	/* Multiplies the base out, noting when the product leaves the reach of any answer. */
	reach = number_multiply_out(&product, base, magnitude);

	/* A product out of reach is too large or too small; a negative power swaps the two. */
	if (reach != 0) {
		if (exponent < 0)
			reach = -reach;

		/* A product above the reach is too large. */
		if (reach > 0)
			return NUMBER_TOO_LARGE;

		/* A product below it is taken for 0, which is not exact. */
		number_zero(&power);
		power.exact = 0;
		*result = power;

		/* Succeeded: the power is below the smallest number. */
		return NUMBER_OK;
	}

	/* A negative power is 1 over the positive one. */
	if (exponent < 0) {
		number_from_integer(&one, 1L);
		number_divide_at(&power, &one, &product, NUMBER_WORK_DIGITS);
	} else {
		power = product;
	}

	/* Rounds to the answer's digits and puts it in range. */
	status = number_finish(result, &power);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the power. */
	return NUMBER_OK;
}

/*
 * Gives the whole number nearest to a value, a half going away from zero.
 */
void
number_nearest_whole(
	struct number *whole,
	const struct number *value)
{
	struct number answer;
	unsigned char digits[NUMBER_WORK_DIGITS + 1];
	int places;
	int i;

	/* The digits at or above the units. */
	places = value->exponent + 1;

	/* 0, and a value below a tenth, are nearest to 0. */
	if (value->count == 0 || places < 0) {
		number_zero(whole);
		return;
	}

	/* A value with no digit below the units is its own answer. */
	if (places >= value->count) {
		answer = *value;
		answer.exact = 1;
		*whole = answer;
		return;
	}

	/* Keeps the digits down to the units, after a place for the carry. */
	digits[0] = 0;
	memcpy(digits + 1, value->digit, (size_t)places);

	/* The first digit dropped is half or more: adds one to the units, carrying over the nines. */
	if (value->digit[places] >= 5) {
		for (i = places; digits[i] == 9; i--)
			digits[i] = 0;

		/* The first digit that is not a nine takes the one. */
		digits[i]++;
	}

	/* The carry's place stands one above the first digit; nothing is rounded here. */
	number_make(&answer, digits, places + 1, value->exponent + 1, NUMBER_WORK_DIGITS, value->negative, 1);
	*whole = answer;
}

/*
 * Tells whether a value is a whole number, and gives the number.
 */
int
number_is_whole(
	const struct number *value,
	struct number *whole)
{
	struct number rounded;

	/* A value that is not exact is looked at with its last digits rounded away. */
	if (value->exact != 0)
		rounded = *value;
	else
		number_make(&rounded, value->digit, value->count, value->exponent, NUMBER_WHOLE_DIGITS, value->negative, value->exact);

	/* A digit below the units makes it a fraction. */
	if (rounded.count > rounded.exponent + 1)
		return 0;

	/* Gives the whole number. */
	*whole = rounded;

	/* Succeeded: the value is whole. */
	return 1;
}

/*
 * Tells whether a whole number is odd.
 */
int
number_whole_is_odd(
	const struct number *whole)
{
	/* Zero, and a number that ends in zeros, are even. */
	if (whole->count == 0 || whole->exponent >= whole->count)
		return 0;

	/* The digit of the units decides. */
	if (whole->digit[whole->exponent] % 2 != 0)
		return 1;

	/* Succeeded: the number is even. */
	return 0;
}

/*
 * Gives a whole number as a long, when its magnitude is small enough.
 */
int
number_to_long(
	const struct number *whole,
	long *integer)
{
	long total;
	int i;

	/* More than nine digits are above NUMBER_LONG_MAX. */
	if (whole->exponent > 8)
		return 0;

	/* Adds up the digits down to the units; those past the count are zero. */
	total = 0;
	for (i = 0; i <= whole->exponent; i++)
		total = total * 10 + whole->digit[i];

	/* Gives the sign. */
	if (whole->negative != 0)
		total = -total;

	/* Gives the signed number. */
	*integer = total;

	/* Succeeded: the number fits. */
	return 1;
}

/* Compares two runs of digits of one length. */
static int
digits_compare(
	const unsigned char *left,
	const unsigned char *right,
	int length)
{
	int i;

	/* The first digit that differs decides. */
	for (i = 0; i < length; i++) {
		if (left[i] < right[i])
			return -1;

		/* The larger digit is on the left. */
		if (left[i] > right[i])
			return 1;
	}

	/* Succeeded: the runs are equal. */
	return 0;
}

/* Takes a run of digits away from a larger or equal one of the same length. */
static void
digits_subtract(
	unsigned char *left,
	const unsigned char *right,
	int length)
{
	int borrow;
	int digit;
	int i;

	/* Subtracts from the last digit, carrying the borrow. */
	borrow = 0;
	for (i = length - 1; i >= 0; i--) {
		digit = left[i] - right[i] - borrow;
		borrow = 0;
		if (digit < 0) {
			digit += 10;
			borrow = 1;
		}

		/* Keeps the digit of this place. */
		left[i] = (unsigned char)digit;
	}
}

/* Adds two to a run of digits that has room for the carry. */
static void
digits_add_two(
	unsigned char *digits,
	int length)
{
	int carry;
	int digit;
	int i;

	/* Adds from the last digit while something is carried. */
	carry = 2;
	for (i = length - 1; i >= 0 && carry != 0; i--) {
		digit = digits[i] + carry;
		digits[i] = (unsigned char)(digit % 10);
		carry = digit / 10;
	}
}

/* Gives the digit of a number at an index, 0 outside its digits. */
static int
number_digit_at(
	const struct number *value,
	int index)
{
	/* The place before the first digit and those past the last are zero. */
	if (index < 0 || index >= value->count)
		return 0;

	/* Succeeded: the digit is one of the number's. */
	return value->digit[index];
}

/* Tells whether a step of a power went above (1) or below (-1) the reach of an answer. */
static int
number_reach(
	const struct number *value)
{
	/* The exponent says how far the value has gone. */
	if (value->exponent > NUMBER_POWER_REACH)
		return 1;

	/* The same below the smallest reach. */
	if (value->exponent < -NUMBER_POWER_REACH)
		return -1;

	/* Succeeded: the value can still be worked with. */
	return 0;
}

/* Multiplies a base, which is not 0, out to a positive power; reports when it goes out of reach. */
static int
number_multiply_out(
	struct number *product,
	const struct number *base,
	long magnitude)
{
	struct number square;
	long remaining;
	int reach;

	/* Starts from 1 and the base itself. */
	number_from_integer(product, 1L);
	square = *base;

	/* Takes the power of each binary digit of the exponent from successive squares. */
	remaining = magnitude;
	for (;;) {
		/* Multiplies in the square this binary digit asks for. */
		if (remaining % 2 != 0) {
			number_multiply_at(product, product, &square, NUMBER_WORK_DIGITS);
			reach = number_reach(product);
			if (reach != 0)
				return reach;
		}

		/* Squares on only while a binary digit is left to use it. */
		remaining /= 2;
		if (remaining == 0)
			break;

		/* Squares the base for the next binary digit, checking its reach too. */
		number_multiply_at(&square, &square, &square, NUMBER_WORK_DIGITS);
		reach = number_reach(&square);
		if (reach != 0)
			return reach;
	}

	/* Succeeded: the product holds the power. */
	return 0;
}
