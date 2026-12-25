/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the constant tables of the fixed codes in the deflate source against
 * the codes derived from the rules: the lengths of RFC 1951, 3.2.6, the codes
 * of 3.2.2, the bits reversed (3.1.1).  The source is included, so that its
 * static tables are in reach.
 */

#include "../userland/base/libz/deflate.c"

#include <stdio.h>

#include "libz-bits.h"

static unsigned int reverse(unsigned int code, unsigned int length);

int
main(void)
{
	unsigned char lengths[288];
	unsigned int codes[288];
	unsigned int symbol;
	unsigned long failures;

	/* The literal/length lengths of 3.2.6 and their codes. */
	for (symbol = 0; symbol < 288; symbol++) {
		if (symbol < 144)
			lengths[symbol] = 8;
		else if (symbol < 256)
			lengths[symbol] = 9;
		else if (symbol < 280)
			lengths[symbol] = 7;
		else
			lengths[symbol] = 8;
	}
	test_codes(lengths, 288, codes);

	/* Both halves of the literal/length table. */
	failures = 0;
	for (symbol = 0; symbol < 288; symbol++) {
		if (deflate_fixed_literals.lengths[symbol] != lengths[symbol])
			failures++;
		if (deflate_fixed_literals.codes[symbol] != reverse(codes[symbol], lengths[symbol]))
			failures++;
	}

	/* The distance codes: 5 bits each, 30 of them used. */
	/* All 32 take part in the assignment, as 3.2.6 says. */
	for (symbol = 0; symbol < 32; symbol++)
		lengths[symbol] = 5;
	test_codes(lengths, 32, codes);

	/* The 30 the table holds. */
	for (symbol = 0; symbol < 30; symbol++) {
		if (deflate_fixed_distances.lengths[symbol] != 5)
			failures++;
		if (deflate_fixed_distances.codes[symbol] != reverse(codes[symbol], 5))
			failures++;
	}

	/* The verdict. */
	printf("deflate-tables: %lu failures\n", failures);
	if (failures != 0)
		return 1;

	/* Succeeded: the tables agree with the rules. */
	return 0;
}

/* Reverses the low length bits of a code. */
static unsigned int
reverse(
	unsigned int code,
	unsigned int length)
{
	unsigned int reversed;
	unsigned int at;

	/* Takes the bits from the low end. */
	reversed = 0;
	for (at = 0; at < length; at++)
		reversed |= ((code >> at) & 1u) << (length - 1u - at);

	/* Succeeded: the code in the order it is written. */
	return reversed;
}
