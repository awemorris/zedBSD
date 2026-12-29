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

/*
 * Ogg framing parser implementing RFC 3533 single-stream packet extraction
 * with bounded sync search, per-instance CRC-32 validation, foreign-serial
 * skipping, and post-header error resynchronization.
 */

#include "internal.h"

#include <stdlib.h>
#include <string.h>

/* Ogg page header flags defined in RFC 3533 section 6. */
#define OGG_FLAG_CONTINUED	0x01U
#define OGG_FLAG_BOS		0x02U
#define OGG_FLAG_EOS		0x04U
#define OGG_FLAG_RESERVED	0xf8U

/* Fixed Ogg header size before the segment table, and maximum full page size. */
#define OGG_FIXED_HDR_SIZE	27U
#define OGG_MAX_PAGE_SIZE	(27U + 255U + 255U * 255U)
#define OGG_BUF_CAP		(65536U + STRATO_OGG_READ_CHUNK)

static void ogg_build_crc_table(uint32_t *table);
static uint32_t ogg_crc32(const uint32_t *table, const unsigned char *page, size_t page_size);
static uint32_t ogg_read_u32_le(const unsigned char *p);
static int64_t ogg_read_i64_le(const unsigned char *p);
static int ogg_fill_buf(struct strato_ogg *ogg, size_t needed);
static void ogg_discard_partial(struct strato_ogg *ogg);
static int ogg_skip_sync_byte(struct strato_ogg *ogg, size_t *sync_discarded);
static int ogg_advance_next_page(struct strato_ogg *ogg);
static int ogg_accept_page(struct strato_ogg *ogg, const unsigned char *p, size_t header_size, size_t page_size);
static void ogg_fail(struct strato_ogg *ogg);

/*
 * Allocates zeroed memory for count elements of size bytes within the 8 MiB limit.
 */
void *
strato_vorbis_alloc(
	struct strato_vorbis *v,
	size_t count,
	size_t size)
{
	size_t total;
	size_t avail;
	void *ptr;

	/* Normalizes zero-sized requests to one byte so NULL always means failure. */
	if (count == 0 || size == 0) {
		count = 1;
		size = 1;
	}

	/* Guards against size_t multiplication overflow. */
	if (size > ((size_t)-1) / count)
		return NULL;

	total = count * size;

	/* Enforces the per-stream 8 MiB allocation ceiling. */
	avail = STRATO_VORBIS_MAX_ALLOC;
	if (v != NULL) {
		if (v->mem_used > STRATO_VORBIS_MAX_ALLOC)
			return NULL;
		avail = STRATO_VORBIS_MAX_ALLOC - v->mem_used;
	}
	if (total > avail)
		return NULL;

	/* Allocates zero-initialized storage. */
	ptr = calloc(count, size);
	if (ptr == NULL)
		return NULL;

	/* Charges the stream budget when a stream context is attached. */
	if (v != NULL)
		v->mem_used += total;

	/* Succeeded: returns the allocated block. */
	return ptr;
}

/*
 * Initializes an Ogg reader with a sequential input callback and allocator context.
 */
int
strato_ogg_init(
	struct strato_ogg *ogg,
	strato_vorbis_read read_fn,
	void *read_ctx,
	struct strato_vorbis *mem)
{
	/* Rejects missing state or input callback. */
	if (ogg == NULL || read_fn == NULL)
		return -1;

	/* Clears all fields and records the caller's stream hooks. */
	memset(ogg, 0, sizeof(*ogg));
	ogg->read_fn = read_fn;
	ogg->read_ctx = read_ctx;
	ogg->mem = mem;

	/* Populates this instance's private CRC-32 lookup table. */
	ogg_build_crc_table(ogg->crc_table);

	/* Allocates the lookahead buffer for 4 KiB reads and full-page validation. */
	ogg->buf_cap = OGG_BUF_CAP;
	ogg->buf = strato_vorbis_alloc(mem, 1, ogg->buf_cap);
	if (ogg->buf == NULL) {
		ogg->error = 1;
		return -1;
	}

	/* Allocates the 1 MiB packet assembly buffer. */
	ogg->packet_cap = STRATO_VORBIS_MAX_PACKET;
	ogg->packet_buf = strato_vorbis_alloc(mem, 1, ogg->packet_cap);
	if (ogg->packet_buf == NULL) {
		free(ogg->buf);
		ogg->buf = NULL;
		ogg->error = 1;
		return -1;
	}

