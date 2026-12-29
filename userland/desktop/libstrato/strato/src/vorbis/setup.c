/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis identification, comment, and setup header decoder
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

/*
 * Vorbis I specification sections 4.2 and 5 header decoder covering the
 * identification, comment, and setup packets.
 */

#include "internal.h"

#include <stdlib.h>
#include <string.h>

/* Vorbis header packet type tags from specification section 4.2.1. */
#define VORBIS_PACKET_ID	1U
#define VORBIS_PACKET_COMMENT	3U
#define VORBIS_PACKET_SETUP	5U

static int setup_read_common_header(struct strato_vorbis_bits *b, unsigned expected_type);
static int setup_read_string(struct strato_vorbis *v, struct strato_vorbis_bits *b, size_t len, char **out);
static int setup_read_mapping(struct strato_vorbis *v, struct strato_vorbis_bits *b, struct strato_vorbis_mapping *m);
static int setup_read_modes(struct strato_vorbis *v, struct strato_vorbis_bits *b);
static int setup_fail(struct strato_vorbis *v, int code);

/*
 * Returns the 1-based position of the highest set bit in x (0 if x == 0).
 */
unsigned
strato_vorbis_ilog(
	uint32_t x)
{
	unsigned bits;

	/* Shifts right until all set bits are counted. */
	bits = 0U;
	while (x > 0U) {
		bits++;
		x >>= 1U;
	}

	/* Succeeded: returns the bit width. */
	return bits;
}

/*
 * Decodes the Vorbis identification header packet into stream state v.
 *
 * Returns 0 on success or a negative error code on invalid or unsupported input.
 */
