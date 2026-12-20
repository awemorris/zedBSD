/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared pieces of the regular expression matcher.
 */

#include "src/libc/regex/rx-base.h"

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_bits_init(struct zed_rx_bits *bits, size_t count)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
	(void)count;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_bits_free(struct zed_rx_bits *bits)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_bits_clear(struct zed_rx_bits *bits)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_bits_set(struct zed_rx_bits *bits, size_t index)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
	(void)index;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_bits_test(const struct zed_rx_bits *bits, size_t index)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
	(void)index;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_bits_and(struct zed_rx_bits *out, const struct zed_rx_bits *other)
{
	/* The arguments are not used until the function is written. */
	(void)out;
	(void)other;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_bits_copy(struct zed_rx_bits *out, const struct zed_rx_bits *in)
{
	/* The arguments are not used until the function is written. */
	(void)out;
	(void)in;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_bits_clear_range(struct zed_rx_bits *bits, size_t low, size_t high)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
	(void)low;
	(void)high;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_bits_highest_both(const struct zed_rx_bits *left,
		const struct zed_rx_bits *right, size_t low, size_t high, size_t *index)
{
	/* The arguments are not used until the function is written. */
	(void)left;
	(void)right;
	(void)low;
	(void)high;
	(void)index;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_bits_lowest_both(const struct zed_rx_bits *left,
		const struct zed_rx_bits *right, size_t low, size_t high, size_t *index)
{
	/* The arguments are not used until the function is written. */
	(void)left;
	(void)right;
	(void)low;
	(void)high;
	(void)index;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_bits_highest(const struct zed_rx_bits *bits, size_t low, size_t high,
		size_t *index)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
	(void)low;
	(void)high;
	(void)index;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_bits_lowest(const struct zed_rx_bits *bits, size_t low, size_t high,
		size_t *index)
{
	/* The arguments are not used until the function is written. */
	(void)bits;
	(void)low;
	(void)high;
	(void)index;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
zed_rx_code
__zed_rx_fold_lower(zed_rx_code code)
{
	/* The arguments are not used until the function is written. */
	(void)code;

	/* Reports 0, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
zed_rx_code
__zed_rx_fold_upper(zed_rx_code code)
{
	/* The arguments are not used until the function is written. */
	(void)code;

	/* Reports 0, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_same(zed_rx_code left, zed_rx_code right, int icase)
{
	/* The arguments are not used until the function is written. */
	(void)left;
	(void)right;
	(void)icase;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_is_word(zed_rx_code code)
{
	/* The arguments are not used until the function is written. */
	(void)code;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
size_t
__zed_rx_decode(const char *bytes, size_t available, zed_rx_code *code)
{
	/* The arguments are not used until the function is written. */
	(void)bytes;
	(void)available;
	(void)code;

	/* Reports 0, as the function is not written yet. */
	return 0;
}
