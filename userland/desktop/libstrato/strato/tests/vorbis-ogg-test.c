/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for Vorbis LSb bit reader, Ogg container page framing,
 * CRC-32 validation, and bounded allocation.
 */

#include "vorbis/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Memory-backed input stream for strato_vorbis_read callbacks. */
struct mem_stream {
	const unsigned char *data;
	size_t size;
	size_t pos;
	size_t max_chunk;
};

/* Counts failed assertions across all test cases. */
static int test_failures;

static void check_cond(int cond, const char *name);
static size_t mem_read_cb(void *context, void *buffer, size_t size);
static void write_u32_le(unsigned char *p, uint32_t v);
static void write_i64_le(unsigned char *p, int64_t v);
static uint32_t ref_ogg_crc32(const unsigned char *data, size_t len);
static size_t append_page(unsigned char *dst, size_t cap, size_t offset, uint8_t flags, int64_t granule, uint32_t serial, uint32_t seq, const uint8_t *segs, unsigned nsegs, const unsigned char *body, size_t body_len);
static void fill_pattern(unsigned char *buf, size_t len, unsigned seed);
static void test_bits_all_widths(void);
static void test_bits_overrun(void);
static void test_alloc_limits(void);
static void test_ogg_basic_and_eos_chained(void);
static void test_ogg_255_and_spanning(void);
static void test_ogg_4k_boundary(void);
static void test_ogg_multiplex_serial(void);
static void test_ogg_sync_and_64k_limit(void);
static void test_ogg_header_corruption_fails(void);
static void test_ogg_audio_resync(void);
static void test_ogg_truncated_and_limits(void);

