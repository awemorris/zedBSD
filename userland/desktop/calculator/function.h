/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The logarithms, exponentials, powers, roots and factorial of the
 * calculator, and the constants they use.
 */

#ifndef CALCULATOR_FUNCTION_H
#define CALCULATOR_FUNCTION_H

#include "number.h"

/* The largest whole number whose factorial is given. */
#define NUMBER_FACTORIAL_MAX	3000L

/*
 * Functions of one or two values, worked out to NUMBER_WORK_DIGITS digits and
 * rounded to NUMBER_DIGITS.  An answer is exact only where the text says so.
 * result may be an operand; any status but NUMBER_OK leaves it alone.
 */
enum number_status number_ln(struct number *result, const struct number *value);
enum number_status number_log10(struct number *result, const struct number *value);	/* A power of ten's is exact. */
enum number_status number_log2(struct number *result, const struct number *value);
enum number_status number_exp(struct number *result, const struct number *value);
enum number_status number_cube_root(struct number *result, const struct number *value);

/* base to the power: exact for a whole power whose digits all fit. */
enum number_status number_power(struct number *result, const struct number *base, const struct number *power);

/* The index-th root of value: index 3 and value 8 give 2. */
enum number_status number_root(struct number *result, const struct number *index, const struct number *value);

/* The factorial of 0 to NUMBER_FACTORIAL_MAX. */
enum number_status number_factorial(struct number *result, const struct number *value);

/* The constants, rounded to NUMBER_DIGITS digits and not exact. */
void number_pi(struct number *result);
void number_euler(struct number *result);

/*
 * The steps other functions are made of, to NUMBER_WORK_DIGITS digits.
 * number_ln_work takes a value above 0; number_ln_one_plus_work gives ln(1 + value)
 * for a value above -1 without losing the digits of a small one;
 * number_exp_work takes a magnitude below 30000.
 */
void number_ln_work(struct number *result, const struct number *value);
void number_ln_one_plus_work(struct number *result, const struct number *value);
void number_exp_work(struct number *result, const struct number *value);
void number_pi_work(struct number *result);

#endif
