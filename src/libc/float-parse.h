/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text-to-number conversion under strtof, strtod and strtold.
 */

#ifndef LIBC_FLOAT_PARSE_H
#define LIBC_FLOAT_PARSE_H

#include <stddef.h>
#include <stdint.h>

#include "src/libc/fpformat.h"

/*
 * The object symbol is reserved for the library, as the functions of
 * fpformat.h are.
 */
#define float_parse_text __zedbsd_float_parse_text

/*
 * The 32-bit limbs of one big integer of a conversion, by precision.
 *
 * A decimal text is read as the quotient of two integers.  The longest one
 * for binary128 has 38511 bits: 11570 digits with the point 4966 places
 * further left make the denominator 5^16535 of 38394 bits, and the quotient
 * needs 117 bits more.  That is 1204 limbs.  For binary64 it is 770 digits and
 * the denominator 5^1093, 2595 bits with the quotient's: 82 limbs.
 */
#define FLOAT_PARSE_LIMBS_DOUBLE 160U
#define FLOAT_PARSE_LIMBS_LONG_DOUBLE 1232U

/*
 * Converts the initial part of a text to a value of a format, rounded once in
 * the direction mode (C17 7.22.1.3, F.5; the first four ZFP_ROUND_ values).
 *
 * The text is white space, an optional sign, and a decimal number, a
 * hexadecimal number after 0x, "inf" or "infinity", or "nan" with an optional
 * "(n-char-sequence)", in any case.  The longest valid beginning is taken.
 * *end receives the first character after it, or text itself when there is
 * none, and may be NULL.
 *
 * workspace has room for 2 * limbs elements, which the function overwrites;
 * the caller provides it so that strtod does not pay for the stack of strtold.
 * limbs is FLOAT_PARSE_LIMBS_LONG_DOUBLE for a precision above 53, and
 * FLOAT_PARSE_LIMBS_DOUBLE is enough for the others.
 *
 * No text is too long: digits past those that can matter only count as "not
 * zero", and an exponent of any size is taken with the count of the digits.
 * errno becomes ERANGE when the result overflows, or is tiny and inexact, and
 * is not changed otherwise; the exceptions are those of zfp_round_pack.  A
 * NaN is quiet with the sign of the text, whatever the n-char-sequence says.
 */
ZFP_HIDDEN struct zfp_bits float_parse_text(const struct zfp_format *format, int mode, const char *text, char **end, uint32_t *workspace, size_t limbs);

#endif
