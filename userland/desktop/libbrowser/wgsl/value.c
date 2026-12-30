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

void wgsl_values_init(struct wgsl_values *values) { wb_vector_init(&values->slots, sizeof(union wgsl_slot)); wb_vector_init(&values->values, sizeof(struct wgsl_value)); wb_vector_init(&values->widths, sizeof(uint32_t)); }
void wgsl_values_release(struct wgsl_values *values) { wb_vector_release(&values->slots); wb_vector_release(&values->values); wb_vector_release(&values->widths); }
const struct wgsl_value *wgsl_value_at(const struct wgsl_values *values, uint32_t number) { static const struct wgsl_value none; (void)values; (void)number; return &none; }
union wgsl_slot wgsl_value_slot(const struct wgsl_values *values, uint32_t number, uint32_t index) { union wgsl_slot slot; (void)values; (void)number; (void)index; slot.integer = -77; return slot; }
int wgsl_value_width(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, uint32_t *width) { (void)values; (void)types; (void)type; *width = 0; return 0; }
int wgsl_value_make(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, const union wgsl_slot *slots, uint32_t *number, const char **why) { (void)values; (void)types; (void)type; (void)slots; *number = 0; *why = "skeleton"; return EINVAL; }
int wgsl_value_zero(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, uint32_t *number) { (void)values; (void)types; (void)type; *number = 0; return 0; }
int wgsl_value_join(struct wgsl_values *values, const struct wgsl_types *types, uint32_t type, const uint32_t *parts, uint32_t count, uint32_t *number, const char **why) { (void)values; (void)types; (void)type; (void)parts; (void)count; *number = 0; *why = "skeleton"; return EINVAL; }
int wgsl_value_part(struct wgsl_values *values, struct wgsl_types *types, uint32_t number, uint32_t index, uint32_t *part, const char **why) { (void)values; (void)types; (void)number; (void)index; *part = 0; *why = "skeleton"; return EINVAL; }
int wgsl_value_convert(struct wgsl_values *values, const struct wgsl_types *types, uint32_t number, uint32_t type, uint32_t *made, const char **why) { (void)values; (void)types; (void)number; (void)type; *made = 0; *why = "skeleton"; return EINVAL; }
int wgsl_type_converts(const struct wgsl_types *types, uint32_t from, uint32_t to) { (void)types; (void)from; (void)to; return 0; }