int
main(void)
{
	/* Exercises bit reader widths, byte boundaries, and overrun behavior. */
	test_bits_all_widths();
	test_bits_overrun();

	/* Exercises overflow and 8 MiB ceiling on strato_vorbis_alloc. */
	test_alloc_limits();

	/* Exercises Ogg framing, boundaries, multiplexing, corruption, and limits. */
	test_ogg_basic_and_eos_chained();
	test_ogg_255_and_spanning();
	test_ogg_4k_boundary();
	test_ogg_multiplex_serial();
	test_ogg_sync_and_64k_limit();
	test_ogg_header_corruption_fails();
	test_ogg_audio_resync();
	test_ogg_truncated_and_limits();

	/* Reports overall pass/fail status. */
	if (test_failures != 0) {
		fprintf(stderr, "vorbis-ogg-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("vorbis-ogg-test: PASS\n");
	return 0;
}

/* Records a failure message if cond is false. */
static void
check_cond(
	int cond,
	const char *name)
{
	/* Prints failing check name without aborting remaining tests. */
	if (cond == 0) {
		fprintf(stderr, "FAIL: %s\n", name);
		test_failures++;
	}
}

/* Feeds sequential bytes from an in-memory buffer. */
static size_t
mem_read_cb(
	void *context,
	void *buffer,
	size_t size)
{
	struct mem_stream *ms;
	size_t avail;
	size_t take;

	ms = (struct mem_stream *)context;
	if (ms->pos >= ms->size)
		return 0;

	avail = ms->size - ms->pos;
	take = size;
	if (ms->max_chunk > 0U && take > ms->max_chunk)
		take = ms->max_chunk;
	if (take > avail)
		take = avail;

	memcpy(buffer, ms->data + ms->pos, take);
	ms->pos += take;

	return take;
}

/* Writes a 32-bit unsigned integer in little-endian order. */
static void
write_u32_le(
	unsigned char *p,
	uint32_t v)
{
	/* Stores bytes from least significant to most significant. */
	p[0] = (unsigned char)(v & 0xffU);
	p[1] = (unsigned char)((v >> 8) & 0xffU);
	p[2] = (unsigned char)((v >> 16) & 0xffU);
	p[3] = (unsigned char)((v >> 24) & 0xffU);
}

/* Writes a 64-bit signed integer in little-endian order. */
static void
write_i64_le(
	unsigned char *p,
	int64_t v)
{
	uint64_t u;

	/* Splits 64-bit value into two 32-bit little-endian halves. */
	u = (uint64_t)v;
	write_u32_le(p, (uint32_t)(u & 0xffffffffUL));
	write_u32_le(p + 4, (uint32_t)(u >> 32));
}

/* Computes Ogg CRC-32 directly bit-by-bit (polynomial 0x04c11db7, unreflected). */
static uint32_t
ref_ogg_crc32(
	const unsigned char *data,
	size_t len)
{
	uint32_t crc;
	size_t i;
	unsigned bit;

	/* Processes each byte MSB-first without reflection or final XOR. */
	crc = 0;
	for (i = 0; i < len; i++) {
		crc ^= (uint32_t)data[i] << 24;
		for (bit = 0; bit < 8U; bit++) {
			if ((crc & 0x80000000U) != 0U)
				crc = (crc << 1) ^ 0x04c11db7U;
			else
				crc <<= 1;
		}
	}

	return crc;
}

/* Appends one complete Ogg page with computed CRC into dst at offset. */
static size_t
append_page(
	unsigned char *dst,
	size_t cap,
	size_t offset,
	uint8_t flags,
	int64_t granule,
	uint32_t serial,
	uint32_t seq,
	const uint8_t *segs,
	unsigned nsegs,
	const unsigned char *body,
	size_t body_len)
{
	size_t hdr_len;
	size_t page_len;
	uint32_t crc;

	hdr_len = 27U + (size_t)nsegs;
	page_len = hdr_len + body_len;
	if (offset + page_len > cap)
		return 0;

	/* Encodes the 27-byte RFC 3533 header with CRC zeroed first. */
	dst[offset + 0] = 'O';
	dst[offset + 1] = 'g';
	dst[offset + 2] = 'g';
	dst[offset + 3] = 'S';
	dst[offset + 4] = 0;
	dst[offset + 5] = flags;
	write_i64_le(dst + offset + 6, granule);
	write_u32_le(dst + offset + 14, serial);
	write_u32_le(dst + offset + 18, seq);
	write_u32_le(dst + offset + 22, 0U);
	dst[offset + 26] = (unsigned char)nsegs;

	if (nsegs > 0U)
		memcpy(dst + offset + 27, segs, nsegs);
	if (body_len > 0U)
		memcpy(dst + offset + hdr_len, body, body_len);

	/* Computes and patches the little-endian page CRC-32. */
	crc = ref_ogg_crc32(dst + offset, page_len);
	write_u32_le(dst + offset + 22, crc);

	return offset + page_len;
}

/* Fills a buffer with deterministic non-repeating test bytes. */
static void
fill_pattern(
	unsigned char *buf,
	size_t len,
	unsigned seed)
{
	size_t i;

	/* Generates pseudo-random bytes using a simple LCG. */
	for (i = 0; i < len; i++) {
		seed = seed * 1664525U + 1013904223U;
		buf[i] = (unsigned char)((seed >> 16) & 0xffU);
	}
}

/* Tests reading every bit width from 1 to 32 across every bit offset 0..7. */
static void
test_bits_all_widths(void)
{
	unsigned char buf[16];
	struct strato_vorbis_bits b;
	unsigned offset;
	unsigned width;
	unsigned bit;
	uint32_t expected;
	uint32_t actual;
	uint32_t skip;
	size_t idx;
	unsigned bp;

	fill_pattern(buf, sizeof(buf), 42U);

	/* Verifies every width 1..32 starting at every sub-byte offset 0..7. */
	for (offset = 0; offset < 8U; offset++) {
		for (width = 1U; width <= 32U; width++) {
			strato_vorbis_bits_init(&b, buf, sizeof(buf));
			skip = strato_vorbis_bits_read(&b, offset);
			(void)skip;

			expected = 0;
			for (bit = 0; bit < width; bit++) {
				idx = (offset + bit) / 8U;
				bp = (offset + bit) % 8U;
				if (((buf[idx] >> bp) & 1U) != 0U)
					expected |= (uint32_t)1U << bit;
			}

			actual = strato_vorbis_bits_read(&b, width);
			check_cond(actual == expected, "bits width/offset value");
			check_cond(strato_vorbis_bits_overrun(&b) == 0, "bits width/offset no overrun");
			check_cond(strato_vorbis_bits_left(&b) == sizeof(buf) * 8U - offset - width, "bits left exact");
		}
	}

	/* Verifies zero-bit reads do not advance or overrun. */
	strato_vorbis_bits_init(&b, buf, 1U);
	check_cond(strato_vorbis_bits_read(&b, 0U) == 0U, "bits read 0");
	check_cond(strato_vorbis_bits_overrun(&b) == 0, "bits read 0 no overrun");
	check_cond(strato_vorbis_bits_read(&b, 8U) == (uint32_t)buf[0], "bits read full byte");
	check_cond(strato_vorbis_bits_left(&b) == 0U, "bits left 0 at exact end");
	check_cond(strato_vorbis_bits_overrun(&b) == 0, "bits no overrun at exact end");
}

/* Tests overrun detection and sticky zero returns. */
static void
test_bits_overrun(void)
{
	unsigned char buf[2];
	struct strato_vorbis_bits b;

	buf[0] = 0x5aU;
	buf[1] = 0xa5U;

	/* Reads past the end of a 2-byte buffer by 1 bit. */
	strato_vorbis_bits_init(&b, buf, sizeof(buf));
	check_cond(strato_vorbis_bits_read(&b, 12U) == 0x55aU, "bits pre-overrun 12");
	check_cond(strato_vorbis_bits_read(&b, 5U) == 0U, "bits overrun returns 0");
	check_cond(strato_vorbis_bits_overrun(&b) == 1, "bits overrun flag set");
	check_cond(strato_vorbis_bits_left(&b) == 0U, "bits left 0 on overrun");
	check_cond(strato_vorbis_bits_read(&b, 1U) == 0U, "bits sticky 0 after overrun");
	check_cond(strato_vorbis_bits_read(&b, 0U) == 0U, "bits sticky 0 for width 0");

	/* Rejects bit counts over 32. */
	strato_vorbis_bits_init(&b, buf, sizeof(buf));
	check_cond(strato_vorbis_bits_read(&b, 33U) == 0U, "bits width 33 returns 0");
	check_cond(strato_vorbis_bits_overrun(&b) == 1, "bits width 33 sets overrun");

	/* Handles NULL empty slice safely and rejects NULL non-empty slice. */
	strato_vorbis_bits_init(&b, NULL, 0U);
	check_cond(strato_vorbis_bits_read(&b, 0U) == 0U, "bits NULL empty read 0");
	check_cond(strato_vorbis_bits_overrun(&b) == 0, "bits NULL empty not overrun");
	check_cond(strato_vorbis_bits_read(&b, 1U) == 0U, "bits NULL empty read 1 fails");
	check_cond(strato_vorbis_bits_overrun(&b) == 1, "bits NULL empty overrun set");

	strato_vorbis_bits_init(&b, NULL, 4U);
	check_cond(strato_vorbis_bits_overrun(&b) == 1, "bits NULL non-empty overrun");
}

/* Tests multiplication overflow and 8 MiB per-stream allocation limit. */
static void
test_alloc_limits(void)
{
	struct strato_vorbis v;
	void *p1;
	void *p2;
	void *p3;

	memset(&v, 0, sizeof(v));

	/* Rejects multiplication overflow. */
	p1 = strato_vorbis_alloc(&v, (size_t)-1, 2U);
	check_cond(p1 == NULL, "alloc rejects overflow");

	/* Allows allocations up to 8 MiB and rejects exceeding 8 MiB. */
	p1 = strato_vorbis_alloc(&v, 4U * 1024U, 1024U);
	check_cond(p1 != NULL, "alloc 4 MiB succeeds");
	p2 = strato_vorbis_alloc(&v, 4U * 1024U, 1024U);
	check_cond(p2 != NULL, "alloc second 4 MiB succeeds");
	p3 = strato_vorbis_alloc(&v, 1U, 1U);
	check_cond(p3 == NULL, "alloc past 8 MiB fails");

	free(p1);
	free(p2);
}

/* Tests multi-packet granule assignment, EOS, and stopping before chained stream. */
static void
test_ogg_basic_and_eos_chained(void)
{
	unsigned char stream[4096];
	unsigned char body[512];
	uint8_t segs0[3];
	uint8_t segs1[2];
	uint8_t segs2[1];
	size_t off;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	fill_pattern(body, sizeof(body), 100U);
	off = 0;

	/* Page 0 (BOS): 3 packets (30, 50, 20 bytes), granule 0. */
	segs0[0] = 30U;
	segs0[1] = 50U;
	segs0[2] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0x11111111U, 0U, segs0, 3U, body, 100U);

	/* Page 1 (EOS): 2 packets (100, 40 bytes), granule 960. */
	segs1[0] = 100U;
	segs1[1] = 40U;
	off = append_page(stream, sizeof(stream), off, 0x04U, 960, 0x11111111U, 1U, segs1, 2U, body + 100, 140U);

	/* Chained stream after EOS that must be ignored. */
	segs2[0] = 10U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0x22222222U, 0U, segs2, 1U, body + 240, 10U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 0;

	rc = strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(rc == 0, "basic init");

	/* Packet 0: not last on page -> granule -1, last 0. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 30U && gran == -1 && last == 0, "basic pkt 0");
	check_cond(memcmp(pkt, body, 30U) == 0, "basic pkt 0 data");

	/* Packet 1: not last on page -> granule -1, last 0. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 50U && gran == -1 && last == 0, "basic pkt 1");
	check_cond(memcmp(pkt, body + 30, 50U) == 0, "basic pkt 1 data");

	/* Packet 2: last on page 0 -> granule 0, last 0. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 20U && gran == 0 && last == 0, "basic pkt 2");

	/* Packet 3: not last on page 1 -> granule -1, last 0. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 100U && gran == -1 && last == 0, "basic pkt 3");

	/* Packet 4: last on EOS page 1 -> granule 960, last 1. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 40U && gran == 960 && last == 1, "basic pkt 4 eos");
	check_cond(memcmp(pkt, body + 200, 40U) == 0, "basic pkt 4 data");

	/* Subsequent read must report 0 and not enter chained stream. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 0, "basic eos stops before chained");

	strato_ogg_cleanup(&ogg);
}

/* Tests 0-byte, 255-byte, 510-byte, and multi-page spanning packets. */
static void
test_ogg_255_and_spanning(void)
{
	unsigned char stream[16384];
	unsigned char body[4096];
	uint8_t segs[16];
	size_t off;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	fill_pattern(body, sizeof(body), 200U);
	off = 0;

	/* Page 0 (BOS): 0-byte packet [0] and 255-byte packet [255, 0]. */
	segs[0] = 0U;
	segs[1] = 255U;
	segs[2] = 0U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 10, 0x33333333U, 0U, segs, 3U, body, 255U);

	/* Page 1: first half of 510-byte packet [255]. */
	segs[0] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x00U, 20, 0x33333333U, 1U, segs, 1U, body + 255, 255U);

	/* Page 2: second half of 510-byte packet [255, 0] with continued flag. */
	segs[0] = 255U;
	segs[1] = 0U;
	off = append_page(stream, sizeof(stream), off, 0x01U, 30, 0x33333333U, 2U, segs, 2U, body + 510, 255U);

	/* Page 3..5: 1100-byte packet spanning 3 pages (510 + 510 + 80). */
	segs[0] = 255U;
	segs[1] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x00U, 40, 0x33333333U, 3U, segs, 2U, body + 765, 510U);

	segs[0] = 255U;
	segs[1] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x01U, 50, 0x33333333U, 4U, segs, 2U, body + 1275, 510U);

	segs[0] = 80U;
	off = append_page(stream, sizeof(stream), off, 0x05U, 60, 0x33333333U, 5U, segs, 1U, body + 1785, 80U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 0;

	rc = strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(rc == 0, "255/span init");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 0U && gran == -1 && last == 0, "zero-byte pkt");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 255U && gran == 10 && last == 0, "255-byte pkt");
	check_cond(memcmp(pkt, body, 255U) == 0, "255-byte pkt data");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 510U && gran == 30 && last == 0, "510-byte spanning pkt");
	check_cond(memcmp(pkt, body + 255, 510U) == 0, "510-byte pkt data");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 1100U && gran == 60 && last == 1, "3-page spanning pkt");
	check_cond(memcmp(pkt, body + 765, 1100U) == 0, "3-page spanning pkt data");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 0, "255/span eos");

	strato_ogg_cleanup(&ogg);
}

