/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The trigonometric functions of the calculator and their inverses.
 *
 * An angle is first split into the quarter turn it lies in and what is left,
 * of at most an eighth of a turn either way, whose sine and cosine are summed
 * as series.  In degrees the split is exact for any size of angle; in radians
 * pi is taken in three pieces so that no digit is lost.  Nothing here
 * allocates.
 */

#include "angle.h"

#include "function.h"
#include "number-root.h"

#include <string.h>

/* A series ends when a term is this far below the sum, past every working digit. */
#define ANGLE_SERIES_PLACES	47

/* The exponent from which a radian angle is no longer told to 34 digits. */
#define ANGLE_RADIAN_EXPONENT	15

/* The places below a radian angle that is not exact at which the rest is only its rounding. */
#define ANGLE_NOISE_PLACES	31

/*
 * pi / 2 in three pieces of 25, 25 and 31 digits, at the units, at 1e-25 and
 * at 1e-50.  A whole multiple below 1e16 of the first two has at most 41
 * digits, so taking it away loses nothing.  They never change.
 */
static const char angle_half_pi_high[] = "1570796326794896619231321";
static const char angle_half_pi_middle[] = "6916397514420985846996875";
static const char angle_half_pi_low[] = "5291048747229615390820314310449";

/*
 * An angle as the functions use it.  It lives for one call.
 */
struct angle_part {
	struct number rest;	/* The angle less its quarter turns, in radians, at most pi / 4 either way. */
	int quadrant;		/* The quarter turn, 0 to 3, of the magnitude of the angle. */
	int on_axis;		/* The rest is nothing: the angle lies on an axis. */
	int negative;		/* The angle is below 0. */
	long degrees;		/* The whole degrees 0 to 359 of the magnitude, or -1. */
};

static enum number_status angle_split(struct angle_part *part, const struct number *angle, enum number_angle unit);
static void angle_split_degrees(struct angle_part *part, const struct number *angle);
static enum number_status angle_split_radians(struct angle_part *part, const struct number *angle);
static void angle_constant(struct number *result, const char *digits, int exponent);
static int angle_digit_at(const struct number *value, int index);
static void angle_series(struct number *result, const struct number *rest, int cosine);
static void angle_sine_cosine(struct number *sine, struct number *cosine, const struct angle_part *part);
static void angle_half(struct number *result, int negative);
static int angle_series_done(const struct number *term, const struct number *sum);
static enum number_status angle_give(struct number *result, const struct number *value, const struct number *angle, enum number_angle unit, int known, int negative);
static void arctan_work(struct number *result, const struct number *value);
static enum number_status angle_give_inverse(struct number *result, const struct number *radians, enum number_angle unit, int exact_zero);

/*
 * Takes the sine of an angle.
 */
enum number_status
number_sin(
	struct number *result,
	const struct number *angle,
	enum number_angle unit)
{
	struct angle_part part;
	struct number sine;
	struct number cosine;
	enum number_status status;
	int known;

	/* Splits the angle into a quarter turn and a rest. */
	status = angle_split(&part, angle, unit);
	if (status != NUMBER_OK)
		return status;

	/* The degrees whose sine is a half are answered exactly. */
	known = part.on_axis;
	if (part.degrees == 30 || part.degrees == 150) {
		angle_half(&sine, 0);
		known = 1;
	} else if (part.degrees == 210 || part.degrees == 330) {
		angle_half(&sine, 1);
		known = 1;
	} else {
		angle_sine_cosine(&sine, &cosine, &part);
	}

	/* The sine is odd: a negative angle turns its sign. */
	status = angle_give(result, &sine, angle, unit, known, part.negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the sine. */
	return NUMBER_OK;
}

/*
 * Takes the cosine of an angle.
 */
enum number_status
number_cos(
	struct number *result,
	const struct number *angle,
	enum number_angle unit)
{
	struct angle_part part;
	struct number sine;
	struct number cosine;
	enum number_status status;
	int known;

	/* Splits the angle into a quarter turn and a rest. */
	status = angle_split(&part, angle, unit);
	if (status != NUMBER_OK)
		return status;

