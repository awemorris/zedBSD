/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HPACK's integers, strings, static table, dynamic tables, decoder and
 * encoder (net/hpack.h).  The Huffman code is in hpack-huffman.c.
 */

#include "net/hpack.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * One entry of a dynamic table: its name and value in one allocation of
 * name_length + value_length octets (bytes, the name first), owned by the
 * table that holds the entry (or, during an encoder's block, by the undo
 * record that holds an evicted one).
 */
struct hpack_entry {
	uint8_t *bytes;
	uint32_t name_length;
	uint32_t value_length;
};

/*
 * Starts a decoder whose dynamic table may hold up to limit octets.
 */
int
hpack_decoder_init(
	struct hpack_decoder *decoder,
	size_t limit)
{
	UNUSED_PARAMETER(decoder);
	UNUSED_PARAMETER(limit);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Frees what a decoder holds.
 */
void
hpack_decoder_release(
	struct hpack_decoder *decoder)
{
	UNUSED_PARAMETER(decoder);
}

/*
 * Decodes one whole field block into its fields.
 */
int
hpack_decode_block(
	struct hpack_decoder *decoder,
	const uint8_t *block,
	size_t size,
	size_t list_limit,
	struct wb_buffer *scratch,
	hpack_sink sink,
	void *context)
{
	UNUSED_PARAMETER(decoder);
	UNUSED_PARAMETER(block);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(list_limit);
	UNUSED_PARAMETER(scratch);
	UNUSED_PARAMETER(sink);
	UNUSED_PARAMETER(context);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Starts an encoder whose own dynamic table holds up to size octets.
 */
int
hpack_encoder_init(
	struct hpack_encoder *encoder,
	size_t size)
{
	UNUSED_PARAMETER(encoder);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Frees what an encoder holds.
 */
void
hpack_encoder_release(
	struct hpack_encoder *encoder)
{
	UNUSED_PARAMETER(encoder);
}

/*
 * Takes the peer decoder's table size limit.
 */
void
hpack_encoder_set_peer_limit(
	struct hpack_encoder *encoder,
	size_t limit)
{
	UNUSED_PARAMETER(encoder);
	UNUSED_PARAMETER(limit);
}

/*
 * Sets how the encoder codes its string literals.
 */
void
hpack_encoder_set_huffman(
	struct hpack_encoder *encoder,
	int mode)
{
	UNUSED_PARAMETER(encoder);
	UNUSED_PARAMETER(mode);
}

/*
 * Appends one field block's representations.
 */
int
hpack_encode_block(
	struct hpack_encoder *encoder,
	const struct hpack_field *fields,
	size_t count,
	struct wb_buffer *out)
{
	UNUSED_PARAMETER(encoder);
	UNUSED_PARAMETER(fields);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Makes the pending block final.
 */
void
hpack_encoder_commit(
	struct hpack_encoder *encoder)
{
	UNUSED_PARAMETER(encoder);
}

/*
 * Undoes the pending block.
 */
void
hpack_encoder_rollback(
	struct hpack_encoder *encoder)
{
	UNUSED_PARAMETER(encoder);
}
