/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The doors into src/libc/format.c that the printf test uses: a floating
 * conversion of a given value in a given rounding direction, which the public
 * functions cannot ask for.
 */

#ifndef LIBC_LONGDOUBLE_PRINT_HOOK_H
#define LIBC_LONGDOUBLE_PRINT_HOOK_H

#include <stddef.h>

#include "src/libc/fpformat.h"

/*
 * Writes the value of an encoding by one directive (such as "%+.35e", without
 * * and n$) through the parts of the value, rounded in the direction mode.
 * Returns the length of the whole text, or -1 when it is longer than INT_MAX,
 * as snprintf does.
 */
int zed_print_encoding(char *output, size_t size, const struct zfp_format *format, int mode, struct zfp_bits bits, const char *directive);

/*
 * Writes a double by one %e, %f or %g directive through the conversion printf
 * uses for a double, rounded in the direction mode.  Returns the length of the
 * whole text.
 */
int zed_print_double(char *output, size_t size, int mode, double value, const char *directive);

#endif
