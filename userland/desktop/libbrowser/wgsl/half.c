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

int wgsl_half_round(double exact, double *result) { *result = exact; return 1; }
uint32_t wgsl_half_bits(double value) { (void)value; return 0; }
double wgsl_half_number(uint32_t bits) { (void)bits; return 0; }
