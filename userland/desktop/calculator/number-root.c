/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Division, square roots, whole powers and whole numbers.
 */

#include "number-root.h"

enum number_status number_divide(struct number *result, const struct number *left, const struct number *right) { (void)result; (void)left; (void)right; return NUMBER_BAD_TEXT; }
enum number_status number_square_root(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
void number_divide_at(struct number *result, const struct number *left, const struct number *right, int precision) { number_zero(result); (void)left; (void)right; (void)precision; }
void number_square_root_at(struct number *result, const struct number *value, int precision) { number_zero(result); (void)value; (void)precision; }
enum number_status number_power_whole(struct number *result, const struct number *base, long exponent) { (void)result; (void)base; (void)exponent; return NUMBER_BAD_TEXT; }
void number_nearest_whole(struct number *whole, const struct number *value) { (void)value; number_zero(whole); }
int number_is_whole(const struct number *value, struct number *whole) { (void)value; (void)whole; return 0; }
int number_whole_is_odd(const struct number *whole) { (void)whole; return 0; }
int number_to_long(const struct number *whole, long *integer) { (void)whole; *integer = 0; return 0; }
