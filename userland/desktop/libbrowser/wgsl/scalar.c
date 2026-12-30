/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A skeleton.
 */

#include "wgsl/value.h"

#include <errno.h>
#include <string.h>

int wgsl_scalar_round(uint32_t kind, double exact, union wgsl_slot *result, const char **why) { (void)kind; (void)exact; result->integer = 0; *why = "skeleton"; return EINVAL; }
int wgsl_scalar_convert(uint32_t from, uint32_t to, union wgsl_slot value, union wgsl_slot *result, const char **why) { (void)from; (void)to; *result = value; *why = "skeleton"; return EINVAL; }
int wgsl_scalar_cast(uint32_t from, uint32_t to, union wgsl_slot value, union wgsl_slot *result, const char **why) { (void)from; (void)to; *result = value; *why = "skeleton"; return EINVAL; }
int wgsl_scalar_unary(enum wgsl_token_kind operator, uint32_t kind, union wgsl_slot value, union wgsl_slot *result, const char **why) { (void)operator; (void)kind; *result = value; *why = "skeleton"; return EINVAL; }
int wgsl_scalar_binary(enum wgsl_token_kind operator, uint32_t kind, union wgsl_slot left, union wgsl_slot right, union wgsl_slot *result, const char **why) { (void)operator; (void)kind; (void)right; *result = left; *why = "skeleton"; return EINVAL; }
uint32_t wgsl_scalar_bits(uint32_t kind, union wgsl_slot value) { (void)kind; (void)value; return 0; }
int wgsl_scalar_from_bits(uint32_t kind, uint32_t bits, union wgsl_slot *result, const char **why) { (void)kind; (void)bits; result->integer = 0; *why = "skeleton"; return EINVAL; }
