/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The trigonometric functions of the calculator and their inverses, in
 * degrees or in radians.
 */

#ifndef CALCULATOR_ANGLE_H
#define CALCULATOR_ANGLE_H

#include "number.h"

/* What an angle is measured in. */
enum number_angle {
	NUMBER_DEGREES,
	NUMBER_RADIANS
};

/*
 * The trigonometric functions and their inverses, worked out to
 * NUMBER_WORK_DIGITS digits and rounded to NUMBER_DIGITS.  Quarter turns, and
 * the degrees whose answer is a half or one, are answered exactly.
 */
enum number_status number_sin(struct number *result, const struct number *angle, enum number_angle unit);
enum number_status number_cos(struct number *result, const struct number *angle, enum number_angle unit);
enum number_status number_tan(struct number *result, const struct number *angle, enum number_angle unit);
enum number_status number_arcsin(struct number *result, const struct number *value, enum number_angle unit);
enum number_status number_arccos(struct number *result, const struct number *value, enum number_angle unit);
enum number_status number_arctan(struct number *result, const struct number *value, enum number_angle unit);

#endif
