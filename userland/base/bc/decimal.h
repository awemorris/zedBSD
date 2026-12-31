/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decimal numbers of bc: a whole number of any size and the number of
 * digits that follow its decimal point.
 *
 * Every function returns 0, or -1 with errno: EDOM for a value out of the
 * domain of the operation, ERANGE or EOVERFLOW for one too large, EINVAL
 * for text that is not a number, ENOMEM without memory.  A function that
 * fails leaves its results as they were.  A result may be one of the
 * operands.
 */

#ifndef KERN_BC_DECIMAL_H
#define KERN_BC_DECIMAL_H

#include "userland/base/bc/number.h"

#include <stddef.h>

/* A decimal number: value divided by ten to the power of scale. */
struct bc_decimal {
	struct bc_number value;
	size_t scale;
};

void bc_decimal_init(struct bc_decimal *number);
void bc_decimal_free(struct bc_decimal *number);
int bc_decimal_copy(struct bc_decimal *result, const struct bc_decimal *source);
int bc_decimal_from_long(struct bc_decimal *result, long value);
int bc_decimal_parse(struct bc_decimal *result, const char *text, size_t length, unsigned base);
int bc_decimal_add(struct bc_decimal *result, const struct bc_decimal *left, const struct bc_decimal *right);
int bc_decimal_subtract(struct bc_decimal *result, const struct bc_decimal *left, const struct bc_decimal *right);
int bc_decimal_multiply(struct bc_decimal *result, const struct bc_decimal *left, const struct bc_decimal *right, size_t scale);
int bc_decimal_divide(struct bc_decimal *result, const struct bc_decimal *left, const struct bc_decimal *right, size_t scale);
int bc_decimal_remainder(struct bc_decimal *result, const struct bc_decimal *left, const struct bc_decimal *right, size_t scale);
int bc_decimal_power(struct bc_decimal *result, const struct bc_decimal *base, const struct bc_decimal *exponent, size_t scale);
int bc_decimal_sqrt(struct bc_decimal *result, const struct bc_decimal *source, size_t scale);
int bc_decimal_negate(struct bc_decimal *result, const struct bc_decimal *source);
int bc_decimal_compare(const struct bc_decimal *left, const struct bc_decimal *right, int *order);
int bc_decimal_is_zero(const struct bc_decimal *number);

/* The significant digits: length(123.45) is 5, length(.001) is 3, length(0) is 1. */
int bc_decimal_length(const struct bc_decimal *number, size_t *length);

/* The integer part, or -1 with ERANGE when it does not fit a long. */
int bc_decimal_to_long(const struct bc_decimal *number, long *value);

/* An allocated string without line breaks, or NULL with errno. */
char *bc_decimal_format(const struct bc_decimal *number, unsigned base);

#endif