/* Tests page headers and capture patterns crossing the 4 KiB read boundary. */
static void
test_ogg_4k_boundary(void)
{
	unsigned char *stream;
	unsigned char *body;
	uint8_t segs[20];
	size_t off;
	unsigned i;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	stream = malloc(16384U);
	body = malloc(8192U);
	check_cond(stream != NULL && body != NULL, "4k alloc");
	fill_pattern(body, 8192U, 300U);

	/* Places page 1 header starting at byte 4094 (splitting "OggS" across 4 KiB). */
	off = 0;
	for (i = 0; i < 16U; i++)
		segs[i] = 250U;
	segs[16] = 50U;
	/* Page 0 header is 27 + 17 = 44 bytes; body = 16*250 + 50 = 4050; total = 4094! */
	off = append_page(stream, 16384U, off, 0x02U, 0, 0x44444444U, 0U, segs, 17U, body, 4050U);
	check_cond(off == 4094U, "4k page 0 ends at 4094");

	/* Page 1 capture pattern and header straddle 4096. */
	segs[0] = 64U;
	off = append_page(stream, 16384U, off, 0x04U, 100, 0x44444444U, 1U, segs, 1U, body + 4050, 64U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 0;

	rc = strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(rc == 0, "4k init");

	for (i = 0; i < 17U; i++) {
		rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
		check_cond(rc == 1, "4k page 0 pkt");
	}

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 64U && gran == 100 && last == 1, "4k boundary pkt");
	check_cond(memcmp(pkt, body + 4050, 64U) == 0, "4k boundary pkt data");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 0, "4k eos");

	strato_ogg_cleanup(&ogg);
	free(stream);
	free(body);
}