	/* The degrees whose cosine is a half are answered exactly. */
	known = part.on_axis;
	if (part.degrees == 60 || part.degrees == 300) {
		angle_half(&cosine, 0);
		known = 1;
	} else if (part.degrees == 120 || part.degrees == 240) {
		angle_half(&cosine, 1);
		known = 1;
	} else {
		angle_sine_cosine(&sine, &cosine, &part);
	}

	/* The cosine is even: the sign of the angle does not matter. */
	status = angle_give(result, &cosine, angle, unit, known, 0);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the cosine. */
	return NUMBER_OK;
}

/*
 * Takes the tangent of an angle; a quarter turn has none.
 */
enum number_status
number_tan(
	struct number *result,
	const struct number *angle,
	enum number_angle unit)
{
	struct angle_part part;
	struct number sine;
	struct number cosine;
	struct number tangent;
	enum number_status status;
	int known;

	/* Splits the angle into a quarter turn and a rest. */
	status = angle_split(&part, angle, unit);
	if (status != NUMBER_OK)
		return status;

	/* The degrees whose tangent is one are answered exactly. */
	known = part.on_axis;
	if (part.degrees == 45 || part.degrees == 225) {
		number_from_integer(&tangent, 1L);
		known = 1;
	} else if (part.degrees == 135 || part.degrees == 315) {
		number_from_integer(&tangent, -1L);
		known = 1;
	} else {
		/* The cosine is 0 only on an axis, where the tangent has no answer. */
		angle_sine_cosine(&sine, &cosine, &part);
		if (cosine.count == 0)
			return NUMBER_NOT_DEFINED;

		/* Divides the sine by the cosine. */
		number_divide_at(&tangent, &sine, &cosine, NUMBER_WORK_DIGITS);
	}

	/* The tangent is odd: a negative angle turns its sign. */
	status = angle_give(result, &tangent, angle, unit, known, part.negative);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the tangent. */
	return NUMBER_OK;
}

/*
 * Takes the inverse sine of a value from -1 to 1.
 */
enum number_status
number_arcsin(
	struct number *result,
	const struct number *value,
	enum number_angle unit)
{
	struct number one;
	struct number two;
	struct number pi;
	struct number radians;
	struct number below;
	struct number above;
	struct number root;
	struct number ratio;
	enum number_status status;
	int order;

	/* Only values of magnitude up to 1 are sines. */
	number_from_integer(&one, 1L);
	order = number_compare_magnitude(value, &one);
	if (order > 0)
		return NUMBER_NOT_REAL;

	/* The ends are quarter turns, and nought is its own answer. */
	if (value->count == 0) {
		number_zero(&radians);
	} else if (order == 0) {
		number_pi_work(&pi);
		number_from_integer(&two, 2L);
		number_divide_at(&radians, &pi, &two, NUMBER_WORK_DIGITS);
		if (value->negative != 0)
			number_negate(&radians);
	} else {
		/* atan(x / sqrt((1 - x)(1 + x))), whose factors lose nothing near 1. */
		number_subtract_at(&below, &one, value, NUMBER_WORK_DIGITS);
		number_add_at(&above, &one, value, NUMBER_WORK_DIGITS);
		number_multiply_at(&root, &below, &above, NUMBER_WORK_DIGITS);
		number_square_root_at(&root, &root, NUMBER_WORK_DIGITS);
		number_divide_at(&ratio, value, &root, NUMBER_WORK_DIGITS);
		arctan_work(&radians, &ratio);
	}

	/* Gives the angle in the unit asked, exact only where no turn is. */
	status = angle_give_inverse(result, &radians, unit, value->exact);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the angle. */
	return NUMBER_OK;
}

/*
 * Takes the inverse cosine of a value from -1 to 1.
 */
enum number_status
number_arccos(
	struct number *result,
	const struct number *value,
	enum number_angle unit)
{
	struct number one;
	struct number radians;
	struct number below;
	struct number above;
	struct number ratio;
	struct number half;
	enum number_status status;
	int order;