int
strato_vorbis_read_id_header(
	struct strato_vorbis *v,
	const unsigned char *data,
	size_t size)
{
	struct strato_vorbis_bits b;
	uint32_t version;
	uint32_t channels;
	uint32_t rate;
	uint32_t br_max;
	uint32_t br_nom;
	uint32_t br_min;
	uint32_t bs0_exp;
	uint32_t bs1_exp;
	uint32_t bs0;
	uint32_t bs1;
	uint32_t framing;
	int overrun;
	int rc;

	/* Rejects invalid pointers or a stream already in sticky error state. */
	if (v == NULL || data == NULL || v->error != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Rejects duplicate identification headers. */
	if (v->id_read != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Verifies packet type 1 and the "vorbis" signature. */
	strato_vorbis_bits_init(&b, data, size);
	rc = setup_read_common_header(&b, VORBIS_PACKET_ID);
	if (rc != 0)
		return setup_fail(v, rc);

	/* Reads version, channel count, and sampling rate. */
	version = strato_vorbis_bits_read(&b, 32U);
	channels = strato_vorbis_bits_read(&b, 8U);
	rate = strato_vorbis_bits_read(&b, 32U);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Enforces Vorbis I version 0 and mono/stereo channels (1..2). */
	if (version != 0U)
		return setup_fail(v, STRATO_VORBIS_ERR_UNSUPPORTED);

	if (channels == 0U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	if (channels > 2U)
		return setup_fail(v, STRATO_VORBIS_ERR_UNSUPPORTED);

	if (rate == 0U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Reads nominal bitrate metadata, blocksize exponents, and framing bit. */
	br_max = strato_vorbis_bits_read(&b, 32U);
	br_nom = strato_vorbis_bits_read(&b, 32U);
	br_min = strato_vorbis_bits_read(&b, 32U);
	bs0_exp = strato_vorbis_bits_read(&b, 4U);
	bs1_exp = strato_vorbis_bits_read(&b, 4U);
	framing = strato_vorbis_bits_read(&b, 1U);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0 || framing != 1U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Validates blocksize exponents (6..13 -> 64..8192) and bs0 <= bs1. */
	if (bs0_exp < 6U || bs0_exp > 13U || bs1_exp < 6U || bs1_exp > 13U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	if (bs0_exp > bs1_exp)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	bs0 = 1U << bs0_exp;
	bs1 = 1U << bs1_exp;

	/* Stores validated stream properties in the decoder state. */
	v->channels = (uint8_t)channels;
	v->rate = rate;
	v->bitrate_max = (int32_t)br_max;
	v->bitrate_nominal = (int32_t)br_nom;
	v->bitrate_min = (int32_t)br_min;
	v->blocksize_0 = (uint16_t)bs0;
	v->blocksize_1 = (uint16_t)bs1;
	v->id_read = 1;

	/* Succeeded: identification header is valid. */
	return 0;
}

/*
 * Decodes the Vorbis comment header packet into stream state v.
 *
 * Returns 0 on success or a negative error code on invalid input.
 */
int
strato_vorbis_read_comment_header(
	struct strato_vorbis *v,
	const unsigned char *data,
	size_t size)
{
	struct strato_vorbis_bits b;
	uint32_t vendor_len;
	uint32_t list_len;
	uint32_t comment_len;
	uint32_t framing;
	uint32_t i;
	size_t total_bytes;
	size_t avail_bytes;
	int overrun;
	int rc;

	/* Rejects invalid pointers or a stream already in sticky error state. */
	if (v == NULL || data == NULL || v->error != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Requires identification header first and rejects duplicate comment headers. */
	if (v->id_read == 0 || v->comment_read != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Verifies packet type 3 and the "vorbis" signature. */
	strato_vorbis_bits_init(&b, data, size);
	rc = setup_read_common_header(&b, VORBIS_PACKET_COMMENT);
	if (rc != 0)
		return setup_fail(v, rc);

	/* Reads and bounds-checks the vendor string length. */
	vendor_len = strato_vorbis_bits_read(&b, 32U);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	avail_bytes = strato_vorbis_bits_left(&b) / 8U;
	if ((size_t)vendor_len > avail_bytes ||
	    (size_t)vendor_len > STRATO_VORBIS_MAX_COMMENT_BYTES)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	total_bytes = (size_t)vendor_len;

	/* Allocates and copies the NUL-terminated vendor string. */
	rc = setup_read_string(v, &b, (size_t)vendor_len, &v->vendor);
	if (rc != 0)
		return setup_fail(v, rc);

	/* Reads and bounds-checks the user comment list count. */
	list_len = strato_vorbis_bits_read(&b, 32U);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	avail_bytes = strato_vorbis_bits_left(&b) / 8U;
	if ((size_t)list_len > avail_bytes / 4U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Allocates pointer table when user comments are present. */
	if (list_len > 0U) {
		v->comments = strato_vorbis_alloc(v, (size_t)list_len, sizeof(*v->comments));
		if (v->comments == NULL)
			return setup_fail(v, STRATO_VORBIS_ERR_NOMEM);
	}

	/* Reads each user comment within remaining bytes and the 64 KiB cap. */
	for (i = 0U; i < list_len; i++) {
		comment_len = strato_vorbis_bits_read(&b, 32U);
		overrun = strato_vorbis_bits_overrun(&b);
		if (overrun != 0)
			return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

		avail_bytes = strato_vorbis_bits_left(&b) / 8U;
		if ((size_t)comment_len > avail_bytes)
			return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

		if ((size_t)comment_len > STRATO_VORBIS_MAX_COMMENT_BYTES - total_bytes)
			return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

		total_bytes += (size_t)comment_len;

		rc = setup_read_string(v, &b, (size_t)comment_len, &v->comments[i]);
		if (rc != 0)
			return setup_fail(v, rc);

		v->comment_count = i + 1U;
	}

	/* Verifies the mandatory framing bit at the end of the comment packet. */
	framing = strato_vorbis_bits_read(&b, 1U);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0 || framing != 1U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	v->comment_read = 1;

	/* Succeeded: comment metadata is loaded. */
	return 0;
}

/*
 * Decodes the Vorbis setup header packet into stream state v.
 *
 * Returns 0 on success or a negative error code on invalid input.
 */
int
strato_vorbis_read_setup_header(
	struct strato_vorbis *v,
	const unsigned char *data,
	size_t size)
{
	struct strato_vorbis_bits b;
	uint32_t cb_count;
	uint32_t time_count;
	uint32_t time_type;
	uint32_t fl_count;
	uint32_t res_count;
	uint32_t map_count;
	uint32_t framing;
	uint32_t i;
	int overrun;
	int rc;

	/* Rejects invalid pointers or a stream already in sticky error state. */
	if (v == NULL || data == NULL || v->error != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Requires prior id/comment headers and rejects duplicate setup headers. */
	if (v->id_read == 0 || v->comment_read == 0 || v->setup_read != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	/* Verifies packet type 5 and the "vorbis" signature. */
	strato_vorbis_bits_init(&b, data, size);
	rc = setup_read_common_header(&b, VORBIS_PACKET_SETUP);
	if (rc != 0)
		return setup_fail(v, rc);

	/* Reads codebook count (1..256) and decodes each codebook. */
	cb_count = strato_vorbis_bits_read(&b, 8U) + 1U;
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	v->codebooks = strato_vorbis_alloc(v, (size_t)cb_count, sizeof(*v->codebooks));
	if (v->codebooks == NULL)
		return setup_fail(v, STRATO_VORBIS_ERR_NOMEM);

	for (i = 0U; i < cb_count; i++) {
		rc = strato_codebook_read(v, &b, &v->codebooks[i]);
		if (rc != 0)
			return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

		v->codebook_count = (uint16_t)(i + 1U);
	}

	/* Reads time-domain transform placeholders and enforces value 0. */
	time_count = strato_vorbis_bits_read(&b, 6U) + 1U;
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	for (i = 0U; i < time_count; i++) {
		time_type = strato_vorbis_bits_read(&b, 16U);
		overrun = strato_vorbis_bits_overrun(&b);
		if (overrun != 0 || time_type != 0U)
			return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);
	}

	/* Reads floor count (1..64) and parses each floor configuration. */
	fl_count = strato_vorbis_bits_read(&b, 6U) + 1U;
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	v->floors = strato_vorbis_alloc(v, (size_t)fl_count, sizeof(*v->floors));
	if (v->floors == NULL)
		return setup_fail(v, STRATO_VORBIS_ERR_NOMEM);

	for (i = 0U; i < fl_count; i++) {
		rc = strato_vorbis_floor_read(v, &b, &v->floors[i]);
		if (rc != 0)
			return setup_fail(v, rc);

		v->floor_count = (uint16_t)(i + 1U);
	}

	/* Reads residue count (1..64) and parses each residue configuration. */
	res_count = strato_vorbis_bits_read(&b, 6U) + 1U;
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	v->residues = strato_vorbis_alloc(v, (size_t)res_count, sizeof(*v->residues));
	if (v->residues == NULL)
		return setup_fail(v, STRATO_VORBIS_ERR_NOMEM);

	for (i = 0U; i < res_count; i++) {
		rc = strato_vorbis_residue_read(v, &b, &v->residues[i]);
		if (rc != 0)
			return setup_fail(v, rc);

		v->residue_count = (uint16_t)(i + 1U);
	}

	/* Reads mapping count (1..64) and parses each channel mapping. */
	map_count = strato_vorbis_bits_read(&b, 6U) + 1U;
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	v->mappings = strato_vorbis_alloc(v, (size_t)map_count, sizeof(*v->mappings));
	if (v->mappings == NULL)
		return setup_fail(v, STRATO_VORBIS_ERR_NOMEM);

	for (i = 0U; i < map_count; i++) {
		rc = setup_read_mapping(v, &b, &v->mappings[i]);
		if (rc != 0)
			return setup_fail(v, rc);

		v->mapping_count = (uint16_t)(i + 1U);
	}

	/* Reads and validates all frame decode modes. */
	rc = setup_read_modes(v, &b);
	if (rc != 0)
		return setup_fail(v, rc);

	/* Verifies the mandatory trailing setup framing bit. */
	framing = strato_vorbis_bits_read(&b, 1U);
	overrun = strato_vorbis_bits_overrun(&b);
	if (overrun != 0 || framing != 1U)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	v->setup_read = 1;

	/* Succeeded: all codec setup structures are ready. */
	return 0;
}

/*
 * Reads and decodes the three mandatory Vorbis header packets from v->ogg.
 *
 * Returns 0 on success or a negative error code on failure.
 */
int
strato_vorbis_read_headers(
	struct strato_vorbis *v)
{
	const unsigned char *pkt_data;
	size_t pkt_size;
	int64_t granule;
	int last;
	int ogg_rc;
	int rc;

	/* Rejects invalid stream state or a stream already in error. */
	if (v == NULL || v->error != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Fetches and parses packet 1: identification header. */
	ogg_rc = strato_ogg_packet(&v->ogg, &pkt_data, &pkt_size, &granule, &last);
	if (ogg_rc != 1)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	rc = strato_vorbis_read_id_header(v, pkt_data, pkt_size);
	if (rc != 0)
		return rc;

	/* Fetches and parses packet 2: comment header. */
	ogg_rc = strato_ogg_packet(&v->ogg, &pkt_data, &pkt_size, &granule, &last);
	if (ogg_rc != 1)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	rc = strato_vorbis_read_comment_header(v, pkt_data, pkt_size);
	if (rc != 0)
		return rc;

	/* Fetches and parses packet 3: setup header. */
	ogg_rc = strato_ogg_packet(&v->ogg, &pkt_data, &pkt_size, &granule, &last);
	if (ogg_rc != 1)
		return setup_fail(v, STRATO_VORBIS_ERR_CORRUPT);

	rc = strato_vorbis_read_setup_header(v, pkt_data, pkt_size);
	if (rc != 0)
		return rc;

	/* Succeeded: all three Vorbis header packets were decoded. */
	return 0;
}

/*
 * Releases all header-derived tables, strings, and scratch buffers in v.
 */
void
strato_vorbis_setup_cleanup(
	struct strato_vorbis *v)
{
	uint32_t i;

	/* Allows NULL to be cleaned up safely. */
	if (v == NULL)
		return;

	/* Frees vendor and user comment strings. */
	free(v->vendor);
	v->vendor = NULL;
	if (v->comments != NULL) {
		for (i = 0U; i < v->comment_count; i++)
			free(v->comments[i]);

		free(v->comments);
		v->comments = NULL;
	}
	v->comment_count = 0U;

	/* Cleans up codebooks and frees the codebook array. */
	if (v->codebooks != NULL) {
		for (i = 0U; i < (uint32_t)v->codebook_count; i++)
			strato_codebook_cleanup(&v->codebooks[i]);

		free(v->codebooks);
		v->codebooks = NULL;
	}
	v->codebook_count = 0U;

	/* Cleans up floors and frees the floor array. */
	if (v->floors != NULL) {
		for (i = 0U; i < (uint32_t)v->floor_count; i++)
			strato_vorbis_floor_cleanup(&v->floors[i]);

		free(v->floors);
		v->floors = NULL;
	}
	v->floor_count = 0U;

	/* Cleans up residues and frees the residue array. */
	if (v->residues != NULL) {
		for (i = 0U; i < (uint32_t)v->residue_count; i++)
			strato_vorbis_residue_cleanup(&v->residues[i]);

		free(v->residues);
		v->residues = NULL;
	}
	v->residue_count = 0U;

	/* Frees mapping coupling tables and the mapping array. */
	if (v->mappings != NULL) {
		for (i = 0U; i < (uint32_t)v->mapping_count; i++) {
			free(v->mappings[i].coupling_mag);
			free(v->mappings[i].coupling_ang);
		}

		free(v->mappings);
		v->mappings = NULL;
	}
	v->mapping_count = 0U;

	/* Frees modes and residue scratch buffers. */
	free(v->modes);
	v->modes = NULL;
	v->mode_count = 0U;

	free(v->residue_class_buf);
	v->residue_class_buf = NULL;
	free(v->residue_temp_buf);
	v->residue_temp_buf = NULL;
	v->residue_scratch_cap = 0U;
}

/* Verifies the 1-byte packet type and 6-byte "vorbis" magic string. */
static int
setup_read_common_header(
	struct strato_vorbis_bits *b,
	unsigned expected_type)
{
	static const unsigned char vorbis_magic[6] = {
		0x76U, 0x6fU, 0x72U, 0x62U, 0x69U, 0x73U
	};
	uint32_t pkt_type;
	uint32_t ch;
	unsigned i;
	int overrun;

	/* Reads and matches the packet type byte. */
	pkt_type = strato_vorbis_bits_read(b, 8U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || pkt_type != expected_type)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Reads and verifies each of the six "vorbis" signature octets. */
	for (i = 0U; i < 6U; i++) {
		ch = strato_vorbis_bits_read(b, 8U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0 || ch != (uint32_t)vorbis_magic[i])
			return STRATO_VORBIS_ERR_CORRUPT;
	}

	/* Succeeded: common Vorbis header signature matched. */
	return 0;
}

/* Allocates and reads a len-byte string, always appending a NUL terminator. */
static int
setup_read_string(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	size_t len,
	char **out)
{
	char *buf;
	size_t i;
	uint32_t ch;
	int overrun;

	/* Allocates len + 1 bytes within the per-stream 8 MiB budget. */
	buf = strato_vorbis_alloc(v, len + 1U, sizeof(char));
	if (buf == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Reads each octet; any embedded NUL naturally terminates the C string. */
	for (i = 0U; i < len; i++) {
		ch = strato_vorbis_bits_read(b, 8U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0) {
			free(buf);
			return STRATO_VORBIS_ERR_CORRUPT;
		}

		buf[i] = (char)(unsigned char)ch;
	}

	buf[len] = '\0';
	*out = buf;

	/* Succeeded: string buffer populated and NUL-terminated. */
	return 0;
}

/* Reads and validates one channel mapping type 0 configuration. */
static int
setup_read_mapping(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b,
	struct strato_vorbis_mapping *m)
{
	uint32_t map_type;
	uint32_t submap_flag;
	uint32_t submaps;
	uint32_t coupling_flag;
	uint32_t coupling_steps;
	uint32_t reserved;
	uint32_t mux;
	uint32_t fl_idx;
	uint32_t res_idx;
	uint32_t mag;
	uint32_t ang;
	unsigned ch_bits;
	uint32_t i;
	int overrun;

	/* Clears the mapping structure before reading. */
	memset(m, 0, sizeof(*m));

	/* Reads and validates mapping type 0. */
	map_type = strato_vorbis_bits_read(b, 16U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || map_type != 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Reads submap count (1..16). */
	submap_flag = strato_vorbis_bits_read(b, 1U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (submap_flag != 0U) {
		submaps = strato_vorbis_bits_read(b, 4U) + 1U;
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;
	} else {
		submaps = 1U;
	}

	/* Reads coupling step count (0..256). */
	coupling_flag = strato_vorbis_bits_read(b, 1U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	if (coupling_flag != 0U) {
		coupling_steps = strato_vorbis_bits_read(b, 8U) + 1U;
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;
	} else {
		coupling_steps = 0U;
	}

	m->type = 0U;
	m->submaps = (uint8_t)submaps;
	m->coupling_steps = (uint16_t)coupling_steps;

	/* Reads and validates coupling magnitude/angle channel pairs. */
	if (coupling_steps > 0U) {
		m->coupling_mag = strato_vorbis_alloc(v, (size_t)coupling_steps, sizeof(uint8_t));
		if (m->coupling_mag == NULL)
			return STRATO_VORBIS_ERR_NOMEM;

		m->coupling_ang = strato_vorbis_alloc(v, (size_t)coupling_steps, sizeof(uint8_t));
		if (m->coupling_ang == NULL)
			return STRATO_VORBIS_ERR_NOMEM;

		ch_bits = strato_vorbis_ilog((uint32_t)v->channels - 1U);
		for (i = 0U; i < coupling_steps; i++) {
			mag = strato_vorbis_bits_read(b, ch_bits);
			ang = strato_vorbis_bits_read(b, ch_bits);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0)
				return STRATO_VORBIS_ERR_CORRUPT;

			if (mag >= (uint32_t)v->channels ||
			    ang >= (uint32_t)v->channels ||
			    mag == ang)
				return STRATO_VORBIS_ERR_CORRUPT;

			m->coupling_mag[i] = (uint8_t)mag;
			m->coupling_ang[i] = (uint8_t)ang;
		}
	}

	/* Enforces the 2-bit reserved field to be zero per Vorbis I section 5.1.1. */
	reserved = strato_vorbis_bits_read(b, 2U);
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0 || reserved != 0U)
		return STRATO_VORBIS_ERR_CORRUPT;

	/* Reads per-channel 4-bit submap multiplex indices when submaps > 1. */
	if (submaps > 1U) {
		for (i = 0U; i < (uint32_t)v->channels; i++) {
			mux = strato_vorbis_bits_read(b, 4U);
			overrun = strato_vorbis_bits_overrun(b);
			if (overrun != 0 || mux >= submaps)
				return STRATO_VORBIS_ERR_CORRUPT;

			m->mux[i] = (uint8_t)mux;
		}
	}

	/* Reads unused time placeholder plus floor and residue indices per submap. */
	for (i = 0U; i < submaps; i++) {
		(void)strato_vorbis_bits_read(b, 8U);
		fl_idx = strato_vorbis_bits_read(b, 8U);
		res_idx = strato_vorbis_bits_read(b, 8U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		if (fl_idx >= (uint32_t)v->floor_count ||
		    res_idx >= (uint32_t)v->residue_count)
			return STRATO_VORBIS_ERR_CORRUPT;

		m->submap_floor[i] = (uint8_t)fl_idx;
		m->submap_residue[i] = (uint8_t)res_idx;
	}

	/* Succeeded: mapping configuration is valid. */
	return 0;
}

/* Reads and validates the array of Vorbis frame decode modes. */
static int
setup_read_modes(
	struct strato_vorbis *v,
	struct strato_vorbis_bits *b)
{
	uint32_t mode_count;
	uint32_t blockflag;
	uint32_t windowtype;
	uint32_t transformtype;
	uint32_t mapping;
	uint32_t i;
	int overrun;

	/* Reads mode count (1..64) and allocates the mode table. */
	mode_count = strato_vorbis_bits_read(b, 6U) + 1U;
	overrun = strato_vorbis_bits_overrun(b);
	if (overrun != 0)
		return STRATO_VORBIS_ERR_CORRUPT;

	v->modes = strato_vorbis_alloc(v, (size_t)mode_count, sizeof(*v->modes));
	if (v->modes == NULL)
		return STRATO_VORBIS_ERR_NOMEM;

	/* Reads and validates each mode's window, transform, and mapping index. */
	for (i = 0U; i < mode_count; i++) {
		blockflag = strato_vorbis_bits_read(b, 1U);
		windowtype = strato_vorbis_bits_read(b, 16U);
		transformtype = strato_vorbis_bits_read(b, 16U);
		mapping = strato_vorbis_bits_read(b, 8U);
		overrun = strato_vorbis_bits_overrun(b);
		if (overrun != 0)
			return STRATO_VORBIS_ERR_CORRUPT;

		if (windowtype != 0U || transformtype != 0U)
			return STRATO_VORBIS_ERR_CORRUPT;

		if (mapping >= (uint32_t)v->mapping_count)
			return STRATO_VORBIS_ERR_CORRUPT;

		v->modes[i].blockflag = (uint8_t)blockflag;
		v->modes[i].windowtype = 0U;
		v->modes[i].transformtype = 0U;
		v->modes[i].mapping = (uint8_t)mapping;
		v->mode_count = (uint16_t)(i + 1U);
	}

	/* Succeeded: all mode entries are valid. */
	return 0;
}

/* Marks the stream as permanently failed and releases partial header state. */
static int
setup_fail(
	struct strato_vorbis *v,
	int code)
{
	/* Sets sticky error and frees any partially decoded header structures. */
	v->error = 1;
	strato_vorbis_setup_cleanup(v);

	/* Reports the caller-supplied negative error code. */
	return code;
}