/* Tests skipping interleaved pages of another serial in a multiplexed stream. */
static void
test_ogg_multiplex_serial(void)
{
	unsigned char stream[8192];
	unsigned char body[512];
	uint8_t segs[2];
	size_t off;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	fill_pattern(body, sizeof(body), 400U);
	off = 0;

	/* First stream BOS (serial 0xaaaa0001). */
	segs[0] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0xaaaa0001U, 0U, segs, 1U, body, 20U);

	/* Second stream BOS (serial 0xbbbb0002) interleaved. */
	segs[0] = 30U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0xbbbb0002U, 0U, segs, 1U, body + 20, 30U);

	/* First stream page 1 starts a 300-byte packet. */
	segs[0] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x00U, -1, 0xaaaa0001U, 1U, segs, 1U, body + 50, 255U);

	/* Second stream EOS interleaved in the middle of first stream's packet. */
	segs[0] = 40U;
	off = append_page(stream, sizeof(stream), off, 0x04U, 500, 0xbbbb0002U, 1U, segs, 1U, body + 305, 40U);

	/* First stream page 2 (EOS) finishes the 300-byte packet. */
	segs[0] = 45U;
	off = append_page(stream, sizeof(stream), off, 0x05U, 123, 0xaaaa0001U, 2U, segs, 1U, body + 345, 45U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 77U; /* Also exercises partial short reads < 4 KiB. */

	rc = strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(rc == 0, "mux init");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 20U && gran == 0 && last == 0, "mux pkt 0");
	check_cond(memcmp(pkt, body, 20U) == 0, "mux pkt 0 data");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 300U && gran == 123 && last == 1, "mux pkt 1");
	check_cond(memcmp(pkt, body + 50, 255U) == 0, "mux pkt 1 part 1");
	check_cond(memcmp(pkt + 255, body + 345, 45U) == 0, "mux pkt 1 part 2");

	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 0, "mux eos");

	strato_ogg_cleanup(&ogg);
}