	/* Only values of magnitude up to 1 are cosines. */
	number_from_integer(&one, 1L);
	order = number_compare_magnitude(value, &one);
	if (order > 0)
		return NUMBER_NOT_REAL;

	/* 1 is no turn and -1 half a turn. */
	if (order == 0 && value->negative == 0) {
		number_zero(&radians);
	} else if (order == 0) {
		number_pi_work(&radians);
	} else {
		/* 2 atan(sqrt((1 - x) / (1 + x))). */
		number_subtract_at(&below, &one, value, NUMBER_WORK_DIGITS);
		number_add_at(&above, &one, value, NUMBER_WORK_DIGITS);
		number_divide_at(&ratio, &below, &above, NUMBER_WORK_DIGITS);
		number_square_root_at(&ratio, &ratio, NUMBER_WORK_DIGITS);
		arctan_work(&half, &ratio);
		number_add_at(&radians, &half, &half, NUMBER_WORK_DIGITS);
	}

	/* Gives the angle in the unit asked, exact only where no turn is. */
	status = angle_give_inverse(result, &radians, unit, value->exact);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the angle. */
	return NUMBER_OK;
}

/*
 * Takes the inverse tangent of a value.
 */
enum number_status
number_arctan(
	struct number *result,
	const struct number *value,
	enum number_angle unit)
{
	struct number radians;
	enum number_status status;

	/* Works the angle out in radians, then gives it in the unit asked. */
	arctan_work(&radians, value);
	status = angle_give_inverse(result, &radians, unit, value->exact);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the angle. */
	return NUMBER_OK;
}

/* Splits an angle in the unit it is measured in. */
static enum number_status
angle_split(
	struct angle_part *part,
	const struct number *angle,
	enum number_angle unit)
{
	enum number_status status;

	/* Degrees split exactly, whatever their size. */
	if (unit == NUMBER_DEGREES) {
		angle_split_degrees(part, angle);

		/* Succeeded: the angle is split. */
		return NUMBER_OK;
	}

