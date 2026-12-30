/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The values of the constant expressions of a WGSL module, and the arithmetic
 * of their scalars.
 *
 * A value is held flat: every scalar of it takes one slot, a vector its
 * components, a matrix its columns' components, an array its elements and a
 * structure its members, in order.  A value is named by a number, from 1 (0 is
 * no value), and never changes once made, so a column, an element or a member
 * is a new number that points at the same slots.  A value that is all zero
 * takes no slots at all.
 *
 * The code here knows no tree and no name: it is given types, slots and
 * numbers.  A refusal leaves the table as it was, and it may be used again.
 */

#ifndef KEILAND_BROWSER_WGSL_VALUE_H
#define KEILAND_BROWSER_WGSL_VALUE_H

#include <stdint.h>

#include "base/base.h"
#include "wgsl/token.h"
#include "wgsl/type.h"

/* How many scalars the constant values of one module may hold together, and the first slot of a value that is all zero. */
#define WGSL_MAX_VALUE_SLOTS	4194304U
#define WGSL_VALUE_ZERO		0xffffffffU

/* One scalar: bool and the integers use integer, the others number. */
union wgsl_slot {
	int64_t integer;
	double number;
};

/* One value: its type and where its scalars begin.  It never changes, so a part of it shares its slots. */
struct wgsl_value {
	uint32_t type;
	uint32_t first;
};

/* The constant values of one module.  It owns its arrays until it is released. */
struct wgsl_values {
	struct wb_vector slots;		/* union wgsl_slot */
	struct wb_vector values;	/* struct wgsl_value: value n is at n - 1 */
	struct wb_vector widths;	/* uint32_t: by type number, how many slots it takes; 0 when it has no value */
};

/* The table (value.c). */
void wgsl_values_init(struct wgsl_values *values);
void wgsl_values_release(struct wgsl_values *values);
const struct wgsl_value *wgsl_value_at(const struct wgsl_values *values, uint32_t number);
union wgsl_slot wgsl_value_slot(const struct wgsl_values *values, uint32_t number, uint32_t index);
int wgsl_value_width(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, uint32_t *width);

/* The makers (value.c): 0, EINVAL with a static text in *why, or ENOMEM.  wgsl_value_part may make the column type of a matrix. */
int wgsl_value_make(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, const union wgsl_slot *slots, uint32_t *number, const char **why);
int wgsl_value_zero(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, uint32_t *number);
int wgsl_value_join(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, const uint32_t *parts, uint32_t count, uint32_t *number, const char **why);
int wgsl_value_part(struct wgsl_values *values, struct wgsl_types *types, uint32_t number, uint32_t index, uint32_t *part, const char **why);
int wgsl_value_convert(struct wgsl_values *values, const struct wgsl_types *types, uint32_t number, uint32_t type, uint32_t *made, const char **why);

/* Whether an automatic conversion exists between two types (no value is looked at). */
int wgsl_type_converts(const struct wgsl_types *types, uint32_t from, uint32_t to);

/* Scalars (scalar.c): a kind is WGSL_TYPE_BOOL to WGSL_TYPE_ABSTRACT_FLOAT. */
int wgsl_scalar_round(uint32_t kind, double exact, union wgsl_slot *result, const char **why);
int wgsl_scalar_convert(uint32_t from, uint32_t to, union wgsl_slot value, union wgsl_slot *result, const char **why);
int wgsl_scalar_cast(uint32_t from, uint32_t to, union wgsl_slot value, union wgsl_slot *result, const char **why);
int wgsl_scalar_unary(enum wgsl_token_kind operator, uint32_t kind, union wgsl_slot value, union wgsl_slot *result, const char **why);
int wgsl_scalar_binary(enum wgsl_token_kind operator, uint32_t kind, union wgsl_slot left, union wgsl_slot right, union wgsl_slot *result, const char **why);
uint32_t wgsl_scalar_bits(uint32_t kind, union wgsl_slot value);
int wgsl_scalar_from_bits(uint32_t kind, uint32_t bits, union wgsl_slot *result, const char **why);

/* binary16 (half.c): rounding to it, its bits, and the number some bits are. */
int wgsl_half_round(double exact, double *result);
uint32_t wgsl_half_bits(double value);
double wgsl_half_number(uint32_t bits);

#endif