/* Tests leading garbage resync and rejecting > 64 KiB without capture pattern. */
static void
test_ogg_sync_and_64k_limit(void)
{
	unsigned char *stream;
	unsigned char body[32];
	uint8_t segs[1];
	size_t off;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	stream = malloc(70000U);
	check_cond(stream != NULL, "sync alloc");
	fill_pattern(body, sizeof(body), 500U);

	/* Places 1000 bytes of garbage including false "OggS" before valid BOS. */
	memset(stream, 0xaa, 1000U);
	memcpy(stream + 100, "OggS\x01", 5U);
	memcpy(stream + 200, "OggS\x00\x02", 6U);
	segs[0] = 16U;
	off = append_page(stream, 70000U, 1000U, 0x06U, 42, 0x55555555U, 0U, segs, 1U, body, 16U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 0;

	rc = strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(rc == 0, "sync good init");
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 16U && gran == 42 && last == 1, "sync recovers past junk");
	strato_ogg_cleanup(&ogg);

	/* Exceeds 64 KiB sync limit with garbage. */
	memset(stream, 0x55, 65600U);
	segs[0] = 16U;
	off = append_page(stream, 70000U, 65600U, 0x06U, 42, 0x55555555U, 0U, segs, 1U, body, 16U);
	ms.data = stream;
	ms.size = off;
	ms.pos = 0;

	rc = strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(rc == 0, "sync limit init");
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc < 0, "sync > 64 KiB fails");
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc < 0, "sync sticky error");
	strato_ogg_cleanup(&ogg);

	free(stream);
}

