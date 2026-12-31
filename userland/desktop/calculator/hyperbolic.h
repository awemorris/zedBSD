/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hyperbolic functions of the calculator and their inverses.
 */

#ifndef CALCULATOR_HYPERBOLIC_H
#define CALCULATOR_HYPERBOLIC_H

#include "number.h"

/*
 * The hyperbolic functions and their inverses, worked out to
 * NUMBER_WORK_DIGITS digits and rounded to NUMBER_DIGITS.  result may be an
 * operand; any status but NUMBER_OK leaves it alone.
 */
enum number_status number_sinh(struct number *result, const struct number *value);
enum number_status number_cosh(struct number *result, const struct number *value);
enum number_status number_tanh(struct number *result, const struct number *value);
enum number_status number_arsinh(struct number *result, const struct number *value);
enum number_status number_arcosh(struct number *result, const struct number *value);
enum number_status number_artanh(struct number *result, const struct number *value);

#endif