	/* Succeeded: the reader is ready to fetch the first page. */
	return 0;
}

/*
 * Releases buffers allocated by an Ogg reader.
 */
void
strato_ogg_cleanup(
	struct strato_ogg *ogg)
{
	/* Ignores a NULL handle. */
	if (ogg == NULL)
		return;

	/* Frees the stream lookahead and packet buffers. */
	free(ogg->buf);
	ogg->buf = NULL;
	free(ogg->packet_buf);
	ogg->packet_buf = NULL;
}

/*
 * Reads the next complete packet from the first logical Ogg stream.
 */
int
strato_ogg_packet(
	struct strato_ogg *ogg,
	const unsigned char **data,
	size_t *size,
	int64_t *granule,
	int *last)
{
	unsigned seg_len;
	int page_status;
	int is_last_on_page;
	int is_eos_page;

	/* Rejects invalid arguments or NULL state. */
	if (ogg == NULL || data == NULL || size == NULL ||
	    granule == NULL || last == NULL)
		return -1;

	/* Keeps returning an error after any prior failure. */
	if (ogg->error != 0)
		return -1;

	/* Reports end of stream once the first logical stream has ended. */
	if (ogg->eos != 0)
		return 0;

	/* Consumes segments across pages until a full packet completes or stream ends. */
	for (;;) {
		/* Loads the next page belonging to the selected stream when needed. */
		if (ogg->have_page == 0) {
			page_status = ogg_advance_next_page(ogg);
			if (page_status <= 0)
				return page_status;
		}

		/* Processes segments from the current page. */
		while (ogg->seg_idx < (unsigned)ogg->page_segments) {
			seg_len = (unsigned)ogg->seg_table[ogg->seg_idx];

			/* Discards remaining segments of a broken packet after resync. */
			if (ogg->resync_packet != 0) {
				ogg->body_offset += seg_len;
				ogg->seg_idx++;
				if (seg_len < 255U)
					ogg->resync_packet = 0;
				continue;
			}

			/* Enforces the 1 MiB maximum packet size before copying. */
			if (seg_len > STRATO_VORBIS_MAX_PACKET - ogg->packet_len) {
				ogg_fail(ogg);
				return -1;
			}

			/* Appends this segment's payload bytes to the packet buffer. */
			if (seg_len > 0U) {
				memcpy(ogg->packet_buf + ogg->packet_len,
				       ogg->buf + ogg->buf_pos + ogg->body_offset,
				       seg_len);
				ogg->packet_len += seg_len;
				ogg->body_offset += seg_len;
			}

			ogg->in_packet = 1;

			/* Keeps reading segments when lacing is 255 (packet continues). */
			if (seg_len == 255U) {
				ogg->seg_idx++;
				continue;
			}

			/* Determines whether this is the final completed packet on this page. */
			is_last_on_page = 0;
			if ((int)ogg->seg_idx == ogg->last_pkt_seg)
				is_last_on_page = 1;

			is_eos_page = 0;
			if ((ogg->page_flags & OGG_FLAG_EOS) != 0U)
				is_eos_page = 1;

			ogg->seg_idx++;

			/* Publishes the completed packet and attaches granule only to the page's last packet. */
			*data = ogg->packet_buf;
			*size = ogg->packet_len;
			if (is_last_on_page != 0)
				*granule = ogg->page_granule;
			else
				*granule = -1;

			*last = 0;
			if (is_last_on_page != 0 && is_eos_page != 0) {
				*last = 1;
				ogg->eos = 1;
			}

			/* Prepares state for the next packet. */
			ogg->packet_len = 0;
			ogg->in_packet = 0;
			ogg->packets_out++;

			/* Releases the current page buffer slice once all segments are read. */
			if (ogg->seg_idx >= (unsigned)ogg->page_segments) {
				ogg->buf_pos += ogg->page_size;
				ogg->have_page = 0;
			}

			/* Succeeded: returns 1 to indicate one packet produced. */
			return 1;
		}

		/* Releases the finished page before fetching the next one. */
		ogg->buf_pos += ogg->page_size;
		ogg->have_page = 0;

		/* Rejects an EOS page that left a packet unfinished. */
		if ((ogg->page_flags & OGG_FLAG_EOS) != 0U) {
			if (ogg->in_packet != 0) {
				ogg_fail(ogg);
				return -1;
			}

			ogg->eos = 1;
			return 0;
		}
	}
}