/* Tests that CRC, sequence, or continued mismatch during first 3 header packets fails. */
static void
test_ogg_header_corruption_fails(void)
{
	unsigned char stream[4096];
	unsigned char body[256];
	uint8_t segs[2];
	size_t off;
	size_t page1_off;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	fill_pattern(body, sizeof(body), 600U);

	/* Case A: sequence jump between header packet 0 and header packet 1. */
	off = 0;
	segs[0] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0x66666666U, 0U, segs, 1U, body, 20U);
	segs[0] = 20U;
	segs[1] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x04U, 0, 0x66666666U, 2U, segs, 2U, body + 20, 40U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1, "hdr seq pkt 0 ok");
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc < 0, "hdr seq jump fails");
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc < 0, "hdr seq jump sticky");
	strato_ogg_cleanup(&ogg);

	/* Case B: CRC error on page carrying header packet 2. */
	off = 0;
	segs[0] = 20U;
	segs[1] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0x66666666U, 0U, segs, 2U, body, 40U);
	page1_off = off;
	segs[0] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x04U, 0, 0x66666666U, 1U, segs, 1U, body + 40, 20U);
	stream[page1_off + 27 + 1 + 5] ^= 0x01U; /* Flip 1 bit in body. */

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "hdr crc pkt 0");
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "hdr crc pkt 1");
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) < 0, "hdr crc pkt 2 fails");
	strato_ogg_cleanup(&ogg);

	/* Case C: continued flag mismatch on header packet 1. */
	off = 0;
	segs[0] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0x66666666U, 0U, segs, 1U, body, 20U);
	segs[0] = 20U;
	off = append_page(stream, sizeof(stream), off, 0x05U, 0, 0x66666666U, 1U, segs, 1U, body + 20, 20U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "hdr cont pkt 0");
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) < 0, "hdr cont mismatch fails");
	strato_ogg_cleanup(&ogg);
}

