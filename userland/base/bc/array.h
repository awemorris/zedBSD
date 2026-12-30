/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arrays of bc: elements numbered from 0, zero until one is assigned.
 * Only the elements up to the highest one assigned are held.
 */

#ifndef KERN_BC_ARRAY_H
#define KERN_BC_ARRAY_H

#include "userland/base/bc/decimal.h"

#include <stddef.h>

/* The numbers of elements an array may have (BC_DIM_MAX). */
#define BC_ARRAY_ELEMENTS	2048U

struct bc_array {
	struct bc_decimal *elements;
	size_t count;
};

void bc_array_init(struct bc_array *array);
void bc_array_free(struct bc_array *array);

/* Makes result, empty, hold the same values; -1 with errno ENOMEM. */
int bc_array_copy(struct bc_array *result, const struct bc_array *source);

/* The element held at an index, or NULL for one that is zero. */
const struct bc_decimal *bc_array_read(const struct bc_array *array, size_t index);

/* The element at an index below BC_ARRAY_ELEMENTS, made; NULL without memory. */
struct bc_decimal *bc_array_element(struct bc_array *array, size_t index);

#endif