/* Builds the 256-entry Ogg CRC-32 table (polynomial 0x04c11db7, unreflected). */
static void
ogg_build_crc_table(
	uint32_t *table)
{
	unsigned i;
	unsigned bit;
	uint32_t r;

	/* Computes one CRC remainder per possible leading byte. */
	for (i = 0; i < 256U; i++) {
		r = (uint32_t)i << 24;
		for (bit = 0; bit < 8U; bit++) {
			if ((r & 0x80000000U) != 0U)
				r = (r << 1) ^ 0x04c11db7U;
			else
				r <<= 1;
		}
		table[i] = r;
	}
}

/* Computes Ogg CRC-32 over page_size bytes while treating the CRC field as zero. */
static uint32_t
ogg_crc32(
	const uint32_t *table,
	const unsigned char *page,
	size_t page_size)
{
	uint32_t crc;
	size_t i;
	unsigned char byte_val;

	/* Updates CRC across every byte of header and body, masking bytes 22..25. */
	crc = 0;
	for (i = 0; i < page_size; i++) {
		byte_val = page[i];
		if (i >= 22U && i < 26U)
			byte_val = 0;
		crc = (crc << 8) ^ table[((crc >> 24) & 0xffU) ^ byte_val];
	}

	/* Succeeded: returns the direct CRC-32 checksum. */
	return crc;
}