/* Tests post-header recovery on sequence gap, CRC error, and continued mismatch. */
static void
test_ogg_audio_resync(void)
{
	unsigned char stream[8192];
	unsigned char body[1024];
	uint8_t segs[3];
	size_t off;
	size_t bad_crc_off;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	fill_pattern(body, sizeof(body), 700U);
	off = 0;

	/* Page 0 (BOS): 3 header packets (10, 10, 10). */
	segs[0] = 10U;
	segs[1] = 10U;
	segs[2] = 10U;
	off = append_page(stream, sizeof(stream), off, 0x02U, 0, 0x77777777U, 0U, segs, 3U, body, 30U);

	/* Page 1 (seq 1): starts a partial packet [255]. */
	segs[0] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x00U, -1, 0x77777777U, 1U, segs, 1U, body + 30, 255U);

	/* Page 2 (seq 3 - jumped! continued=1): finishes lost pkt [15] then fresh pkt [25]. */
	segs[0] = 15U;
	segs[1] = 25U;
	off = append_page(stream, sizeof(stream), off, 0x01U, 200, 0x77777777U, 3U, segs, 2U, body + 285, 40U);

	/* Page 3 (seq 4): starts another partial packet [255]. */
	segs[0] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x00U, -1, 0x77777777U, 4U, segs, 1U, body + 325, 255U);

	/* Page 4 (seq 5): corrupted CRC! */
	bad_crc_off = off;
	segs[0] = 30U;
	off = append_page(stream, sizeof(stream), off, 0x01U, 300, 0x77777777U, 5U, segs, 1U, body + 580, 30U);
	stream[bad_crc_off + 22] ^= 0xffU;

	/* Page 5 (seq 6, continued=0): delivers fresh packet [35], then page 6 (seq 7, unexpected continued=1) drops [12] and delivers [22]. */
	segs[0] = 35U;
	off = append_page(stream, sizeof(stream), off, 0x00U, 400, 0x77777777U, 6U, segs, 1U, body + 610, 35U);

	segs[0] = 12U;
	segs[1] = 22U;
	off = append_page(stream, sizeof(stream), off, 0x01U, 500, 0x77777777U, 7U, segs, 2U, body + 645, 34U);

	/* Page 7 (seq 8): starts partial [255], then Page 8 (seq 9, missing continued=0!) drops it and delivers [18] with EOS. */
	segs[0] = 255U;
	off = append_page(stream, sizeof(stream), off, 0x00U, -1, 0x77777777U, 8U, segs, 1U, body + 679, 255U);

	segs[0] = 18U;
	off = append_page(stream, sizeof(stream), off, 0x04U, 600, 0x77777777U, 9U, segs, 1U, body + 934, 18U);

	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	ms.max_chunk = 0;

	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);

	/* Reads the 3 header packets. */
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "resync hdr 0");
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "resync hdr 1");
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "resync hdr 2");

	/* Sequence jump drops Page 1's 255 bytes and Page 2's 15-byte tail, returns Page 2's 25-byte fresh packet. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 25U && gran == 200 && last == 0, "resync after seq jump");
	check_cond(memcmp(pkt, body + 300, 25U) == 0, "resync after seq jump data");

	/* CRC error drops Page 3's 255 bytes and Page 4, returns Page 5's 35-byte fresh packet. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 35U && gran == 400 && last == 0, "resync after bad crc");
	check_cond(memcmp(pkt, body + 610, 35U) == 0, "resync after bad crc data");

	/* Unexpected continued=1 skips [12] and delivers [22]. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 22U && gran == 500 && last == 0, "resync unexpected cont");
	check_cond(memcmp(pkt, body + 657, 22U) == 0, "resync unexpected cont data");

	/* Missing continued=0 drops Page 7's 255 bytes and delivers Page 8's [18] with EOS. */
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc == 1 && pkt_len == 18U && gran == 600 && last == 1, "resync missing cont");
	check_cond(memcmp(pkt, body + 934, 18U) == 0, "resync missing cont data");

	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 0, "resync eos");
	strato_ogg_cleanup(&ogg);
}

