/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Ogg page and packet framer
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

#ifndef STRATOHAL_VORBIS_OGG_H
#define STRATOHAL_VORBIS_OGG_H

#include "vorbis.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Ogg logical bitstream demultiplexer for a single Vorbis stream.
 *
 * Reads input in 4 KiB chunks, validates page CRCs using a per-instance
 * lookup table, skips foreign serials in multiplexed streams, stops at
 * the first stream's EOS, and assembles packets up to 1 MiB.
 */
struct strato_ogg {
	strato_vorbis_read read_fn;
	void *read_ctx;
	struct strato_vorbis *mem;

	/* Per-instance Ogg CRC-32 table (polynomial 0x04c11db7, unreflected). */
	uint32_t crc_table[256];

	/* Stream lookahead buffer holding at least one maximum-size page plus 4 KiB. */
	unsigned char *buf;
	size_t buf_cap;
	size_t buf_pos;
	size_t buf_len;
	int eof;

	/* Current valid page state inside buf[buf_pos .. buf_pos + page_size). */
	int have_page;
	size_t page_size;
	size_t body_offset;
	unsigned char page_flags;
	uint8_t page_segments;
	int64_t page_granule;
	uint8_t seg_table[255];
	unsigned seg_idx;
	int last_pkt_seg;

	/* Logical stream selection and sequence tracking. */
	int have_serial;
	uint32_t serial;
	uint32_t expected_seq;
	unsigned empty_pages;
	unsigned long packets_out;

	/* Packet assembly buffer (up to 1 MiB). */
	unsigned char *packet_buf;
	size_t packet_cap;
	size_t packet_len;
	int in_packet;
	int resync_packet;

	/* Sticky terminal states: eos after end-of-stream, error on corruption. */
	int eos;
	int error;
};

/*
 * Initializes an Ogg reader with a sequential input callback and allocator context.
 *
 * Returns 0 on success or -1 on allocation or parameter failure.
 */
int
strato_ogg_init(
	struct strato_ogg *ogg,
	strato_vorbis_read read_fn,
	void *read_ctx,
	struct strato_vorbis *mem);

/*
 * Releases buffers allocated by an Ogg reader.
 */
void
strato_ogg_cleanup(
	struct strato_ogg *ogg);

/*
 * Reads the next complete packet from the first logical Ogg stream.
 *
 * Returns 1 when a packet is produced, 0 at end of stream, or -1 on error.
 */
int
strato_ogg_packet(
	struct strato_ogg *ogg,
	const unsigned char **data,
	size_t *size,
	int64_t *granule,
	int *last);

#endif