/* Decodes a 32-bit little-endian unsigned integer from four bytes. */
static uint32_t
ogg_read_u32_le(
	const unsigned char *p)
{
	/* Combines bytes from least significant to most significant. */
	return (uint32_t)p[0] |
	       ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

/* Decodes a 64-bit little-endian signed granule position from eight bytes. */
static int64_t
ogg_read_i64_le(
	const unsigned char *p)
{
	uint64_t lo;
	uint64_t hi;

	/* Reads the two 32-bit halves and combines them into a signed 64-bit value. */
	lo = (uint64_t)ogg_read_u32_le(p);
	hi = (uint64_t)ogg_read_u32_le(p + 4);
	return (int64_t)(lo | (hi << 32));
}

/* Refills the lookahead buffer in 4 KiB chunks until needed bytes are present. */
static int
ogg_fill_buf(
	struct strato_ogg *ogg,
	size_t needed)
{
	size_t avail;
	size_t got;

	/* Rejects requests larger than the lookahead buffer capacity. */
	if (needed > ogg->buf_cap) {
		ogg_fail(ogg);
		return -1;
	}

	/* Compacts unread bytes and reads 4 KiB chunks until needed bytes are buffered. */
	while (ogg->buf_len - ogg->buf_pos < needed) {
		if (ogg->eof != 0)
			return 0;

		if (ogg->buf_cap - ogg->buf_len < STRATO_OGG_READ_CHUNK) {
			avail = ogg->buf_len - ogg->buf_pos;
			if (avail > 0U && ogg->buf_pos > 0U)
				memmove(ogg->buf, ogg->buf + ogg->buf_pos, avail);
			ogg->buf_len = avail;
			ogg->buf_pos = 0;
		}

		got = ogg->read_fn(ogg->read_ctx,
				   ogg->buf + ogg->buf_len,
				   STRATO_OGG_READ_CHUNK);
		if (got > STRATO_OGG_READ_CHUNK) {
			ogg_fail(ogg);
			return -1;
		}
		if (got == 0U) {
			ogg->eof = 1;
			return 0;
		}

		ogg->buf_len += got;
	}

	/* Succeeded: at least needed bytes are now available at buf + buf_pos. */
	return 1;
}

/* Drops any partial packet under assembly and arms resync for the next page. */
static void
ogg_discard_partial(
	struct strato_ogg *ogg)
{
	/* Clears partial packet state so decoding resumes at the next fresh packet. */
	ogg->in_packet = 0;
	ogg->packet_len = 0;
	ogg->resync_packet = 1;
}

/* Marks the stream permanently failed. */
static void
ogg_fail(
	struct strato_ogg *ogg)
{
	/* Latches the sticky error flag so all future calls fail too. */
	ogg->error = 1;
	ogg->packet_len = 0;
	ogg->in_packet = 0;
}

/* Advances one byte during sync search and fails past the 64 KiB discard limit. */
static int
ogg_skip_sync_byte(
	struct strato_ogg *ogg,
	size_t *sync_discarded)
{
	/* Consumes one non-matching byte toward the sync discard budget. */
	ogg->buf_pos++;
	(*sync_discarded)++;

	/* Rejects the stream if no valid capture arrives within 64 KiB. */
	if (*sync_discarded > STRATO_OGG_SYNC_LIMIT) {
		ogg_fail(ogg);
		return -1;
	}

	/* Succeeded: caller may continue scanning for "OggS". */
	return 0;
}

/* Scans for, validates, and loads the next page belonging to our logical stream. */
static int
ogg_advance_next_page(
	struct strato_ogg *ogg)
{
	size_t sync_discarded;
	size_t avail;
	size_t header_size;
	size_t body_size;
	size_t page_size;
	unsigned i;
	int status;
	const unsigned char *p;
	uint8_t version;
	uint8_t flags;
	uint8_t nsegs;
	uint32_t expected_crc;
	uint32_t actual_crc;
	int accepted;
	int skip_rc;

	sync_discarded = 0;

	/* Loops until a page for the selected logical stream is loaded, EOF, or error. */
	for (;;) {
		/* Ensures at least 4 bytes are buffered to test the capture pattern. */
		status = ogg_fill_buf(ogg, 4U);
		if (status < 0)
			return -1;
		if (status == 0) {
			avail = ogg->buf_len - ogg->buf_pos;
			if (avail > 0U || ogg->in_packet != 0 || sync_discarded > 0U) {
				ogg_fail(ogg);
				return -1;
			}
			ogg->eos = 1;
			return 0;
		}

		p = ogg->buf + ogg->buf_pos;

		/* Advances one byte when the capture pattern "OggS" does not match. */
		if (p[0] != 'O' || p[1] != 'g' || p[2] != 'g' || p[3] != 'S') {
			skip_rc = ogg_skip_sync_byte(ogg, &sync_discarded);
			if (skip_rc < 0)
				return -1;
			continue;
		}

		/* Reads the 27-byte fixed page header. */
		status = ogg_fill_buf(ogg, OGG_FIXED_HDR_SIZE);
		if (status < 0)
			return -1;
		if (status == 0) {
			if (ogg->have_serial == 0) {
				skip_rc = ogg_skip_sync_byte(ogg, &sync_discarded);
				if (skip_rc < 0)
					return -1;
				continue;
			}
			ogg_fail(ogg);
			return -1;
		}

		p = ogg->buf + ogg->buf_pos;
		version = p[4];
		flags = p[5];
		nsegs = p[26];

		/* Rejects false capture matches with wrong version or reserved flags. */
		if (version != 0U || (flags & OGG_FLAG_RESERVED) != 0U) {
			skip_rc = ogg_skip_sync_byte(ogg, &sync_discarded);
			if (skip_rc < 0)
				return -1;
			continue;
		}

		/* Reads the full segment table. */
		header_size = OGG_FIXED_HDR_SIZE + (size_t)nsegs;
		status = ogg_fill_buf(ogg, header_size);
		if (status < 0)
			return -1;
		if (status == 0) {
			if (ogg->have_serial == 0) {
				skip_rc = ogg_skip_sync_byte(ogg, &sync_discarded);
				if (skip_rc < 0)
					return -1;
				continue;
			}
			ogg_fail(ogg);
			return -1;
		}

		p = ogg->buf + ogg->buf_pos;

		/* Sums the segment lengths to obtain the full page size. */
		body_size = 0;
		for (i = 0; i < (unsigned)nsegs; i++)
			body_size += (size_t)p[OGG_FIXED_HDR_SIZE + i];
		page_size = header_size + body_size;

		/* Buffers the entire page so its CRC can be verified before use. */
		status = ogg_fill_buf(ogg, page_size);
		if (status < 0)
			return -1;
		if (status == 0) {
			if (ogg->have_serial == 0) {
				skip_rc = ogg_skip_sync_byte(ogg, &sync_discarded);
				if (skip_rc < 0)
					return -1;
				continue;
			}
			ogg_fail(ogg);
			return -1;
		}

		p = ogg->buf + ogg->buf_pos;
		expected_crc = ogg_read_u32_le(p + 22);
		actual_crc = ogg_crc32(ogg->crc_table, p, page_size);

		/* Handles a CRC mismatch according to whether stream headers are complete. */
		if (actual_crc != expected_crc) {
			if (ogg->have_serial == 0) {
				skip_rc = ogg_skip_sync_byte(ogg, &sync_discarded);
				if (skip_rc < 0)
					return -1;
				continue;
			}
			if (ogg->packets_out < 3UL) {
				ogg_fail(ogg);
				return -1;
			}

			ogg_discard_partial(ogg);
			ogg->buf_pos += page_size;
			sync_discarded = 0;
			continue;
		}

		/* Resets sync discard counter after capturing a CRC-valid page. */
		sync_discarded = 0;

		/* Applies stream selection, sequence, continued-flag, and empty-page checks. */
		accepted = ogg_accept_page(ogg, p, header_size, page_size);
		if (accepted < 0)
			return -1;
		if (ogg->eos != 0)
			return 0;
		if (accepted == 0)
			continue;

		/* Succeeded: a page of our logical stream is now ready in buf. */
		return 1;
	}
}

/* Validates a CRC-verified page and loads it into ogg if it belongs to our stream. */
static int
ogg_accept_page(
	struct strato_ogg *ogg,
	const unsigned char *p,
	size_t header_size,
	size_t page_size)
{
	uint8_t flags;
	uint32_t serial;
	uint32_t seq;
	uint8_t nsegs;
	int is_cont;
	unsigned i;
	int last_pkt;

	flags = p[5];
	serial = ogg_read_u32_le(p + 14);
	seq = ogg_read_u32_le(p + 18);
	nsegs = p[26];

	/* Limits consecutive empty pages across the stream to avoid looping forever. */
	if (nsegs == 0U) {
		ogg->empty_pages++;
		if (ogg->empty_pages > STRATO_OGG_EMPTY_PAGE_LIMIT) {
			ogg_fail(ogg);
			return -1;
		}
	} else {
		ogg->empty_pages = 0;
	}

	/* Locks onto the first logical stream at its beginning-of-stream page. */
	if (ogg->have_serial == 0) {
		if ((flags & OGG_FLAG_BOS) == 0U ||
		    (flags & OGG_FLAG_CONTINUED) != 0U) {
			ogg_fail(ogg);
			return -1;
		}

		ogg->serial = serial;
		ogg->have_serial = 1;
		ogg->expected_seq = seq + 1U;
	} else if (serial != ogg->serial) {
		/* Skips pages belonging to other multiplexed logical streams. */
		ogg->buf_pos += page_size;
		return 0;
	} else {
		/* Rejects a duplicate BOS flag on the already-active stream. */
		if ((flags & OGG_FLAG_BOS) != 0U) {
			ogg_fail(ogg);
			return -1;
		}

		/* Handles a page sequence discontinuity. */
		if (seq != ogg->expected_seq) {
			if (ogg->packets_out < 3UL) {
				ogg_fail(ogg);
				return -1;
			}
			ogg_discard_partial(ogg);
		}
		ogg->expected_seq = seq + 1U;

		/* Verifies that the continued flag agrees with partial packet state. */
		is_cont = 0;
		if ((flags & OGG_FLAG_CONTINUED) != 0U)
			is_cont = 1;

		if (ogg->resync_packet == 0 && is_cont != ogg->in_packet) {
			if (ogg->packets_out < 3UL) {
				ogg_fail(ogg);
				return -1;
			}
			ogg_discard_partial(ogg);
			if (is_cont == 0)
				ogg->resync_packet = 0;
		} else if (ogg->resync_packet != 0 && is_cont == 0) {
			ogg->resync_packet = 0;
		}
	}

	/* Handles an empty page of our stream immediately without entering packet loop. */
	if (nsegs == 0U) {
		ogg->buf_pos += page_size;
		if ((flags & OGG_FLAG_EOS) != 0U) {
			if (ogg->in_packet != 0) {
				ogg_fail(ogg);
				return -1;
			}
			ogg->eos = 1;
		}
		return 0;
	}

	/* Copies the segment table and finds the last completing packet on this page. */
	last_pkt = -1;
	for (i = 0; i < (unsigned)nsegs; i++) {
		ogg->seg_table[i] = p[OGG_FIXED_HDR_SIZE + i];
		if (ogg->seg_table[i] < 255U)
			last_pkt = (int)i;
	}

	/* Publishes the loaded page metadata for segment extraction. */
	ogg->have_page = 1;
	ogg->page_size = page_size;
	ogg->body_offset = header_size;
	ogg->page_flags = flags;
	ogg->page_segments = nsegs;
	ogg->page_granule = ogg_read_i64_le(p + 6);
	ogg->seg_idx = 0;
	ogg->last_pkt_seg = last_pkt;

	/* Succeeded: page is loaded and ready for packet extraction. */
	return 1;
}
