/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decimal numbers of the calculator.
 */

#include "number.h"

#include <string.h>

/*
 * Sets the exact value 0.
 */
void
number_zero(
	struct number *number)
{
	memset(number, 0, sizeof(*number));
}

void number_from_integer(struct number *number, long integer) { (void)integer; number_zero(number); }
enum number_status number_from_text(struct number *number, const char *text, size_t length) { (void)number; (void)text; (void)length; return NUMBER_BAD_TEXT; }
size_t number_to_text(const struct number *number, char *text, size_t size) { (void)number; (void)size; text[0] = '\0'; return 0; }
int number_compare(const struct number *left, const struct number *right) { (void)left; (void)right; return 0; }
int number_compare_magnitude(const struct number *left, const struct number *right) { (void)left; (void)right; return 0; }
void number_negate(struct number *number) { (void)number; }
enum number_status number_add(struct number *result, const struct number *left, const struct number *right) { (void)result; (void)left; (void)right; return NUMBER_BAD_TEXT; }
enum number_status number_subtract(struct number *result, const struct number *left, const struct number *right) { (void)result; (void)left; (void)right; return NUMBER_BAD_TEXT; }
enum number_status number_multiply(struct number *result, const struct number *left, const struct number *right) { (void)result; (void)left; (void)right; return NUMBER_BAD_TEXT; }
void number_add_at(struct number *result, const struct number *left, const struct number *right, int precision) { (void)result; (void)left; (void)right; (void)precision; }
void number_subtract_at(struct number *result, const struct number *left, const struct number *right, int precision) { (void)result; (void)left; (void)right; (void)precision; }
void number_multiply_at(struct number *result, const struct number *left, const struct number *right, int precision) { (void)result; (void)left; (void)right; (void)precision; }
void number_make(struct number *number, const unsigned char *digits, int length, int exponent, int precision, int negative, int exact) { (void)digits; (void)length; (void)exponent; (void)precision; (void)negative; (void)exact; number_zero(number); }
enum number_status number_finish(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
void number_round_shown(struct number *result, const struct number *value, int digits) { (void)result; (void)value; (void)digits; }