	/* Radians split only up to a size. */
	status = angle_split_radians(part, angle);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the angle is split. */
	return NUMBER_OK;
}

/* Splits an angle in degrees: whole turns are taken off digit by digit. */
static void
angle_split_degrees(
	struct angle_part *part,
	const struct number *angle)
{
	struct number value;
	struct number whole;
	struct number fraction;
	struct number within;
	struct number quarters;
	struct number pi;
	struct number part_of_turn;
	long turn;
	int quadrant;
	int is_whole;
	int order;
	int start;
	int i;

	/* An angle that is not exact but whole at 31 digits is that whole number. */
	value = *angle;
	if (angle->exact == 0) {
		is_whole = number_is_whole(angle, &whole);
		if (is_whole != 0)
			value = whole;
	}

	/* The magnitude is split; the sign is put back at the end. */
	part->negative = value.negative;
	value.negative = 0;

	/* The remainder of the digits down to the units by 360. */
	turn = 0;
	for (i = 0; i <= value.exponent; i++)
		turn = (turn * 10 + angle_digit_at(&value, i)) % 360;

	/* The digits below the units. */
	start = value.exponent + 1;
	if (value.exponent < 0)
		fraction = value;
	else if (start >= value.count)
		number_zero(&fraction);
	else
		number_make(&fraction, value.digit + start, value.count - start, -1, NUMBER_WORK_DIGITS, 0, 1);

	/* The angle within the turn, then within its quarter. */
	number_from_integer(&within, turn);
	number_add_at(&within, &within, &fraction, NUMBER_WORK_DIGITS);
	quadrant = (int)(turn / 90);
	number_from_integer(&quarters, 90L * quadrant);
	number_subtract_at(&within, &within, &quarters, NUMBER_WORK_DIGITS);

	/* Whole degrees have answers of their own. */
	part->degrees = -1;
	if (fraction.count == 0)
		part->degrees = turn;

	/* Past half a quarter the next axis is nearer. */
	number_from_integer(&part_of_turn, 45L);
	order = number_compare(&within, &part_of_turn);
	if (order > 0) {
		number_from_integer(&quarters, 90L);
		number_subtract_at(&within, &within, &quarters, NUMBER_WORK_DIGITS);
		quadrant = (quadrant + 1) % 4;
	}

	/* Records the quarter turn, and whether the angle lies on an axis. */
	part->quadrant = quadrant;
	part->on_axis = 0;
	if (within.count == 0)
		part->on_axis = 1;

	/* The rest in radians. */
	number_pi_work(&pi);
	number_from_integer(&part_of_turn, 180L);
	number_multiply_at(&within, &within, &pi, NUMBER_WORK_DIGITS);
	number_divide_at(&part->rest, &within, &part_of_turn, NUMBER_WORK_DIGITS);
}

/* Splits an angle in radians: the nearest whole number of quarter turns is taken off. */
static enum number_status
angle_split_radians(
	struct angle_part *part,
	const struct number *angle)
{
	struct number magnitude;
	struct number pi;
	struct number two;
	struct number half_pi;
	struct number quotient;
	struct number turns;
	struct number piece;
	struct number product;
	struct number rest;
	int tens;
	int units;

	/* A larger angle is not told: its 34 digits do not say where in the turn it is. */
	if (angle->count != 0 && angle->exponent >= ANGLE_RADIAN_EXPONENT)
		return NUMBER_TOO_LARGE;

	/* The magnitude is split; the sign is put back at the end. */
	magnitude = *angle;
	part->negative = magnitude.negative;
	magnitude.negative = 0;

	/* The nearest whole number of quarter turns. */
	number_pi_work(&pi);
	number_from_integer(&two, 2L);
	number_divide_at(&half_pi, &pi, &two, NUMBER_WORK_DIGITS);
	number_divide_at(&quotient, &magnitude, &half_pi, NUMBER_WORK_DIGITS);
	number_nearest_whole(&turns, &quotient);

	/* Takes them off in three pieces of pi / 2. */
	angle_constant(&piece, angle_half_pi_high, 0);
	number_multiply_at(&product, &turns, &piece, NUMBER_WORK_DIGITS);
	number_subtract_at(&rest, &magnitude, &product, NUMBER_WORK_DIGITS);
	angle_constant(&piece, angle_half_pi_middle, -25);
	number_multiply_at(&product, &turns, &piece, NUMBER_WORK_DIGITS);
	number_subtract_at(&rest, &rest, &product, NUMBER_WORK_DIGITS);
	angle_constant(&piece, angle_half_pi_low, -50);
	number_multiply_at(&product, &turns, &piece, NUMBER_WORK_DIGITS);
	number_subtract_at(&rest, &rest, &product, NUMBER_WORK_DIGITS);

	/* The last two digits of the number of quarter turns give it modulo 4. */
	tens = angle_digit_at(&turns, turns.exponent - 1);
	units = angle_digit_at(&turns, turns.exponent);
	part->quadrant = (tens * 10 + units) % 4;

	/* What is left of a rounded multiple of pi is nothing. */
	part->on_axis = 0;
	if (rest.count == 0)
		part->on_axis = 1;
	else if (angle->exact == 0 && rest.exponent < magnitude.exponent - ANGLE_NOISE_PLACES)
		part->on_axis = 1;

	/* Keeps the rest, which has no whole degrees. */
	part->rest = rest;
	part->degrees = -1;

	/* Succeeded: the angle is split. */
	return NUMBER_OK;
}

/* Makes a piece of pi / 2 of its digits, the first at the given exponent. */
static void
angle_constant(
	struct number *result,
	const char *digits,
	int exponent)
{
	unsigned char run[NUMBER_WORK_DIGITS];
	size_t length;
	size_t i;

	/* Turns the characters into digits. */
	length = strlen(digits);
	for (i = 0; i < length; i++)
		run[i] = (unsigned char)(digits[i] - '0');

	/* The digits of a constant are never exact. */
	number_make(result, run, (int)length, exponent, NUMBER_WORK_DIGITS, 0, 0);
}

/* Gives the digit of a number at an index, 0 outside its digits. */
static int
angle_digit_at(
	const struct number *value,
	int index)
{
	/* The place before the first digit and those past the last are zero. */
	if (index < 0 || index >= value->count)
		return 0;

	/* Succeeded: the digit is one of the number's. */
	return value->digit[index];
}

/* Sums the sine, r - r^3 / 3! + ..., or the cosine, 1 - r^2 / 2! + ..., of a small rest. */
static void
angle_series(
	struct number *result,
	const struct number *rest,
	int cosine)
{
	struct number square;
	struct number term;
	struct number sum;
	struct number divisor;
	long n;
	int done;

	/* Starts with the first term of the series asked for. */
	number_multiply_at(&square, rest, rest, NUMBER_WORK_DIGITS);
	if (cosine != 0) {
		number_from_integer(&term, 1L);
		n = 0;
	} else {
		term = *rest;
		n = 1;
	}

	/* The sum starts as the first term. */
	sum = term;

	/* Each term is the one before times -r^2 over the next two whole numbers. */
	for (;;) {
		number_multiply_at(&term, &term, &square, NUMBER_WORK_DIGITS);
		number_from_integer(&divisor, (n + 1) * (n + 2));
		number_divide_at(&term, &term, &divisor, NUMBER_WORK_DIGITS);
		number_negate(&term);
		number_add_at(&sum, &sum, &term, NUMBER_WORK_DIGITS);
		done = angle_series_done(&term, &sum);
		if (done != 0)
			break;

		/* The next term takes the next two whole numbers. */
		n += 2;
	}

	/* Gives the sum of the series. */
	*result = sum;
}

/* Gives the sine and cosine of the magnitude of a split angle. */
static void
angle_sine_cosine(
	struct number *sine,
	struct number *cosine,
	const struct angle_part *part)
{
	struct number s;
	struct number c;

	/* On an axis the rest is nothing; elsewhere it is summed. */
	if (part->on_axis != 0) {
		number_zero(&s);
		number_from_integer(&c, 1L);
	} else {
		angle_series(&s, &part->rest, 0);
		angle_series(&c, &part->rest, 1);
	}

	/* Turns the pair by the quarter turns. */
	switch (part->quadrant) {
	case 0:
		*sine = s;
		*cosine = c;
		break;
	case 1:
		*sine = c;
		*cosine = s;
		number_negate(cosine);
		break;
	case 2:
		*sine = s;
		number_negate(sine);
		*cosine = c;
		number_negate(cosine);
		break;
	default:
		*sine = c;
		number_negate(sine);
		*cosine = s;
		break;
	}
}

/* Sets a half or minus a half. */
static void
angle_half(
	struct number *result,
	int negative)
{
	static const unsigned char five[] = {5};

	/* The digit 5 just below the units. */
	number_make(result, five, 1, -1, NUMBER_WORK_DIGITS, negative, 1);
}

/* Tells whether a term of a series no longer changes its sum. */
static int
angle_series_done(
	const struct number *term,
	const struct number *sum)
{
	/* A zero term ends it. */
	if (term->count == 0)
		return 1;

	/* So does one past every working digit of the sum. */
	if (term->exponent < sum->exponent - ANGLE_SERIES_PLACES)
		return 1;

	/* Succeeded: the term still counts. */
	return 0;
}

/* Gives the answer of a sine, cosine or tangent, with a minus when negative. */
static enum number_status
angle_give(
	struct number *result,
	const struct number *value,
	const struct number *angle,
	enum number_angle unit,
	int known,
	int negative)
{
	struct number answer;
	enum number_status status;

	/* Gives the value its sign. */
	answer = *value;
	if (negative != 0)
		number_negate(&answer);

	/* The answers known by heart in degrees are as exact as the angle. */
	answer.exact = 0;
	if (unit == NUMBER_DEGREES && known != 0)
		answer.exact = angle->exact;

	/* Rounds it and puts it in range. */
	status = number_finish(result, &answer);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the answer. */
	return NUMBER_OK;
}

/* Takes the inverse tangent of a value, in radians to the working digits. */
static void
arctan_work(
	struct number *result,
	const struct number *value)
{
	static const unsigned char one_digit[] = {1};
	struct number a;
	struct number one;
	struct number tenth;
	struct number square;
	struct number root;
	struct number sum;
	struct number power;
	struct number term;
	struct number divisor;
	struct number factor;
	struct number pi;
	long k;
	int negative;
	int inverted;
	int halvings;
	int order;
	int done;

	/* The magnitude is worked out; atan is odd. */
	a = *value;
	negative = a.negative;
	a.negative = 0;

	/* Above 1, atan(a) is pi / 2 less atan(1 / a). */
	number_from_integer(&one, 1L);
	inverted = 0;
	order = number_compare_magnitude(&a, &one);
	if (order > 0) {
		number_divide_at(&a, &one, &a, NUMBER_WORK_DIGITS);
		inverted = 1;
	}

	/* Halves the angle until the series is short: a / (1 + sqrt(1 + a^2)). */
	number_make(&tenth, one_digit, 1, -1, NUMBER_WORK_DIGITS, 0, 1);
	halvings = 0;
	for (;;) {
		order = number_compare_magnitude(&a, &tenth);
		if (order <= 0)
			break;

		/* Divides by 1 + sqrt(1 + a^2), which gives the tangent of half the angle. */
		number_multiply_at(&square, &a, &a, NUMBER_WORK_DIGITS);
		number_add_at(&root, &one, &square, NUMBER_WORK_DIGITS);
		number_square_root_at(&root, &root, NUMBER_WORK_DIGITS);
		number_add_at(&root, &one, &root, NUMBER_WORK_DIGITS);
		number_divide_at(&a, &a, &root, NUMBER_WORK_DIGITS);
		halvings++;
	}

	/* Sums a - a^3 / 3 + a^5 / 5 - ... */
	number_multiply_at(&square, &a, &a, NUMBER_WORK_DIGITS);
	number_negate(&square);
	sum = a;
	power = a;
	k = 1;
	for (;;) {
		number_multiply_at(&power, &power, &square, NUMBER_WORK_DIGITS);
		k += 2;
		number_from_integer(&divisor, k);
		number_divide_at(&term, &power, &divisor, NUMBER_WORK_DIGITS);
		number_add_at(&sum, &sum, &term, NUMBER_WORK_DIGITS);
		done = angle_series_done(&term, &sum);
		if (done != 0)
			break;
	}

	/* Doubles the angle back once for each halving. */
	number_from_integer(&factor, 1L << halvings);
	number_multiply_at(&sum, &sum, &factor, NUMBER_WORK_DIGITS);

	/* Takes it from a quarter turn when the value was inverted. */
	if (inverted != 0) {
		number_pi_work(&pi);
		number_from_integer(&factor, 2L);
		number_divide_at(&pi, &pi, &factor, NUMBER_WORK_DIGITS);
		number_subtract_at(&sum, &pi, &sum, NUMBER_WORK_DIGITS);
	}

	/* Turns the sign back, since atan is odd. */
	if (negative != 0)
		number_negate(&sum);

	/* Gives the angle. */
	*result = sum;
}

/* Gives an angle worked out in radians in the unit asked. */
static enum number_status
angle_give_inverse(
	struct number *result,
	const struct number *radians,
	enum number_angle unit,
	int exact_zero)
{
	struct number answer;
	struct number half_turn;
	struct number pi;
	enum number_status status;

	/* No turn is as exact as the value it came from; any other angle is not exact. */
	answer = *radians;
	if (answer.count == 0) {
		number_zero(&answer);
		answer.exact = exact_zero;
	} else {
		if (unit == NUMBER_DEGREES) {
			number_from_integer(&half_turn, 180L);
			number_multiply_at(&answer, &answer, &half_turn, NUMBER_WORK_DIGITS);
			number_pi_work(&pi);
			number_divide_at(&answer, &answer, &pi, NUMBER_WORK_DIGITS);
		}

		/* Any turn worked out is not exact. */
		answer.exact = 0;
	}

	/* Rounds it and puts it in range. */
	status = number_finish(result, &answer);
	if (status != NUMBER_OK)
		return status;

	/* Succeeded: the result holds the angle. */
	return NUMBER_OK;
}
