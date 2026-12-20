/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HPACK's static Huffman code (net/hpack.h): the length, the encoding and
 * the decoding of a string.
 */

#include "net/hpack.h"

#include <errno.h>
#include <string.h>

/*
 * Counts the octets the Huffman code of a string takes.
 */
size_t
hpack_huffman_length(
	const uint8_t *bytes,
	size_t size)
{
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return 0;
}

/*
 * Appends the Huffman code of a string.
 */
int
hpack_huffman_encode(
	const uint8_t *bytes,
	size_t size,
	struct wb_buffer *out)
{
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Appends the octets a Huffman-coded string decodes to.
 */
int
hpack_huffman_decode(
	const uint8_t *bytes,
	size_t size,
	struct wb_buffer *out)
{
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}