/* Tests truncated files, > 1 MiB packet limit, and > 1024 empty page limit. */
static void
test_ogg_truncated_and_limits(void)
{
	unsigned char *stream;
	unsigned char body[256];
	uint8_t segs[255];
	size_t off;
	unsigned i;
	uint8_t fl;
	struct mem_stream ms;
	struct strato_ogg ogg;
	const unsigned char *pkt;
	size_t pkt_len;
	int64_t gran;
	int last;
	int rc;

	stream = malloc(1200000U);
	check_cond(stream != NULL, "limits alloc");
	fill_pattern(body, sizeof(body), 800U);

	/* Case A: truncated mid-page. */
	segs[0] = 50U;
	off = append_page(stream, 1200000U, 0U, 0x02U, 0, 0x88888888U, 0U, segs, 1U, body, 50U);
	ms.data = stream;
	ms.size = off - 10U;
	ms.pos = 0;
	ms.max_chunk = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) < 0, "truncated mid-page fails");
	strato_ogg_cleanup(&ogg);

	/* Case B: truncated mid-packet (dangling 255 lacing at EOF). */
	segs[0] = 255U;
	off = append_page(stream, 1200000U, 0U, 0x02U, 0, 0x88888888U, 0U, segs, 1U, body, 255U);
	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) < 0, "truncated mid-packet fails");
	strato_ogg_cleanup(&ogg);

	/* Case C: 1025 consecutive empty pages (> 1024 limit) fails. */
	off = 0;
	segs[0] = 10U;
	off = append_page(stream, 1200000U, off, 0x02U, 0, 0x88888888U, 0U, segs, 1U, body, 10U);
	for (i = 1U; i <= 1025U; i++)
		off = append_page(stream, 1200000U, off, 0x00U, -1, 0x88888888U, i, NULL, 0U, NULL, 0U);
	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) == 1, "empty limit pkt 0");
	check_cond(strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last) < 0, "1025 empty pages fails");
	strato_ogg_cleanup(&ogg);

	/* Case D: packet larger than 1 MiB fails. */
	off = 0;
	memset(segs, 255U, 255U);
	memset(stream + 900000U, 0x11, 255U * 255U);
	for (i = 0U; i < 17U; i++) {
		fl = (i == 0U) ? 0x02U : 0x01U;
		off = append_page(stream, 1200000U, off, fl, -1, 0x99999999U, i, segs, 255U, stream + 900000U, 255U * 255U);
	}
	ms.data = stream;
	ms.size = off;
	ms.pos = 0;
	strato_ogg_init(&ogg, mem_read_cb, &ms, NULL);
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc < 0, "packet > 1 MiB fails");
	rc = strato_ogg_packet(&ogg, &pkt, &pkt_len, &gran, &last);
	check_cond(rc < 0, "packet > 1 MiB sticky error");
	strato_ogg_cleanup(&ogg);

	free(stream);
}
