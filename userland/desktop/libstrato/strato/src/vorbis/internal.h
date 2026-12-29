/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Ogg Vorbis internal declarations
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#ifndef STRATOHAL_VORBIS_INTERNAL_H
#define STRATOHAL_VORBIS_INTERNAL_H

#include "vorbis.h"
#include "bits.h"
#include "ogg.h"

#include <stddef.h>
#include <stdint.h>

/* Maximum total memory allocated for a single Vorbis stream (8 MiB). */
#define STRATO_VORBIS_MAX_ALLOC		(8U * 1024U * 1024U)

/* Maximum size of a single assembled Ogg packet (1 MiB). */
#define STRATO_VORBIS_MAX_PACKET	(1024U * 1024U)

/* Maximum discarded bytes while searching for an Ogg capture pattern (64 KiB). */
#define STRATO_OGG_SYNC_LIMIT		(64U * 1024U)

/* Maximum consecutive empty Ogg pages before treating the stream as corrupt. */
#define STRATO_OGG_EMPTY_PAGE_LIMIT	1024U

/* Input chunk size passed to the read callback (4 KiB). */
#define STRATO_OGG_READ_CHUNK		4096U

/*
 * Decoder state for a single Vorbis stream.
 *
 * Tracks per-stream memory usage across all allocations so corrupt streams
 * cannot exceed STRATO_VORBIS_MAX_ALLOC.
 */
struct strato_vorbis {
	size_t mem_used;
	struct strato_ogg ogg;
	int error;
};

/*
 * Fast 8-bit direct lookup entry for short Huffman codewords (lengths 1..8).
 */
struct strato_vorbis_cb_fast {
	uint32_t entry;
	uint8_t len;
};

/*
 * Sorted entry for Huffman codewords longer than 8 bits (lengths 9..32).
 *
 * key holds the MSB-first codeword left-aligned in 32 bits so binary search
 * matches bit-reversed lookahead prefixes in ascending order.
 */
struct strato_vorbis_cb_entry {
	uint32_t key;
	uint32_t entry;
	uint8_t len;
};

/*
 * Decoded Vorbis I codebook holding Huffman tables and VQ lookup parameters.
 *
 * Lookup type 1 computes vector elements on demand from multiplicands instead
 * of pre-expanding an entries * dimensions table.
 */
struct strato_vorbis_codebook {
	uint32_t dimensions;
	uint32_t entries;
	unsigned lookup_type;
	unsigned sequence_p;
	unsigned single_entry;
	uint32_t single_index;
	size_t lookup_values;
	size_t sorted_count;
	float min_value;
	float delta_value;
	struct strato_vorbis_cb_fast *fast;
	struct strato_vorbis_cb_entry *sorted;
	uint16_t *multiplicands;
};

/*
 * Allocates zeroed memory for count elements of size bytes within the 8 MiB limit.
 *
 * Returns NULL on overflow, limit exceeded, or allocator failure.
 */
void *
strato_vorbis_alloc(
	struct strato_vorbis *v,
	size_t count,
	size_t size);

/*
 * Reads and validates one Vorbis I codebook from bit reader b.
 *
 * Returns 0 on success or -1 on malformed input or allocation failure.
 */
int
strato_codebook_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_codebook *cb);

/*
 * Releases all heap tables owned by a codebook and clears its fields.
 */
void
strato_codebook_cleanup(
	struct strato_vorbis_codebook *cb);

/*
 * Decodes the next Huffman symbol from bit reader b.
 *
 * Returns the non-negative entry index on success or -1 on bitstream overrun
 * or invalid codebook state.
 */
long
strato_codebook_scalar(
	const struct strato_vorbis_codebook *cb,
	struct strato_vorbis_bits *b);

/*
 * Decodes one VQ entry from bit reader b and stores or adds its vector to out.
 *
 * When add is non-zero, each decoded scalar is added to out[i]; otherwise it
 * overwrites out[i].  Returns 0 on success or -1 on error.
 */
int
strato_codebook_vector(
	const struct strato_vorbis_codebook *cb,
	struct strato_vorbis_bits *b,
	float *out,
	int add);

#endif
