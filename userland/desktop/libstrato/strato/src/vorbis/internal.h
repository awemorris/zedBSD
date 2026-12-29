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

/* Maximum total bytes allowed across vendor and user comment strings (64 KiB). */
#define STRATO_VORBIS_MAX_COMMENT_BYTES	(64U * 1024U)

/* Allowed Vorbis I blocksize bounds (powers of 2 from 64 to 8192). */
#define STRATO_VORBIS_MIN_BLOCKSIZE	64U
#define STRATO_VORBIS_MAX_BLOCKSIZE	8192U

/* Maximum number of X coordinates in a Floor 1 configuration. */
#define STRATO_VORBIS_FLOOR1_MAX_VALUES	65U

/* Internal error codes returned by header and packet decoders. */
#define STRATO_VORBIS_ERR_CORRUPT	(-1)
#define STRATO_VORBIS_ERR_UNSUPPORTED	(-2)
#define STRATO_VORBIS_ERR_NOMEM		(-3)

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
 * Floor type 0 configuration parameters decoded from the setup header.
 */
struct strato_vorbis_floor0 {
	uint8_t order;
	uint16_t rate;
	uint16_t bark_map_size;
	uint8_t amplitude_bits;
	uint8_t amplitude_offset;
	uint8_t number_of_books;
	uint8_t book_list[16];
};

/*
 * Floor type 1 configuration parameters decoded from the setup header.
 */
struct strato_vorbis_floor1 {
	uint8_t partitions;
	uint8_t partition_class_list[31];
	uint8_t class_count;
	uint8_t class_dimensions[16];
	uint8_t class_subclasses[16];
	uint8_t class_masterbooks[16];
	int16_t subclass_books[16][8];
	uint8_t multiplier;
	uint8_t rangebits;
	uint8_t values;
	uint16_t x_list[STRATO_VORBIS_FLOOR1_MAX_VALUES];
};

/*
 * Unified Vorbis I floor configuration for floor types 0 and 1.
 */
struct strato_vorbis_floor {
	uint16_t type;
	struct strato_vorbis_floor0 f0;
	struct strato_vorbis_floor1 f1;
};

/*
 * Vorbis I residue configuration for residue types 0, 1, and 2.
 */
struct strato_vorbis_residue {
	uint16_t type;
	uint32_t begin;
	uint32_t end;
	uint32_t partition_size;
	uint8_t classifications;
	uint8_t classbook;
	uint8_t cascade[64];
	int16_t books[64][8];
};

/*
 * Vorbis I channel mapping type 0 configuration.
 */
struct strato_vorbis_mapping {
	uint16_t type;
	uint8_t submaps;
	uint16_t coupling_steps;
	uint8_t *coupling_mag;
	uint8_t *coupling_ang;
	uint8_t mux[2];
	uint8_t submap_floor[16];
	uint8_t submap_residue[16];
};

/*
 * Vorbis I frame decode mode selecting blockflag and channel mapping.
 */
struct strato_vorbis_mode {
	uint8_t blockflag;
	uint16_t windowtype;
	uint16_t transformtype;
	uint8_t mapping;
};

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

	/* Header decode state flags. */
	int id_read;
	int comment_read;
	int setup_read;

	/* Stream properties from the identification header. */
	uint8_t channels;
	uint32_t rate;
	int32_t bitrate_max;
	int32_t bitrate_nominal;
	int32_t bitrate_min;
	uint16_t blocksize_0;
	uint16_t blocksize_1;

	/* Metadata strings from the comment header. */
	char *vendor;
	char **comments;
	uint32_t comment_count;

	/* Codec tables from the setup header. */
	struct strato_vorbis_codebook *codebooks;
	uint16_t codebook_count;
	struct strato_vorbis_floor *floors;
	uint16_t floor_count;
	struct strato_vorbis_residue *residues;
	uint16_t residue_count;
	struct strato_vorbis_mapping *mappings;
	uint16_t mapping_count;
	struct strato_vorbis_mode *modes;
	uint16_t mode_count;

	/* Preallocated scratch buffers for residue decoding. */
	uint8_t *residue_class_buf;
	float *residue_temp_buf;
	size_t residue_scratch_cap;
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
 * Returns the 1-based position of the highest set bit in x (0 if x == 0).
 */
unsigned
strato_vorbis_ilog(
	uint32_t x);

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

/*
 * Reads and validates one Vorbis I floor configuration from bit reader b.
 *
 * Returns 0 on success or a negative error code on malformed input.
 */
int
strato_vorbis_floor_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_floor *fl);

/*
 * Releases any resources owned by a floor configuration and clears its fields.
 */
void
strato_vorbis_floor_cleanup(
	struct strato_vorbis_floor *fl);

/*
 * Reads and validates one Vorbis I residue configuration from bit reader b.
 *
 * Returns 0 on success or a negative error code on malformed input.
 */
int
strato_vorbis_residue_read(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_residue *r);

/*
 * Releases any resources owned by a residue configuration and clears its fields.
 */
void
strato_vorbis_residue_cleanup(
	struct strato_vorbis_residue *r);

/*
 * Decodes residue vectors for ch channels at the given blocksize into out.
 *
 * Returns 0 on success (including nominal end-of-packet truncation) or a
 * negative error code on invalid configuration or state.
 */
int
strato_vorbis_residue_decode(
	struct strato_vorbis *v,
	const struct strato_vorbis_residue *r,
	struct strato_vorbis_bits *b,
	float **out,
	const int *do_not_decode,
	unsigned ch,
	unsigned blocksize);

/*
 * Decodes the Vorbis identification header packet into stream state v.
 *
 * Returns 0 on success or a negative error code on invalid or unsupported input.
 */
int
strato_vorbis_read_id_header(
	struct strato_vorbis *v,
	const unsigned char *data,
	size_t size);

/*
 * Decodes the Vorbis comment header packet into stream state v.
 *
 * Returns 0 on success or a negative error code on invalid input.
 */
int
strato_vorbis_read_comment_header(
	struct strato_vorbis *v,
	const unsigned char *data,
	size_t size);

/*
 * Decodes the Vorbis setup header packet into stream state v.
 *
 * Returns 0 on success or a negative error code on invalid input.
 */
int
strato_vorbis_read_setup_header(
	struct strato_vorbis *v,
	const unsigned char *data,
	size_t size);

/*
 * Reads and decodes the three mandatory Vorbis header packets from v->ogg.
 *
 * Returns 0 on success or a negative error code on failure.
 */
int
strato_vorbis_read_headers(
	struct strato_vorbis *v);

/*
 * Releases all header-derived tables, strings, and scratch buffers in v.
 */
void
strato_vorbis_setup_cleanup(
	struct strato_vorbis *v);

#endif
