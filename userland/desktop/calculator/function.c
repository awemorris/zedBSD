/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The logarithms, exponentials, powers, roots and factorial.
 */

#include "function.h"

enum number_status number_ln(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
enum number_status number_log10(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
enum number_status number_log2(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
enum number_status number_exp(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
enum number_status number_cube_root(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
enum number_status number_power(struct number *result, const struct number *base, const struct number *power) { (void)result; (void)base; (void)power; return NUMBER_BAD_TEXT; }
enum number_status number_root(struct number *result, const struct number *index, const struct number *value) { (void)result; (void)index; (void)value; return NUMBER_BAD_TEXT; }
enum number_status number_factorial(struct number *result, const struct number *value) { (void)result; (void)value; return NUMBER_BAD_TEXT; }
void number_pi(struct number *result) { number_zero(result); }
void number_euler(struct number *result) { number_zero(result); }
void number_ln_work(struct number *result, const struct number *value) { (void)value; number_zero(result); }
void number_ln_one_plus_work(struct number *result, const struct number *value) { (void)value; number_zero(result); }
void number_exp_work(struct number *result, const struct number *value) { (void)value; number_zero(result); }
void number_pi_work(struct number *result) { number_zero(result); }
