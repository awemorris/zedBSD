/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for the RDP ZGFX decompressor and MS-RDPEGFX surface,
 * cache, codec bridge, and frame compositing pipeline.
 */

#include "userland/desktop/librdp/rdp.h"
#include "userland/desktop/librdp/zgfx.h"
#include "userland/desktop/librdp/gfx-surface.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Deterministic PRNG seed and fuzzing iteration count. */
#define FUZZ_SEED		0x5A47465812345678ULL
#define FUZZ_ITERS		50000U
#define FUZZ_MAX_NS		1000000000LL

/* Failure counter incremented by every failed assertion. */
static unsigned int test_failures;

/* Total assertion counter for summary reporting. */
static unsigned int test_checks;

/*
 * Dynamic byte array used by test PDU builders and the ZGFX test compressor.
 */
struct byte_vec {
	uint8_t *data;
	size_t len;
	size_t cap;
};

/*
 * Bitstream writer used by the small ZGFX compressor in this test suite.
 */
struct bit_writer {
	struct byte_vec bytes;
	uint8_t cur;
	unsigned int bit_count;
};

/*
 * Recorded callbacks and captured output for testing struct rdp_gfx.
 */
struct mock_gfx_owner {
	uint8_t sent_buf[64];
	size_t sent_len;
	unsigned int send_count;
	int send_error;
	uint32_t reset_w;
	uint32_t reset_h;
	unsigned int reset_count;
	int reset_error;
	unsigned int avc_count;
	uint16_t avc_last_surface;
	uint32_t avc_fill_color;
	int avc_write_pixels;
	int avc_error;
	size_t avc_last_len;
	unsigned int avc_release_count;
	uint16_t avc_last_released;
	unsigned int frame_count;
	uint32_t frame_last_id;
	uint32_t frame_w;
	uint32_t frame_h;
	struct rdp_gfx_rect frame_damaged;
	uint32_t *frame_copy;
	size_t frame_copy_pixels;
	int frame_error;
	unsigned int rfx_count;
	unsigned int clear_count;
	unsigned int planar_count;
	int codec_error;
	int codec_noop;
	uint32_t codec_fill_color;
};

static void check_cond(int cond, const char *expr, int line);
static void vec_init(struct byte_vec *v);
static void vec_free(struct byte_vec *v);
static void vec_clear(struct byte_vec *v);
static void vec_push_u8(struct byte_vec *v, uint8_t b);
static void vec_push_u16_le(struct byte_vec *v, uint16_t val);
static void vec_push_u32_le(struct byte_vec *v, uint32_t val);
static void vec_push_u64_le(struct byte_vec *v, uint64_t val);
static void vec_push_bytes(struct byte_vec *v, const void *src, size_t len);
static void bw_init(struct bit_writer *bw);
static void bw_free(struct bit_writer *bw);
static void bw_put_bits(struct bit_writer *bw, uint32_t val, unsigned int count);
static void bw_emit_literal(struct bit_writer *bw, uint8_t b);
static void bw_emit_match_distance(struct bit_writer *bw, uint32_t dist);
static void bw_emit_match_length(struct bit_writer *bw, uint32_t len);
static void bw_emit_match(struct bit_writer *bw, uint32_t dist, uint32_t len);
static void bw_emit_unencoded(struct bit_writer *bw, const uint8_t *raw, uint32_t len);
static void bw_finish_segment(struct bit_writer *bw, struct byte_vec *seg_out);
static void append_pdu_hdr(struct byte_vec *v, uint16_t cmd_id, uint32_t body_len);
static void build_caps_confirm(struct byte_vec *v, uint32_t version, uint32_t flags);
static void build_reset_graphics(struct byte_vec *v, uint32_t w, uint32_t h, uint32_t monitors);
static void build_create_surface(struct byte_vec *v, uint16_t id, uint16_t w, uint16_t h);
static void build_delete_surface(struct byte_vec *v, uint16_t id);
static void build_map_to_output(struct byte_vec *v, uint16_t id, uint32_t x, uint32_t y);
static void build_start_frame(struct byte_vec *v, uint32_t ts, uint32_t frame_id);
static void build_end_frame(struct byte_vec *v, uint32_t frame_id);
static void build_solidfill(struct byte_vec *v, uint16_t surface_id, uint8_t b, uint8_t g, uint8_t r, uint8_t x, uint16_t count, const struct rdp_gfx_rect *rects);
static void build_surface_to_surface(struct byte_vec *v, uint16_t src_id, uint16_t dst_id, struct rdp_gfx_rect rect, uint16_t pt_count, const uint16_t *pts_xy);
static void build_surface_to_cache(struct byte_vec *v, uint16_t surface_id, uint64_t key, uint16_t slot, struct rdp_gfx_rect rect);
static void build_cache_to_surface(struct byte_vec *v, uint16_t slot, uint16_t surface_id, uint16_t pt_count, const uint16_t *pts_xy);
static void build_evict_cache(struct byte_vec *v, uint16_t slot);
static void build_wire_to_surface_1(struct byte_vec *v, uint16_t surface_id, uint16_t codec_id, struct rdp_gfx_rect rect, const uint8_t *payload, size_t payload_len);
static void build_wire_to_surface_2(struct byte_vec *v, uint16_t surface_id, uint16_t codec_id, uint32_t ctx_id, const uint8_t *payload, size_t payload_len);
static int mock_send(void *user, const uint8_t *data, size_t len);
static int mock_reset(void *user, uint32_t width, uint32_t height);
static int mock_avc(void *user, uint16_t surface_id, const uint8_t *data, size_t len, uint32_t *pixels, size_t stride, uint32_t width, uint32_t height);
static void mock_avc_release(void *user, uint16_t surface_id);
static int mock_frame(void *user, uint32_t frame_id, const uint32_t *pixels, size_t stride, uint32_t width, uint32_t height, const struct rdp_gfx_rect *damaged);
static int mock_planar(const uint8_t *data, size_t len, uint32_t width, uint32_t height, uint32_t *pixels, size_t stride);
static int mock_clear(struct rdp_clear *clear, const uint8_t *data, size_t len, uint32_t width, uint32_t height, uint32_t *pixels, size_t stride);
static int mock_rfx(struct rdp_rfx *rfx, const uint8_t *data, size_t len, uint32_t width, uint32_t height, uint32_t *pixels, size_t stride);
static void owner_free(struct mock_gfx_owner *owner);
static struct rdp_gfx *make_test_gfx(struct mock_gfx_owner *owner, int with_avc, int with_codecs);
static uint64_t next_rand(uint64_t *state);
static int64_t monotonic_ns(void);
static void test_zgfx_spec_examples(void);
static void test_zgfx_tokens_wrap_and_cross_message(void);
static void test_zgfx_errors_and_limits(void);
static void test_gfx_advertise_and_caps(void);
static void test_gfx_commands_and_overlap(void);
static void test_gfx_cache_and_replacement(void);
static void test_gfx_codecs_and_avc(void);
static void test_gfx_multi_pdu_frame_and_ack(void);
static void test_gfx_limits(void);
static void test_fuzz_corrupted(void);

#define CHECK(cond)	check_cond((cond) ? 1 : 0, #cond, __LINE__)

/*
 * Runs the complete graphics pipeline host test suite and reports PASS/FAIL.
 */
int
main(void)
{
	/* Exercises all ZGFX examples, ring wrap, cross-message history, and limits. */
	test_zgfx_spec_examples();
	test_zgfx_tokens_wrap_and_cross_message();
	test_zgfx_errors_and_limits();

	/* Exercises every graphics pipeline command, codec, frame ack, and limit. */
	test_gfx_advertise_and_caps();
	test_gfx_commands_and_overlap();
	test_gfx_cache_and_replacement();
	test_gfx_codecs_and_avc();
	test_gfx_multi_pdu_frame_and_ack();
	test_gfx_limits();

	/* Exercises 50,000 mutated inputs each on ZGFX and rdp_gfx_feed. */
	test_fuzz_corrupted();

	/* Reports the assertion summary and exits nonzero on any failure. */
	if (test_failures != 0U) {
		fprintf(stderr, "librdp-gfx-host-test: %u failures out of %u checks\n",
			test_failures, test_checks);
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("librdp-gfx-host-test: %u checks passed\n", test_checks);
	return 0;
}

/* Records one test assertion outcome. */
static void
check_cond(
	int cond,
	const char *expr,
	int line)
{
	/* Counts every check and logs failures with their line number. */
	test_checks++;
	if (cond == 0) {
		fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		test_failures++;
	}
}

/* Initializes an empty dynamic byte vector. */
static void
vec_init(
	struct byte_vec *v)
{
	/* Clears pointer, length, and capacity. */
	v->data = NULL;
	v->len = 0U;
	v->cap = 0U;
}

/* Releases storage owned by a dynamic byte vector. */
static void
vec_free(
	struct byte_vec *v)
{
	/* Frees the buffer and resets fields. */
	free(v->data);
	v->data = NULL;
	v->len = 0U;
	v->cap = 0U;
}

/* Resets the length of a byte vector without freeing its allocation. */
static void
vec_clear(
	struct byte_vec *v)
{
	/* Discards current bytes. */
	v->len = 0U;
}

/* Appends one byte to a dynamic byte vector, aborting on allocation failure. */
static void
vec_push_u8(
	struct byte_vec *v,
	uint8_t b)
{
	size_t new_cap;
	uint8_t *new_data;

	/* Grows backing storage geometrically when full. */
	if (v->len == v->cap) {
		new_cap = v->cap == 0U ? 256U : v->cap * 2U;
		new_data = (uint8_t *)realloc(v->data, new_cap);
		if (new_data == NULL)
			abort();

		/* Keeps the grown buffer. */
		v->data = new_data;
		v->cap = new_cap;
	}

	/* Stores the appended byte. */
	v->data[v->len] = b;
	v->len++;
}

/* Appends a 16-bit little-endian unsigned integer to v. */
static void
vec_push_u16_le(
	struct byte_vec *v,
	uint16_t val)
{
	/* Emits low byte then high byte. */
	vec_push_u8(v, (uint8_t)(val & 0xFFU));
	vec_push_u8(v, (uint8_t)((val >> 8) & 0xFFU));
}

/* Appends a 32-bit little-endian unsigned integer to v. */
static void
vec_push_u32_le(
	struct byte_vec *v,
	uint32_t val)
{
	/* Emits four bytes from LSB to MSB. */
	vec_push_u8(v, (uint8_t)(val & 0xFFU));
	vec_push_u8(v, (uint8_t)((val >> 8) & 0xFFU));
	vec_push_u8(v, (uint8_t)((val >> 16) & 0xFFU));
	vec_push_u8(v, (uint8_t)((val >> 24) & 0xFFU));
}

/* Appends a 64-bit little-endian unsigned integer to v. */
static void
vec_push_u64_le(
	struct byte_vec *v,
	uint64_t val)
{
	/* Emits low 32 bits followed by high 32 bits. */
	vec_push_u32_le(v, (uint32_t)(val & 0xFFFFFFFFULL));
	vec_push_u32_le(v, (uint32_t)((val >> 32) & 0xFFFFFFFFULL));
}

/* Appends a contiguous byte slice to v. */
static void
vec_push_bytes(
	struct byte_vec *v,
	const void *src,
	size_t len)
{
	const uint8_t *p;
	size_t i;

	/* Appends each byte in order. */
	p = (const uint8_t *)src;
	for (i = 0U; i < len; i++)
		vec_push_u8(v, p[i]);
}

/* Initializes a ZGFX bitstream writer. */
static void
bw_init(
	struct bit_writer *bw)
{
	/* Clears the byte vector and partial-byte accumulator. */
	vec_init(&bw->bytes);
	bw->cur = 0U;
	bw->bit_count = 0U;
}

/* Releases resources held by a ZGFX bitstream writer. */
static void
bw_free(
	struct bit_writer *bw)
{
	/* Frees the underlying byte vector. */
	vec_free(&bw->bytes);
}

/* Writes count bits (MSB-first) into the ZGFX bitstream writer. */
static void
bw_put_bits(
	struct bit_writer *bw,
	uint32_t val,
	unsigned int count)
{
	unsigned int i;
	uint32_t bit;

	/* Shifts bits into cur from MSB to LSB and flushes full bytes. */
	for (i = count; i > 0U; i--) {
		bit = (val >> (i - 1U)) & 1U;
		bw->cur = (uint8_t)((bw->cur << 1) | bit);
		bw->bit_count++;
		if (bw->bit_count == 8U) {
			vec_push_u8(&bw->bytes, bw->cur);
			bw->cur = 0U;
			bw->bit_count = 0U;
		}
	}
}

/* Encodes one literal byte using its short Huffman token or 9-bit fallback. */
static void
bw_emit_literal(
	struct bit_writer *bw,
	uint8_t b)
{
	/* Maps the 25 short-code literals to their exact table prefixes. */
	switch (b) {
	case 0x00U:
		bw_put_bits(bw, 24U, 5U);
		return;
	case 0x01U:
		bw_put_bits(bw, 25U, 5U);
		return;
	case 0x02U:
		bw_put_bits(bw, 52U, 6U);
		return;
	case 0x03U:
		bw_put_bits(bw, 53U, 6U);
		return;
	case 0xFFU:
		bw_put_bits(bw, 54U, 6U);
		return;
	case 0x04U:
		bw_put_bits(bw, 110U, 7U);
		return;
	case 0x05U:
		bw_put_bits(bw, 111U, 7U);
		return;
	case 0x06U:
		bw_put_bits(bw, 112U, 7U);
		return;
	case 0x07U:
		bw_put_bits(bw, 113U, 7U);
		return;
	case 0x08U:
		bw_put_bits(bw, 114U, 7U);
		return;
	case 0x09U:
		bw_put_bits(bw, 115U, 7U);
		return;
	case 0x0AU:
		bw_put_bits(bw, 116U, 7U);
		return;
	case 0x0BU:
		bw_put_bits(bw, 117U, 7U);
		return;
	case 0x3AU:
		bw_put_bits(bw, 118U, 7U);
		return;
	case 0x3BU:
		bw_put_bits(bw, 119U, 7U);
		return;
	case 0x3CU:
		bw_put_bits(bw, 120U, 7U);
		return;
	case 0x3DU:
		bw_put_bits(bw, 121U, 7U);
		return;
	case 0x3EU:
		bw_put_bits(bw, 122U, 7U);
		return;
	case 0x3FU:
		bw_put_bits(bw, 123U, 7U);
		return;
	case 0x40U:
		bw_put_bits(bw, 124U, 7U);
		return;
	case 0x80U:
		bw_put_bits(bw, 125U, 7U);
		return;
	case 0x0CU:
		bw_put_bits(bw, 252U, 8U);
		return;
	case 0x38U:
		bw_put_bits(bw, 253U, 8U);
		return;
	case 0x39U:
		bw_put_bits(bw, 254U, 8U);
		return;
	case 0x66U:
		bw_put_bits(bw, 255U, 8U);
		return;
	default:
		break;
	}

	/* Encodes all other literals with a leading 0 bit and 8 value bits. */
	bw_put_bits(bw, 0U, 1U);
	bw_put_bits(bw, (uint32_t)b, 8U);
}

/* Encodes a match distance token (1..2,500,000 or intentional out-of-range). */
static void
bw_emit_match_distance(
	struct bit_writer *bw,
	uint32_t dist)
{
	/* Selects the matching distance bucket from the static token table. */
	if (dist <= 31U) {
		bw_put_bits(bw, 17U, 5U);
		bw_put_bits(bw, dist, 5U);
	} else if (dist <= 159U) {
		bw_put_bits(bw, 18U, 5U);
		bw_put_bits(bw, dist - 32U, 7U);
	} else if (dist <= 671U) {
		bw_put_bits(bw, 19U, 5U);
		bw_put_bits(bw, dist - 160U, 9U);
	} else if (dist <= 1695U) {
		bw_put_bits(bw, 20U, 5U);
		bw_put_bits(bw, dist - 672U, 10U);
	} else if (dist <= 5791U) {
		bw_put_bits(bw, 21U, 5U);
		bw_put_bits(bw, dist - 1696U, 12U);
	} else if (dist <= 22175U) {
		bw_put_bits(bw, 44U, 6U);
		bw_put_bits(bw, dist - 5792U, 14U);
	} else if (dist <= 54943U) {
		bw_put_bits(bw, 45U, 6U);
		bw_put_bits(bw, dist - 22176U, 15U);
	} else if (dist <= 317087U) {
		bw_put_bits(bw, 92U, 7U);
		bw_put_bits(bw, dist - 54944U, 18U);
	} else if (dist <= 1365663U) {
		bw_put_bits(bw, 93U, 7U);
		bw_put_bits(bw, dist - 317088U, 20U);
	} else if (dist <= 2414239U) {
		bw_put_bits(bw, 188U, 8U);
		bw_put_bits(bw, dist - 1365664U, 20U);
	} else {
		bw_put_bits(bw, 189U, 8U);
		bw_put_bits(bw, dist - 2414240U, 21U);
	}
}

/* Encodes a match length (3..65535) using the unary-plus-offset length code. */
static void
bw_emit_match_length(
	struct bit_writer *bw,
	uint32_t len)
{
	unsigned int ones;
	uint32_t base;

	/* Length 3 uses the single-bit prefix 0. */
	if (len == 3U) {
		bw_put_bits(bw, 0U, 1U);
		return;
	}

	/* Finds the power-of-two bucket 2^(ones + 1) covering len. */
	ones = 1U;
	base = 4U;
	while (len >= base * 2U) {
		ones++;
		base *= 2U;
	}

	/* Emits ones 1 bits, a terminating 0 bit, and ones + 1 offset bits. */
	bw_put_bits(bw, ((uint32_t)1U << ones) - 1U, ones);
	bw_put_bits(bw, 0U, 1U);
	bw_put_bits(bw, len - base, ones + 1U);
}

/* Encodes a complete match token (distance followed by length). */
static void
bw_emit_match(
	struct bit_writer *bw,
	uint32_t dist,
	uint32_t len)
{
	/* Emits distance token then length token. */
	bw_emit_match_distance(bw, dist);
	bw_emit_match_length(bw, len);
}

/* Encodes a distance-0 unencoded byte run aligned to a byte boundary. */
static void
bw_emit_unencoded(
	struct bit_writer *bw,
	const uint8_t *raw,
	uint32_t len)
{
	uint32_t i;

	/* Emits 10001 00000 and the 15-bit length count. */
	bw_put_bits(bw, 17U, 5U);
	bw_put_bits(bw, 0U, 5U);
	bw_put_bits(bw, len, 15U);

	/* Pads to the next whole byte boundary with zero bits. */
	if (bw->bit_count != 0U)
		bw_put_bits(bw, 0U, 8U - bw->bit_count);

	/* Appends the raw bytes verbatim. */
	for (i = 0U; i < len; i++)
		vec_push_u8(&bw->bytes, raw[i]);
}

/* Finishes a compressed segment with header 0x24 and trailing unused-bit count. */
static void
bw_finish_segment(
	struct bit_writer *bw,
	struct byte_vec *seg_out)
{
	uint8_t unused;

	/* Flushes any partial trailing byte and records its unused bit count. */
	unused = 0U;
	if (bw->bit_count != 0U) {
		unused = (uint8_t)(8U - bw->bit_count);
		vec_push_u8(&bw->bytes, (uint8_t)(bw->cur << unused));
		bw->cur = 0U;
		bw->bit_count = 0U;
	}

	/* Emits the 0x24 header, bitstream bytes, and unused-bit trailer. */
	vec_push_u8(seg_out, 0x24U);
	vec_push_bytes(seg_out, bw->bytes.data, bw->bytes.len);
	vec_push_u8(seg_out, unused);
}

/* Appends an 8-byte RDPGFX_HEADER for cmd_id and body_len. */
static void
append_pdu_hdr(
	struct byte_vec *v,
	uint16_t cmd_id,
	uint32_t body_len)
{
	/* Writes cmdId, zero flags, and pduLength = 8 + body_len. */
	vec_push_u16_le(v, cmd_id);
	vec_push_u16_le(v, 0U);
	vec_push_u32_le(v, 8U + body_len);
}

/* Appends an RDPGFX_CAPS_CONFIRM_PDU to v. */
static void
build_caps_confirm(
	struct byte_vec *v,
	uint32_t version,
	uint32_t flags)
{
	/* Encodes a 20-byte CAPS_CONFIRM PDU with a 4-byte flags payload. */
	append_pdu_hdr(v, 0x0013U, 12U);
	vec_push_u32_le(v, version);
	vec_push_u32_le(v, 4U);
	vec_push_u32_le(v, flags);
}

/* Appends an RDPGFX_RESET_GRAPHICS_PDU with monitors entries to v. */
static void
build_reset_graphics(
	struct byte_vec *v,
	uint32_t w,
	uint32_t h,
	uint32_t monitors)
{
	uint32_t i;

	/* Encodes width, height, monitorCount, and monitorCount zeroed defs. */
	append_pdu_hdr(v, 0x000EU, 12U + monitors * 20U);
	vec_push_u32_le(v, w);
	vec_push_u32_le(v, h);
	vec_push_u32_le(v, monitors);
	for (i = 0U; i < monitors * 5U; i++)
		vec_push_u32_le(v, 0U);
}

/* Appends an RDPGFX_CREATE_SURFACE_PDU to v. */
static void
build_create_surface(
	struct byte_vec *v,
	uint16_t id,
	uint16_t w,
	uint16_t h)
{
	/* Encodes surfaceId, width, height, and PIXEL_FORMAT_XRGB_8888 (0x20). */
	append_pdu_hdr(v, 0x0009U, 7U);
	vec_push_u16_le(v, id);
	vec_push_u16_le(v, w);
	vec_push_u16_le(v, h);
	vec_push_u8(v, 0x20U);
}

/* Appends an RDPGFX_DELETE_SURFACE_PDU to v. */
static void
build_delete_surface(
	struct byte_vec *v,
	uint16_t id)
{
	/* Encodes surfaceId. */
	append_pdu_hdr(v, 0x000AU, 2U);
	vec_push_u16_le(v, id);
}

/* Appends an RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU to v. */
static void
build_map_to_output(
	struct byte_vec *v,
	uint16_t id,
	uint32_t x,
	uint32_t y)
{
	/* Encodes surfaceId, reserved zero, outputOriginX, and outputOriginY. */
	append_pdu_hdr(v, 0x000FU, 12U);
	vec_push_u16_le(v, id);
	vec_push_u16_le(v, 0U);
	vec_push_u32_le(v, x);
	vec_push_u32_le(v, y);
}

/* Appends an RDPGFX_START_FRAME_PDU to v. */
static void
build_start_frame(
	struct byte_vec *v,
	uint32_t ts,
	uint32_t frame_id)
{
	/* Encodes timestamp and frameId. */
	append_pdu_hdr(v, 0x000BU, 8U);
	vec_push_u32_le(v, ts);
	vec_push_u32_le(v, frame_id);
}

/* Appends an RDPGFX_END_FRAME_PDU to v. */
static void
build_end_frame(
	struct byte_vec *v,
	uint32_t frame_id)
{
	/* Encodes frameId. */
	append_pdu_hdr(v, 0x000CU, 4U);
	vec_push_u32_le(v, frame_id);
}

/* Appends an RDPGFX_SOLIDFILL_PDU to v. */
static void
build_solidfill(
	struct byte_vec *v,
	uint16_t surface_id,
	uint8_t b,
	uint8_t g,
	uint8_t r,
	uint8_t x,
	uint16_t count,
	const struct rdp_gfx_rect *rects)
{
	uint16_t i;

	/* Encodes surfaceId, BGRX color, rect count, and rect array. */
	append_pdu_hdr(v, 0x0004U, 8U + (uint32_t)count * 8U);
	vec_push_u16_le(v, surface_id);
	vec_push_u8(v, b);
	vec_push_u8(v, g);
	vec_push_u8(v, r);
	vec_push_u8(v, x);
	vec_push_u16_le(v, count);
	for (i = 0U; i < count; i++) {
		vec_push_u16_le(v, rects[i].left);
		vec_push_u16_le(v, rects[i].top);
		vec_push_u16_le(v, rects[i].right);
		vec_push_u16_le(v, rects[i].bottom);
	}
}

/* Appends an RDPGFX_SURFACE_TO_SURFACE_PDU to v. */
static void
build_surface_to_surface(
	struct byte_vec *v,
	uint16_t src_id,
	uint16_t dst_id,
	struct rdp_gfx_rect rect,
	uint16_t pt_count,
	const uint16_t *pts_xy)
{
	uint16_t i;

	/* Encodes src, dst, rectSrc, destPtsCount, and destination points. */
	append_pdu_hdr(v, 0x0005U, 14U + (uint32_t)pt_count * 4U);
	vec_push_u16_le(v, src_id);
	vec_push_u16_le(v, dst_id);
	vec_push_u16_le(v, rect.left);
	vec_push_u16_le(v, rect.top);
	vec_push_u16_le(v, rect.right);
	vec_push_u16_le(v, rect.bottom);
	vec_push_u16_le(v, pt_count);
	for (i = 0U; i < pt_count; i++) {
		vec_push_u16_le(v, pts_xy[i * 2U]);
		vec_push_u16_le(v, pts_xy[i * 2U + 1U]);
	}
}

/* Appends an RDPGFX_SURFACE_TO_CACHE_PDU to v. */
static void
build_surface_to_cache(
	struct byte_vec *v,
	uint16_t surface_id,
	uint64_t key,
	uint16_t slot,
	struct rdp_gfx_rect rect)
{
	/* Encodes surfaceId, cacheKey, cacheSlot, and rectSrc. */
	append_pdu_hdr(v, 0x0006U, 20U);
	vec_push_u16_le(v, surface_id);
	vec_push_u64_le(v, key);
	vec_push_u16_le(v, slot);
	vec_push_u16_le(v, rect.left);
	vec_push_u16_le(v, rect.top);
	vec_push_u16_le(v, rect.right);
	vec_push_u16_le(v, rect.bottom);
}

/* Appends an RDPGFX_CACHE_TO_SURFACE_PDU to v. */
static void
build_cache_to_surface(
	struct byte_vec *v,
	uint16_t slot,
	uint16_t surface_id,
	uint16_t pt_count,
	const uint16_t *pts_xy)
{
	uint16_t i;

	/* Encodes cacheSlot, surfaceId, destPtsCount, and destination points. */
	append_pdu_hdr(v, 0x0007U, 6U + (uint32_t)pt_count * 4U);
	vec_push_u16_le(v, slot);
	vec_push_u16_le(v, surface_id);
	vec_push_u16_le(v, pt_count);
	for (i = 0U; i < pt_count; i++) {
		vec_push_u16_le(v, pts_xy[i * 2U]);
		vec_push_u16_le(v, pts_xy[i * 2U + 1U]);
	}
}

/* Appends an RDPGFX_EVICT_CACHE_ENTRY_PDU to v. */
static void
build_evict_cache(
	struct byte_vec *v,
	uint16_t slot)
{
	/* Encodes cacheSlot. */
	append_pdu_hdr(v, 0x0008U, 2U);
	vec_push_u16_le(v, slot);
}

/* Appends an RDPGFX_WIRE_TO_SURFACE_PDU_1 to v. */
static void
build_wire_to_surface_1(
	struct byte_vec *v,
	uint16_t surface_id,
	uint16_t codec_id,
	struct rdp_gfx_rect rect,
	const uint8_t *payload,
	size_t payload_len)
{
	/* Encodes the 17-byte fixed fields followed by bitmapData. */
	append_pdu_hdr(v, 0x0001U, 17U + (uint32_t)payload_len);
	vec_push_u16_le(v, surface_id);
	vec_push_u16_le(v, codec_id);
	vec_push_u8(v, 0x20U);
	vec_push_u16_le(v, rect.left);
	vec_push_u16_le(v, rect.top);
	vec_push_u16_le(v, rect.right);
	vec_push_u16_le(v, rect.bottom);
	vec_push_u32_le(v, (uint32_t)payload_len);
	vec_push_bytes(v, payload, payload_len);
}

/* Appends an RDPGFX_WIRE_TO_SURFACE_PDU_2 to v. */
static void
build_wire_to_surface_2(
	struct byte_vec *v,
	uint16_t surface_id,
	uint16_t codec_id,
	uint32_t ctx_id,
	const uint8_t *payload,
	size_t payload_len)
{
	/* Encodes the 13-byte fixed fields followed by bitmapData. */
	append_pdu_hdr(v, 0x0002U, 13U + (uint32_t)payload_len);
	vec_push_u16_le(v, surface_id);
	vec_push_u16_le(v, codec_id);
	vec_push_u32_le(v, ctx_id);
	vec_push_u8(v, 0x20U);
	vec_push_u32_le(v, (uint32_t)payload_len);
	vec_push_bytes(v, payload, payload_len);
}

/* Records outbound graphics PDUs emitted by the pipeline. */
static int
mock_send(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct mock_gfx_owner *o;

	/* Captures the latest sent PDU bytes up to the mock buffer size. */
	o = (struct mock_gfx_owner *)user;
	o->send_count++;
	o->sent_len = len;
	if (len <= sizeof(o->sent_buf))
		memcpy(o->sent_buf, data, len);

	/* Propagates an injected send error when requested. */
	if (o->send_error != RDP_OK)
		return o->send_error;

	/* Succeeded: PDU recorded. */
	return RDP_OK;
}

/* Records RESET_GRAPHICS notifications from the pipeline. */
static int
mock_reset(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct mock_gfx_owner *o;

	/* Records the latest output dimensions. */
	o = (struct mock_gfx_owner *)user;
	o->reset_count++;
	o->reset_w = width;
	o->reset_h = height;

	/* Propagates an injected reset error when requested. */
	if (o->reset_error != RDP_OK)
		return o->reset_error;

	/* Succeeded: reset notification recorded. */
	return RDP_OK;
}

/* Simulates H.264 decoding into a full-surface scratch picture. */
static int
mock_avc(
	void *user,
	uint16_t surface_id,
	const uint8_t *data,
	size_t len,
	uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height)
{
	struct mock_gfx_owner *o;
	uint32_t y;
	uint32_t x;

	/* Records call metadata for verification. */
	(void)data;
	o = (struct mock_gfx_owner *)user;
	o->avc_count++;
	o->avc_last_surface = surface_id;
	o->avc_last_len = len;

	/* Optionally fails without updating pixels. */
	if (o->avc_error != RDP_OK)
		return o->avc_error;

	/* Paints the entire scratch picture when avc_write_pixels is enabled. */
	if (o->avc_write_pixels != 0) {
		for (y = 0U; y < height; y++) {
			for (x = 0U; x < width; x++)
				pixels[(size_t)y * stride + x] = o->avc_fill_color;
		}
	}

	/* Succeeded: mock AVC decode finished. */
	return RDP_OK;
}

/* Records surface H.264 decoder release notifications. */
static void
mock_avc_release(
	void *user,
	uint16_t surface_id)
{
	struct mock_gfx_owner *o;

	/* Records the released surface identifier. */
	o = (struct mock_gfx_owner *)user;
	o->avc_release_count++;
	o->avc_last_released = surface_id;
}

/* Captures the completed output framebuffer and damaged rectangle on END_FRAME. */
static int
mock_frame(
	void *user,
	uint32_t frame_id,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height,
	const struct rdp_gfx_rect *damaged)
{
	struct mock_gfx_owner *o;
	size_t need;
	uint32_t y;

	/* Records frame metadata and damaged rectangle. */
	o = (struct mock_gfx_owner *)user;
	o->frame_count++;
	o->frame_last_id = frame_id;
	o->frame_w = width;
	o->frame_h = height;
	o->frame_damaged = *damaged;

	/* Copies the output framebuffer for post-call pixel assertions. */
	need = (size_t)width * (size_t)height;
	if (need > o->frame_copy_pixels) {
		free(o->frame_copy);
		o->frame_copy = (uint32_t *)malloc(need * sizeof(uint32_t));
		if (o->frame_copy == NULL)
			return RDP_ERR_NOMEM;

		/* Records the new room. */
		o->frame_copy_pixels = need;
	}

	/* Keeps a copy of the frame's pixels. */
	if (pixels != NULL && need > 0U) {
		for (y = 0U; y < height; y++) {
			memcpy(o->frame_copy + (size_t)y * (size_t)width,
			       pixels + (size_t)y * stride,
			       (size_t)width * sizeof(uint32_t));
		}
	}

	/* Propagates an injected frame callback error when requested. */
	if (o->frame_error != RDP_OK)
		return o->frame_error;

	/* Succeeded: frame snapshot captured. */
	return RDP_OK;
}

/* Active mock owner pointer for mock_planar, which takes no state parameter. */
static struct mock_gfx_owner *g_planar_owner;

/* Simulates Planar bitmap decoding into a surface sub-rectangle. */
static int
mock_planar(
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	uint32_t y;
	uint32_t x;
	uint32_t color;

	/* Records invocation against the active test owner. */
	(void)data;
	(void)len;
	if (g_planar_owner != NULL) {
		g_planar_owner->planar_count++;
		if (g_planar_owner->codec_error != RDP_OK)
			return g_planar_owner->codec_error;

		/* A codec asked to do nothing draws nothing. */
		if (g_planar_owner->codec_noop != 0)
			return RDP_OK;

		/* Takes the color the test chose. */
		color = g_planar_owner->codec_fill_color;
	} else {
		color = 0xFF112233U;
	}

	/* Writes the test color across the target rectangle using stride. */
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++)
			pixels[(size_t)y * stride + x] = color;
	}

	/* Succeeded: mock Planar decode completed. */
	return RDP_OK;
}

/* Simulates ClearCodec bitmap decoding into a surface sub-rectangle. */
static int
mock_clear(
	struct rdp_clear *clear,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	struct mock_gfx_owner *o;
	uint32_t y;
	uint32_t x;

	/* Uses the borrowed clear pointer to reach the test owner. */
	(void)data;
	(void)len;
	o = (struct mock_gfx_owner *)clear;
	o->clear_count++;
	if (o->codec_error != RDP_OK)
		return o->codec_error;

	/* Writes the test color across the target rectangle using stride. */
	if (o->codec_noop == 0) {
		for (y = 0U; y < height; y++) {
			for (x = 0U; x < width; x++)
				pixels[(size_t)y * stride + x] = o->codec_fill_color;
		}
	}

	/* Succeeded: mock ClearCodec decode completed. */
	return RDP_OK;
}

/* Simulates RemoteFX (CAVIDEO) decoding into a surface sub-rectangle. */
static int
mock_rfx(
	struct rdp_rfx *rfx,
	const uint8_t *data,
	size_t len,
	uint32_t width,
	uint32_t height,
	uint32_t *pixels,
	size_t stride)
{
	struct mock_gfx_owner *o;
	uint32_t y;
	uint32_t x;

	/* Uses the borrowed rfx pointer to reach the test owner. */
	(void)data;
	(void)len;
	o = (struct mock_gfx_owner *)rfx;
	o->rfx_count++;
	if (o->codec_error != RDP_OK)
		return o->codec_error;

	/* Writes the test color across the target rectangle using stride. */
	if (o->codec_noop == 0) {
		for (y = 0U; y < height; y++) {
			for (x = 0U; x < width; x++)
				pixels[(size_t)y * stride + x] = o->codec_fill_color;
		}
	}

	/* Succeeded: mock RemoteFX decode completed. */
	return RDP_OK;
}

/* Releases snapshot storage owned by a mock_gfx_owner. */
static void
owner_free(
	struct mock_gfx_owner *owner)
{
	/* Frees any captured output copy. */
	free(owner->frame_copy);
	owner->frame_copy = NULL;
	owner->frame_copy_pixels = 0U;
}

/* Creates a test rdp_gfx instance wired to owner with optional AVC and codecs. */
static struct rdp_gfx *
make_test_gfx(
	struct mock_gfx_owner *owner,
	int with_avc,
	int with_codecs)
{
	struct rdp_gfx_ops ops;
	struct rdp_gfx_codecs codecs;
	struct rdp_gfx *gfx;

	/* Populates the owner callbacks. */
	memset(owner, 0, sizeof(*owner));
	memset(&ops, 0, sizeof(ops));
	ops.send = mock_send;
	ops.reset = mock_reset;
	ops.avc = with_avc != 0 ? mock_avc : NULL;
	ops.avc_release = mock_avc_release;
	ops.frame = mock_frame;

	/* Populates optional mock bitmap codecs. */
	memset(&codecs, 0, sizeof(codecs));
	if (with_codecs != 0) {
		codecs.planar = mock_planar;
		codecs.clear = mock_clear;
		codecs.rfx = mock_rfx;
		codecs.clear_state = (struct rdp_clear *)owner;
		codecs.rfx_state = (struct rdp_rfx *)owner;
	}

	/* Lets the planar stub find its owner. */
	g_planar_owner = owner;

	/* Allocates the pipeline context under test. */
	gfx = rdp_gfx_new(&ops, &codecs, owner);
	CHECK(gfx != NULL);

	/* Succeeded: returns the initialized pipeline. */
	return gfx;
}

/* Advances a deterministic 64-bit xorshift PRNG. */
static uint64_t
next_rand(
	uint64_t *state)
{
	uint64_t x;

	/* Applies xorshift64* mixing steps. */
	x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;

	/* Succeeded: returns the next pseudorandom value. */
	return x * 2685821657736338717ULL;
}

/* Reads the monotonic clock in nanoseconds for per-call timing bounds. */
static int64_t
monotonic_ns(void)
{
	struct timespec ts;
	int result;

	/* Queries CLOCK_MONOTONIC for elapsed wall time. */
	result = clock_gettime(CLOCK_MONOTONIC, &ts);
	if (result != 0)
		return 0;

	/* Succeeded: returns nanoseconds since clock epoch. */
	return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

/* Verifies all five official compression examples from MS-RDPEGFX 4.2.1.1. */
static void
test_zgfx_spec_examples(void)
{
	static const uint8_t ex1_in[] = {
		0xE0U, 0x24U, 0xCEU, 0x9BU, 0x19U, 0x62U, 0x18U, 0x00U
	};
	static const uint8_t ex1_exp[] = {
		0x01U, 0x02U, 0xFFU, 0x65U, 0x65U, 0x65U, 0x65U, 0x65U
	};
	static const uint8_t ex2_in[] = {
		0xE0U, 0x04U,
		0x54U, 0x68U, 0x65U, 0x20U, 0x71U, 0x75U, 0x69U, 0x63U,
		0x6BU, 0x20U, 0x62U, 0x72U, 0x6FU, 0x77U, 0x6EU, 0x20U,
		0x66U, 0x6FU, 0x78U, 0x20U, 0x6AU, 0x75U, 0x6DU, 0x70U,
		0x73U, 0x20U, 0x6FU, 0x76U, 0x65U, 0x72U, 0x20U, 0x74U,
		0x68U, 0x65U, 0x20U, 0x6CU, 0x61U, 0x7AU, 0x79U, 0x20U,
		0x64U, 0x6FU, 0x67U
	};
	static const char ex2_exp[] = "The quick brown fox jumps over the lazy dog";
	static const uint8_t ex3_in[] = {
		0xE0U, 0x24U, 0x20U, 0x90U, 0x88U, 0x71U, 0x1FU, 0xB2U, 0x01U
	};
	static const uint8_t ex4_in[] = {
		0xE1U, 0x03U, 0x00U, 0x2BU, 0x00U, 0x00U, 0x00U, 0x11U,
		0x00U, 0x00U, 0x00U, 0x04U, 0x54U, 0x68U, 0x65U, 0x20U,
		0x71U, 0x75U, 0x69U, 0x63U, 0x6BU, 0x20U, 0x62U, 0x72U,
		0x6FU, 0x77U, 0x6EU, 0x20U, 0x0EU, 0x00U, 0x00U, 0x00U,
		0x04U, 0x66U, 0x6FU, 0x78U, 0x20U, 0x6AU, 0x75U, 0x6DU,
		0x70U, 0x73U, 0x20U, 0x6FU, 0x76U, 0x65U, 0x10U, 0x00U,
		0x00U, 0x00U, 0x24U, 0x39U, 0x08U, 0x0EU, 0x91U, 0xF8U,
		0xD8U, 0x61U, 0x3DU, 0x1EU, 0x44U, 0x06U, 0x43U, 0x79U,
		0x9CU, 0x02U
	};
	uint8_t ex3_exp[60];
	uint8_t ex5_exp[1000];
	uint8_t ex5_in[1007];
	struct rdp_zgfx *zgfx;
	const uint8_t *out;
	size_t out_len;
	size_t i;
	int err;

	/* Tests Example 1: short literals + regular literal + overlapping match. */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, ex1_in, sizeof(ex1_in), &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == sizeof(ex1_exp));
	CHECK(out_len == sizeof(ex1_exp) && memcmp(out, ex1_exp, sizeof(ex1_exp)) == 0);
	rdp_zgfx_free(zgfx);

	/* Tests Example 2: single unencoded segment. */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, ex2_in, sizeof(ex2_in), &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == 43U);
	CHECK(out_len == 43U && memcmp(out, ex2_exp, 43U) == 0);
	rdp_zgfx_free(zgfx);

	/* Tests Example 3: overlapping match producing "ABC" twenty times. */
	for (i = 0U; i < 20U; i++) {
		ex3_exp[i * 3U + 0U] = (uint8_t)'A';
		ex3_exp[i * 3U + 1U] = (uint8_t)'B';
		ex3_exp[i * 3U + 2U] = (uint8_t)'C';
	}

	/* Expands example 3. */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, ex3_in, sizeof(ex3_in), &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == sizeof(ex3_exp));
	CHECK(out_len == sizeof(ex3_exp) && memcmp(out, ex3_exp, sizeof(ex3_exp)) == 0);
	rdp_zgfx_free(zgfx);

	/* Tests Example 4: multipart envelope mixing raw and compressed segments. */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, ex4_in, sizeof(ex4_in), &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == 43U);
	CHECK(out_len == 43U && memcmp(out, ex2_exp, 43U) == 0);
	rdp_zgfx_free(zgfx);

	/* Tests Example 5: unencoded sequence (distance 0, 1000 raw bytes). */
	memcpy(ex5_exp, ex2_exp, 43U);
	ex5_exp[43] = 0xBAU;
	ex5_exp[44] = 0xADU;
	ex5_exp[45] = 0xC0U;
	ex5_exp[46] = 0xDEU;
	ex5_exp[47] = 0xF1U;
	for (i = 48U; i < 1000U; i++)
		ex5_exp[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);

	/* Builds example 5 as one segment. */
	ex5_in[0] = 0xE0U;
	ex5_in[1] = 0x24U;
	ex5_in[2] = 0x88U;
	ex5_in[3] = 0x01U;
	ex5_in[4] = 0xF4U;
	ex5_in[5] = 0x00U;
	memcpy(ex5_in + 6U, ex5_exp, 1000U);
	ex5_in[1006] = 0x00U;
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, ex5_in, sizeof(ex5_in), &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == 1000U);
	CHECK(out_len == 1000U && memcmp(out, ex5_exp, 1000U) == 0);
	rdp_zgfx_free(zgfx);
}

/* Verifies all 256 literals, history wrap beyond 2,500,000 bytes, and cross-message matches. */
static void
test_zgfx_tokens_wrap_and_cross_message(void)
{
	struct rdp_zgfx *zgfx;
	struct bit_writer bw;
	struct byte_vec msg;
	struct byte_vec seg;
	uint8_t all_bytes[256];
	uint8_t *big_expected;
	const uint8_t *out;
	size_t out_len;
	size_t total_len;
	size_t offset;
	size_t chunk;
	uint32_t i;
	uint32_t dist_tests[13];
	size_t num_dists;
	size_t d;
	uint32_t dist;
	uint32_t seg_count;
	int err;

	/* Encodes all 256 byte values (exercising every short literal token) in one segment. */
	bw_init(&bw);
	vec_init(&msg);
	vec_init(&seg);
	for (i = 0U; i < 256U; i++) {
		all_bytes[i] = (uint8_t)i;
		bw_emit_literal(&bw, (uint8_t)i);
	}

	/* Sends every byte value as a literal in one segment. */
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == 256U && memcmp(out, all_bytes, 256U) == 0);

	/* Sends a second message referencing history emitted by the first message. */
	bw_free(&bw);
	bw_init(&bw);
	vec_clear(&msg);
	bw_emit_match(&bw, 256U, 16U);
	bw_emit_unencoded(&bw, (const uint8_t *)"ZGFX", 4U);
	bw_emit_match(&bw, 4U, 12U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == 32U);
	CHECK(out_len == 32U && memcmp(out, all_bytes, 16U) == 0);
	CHECK(out_len == 32U && memcmp(out + 16U, "ZGFXZGFXZGFXZGFX", 16U) == 0);
	rdp_zgfx_free(zgfx);

	/* Builds a 2,600,000-byte stream wrapping the 2,500,000-byte history ring. */
	total_len = 2600000U;
	big_expected = (uint8_t *)malloc(total_len + 256U);
	CHECK(big_expected != NULL);
	for (offset = 0U; offset < total_len; offset++) {
		/* Repeats a 64-byte block with per-segment variation so matches compress well. */
		big_expected[offset] = (uint8_t)(((offset & 63U) * 7U + (offset / 65535U) * 19U) & 0xFFU);
	}

	/* Compresses all 2,600,000 bytes with the test compressor across multipart segments. */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	seg_count = (uint32_t)((total_len + 65534U) / 65535U);
	vec_clear(&msg);
	vec_push_u8(&msg, 0xE1U);
	vec_push_u16_le(&msg, (uint16_t)seg_count);
	vec_push_u32_le(&msg, (uint32_t)total_len);
	offset = 0U;
	while (offset < total_len) {
		chunk = total_len - offset;
		if (chunk > 65535U)
			chunk = 65535U;

		/* Starts a new bit stream for the segment. */
		bw_free(&bw);
		bw_init(&bw);
		/* Emits the first 64 bytes as literals, then replicates via distance-64 matches. */
		for (i = 0U; i < 64U && i < (uint32_t)chunk; i++)
			bw_emit_literal(&bw, big_expected[offset + i]);

		/* Fills the rest with matches. */
		if (chunk > 64U)
			bw_emit_match(&bw, 64U, (uint32_t)(chunk - 64U));

		/* Appends the segment with its length. */
		vec_clear(&seg);
		bw_finish_segment(&bw, &seg);
		vec_push_u32_le(&msg, (uint32_t)seg.len);
		vec_push_bytes(&msg, seg.data, seg.len);
		offset += chunk;
	}

	/* Expands all segments and compares. */
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == total_len);
	CHECK(out_len == total_len && memcmp(out, big_expected, total_len) == 0);

	/* Tests matches across all 11 distance buckets including exact max distance 2,500,000. */
	dist_tests[0] = 1U;
	dist_tests[1] = 31U;
	dist_tests[2] = 32U;
	dist_tests[3] = 159U;
	dist_tests[4] = 160U;
	dist_tests[5] = 672U;
	dist_tests[6] = 1696U;
	dist_tests[7] = 5792U;
	dist_tests[8] = 22176U;
	dist_tests[9] = 54944U;
	dist_tests[10] = 317088U;
	dist_tests[11] = 1365664U;
	dist_tests[12] = 2500000U;
	num_dists = sizeof(dist_tests) / sizeof(dist_tests[0]);

	/* Issues each distance match in a separate message and verifies every output byte. */
	offset = total_len;
	for (d = 0U; d < num_dists; d++) {
		dist = dist_tests[d];
		bw_free(&bw);
		bw_init(&bw);
		vec_clear(&msg);
		bw_emit_match(&bw, dist, 8U);
		vec_push_u8(&msg, 0xE0U);
		bw_finish_segment(&bw, &msg);
		err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
		CHECK(err == RDP_OK);
		CHECK(out_len == 8U);
		if (err == RDP_OK && out_len == 8U) {
			for (i = 0U; i < 8U; i++) {
				big_expected[offset] = big_expected[offset - dist];
				CHECK(out[i] == big_expected[offset]);
				offset++;
			}
		}
	}

	/* Tests distance 2,500,001 after ring is full: must return RDP_ERR_PROTO. */
	bw_free(&bw);
	bw_init(&bw);
	vec_clear(&msg);
	bw_emit_match(&bw, 2500001U, 3U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Releases temporary vectors and decompressor. */
	rdp_zgfx_free(zgfx);
	free(big_expected);
	bw_free(&bw);
	vec_free(&msg);
	vec_free(&seg);
}

/* Verifies every ZGFX protocol error condition and resource cap. */
static void
test_zgfx_errors_and_limits(void)
{
	struct rdp_zgfx *zgfx;
	struct bit_writer bw;
	struct byte_vec msg;
	struct byte_vec seg;
	const uint8_t *out;
	size_t out_len;
	uint8_t bad_desc[2];
	uint8_t bad_type[3];
	uint8_t bad_unused[4];
	uint8_t bad_seg_count[32];
	uint8_t huge_declared[20];
	uint8_t raw_too_big_hdr[2];
	uint8_t *raw_65536;
	uint32_t i;
	int err;

	/* Rejects bad descriptors, empty messages, and wrong compression type nibbles. */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	err = rdp_zgfx_expand(zgfx, (const uint8_t *)"", 0U, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);
	bad_desc[0] = 0xE2U;
	bad_desc[1] = 0x04U;
	err = rdp_zgfx_expand(zgfx, bad_desc, sizeof(bad_desc), &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);
	bad_type[0] = 0xE0U;
	bad_type[1] = 0x05U;
	bad_type[2] = 0x41U;
	err = rdp_zgfx_expand(zgfx, bad_type, sizeof(bad_type), &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects unused_bits > 7 in compressed segment trailer (with 1 data byte). */
	bad_unused[0] = 0xE0U;
	bad_unused[1] = 0x24U;
	bad_unused[2] = 0x00U;
	bad_unused[3] = 0x08U;
	err = rdp_zgfx_expand(zgfx, bad_unused, sizeof(bad_unused), &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects undefined Huffman prefixes 10000 and 1011111. */
	bw_init(&bw);
	vec_init(&msg);
	vec_init(&seg);
	bw_put_bits(&bw, 16U, 5U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Starts a new message for the next case. */
	bw_free(&bw);
	bw_init(&bw);
	vec_clear(&msg);
	bw_put_bits(&bw, 95U, 7U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects reading into unused bits (truncated 9-bit literal). */
	vec_clear(&msg);
	vec_push_u8(&msg, 0xE0U);
	vec_push_u8(&msg, 0x24U);
	vec_push_u8(&msg, 0x00U);
	vec_push_u8(&msg, 0x04U);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects match distance exceeding bytes pushed so far. */
	bw_free(&bw);
	bw_init(&bw);
	vec_clear(&msg);
	bw_emit_literal(&bw, (uint8_t)'A');
	bw_emit_match(&bw, 2U, 3U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);
	rdp_zgfx_free(zgfx);

	/* Rejects single compressed segment outputting 65,536 bytes (> 65,535). */
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	bw_free(&bw);
	bw_init(&bw);
	vec_clear(&msg);
	bw_emit_literal(&bw, (uint8_t)'X');
	bw_emit_match(&bw, 1U, 65535U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Accepts exact 65,535-byte compressed segment (1 literal + 65,534 match). */
	bw_free(&bw);
	bw_init(&bw);
	vec_clear(&msg);
	bw_emit_literal(&bw, (uint8_t)'Y');
	bw_emit_match(&bw, 1U, 65534U);
	vec_push_u8(&msg, 0xE0U);
	bw_finish_segment(&bw, &msg);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_OK);
	CHECK(out_len == 65535U);

	/* Rejects single raw segment of 65,536 bytes (> 65,535). */
	raw_65536 = (uint8_t *)malloc(65538U);
	CHECK(raw_65536 != NULL);
	raw_too_big_hdr[0] = 0xE0U;
	raw_too_big_hdr[1] = 0x04U;
	memcpy(raw_65536, raw_too_big_hdr, 2U);
	memset(raw_65536 + 2U, 0x42, 65536U);
	err = rdp_zgfx_expand(zgfx, raw_65536, 65538U, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);
	free(raw_65536);

	/* Rejects 0xE1 when segmentCount > remaining / 5. */
	memset(bad_seg_count, 0, sizeof(bad_seg_count));
	bad_seg_count[0] = 0xE1U;
	bad_seg_count[1] = 6U;
	bad_seg_count[2] = 0U;
	bad_seg_count[3] = 6U;
	err = rdp_zgfx_expand(zgfx, bad_seg_count, 31U, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects 0xE1 with declared uncompressedSize > 64 MiB. */
	memset(huge_declared, 0, sizeof(huge_declared));
	huge_declared[0] = 0xE1U;
	huge_declared[1] = 1U;
	huge_declared[3] = 0x01U;
	huge_declared[4] = 0x00U;
	huge_declared[5] = 0x00U;
	huge_declared[6] = 0x04U;
	huge_declared[7] = 1U;
	huge_declared[11] = 0x04U;
	err = rdp_zgfx_expand(zgfx, huge_declared, 12U, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects 0xE1 when total expanded bytes differ from uncompressedSize. */
	vec_clear(&msg);
	vec_push_u8(&msg, 0xE1U);
	vec_push_u16_le(&msg, 1U);
	vec_push_u32_le(&msg, 100U);
	vec_push_u32_le(&msg, 4U);
	vec_push_u8(&msg, 0x04U);
	vec_push_bytes(&msg, "abc", 3U);
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Rejects 0xE1 whose matching expanded output crosses 64 MiB (1025 * 65535). */
	bw_free(&bw);
	bw_init(&bw);
	bw_emit_literal(&bw, (uint8_t)'Z');
	bw_emit_match(&bw, 1U, 65534U);
	vec_clear(&seg);
	bw_finish_segment(&bw, &seg);
	vec_clear(&msg);
	vec_push_u8(&msg, 0xE1U);
	vec_push_u16_le(&msg, 1025U);
	vec_push_u32_le(&msg, 1025U * 65535U);
	for (i = 0U; i < 1025U; i++) {
		vec_push_u32_le(&msg, (uint32_t)seg.len);
		vec_push_bytes(&msg, seg.data, seg.len);
	}

	/* A total past the limit is refused. */
	err = rdp_zgfx_expand(zgfx, msg.data, msg.len, &out, &out_len);
	CHECK(err == RDP_ERR_PROTO);

	/* Releases test buffers. */
	rdp_zgfx_free(zgfx);
	bw_free(&bw);
	vec_free(&msg);
	vec_free(&seg);
}

/* Verifies rdp_gfx_advertise bytes (with and without AVC) and CAPS_CONFIRM. */
static void
test_gfx_advertise_and_caps(void)
{
	static const uint8_t exp_with_avc[34] = {
		0x12U, 0x00U, 0x00U, 0x00U, 0x22U, 0x00U, 0x00U, 0x00U,
		0x02U, 0x00U,
		0x05U, 0x01U, 0x08U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
		0x13U, 0x00U, 0x00U, 0x00U,
		0x04U, 0x00U, 0x08U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t exp_no_avc[34] = {
		0x12U, 0x00U, 0x00U, 0x00U, 0x22U, 0x00U, 0x00U, 0x00U,
		0x02U, 0x00U,
		0x05U, 0x01U, 0x08U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U,
		0x04U, 0x00U, 0x08U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U
	};
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct byte_vec msg;
	int err;

	/* Verifies capability advertisement when ops.avc is present. */
	gfx = make_test_gfx(&owner, 1, 1);
	err = rdp_gfx_advertise(gfx);
	CHECK(err == RDP_OK);
	CHECK(owner.send_count == 1U);
	CHECK(owner.sent_len == sizeof(exp_with_avc));
	CHECK(memcmp(owner.sent_buf, exp_with_avc, sizeof(exp_with_avc)) == 0);

	/* Verifies CAPS_CONFIRM accepts 8.1 and 8.0 and rejects other versions. */
	vec_init(&msg);
	build_caps_confirm(&msg, 0x00080105U, 0x13U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_caps_confirm(&msg, 0x00080004U, 0x01U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_caps_confirm(&msg, 0x000A0600U, 0x01U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* Verifies capability advertisement when ops.avc is NULL (8.1 flags == 0x01). */
	gfx = make_test_gfx(&owner, 0, 1);
	err = rdp_gfx_advertise(gfx);
	CHECK(err == RDP_OK);
	CHECK(owner.sent_len == sizeof(exp_no_avc));
	CHECK(memcmp(owner.sent_buf, exp_no_avc, sizeof(exp_no_avc)) == 0);
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&msg);
}

/* Verifies SOLIDFILL, SURFACE_TO_SURFACE (4 overlap directions + clipping), and DELETE. */
static void
test_gfx_commands_and_overlap(void)
{
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct byte_vec msg;
	struct rdp_gfx_rect rect;
	uint8_t raw_px[16 * 16 * 4];
	uint32_t ref_px[16 * 16];
	uint32_t expected[16 * 16];
	uint16_t pts[4];
	int dirs[4][2];
	int d;
	uint32_t x;
	uint32_t y;
	uint32_t sx;
	uint32_t sy;
	uint32_t dx;
	uint32_t dy;
	int err;

	/* Sets up a 200x200 output and a 16x16 mapped surface. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_init(&msg);
	build_reset_graphics(&msg, 200U, 200U, 1U);
	build_create_surface(&msg, 1U, 16U, 16U);
	build_map_to_output(&msg, 1U, 0U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.reset_count == 1U && owner.reset_w == 200U && owner.reset_h == 200U);

	/* Tests SOLIDFILL with X != 0xFF and right/bottom clipping. */
	rect.left = 12U;
	rect.top = 12U;
	rect.right = 30U;
	rect.bottom = 30U;
	vec_clear(&msg);
	build_start_frame(&msg, 1U, 10U);
	build_solidfill(&msg, 1U, 0x11U, 0x22U, 0x33U, 0x00U, 1U, &rect);
	build_end_frame(&msg, 10U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_count == 1U);
	CHECK(owner.frame_damaged.left == 12U && owner.frame_damaged.top == 12U);
	CHECK(owner.frame_damaged.right == 16U && owner.frame_damaged.bottom == 16U);
	CHECK(owner.frame_copy[12U * 200U + 12U] == 0xFF332211U);
	CHECK(owner.frame_copy[11U * 200U + 12U] == 0xFF000000U);

	/* Tests overlapping self-copy in all 4 directions against a reference snapshot. */
	dirs[0][0] = 2;
	dirs[0][1] = 2;
	dirs[1][0] = 6;
	dirs[1][1] = 2;
	dirs[2][0] = 2;
	dirs[2][1] = 6;
	dirs[3][0] = 6;
	dirs[3][1] = 6;
	for (d = 0; d < 4; d++) {
		/* Fills surface 1 with unique coordinates per pixel via Uncompressed. */
		for (y = 0U; y < 16U; y++) {
			for (x = 0U; x < 16U; x++) {
				raw_px[(y * 16U + x) * 4U + 0U] = (uint8_t)(x + 1U);
				raw_px[(y * 16U + x) * 4U + 1U] = (uint8_t)(y + 1U);
				raw_px[(y * 16U + x) * 4U + 2U] = (uint8_t)(0x80U + d);
				raw_px[(y * 16U + x) * 4U + 3U] = 0x55U;
				ref_px[y * 16U + x] = 0xFF000000U |
						      ((uint32_t)(0x80U + d) << 16) |
						      ((uint32_t)(y + 1U) << 8) |
						      (uint32_t)(x + 1U);
			}
		}

		/* Predicts the copy in the reference picture. */
		memcpy(expected, ref_px, sizeof(expected));
		dx = (uint32_t)dirs[d][0];
		dy = (uint32_t)dirs[d][1];
		for (sy = 0U; sy < 8U; sy++) {
			for (sx = 0U; sx < 8U; sx++)
				expected[(dy + sy) * 16U + (dx + sx)] = ref_px[(4U + sy) * 16U + (4U + sx)];
		}

		/* Uploads pattern, copies [4..12)x[4..12) to (dx, dy), and checks output. */
		rect.left = 0U;
		rect.top = 0U;
		rect.right = 16U;
		rect.bottom = 16U;
		vec_clear(&msg);
		build_start_frame(&msg, 2U, (uint32_t)(20 + d));
		build_wire_to_surface_1(&msg, 1U, 0U, rect, raw_px, sizeof(raw_px));
		rect.left = 4U;
		rect.top = 4U;
		rect.right = 12U;
		rect.bottom = 12U;
		pts[0] = (uint16_t)dx;
		pts[1] = (uint16_t)dy;
		build_surface_to_surface(&msg, 1U, 1U, rect, 1U, pts);
		build_end_frame(&msg, (uint32_t)(20 + d));
		CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
		for (y = 0U; y < 16U; y++) {
			for (x = 0U; x < 16U; x++)
				CHECK(owner.frame_copy[y * 200U + x] == expected[y * 16U + x]);
		}
	}

	/* Tests multi-point overlapping self-copy (pt 0 overwrites rectSrc before pt 1). */
	memcpy(expected, ref_px, sizeof(expected));
	for (sy = 0U; sy < 4U; sy++) {
		for (sx = 0U; sx < 4U; sx++) {
			expected[(2U + sy) * 16U + (2U + sx)] = ref_px[(0U + sy) * 16U + (0U + sx)];
			expected[(10U + sy) * 16U + (10U + sx)] = ref_px[(0U + sy) * 16U + (0U + sx)];
		}
	}

	/* Copies the rectangle with the pipeline. */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 16U;
	rect.bottom = 16U;
	vec_clear(&msg);
	build_start_frame(&msg, 3U, 30U);
	build_wire_to_surface_1(&msg, 1U, 0U, rect, raw_px, sizeof(raw_px));
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4U;
	rect.bottom = 4U;
	pts[0] = 2U;
	pts[1] = 2U;
	pts[2] = 10U;
	pts[3] = 10U;
	build_surface_to_surface(&msg, 1U, 1U, rect, 2U, pts);
	build_end_frame(&msg, 30U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	for (y = 0U; y < 16U; y++) {
		for (x = 0U; x < 16U; x++)
			CHECK(owner.frame_copy[y * 200U + x] == expected[y * 16U + x]);
	}

	/* Rejects out-of-bounds source rect on SURFACE_TO_SURFACE. */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 17U;
	rect.bottom = 4U;
	pts[0] = 0U;
	pts[1] = 0U;
	vec_clear(&msg);
	build_surface_to_surface(&msg, 1U, 1U, rect, 1U, pts);
	err = rdp_gfx_feed(gfx, msg.data, msg.len);
	CHECK(err == RDP_ERR_PROTO);

	/* Tests right/bottom and negative-coordinate clipping on SURFACE_TO_SURFACE. */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 16U;
	rect.bottom = 16U;
	vec_clear(&msg);
	build_start_frame(&msg, 3U, 31U);
	build_wire_to_surface_1(&msg, 1U, 0U, rect, raw_px, sizeof(raw_px));
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4U;
	rect.bottom = 4U;
	pts[0] = 14U;
	pts[1] = 14U;
	pts[2] = 0xFFFEU;
	pts[3] = 0xFFFEU;
	build_surface_to_surface(&msg, 1U, 1U, rect, 2U, pts);
	build_end_frame(&msg, 31U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_copy[14U * 200U + 14U] == ref_px[0U]);
	CHECK(owner.frame_copy[0U * 200U + 0U] == ref_px[2U * 16U + 2U]);

	/* Tests trailing unused bytes inside a PDU body and huge output origins are safe. */
	vec_clear(&msg);
	append_pdu_hdr(&msg, 0x0009U, 12U);
	vec_push_u16_le(&msg, 99U);
	vec_push_u16_le(&msg, 8U);
	vec_push_u16_le(&msg, 8U);
	vec_push_u8(&msg, 0x20U);
	vec_push_bytes(&msg, "EXTRA", 5U);
	build_map_to_output(&msg, 99U, 0xFFFFFFF0U, 0xFFFFFFF0U);
	build_start_frame(&msg, 3U, 32U);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4U;
	rect.bottom = 4U;
	build_solidfill(&msg, 99U, 1U, 2U, 3U, 0U, 1U, &rect);
	build_end_frame(&msg, 32U);
	build_delete_surface(&msg, 99U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);

	/* Tests surface replacement, deletion, and ignoring missing IDs for MAP/DELETE. */
	vec_clear(&msg);
	build_create_surface(&msg, 1U, 8U, 8U);
	build_delete_surface(&msg, 1U);
	build_delete_surface(&msg, 999U);
	build_map_to_output(&msg, 999U, 0U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.avc_release_count == 3U && owner.avc_last_released == 1U);

	/* Rejects drawing to a deleted surface. */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4U;
	rect.bottom = 4U;
	vec_clear(&msg);
	build_solidfill(&msg, 1U, 1U, 2U, 3U, 0U, 1U, &rect);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);

	/* Tests RESET_GRAPHICS preserving surfaces and repaints mapped surface on next frame. */
	vec_clear(&msg);
	build_create_surface(&msg, 5U, 10U, 10U);
	build_map_to_output(&msg, 5U, 20U, 30U);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 10U;
	rect.bottom = 10U;
	build_start_frame(&msg, 4U, 40U);
	build_solidfill(&msg, 5U, 0xAAU, 0xBBU, 0xCCU, 0x00U, 1U, &rect);
	build_end_frame(&msg, 40U);
	build_reset_graphics(&msg, 220U, 210U, 0U);
	build_start_frame(&msg, 5U, 41U);
	build_end_frame(&msg, 41U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_w == 220U && owner.frame_h == 210U);
	CHECK(owner.frame_damaged.left == 20U && owner.frame_damaged.top == 30U);
	CHECK(owner.frame_damaged.right == 30U && owner.frame_damaged.bottom == 40U);
	CHECK(owner.frame_copy[30U * 220U + 20U] == 0xFFCCBBAAU);
	CHECK(owner.frame_copy[0U] == 0xFF000000U);

	/* Releases pipeline and test vectors. */
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&msg);
}

/* Verifies SURFACE_TO_CACHE, CACHE_TO_SURFACE, replacement, and EVICT. */
static void
test_gfx_cache_and_replacement(void)
{
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct byte_vec msg;
	struct rdp_gfx_rect rect;
	uint16_t pts[4];

	/* Creates an output and surface 1 (1024x1024) for cache tests. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_init(&msg);
	build_reset_graphics(&msg, 200U, 200U, 1U);
	build_create_surface(&msg, 1U, 1024U, 1024U);
	build_map_to_output(&msg, 1U, 0U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);

	/* Fills [0..8)x[0..8) green, caches in slot 1, replaces slot 1 with red, copies to (20, 10). */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 8U;
	rect.bottom = 8U;
	vec_clear(&msg);
	build_solidfill(&msg, 1U, 0x00U, 0xEEU, 0x00U, 0x00U, 1U, &rect);
	build_surface_to_cache(&msg, 1U, 0x1111ULL, 1U, rect);
	build_solidfill(&msg, 1U, 0x00U, 0x00U, 0xDDU, 0x00U, 1U, &rect);
	build_surface_to_cache(&msg, 1U, 0x2222ULL, 1U, rect);
	pts[0] = 20U;
	pts[1] = 10U;
	build_start_frame(&msg, 1U, 1U);
	build_cache_to_surface(&msg, 1U, 1U, 1U, pts);
	build_end_frame(&msg, 1U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_copy[10U * 200U + 20U] == 0xFFDD0000U);

	/* Tests evicting slot 1 (then CACHE_TO_SURFACE fails) and evicting an empty slot. */
	vec_clear(&msg);
	build_evict_cache(&msg, 1U);
	build_evict_cache(&msg, 1U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_cache_to_surface(&msg, 1U, 1U, 1U, pts);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);

	/* Tests replacing a slot at the 16 MiB cache boundary (old freed before checking cap). */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 1024U;
	rect.bottom = 1024U;
	vec_clear(&msg);
	build_surface_to_cache(&msg, 1U, 1ULL, 1U, rect);
	build_surface_to_cache(&msg, 1U, 2ULL, 2U, rect);
	build_surface_to_cache(&msg, 1U, 3ULL, 3U, rect);
	build_surface_to_cache(&msg, 1U, 4ULL, 4096U, rect);
	build_surface_to_cache(&msg, 1U, 5ULL, 4096U, rect);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);

	/* Releases pipeline and vector. */
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&msg);
}

/* Verifies WIRE_TO_SURFACE_1 codecs, AVC420 masking/preservation, and WIRE_TO_SURFACE_2. */
static void
test_gfx_codecs_and_avc(void)
{
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct byte_vec msg;
	struct byte_vec avc_payload;
	struct rdp_gfx_rect rect;
	uint8_t dummy[4];
	uint32_t x;
	uint32_t y;
	int err;

	/* Sets up 200x200 output and 32x32 mapped surface 7. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_init(&msg);
	vec_init(&avc_payload);
	build_reset_graphics(&msg, 200U, 200U, 1U);
	build_create_surface(&msg, 7U, 32U, 32U);
	build_map_to_output(&msg, 7U, 0U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);

	/* Tests CAVIDEO (3), ClearCodec (8), and Planar (0xA) dispatch. */
	dummy[0] = 0xAAU;
	dummy[1] = 0xBBU;
	dummy[2] = 0xCCU;
	dummy[3] = 0xDDU;
	owner.codec_fill_color = 0xFF123456U;
	rect.left = 2U;
	rect.top = 2U;
	rect.right = 6U;
	rect.bottom = 6U;
	vec_clear(&msg);
	build_start_frame(&msg, 1U, 100U);
	build_wire_to_surface_1(&msg, 7U, 0x0003U, rect, dummy, sizeof(dummy));
	rect.left = 8U;
	rect.right = 12U;
	build_wire_to_surface_1(&msg, 7U, 0x0008U, rect, dummy, sizeof(dummy));
	rect.left = 14U;
	rect.right = 18U;
	build_wire_to_surface_1(&msg, 7U, 0x000AU, rect, dummy, sizeof(dummy));
	build_end_frame(&msg, 100U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.rfx_count == 1U && owner.clear_count == 1U && owner.planar_count == 1U);
	CHECK(owner.frame_copy[2U * 200U + 2U] == 0xFF123456U);
	CHECK(owner.frame_copy[2U * 200U + 8U] == 0xFF123456U);
	CHECK(owner.frame_copy[2U * 200U + 14U] == 0xFF123456U);
	CHECK(owner.frame_copy[2U * 200U + 7U] == 0xFF000000U);

	/* Tests AVC420: paints whole work buffer, only regionRects must change on surface. */
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 32U;
	rect.bottom = 32U;
	vec_clear(&msg);
	build_solidfill(&msg, 7U, 0x10U, 0x20U, 0x30U, 0x00U, 1U, &rect);
	vec_clear(&avc_payload);
	vec_push_u32_le(&avc_payload, 2U);
	vec_push_u16_le(&avc_payload, 4U);
	vec_push_u16_le(&avc_payload, 4U);
	vec_push_u16_le(&avc_payload, 10U);
	vec_push_u16_le(&avc_payload, 10U);
	vec_push_u16_le(&avc_payload, 28U);
	vec_push_u16_le(&avc_payload, 28U);
	vec_push_u16_le(&avc_payload, 40U);
	vec_push_u16_le(&avc_payload, 40U);
	vec_push_u8(&avc_payload, 22U);
	vec_push_u8(&avc_payload, 100U);
	vec_push_u8(&avc_payload, 22U);
	vec_push_u8(&avc_payload, 100U);
	vec_push_bytes(&avc_payload, dummy, sizeof(dummy));
	owner.avc_write_pixels = 1;
	owner.avc_fill_color = 0x00AABBCCU;
	build_start_frame(&msg, 2U, 101U);
	build_wire_to_surface_1(&msg, 7U, 0x000BU, rect, avc_payload.data, avc_payload.len);
	build_end_frame(&msg, 101U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.avc_count == 1U && owner.avc_last_surface == 7U && owner.avc_last_len == 4U);
	for (y = 0U; y < 32U; y++) {
		for (x = 0U; x < 32U; x++) {
			if ((x >= 4U && x < 10U && y >= 4U && y < 10U) ||
			    (x >= 28U && x < 32U && y >= 28U && y < 32U)) {
				CHECK(owner.frame_copy[y * 200U + x] == 0xFFAABBCCU);
			} else {
				CHECK(owner.frame_copy[y * 200U + x] == 0xFF302010U);
			}
		}
	}

	/* Tests AVC420 when decoder emits no picture: pre-copied surface pixels remain intact. */
	owner.avc_write_pixels = 0;
	vec_clear(&msg);
	build_start_frame(&msg, 3U, 102U);
	build_wire_to_surface_1(&msg, 7U, 0x000BU, rect, avc_payload.data, avc_payload.len);
	build_end_frame(&msg, 102U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_copy[5U * 200U + 5U] == 0xFFAABBCCU);
	CHECK(owner.frame_copy[0U] == 0xFF302010U);

	/* Tests codec error propagation without invoking frame callback. */
	owner.codec_error = RDP_ERR_PROTO;
	vec_clear(&msg);
	build_start_frame(&msg, 4U, 103U);
	build_wire_to_surface_1(&msg, 7U, 0x0003U, rect, dummy, sizeof(dummy));
	build_end_frame(&msg, 103U);
	err = rdp_gfx_feed(gfx, msg.data, msg.len);
	CHECK(err == RDP_ERR_PROTO);
	CHECK(owner.frame_last_id == 102U);
	owner.codec_error = RDP_OK;

	/* Tests WIRE_TO_SURFACE_2 recording codecId 9 and returning RDP_ERR_UNSUPPORTED. */
	vec_clear(&msg);
	build_wire_to_surface_2(&msg, 7U, 9U, 1U, dummy, sizeof(dummy));
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_UNSUPPORTED);
	CHECK(rdp_gfx_unsupported_codec(gfx) == 9U);

	/* Tests unknown codec in WIRE_TO_SURFACE_1 recording codecId 0x000C. */
	vec_clear(&msg);
	build_wire_to_surface_1(&msg, 7U, 0x000CU, rect, dummy, sizeof(dummy));
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_UNSUPPORTED);
	CHECK(rdp_gfx_unsupported_codec(gfx) == 0x000CU);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* Tests NULL codec entries returning RDP_ERR_UNSUPPORTED with exact codecId. */
	gfx = make_test_gfx(&owner, 0, 0);
	vec_clear(&msg);
	build_create_surface(&msg, 1U, 16U, 16U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4U;
	rect.bottom = 4U;
	vec_clear(&msg);
	build_wire_to_surface_1(&msg, 1U, 0x000AU, rect, dummy, sizeof(dummy));
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_UNSUPPORTED);
	CHECK(rdp_gfx_unsupported_codec(gfx) == 0x000AU);
	vec_clear(&msg);
	build_wire_to_surface_1(&msg, 1U, 0x000BU, rect, avc_payload.data, avc_payload.len);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_UNSUPPORTED);
	CHECK(rdp_gfx_unsupported_codec(gfx) == 0x000BU);

	/* Releases pipeline and vectors. */
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&msg);
	vec_free(&avc_payload);
}

/* Verifies 5-PDU messages, ascending id compositing, empty damage, ignored PDUs, and ack bytes. */
static void
test_gfx_multi_pdu_frame_and_ack(void)
{
	static const uint8_t exp_ack1[20] = {
		0x0DU, 0x00U, 0x00U, 0x00U, 0x14U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x2AU, 0x00U, 0x00U, 0x00U,
		0x01U, 0x00U, 0x00U, 0x00U
	};
	static const uint8_t exp_ack2[20] = {
		0x0DU, 0x00U, 0x00U, 0x00U, 0x14U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x00U, 0x00U,
		0x2BU, 0x00U, 0x00U, 0x00U,
		0x02U, 0x00U, 0x00U, 0x00U
	};
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct byte_vec msg;
	struct rdp_gfx_rect rect;
	uint8_t raw_px[4 * 4 * 4];
	uint16_t pts[2];
	size_t i;

	/* Sets up 200x200 output and two overlapping surfaces created in reverse ID order. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_init(&msg);
	build_reset_graphics(&msg, 200U, 200U, 1U);
	build_create_surface(&msg, 20U, 20U, 20U);
	build_create_surface(&msg, 10U, 20U, 20U);
	build_map_to_output(&msg, 20U, 10U, 10U);
	build_map_to_output(&msg, 10U, 0U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);

	/* Sends 5 PDUs in a single message (START, SOLIDFILL, S2S, WIRE1, END) + ignored PDUs. */
	for (i = 0U; i < 16U; i++) {
		raw_px[i * 4U + 0U] = 0x99U;
		raw_px[i * 4U + 1U] = 0x88U;
		raw_px[i * 4U + 2U] = 0x77U;
		raw_px[i * 4U + 3U] = 0x00U;
	}

	/* Sends a frame with a raw picture. */
	vec_clear(&msg);
	build_start_frame(&msg, 1U, 42U);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 20U;
	rect.bottom = 20U;
	build_solidfill(&msg, 10U, 0x00U, 0x00U, 0xFFU, 0x00U, 1U, &rect);
	build_solidfill(&msg, 20U, 0xFFU, 0x00U, 0x00U, 0x00U, 1U, &rect);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4U;
	rect.bottom = 4U;
	pts[0] = 4U;
	pts[1] = 4U;
	build_surface_to_surface(&msg, 10U, 10U, rect, 1U, pts);
	build_wire_to_surface_1(&msg, 10U, 0U, rect, raw_px, sizeof(raw_px));
	append_pdu_hdr(&msg, 0x0003U, 6U);
	vec_push_u16_le(&msg, 10U);
	vec_push_u32_le(&msg, 1U);
	append_pdu_hdr(&msg, 0x0015U, 4U);
	vec_push_u32_le(&msg, 0U);
	append_pdu_hdr(&msg, 0x0011U, 2U);
	vec_push_u16_le(&msg, 0U);
	append_pdu_hdr(&msg, 0x0017U, 4U);
	vec_push_u32_le(&msg, 0U);
	append_pdu_hdr(&msg, 0x0018U, 4U);
	vec_push_u32_le(&msg, 0U);
	append_pdu_hdr(&msg, 0x0099U, 2U);
	vec_push_u16_le(&msg, 0U);
	build_end_frame(&msg, 42U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_count == 1U);
	CHECK(owner.frame_damaged.left == 0U && owner.frame_damaged.top == 0U);
	CHECK(owner.frame_damaged.right == 30U && owner.frame_damaged.bottom == 30U);
	CHECK(owner.frame_copy[0U * 200U + 0U] == 0xFF778899U);
	CHECK(owner.frame_copy[5U * 200U + 5U] == 0xFFFF0000U);
	CHECK(owner.frame_copy[12U * 200U + 12U] == 0xFF0000FFU);
	CHECK(owner.send_count == 1U && owner.sent_len == sizeof(exp_ack1));
	CHECK(memcmp(owner.sent_buf, exp_ack1, sizeof(exp_ack1)) == 0);

	/* Sends an unchanged frame: damaged must be empty and ack total must increment to 2. */
	vec_clear(&msg);
	build_start_frame(&msg, 2U, 43U);
	build_end_frame(&msg, 43U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_count == 2U);
	CHECK(owner.frame_damaged.left == 0U && owner.frame_damaged.top == 0U);
	CHECK(owner.frame_damaged.right == 0U && owner.frame_damaged.bottom == 0U);
	CHECK(owner.send_count == 2U && owner.sent_len == sizeof(exp_ack2));
	CHECK(memcmp(owner.sent_buf, exp_ack2, sizeof(exp_ack2)) == 0);

	/* Updates only lower-id surface 10 inside overlap: higher-id surface 20 must stay on top. */
	rect.left = 8U;
	rect.top = 8U;
	rect.right = 16U;
	rect.bottom = 16U;
	vec_clear(&msg);
	build_start_frame(&msg, 3U, 44U);
	build_solidfill(&msg, 10U, 0x00U, 0xFFU, 0x00U, 0x00U, 1U, &rect);
	build_end_frame(&msg, 44U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	CHECK(owner.frame_copy[9U * 200U + 9U] == 0xFF00FF00U);
	CHECK(owner.frame_copy[12U * 200U + 12U] == 0xFF0000FFU);

	/* Rejects END_FRAME without START_FRAME and END_FRAME with mismatched id. */
	vec_clear(&msg);
	build_end_frame(&msg, 99U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_start_frame(&msg, 4U, 50U);
	build_end_frame(&msg, 51U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);

	/* Releases pipeline and vector. */
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&msg);
}

/* Verifies every resource, geometry, cache, AVC, and pixel-budget boundary. */
static void
test_gfx_limits(void)
{
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct byte_vec msg;
	struct byte_vec avc_payload;
	struct rdp_gfx_rect rect;
	struct rdp_gfx_rect *many_rects;
	uint32_t i;

	/* 1. Surface count limit: 256 surfaces succeed, 257th returns RDP_ERR_PROTO. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_init(&msg);
	vec_init(&avc_payload);
	for (i = 0U; i < 256U; i++)
		build_create_surface(&msg, (uint16_t)i, 1U, 1U);

	/* The limit of surfaces is accepted. */
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_create_surface(&msg, 256U, 1U, 1U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* 2. Surface dimension limits: 1..8192 pass, 0 and 8193 fail. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_clear(&msg);
	build_create_surface(&msg, 1U, 1U, 1U);
	build_create_surface(&msg, 2U, 8192U, 1U);
	build_create_surface(&msg, 3U, 1U, 8192U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_create_surface(&msg, 4U, 0U, 10U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_create_surface(&msg, 5U, 10U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_create_surface(&msg, 6U, 8193U, 1U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_create_surface(&msg, 7U, 1U, 8193U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* 3. Surface total memory limit: 256 MiB passes, +1x1 fails. */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_clear(&msg);
	for (i = 0U; i < 64U; i++)
		build_create_surface(&msg, (uint16_t)i, 1024U, 1024U);

	/* The limit of surface pixels is accepted. */
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_create_surface(&msg, 64U, 1U, 1U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* 4. Output dimension limits (200..8192) and monitorCount (<= 16). */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_clear(&msg);
	build_reset_graphics(&msg, 200U, 200U, 16U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_reset_graphics(&msg, 8192U, 200U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_reset_graphics(&msg, 200U, 8192U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&msg);
	build_reset_graphics(&msg, 199U, 200U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_reset_graphics(&msg, 200U, 199U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_reset_graphics(&msg, 8193U, 200U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_reset_graphics(&msg, 200U, 8193U, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_reset_graphics(&msg, 200U, 200U, 17U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* 5. Cache slot range (1..4096) and total cache memory limit (16 MiB). */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_clear(&msg);
	build_create_surface(&msg, 1U, 1024U, 1024U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 1U;
	rect.bottom = 1U;
	vec_clear(&msg);
	build_surface_to_cache(&msg, 1U, 0ULL, 0U, rect);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_surface_to_cache(&msg, 1U, 0ULL, 4097U, rect);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_evict_cache(&msg, 0U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&msg);
	build_evict_cache(&msg, 4097U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rect.right = 1024U;
	rect.bottom = 1024U;
	vec_clear(&msg);
	build_surface_to_cache(&msg, 1U, 1ULL, 1U, rect);
	build_surface_to_cache(&msg, 1U, 2ULL, 2U, rect);
	build_surface_to_cache(&msg, 1U, 3ULL, 3U, rect);
	build_surface_to_cache(&msg, 1U, 4ULL, 4096U, rect);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	rect.right = 1U;
	rect.bottom = 1U;
	vec_clear(&msg);
	build_surface_to_cache(&msg, 1U, 5ULL, 5U, rect);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* 6. AVC420 region rectangle count bounds (1..4096). */
	gfx = make_test_gfx(&owner, 1, 1);
	vec_clear(&msg);
	build_create_surface(&msg, 1U, 16U, 16U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 16U;
	rect.bottom = 16U;
	vec_clear(&avc_payload);
	vec_push_u32_le(&avc_payload, 0U);
	vec_clear(&msg);
	build_wire_to_surface_1(&msg, 1U, 0x000BU, rect, avc_payload.data, avc_payload.len);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	vec_clear(&avc_payload);
	vec_push_u32_le(&avc_payload, 4096U);
	for (i = 0U; i < 4096U; i++) {
		vec_push_u16_le(&avc_payload, 0U);
		vec_push_u16_le(&avc_payload, 0U);
		vec_push_u16_le(&avc_payload, 1U);
		vec_push_u16_le(&avc_payload, 1U);
	}

	/* Adds a quant entry for every rectangle. */
	for (i = 0U; i < 4096U; i++) {
		vec_push_u8(&avc_payload, 22U);
		vec_push_u8(&avc_payload, 100U);
	}

	/* Ends the payload. */
	vec_push_u8(&avc_payload, 0x00U);
	vec_clear(&msg);
	build_wire_to_surface_1(&msg, 1U, 0x000BU, rect, avc_payload.data, avc_payload.len);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	vec_clear(&avc_payload);
	vec_push_u32_le(&avc_payload, 4097U);
	for (i = 0U; i < 4097U * 10U; i++)
		vec_push_u8(&avc_payload, 0U);

	/* A rectangle count over the limit is refused. */
	vec_clear(&msg);
	build_wire_to_surface_1(&msg, 1U, 0x000BU, rect, avc_payload.data, avc_payload.len);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);
	rdp_gfx_free(gfx);
	owner_free(&owner);

	/* 7. Per-message pixel write limit: exact 2^30 passes, 2^30 + 1 fails before writing. */
	gfx = make_test_gfx(&owner, 1, 1);
	owner.codec_noop = 1;
	vec_clear(&msg);
	build_create_surface(&msg, 1U, 4096U, 4096U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 4096U;
	rect.bottom = 4096U;
	vec_clear(&msg);
	for (i = 0U; i < 64U; i++)
		build_wire_to_surface_1(&msg, 1U, 0x000AU, rect, (const uint8_t *)"p", 1U);

	/* The limit of calls is accepted. */
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_OK);
	rect.right = 1U;
	rect.bottom = 1U;
	build_wire_to_surface_1(&msg, 1U, 0x000AU, rect, (const uint8_t *)"p", 1U);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);

	/* Verifies SOLIDFILL refuses 65 full 4096x4096 fills (> 2^30) before writing. */
	many_rects = (struct rdp_gfx_rect *)malloc(65U * sizeof(*many_rects));
	CHECK(many_rects != NULL);
	for (i = 0U; i < 65U; i++) {
		many_rects[i].left = 0U;
		many_rects[i].top = 0U;
		many_rects[i].right = 4096U;
		many_rects[i].bottom = 4096U;
	}

	/* A rectangle count over the limit is refused. */
	vec_clear(&msg);
	build_solidfill(&msg, 1U, 0x11U, 0x22U, 0x33U, 0x00U, 65U, many_rects);
	CHECK(rdp_gfx_feed(gfx, msg.data, msg.len) == RDP_ERR_PROTO);

	/* Releases test allocations. */
	free(many_rects);
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&msg);
	vec_free(&avc_payload);
}

/* Mutates 1..8 bytes of valid ZGFX and GFX messages 50,000 times each. */
static void
test_fuzz_corrupted(void)
{
	static const uint8_t zgfx_s0[] = {
		0xE0U, 0x24U, 0xCEU, 0x9BU, 0x19U, 0x62U, 0x18U, 0x00U
	};
	static const uint8_t zgfx_s1[] = {
		0xE0U, 0x24U, 0x20U, 0x90U, 0x88U, 0x71U, 0x1FU, 0xB2U, 0x01U
	};
	static const uint8_t zgfx_s2[] = {
		0xE1U, 0x03U, 0x00U, 0x2BU, 0x00U, 0x00U, 0x00U, 0x11U,
		0x00U, 0x00U, 0x00U, 0x04U, 0x54U, 0x68U, 0x65U, 0x20U,
		0x71U, 0x75U, 0x69U, 0x63U, 0x6BU, 0x20U, 0x62U, 0x72U,
		0x6FU, 0x77U, 0x6EU, 0x20U, 0x0EU, 0x00U, 0x00U, 0x00U,
		0x04U, 0x66U, 0x6FU, 0x78U, 0x20U, 0x6AU, 0x75U, 0x6DU,
		0x70U, 0x73U, 0x20U, 0x6FU, 0x76U, 0x65U, 0x10U, 0x00U,
		0x00U, 0x00U, 0x24U, 0x39U, 0x08U, 0x0EU, 0x91U, 0xF8U,
		0xD8U, 0x61U, 0x3DU, 0x1EU, 0x44U, 0x06U, 0x43U, 0x79U,
		0x9CU, 0x02U
	};
	static const uint8_t zgfx_s3[] = {
		0xE0U, 0x24U, 0x88U, 0x00U, 0x08U, 0x00U, 0x41U, 0x42U,
		0x43U, 0x44U, 0x00U
	};
	const uint8_t *zgfx_seeds[4];
	size_t zgfx_seed_lens[4];
	struct byte_vec gfx_seeds[6];
	struct rdp_zgfx *zgfx;
	struct mock_gfx_owner owner;
	struct rdp_gfx *gfx;
	struct rdp_gfx_rect rect;
	struct byte_vec avc_body;
	uint8_t mut[256];
	uint16_t pts[2];
	uint8_t raw_px[16];
	uint64_t rng;
	uint32_t iter;
	size_t idx;
	size_t slen;
	size_t k;
	size_t flips;
	size_t pos;
	const uint8_t *out;
	size_t out_len;
	int64_t t0;
	int64_t t1;
	int64_t max_zgfx_ns;
	int64_t max_gfx_ns;
	uint64_t cut_pick;

	/* Prepares valid ZGFX corpus messages. */
	zgfx_seeds[0] = zgfx_s0;
	zgfx_seed_lens[0] = sizeof(zgfx_s0);
	zgfx_seeds[1] = zgfx_s1;
	zgfx_seed_lens[1] = sizeof(zgfx_s1);
	zgfx_seeds[2] = zgfx_s2;
	zgfx_seed_lens[2] = sizeof(zgfx_s2);
	zgfx_seeds[3] = zgfx_s3;
	zgfx_seed_lens[3] = sizeof(zgfx_s3);

	/* Fuzzes rdp_zgfx_expand 50,000 times with 1..8 random byte mutations. */
	rng = FUZZ_SEED;
	zgfx = rdp_zgfx_new();
	CHECK(zgfx != NULL);
	max_zgfx_ns = 0;
	for (iter = 0U; iter < FUZZ_ITERS; iter++) {
		if ((iter & 2047U) == 0U && iter != 0U) {
			rdp_zgfx_free(zgfx);
			zgfx = rdp_zgfx_new();
			CHECK(zgfx != NULL);
		}

		/* Picks a seed and changes some of its bytes. */
		idx = (size_t)(next_rand(&rng) % 4U);
		slen = zgfx_seed_lens[idx];
		memcpy(mut, zgfx_seeds[idx], slen);
		flips = 1U + (size_t)(next_rand(&rng) % 8U);
		for (k = 0U; k < flips; k++) {
			pos = (size_t)(next_rand(&rng) % slen);
			mut[pos] = (uint8_t)(next_rand(&rng) & 0xFFU);
		}

		/* One round in eight also cuts the message short. */
		cut_pick = next_rand(&rng);
		if ((cut_pick & 7U) == 0U && slen > 1U)
			slen = (size_t)(next_rand(&rng) % slen);

		/* Times the expansion. */
		t0 = monotonic_ns();
		(void)rdp_zgfx_expand(zgfx, mut, slen, &out, &out_len);
		t1 = monotonic_ns();
		if (t1 - t0 > max_zgfx_ns)
			max_zgfx_ns = t1 - t0;
	}

	/* Releases the decompressor and checks the time. */
	rdp_zgfx_free(zgfx);
	CHECK(max_zgfx_ns < FUZZ_MAX_NS);

	/* Prepares a corpus of valid GFX PDU messages covering all commands. */
	for (idx = 0U; idx < 6U; idx++)
		vec_init(&gfx_seeds[idx]);

	/* Makes one valid message of every command. */
	build_caps_confirm(&gfx_seeds[0], 0x00080105U, 0x13U);
	build_reset_graphics(&gfx_seeds[0], 200U, 200U, 1U);
	build_create_surface(&gfx_seeds[1], 1U, 16U, 16U);
	build_map_to_output(&gfx_seeds[1], 1U, 0U, 0U);
	rect.left = 0U;
	rect.top = 0U;
	rect.right = 8U;
	rect.bottom = 8U;
	build_start_frame(&gfx_seeds[2], 1U, 1U);
	build_solidfill(&gfx_seeds[2], 1U, 0x11U, 0x22U, 0x33U, 0x00U, 1U, &rect);
	pts[0] = 4U;
	pts[1] = 4U;
	build_surface_to_surface(&gfx_seeds[2], 1U, 1U, rect, 1U, pts);
	build_end_frame(&gfx_seeds[2], 1U);
	build_surface_to_cache(&gfx_seeds[3], 1U, 99ULL, 1U, rect);
	build_cache_to_surface(&gfx_seeds[3], 1U, 1U, 1U, pts);
	build_evict_cache(&gfx_seeds[3], 1U);
	memset(raw_px, 0x5AU, sizeof(raw_px));
	rect.right = 2U;
	rect.bottom = 2U;
	build_wire_to_surface_1(&gfx_seeds[4], 1U, 0U, rect, raw_px, sizeof(raw_px));
	build_wire_to_surface_1(&gfx_seeds[4], 1U, 0x000AU, rect, raw_px, 4U);
	vec_init(&avc_body);
	vec_push_u32_le(&avc_body, 1U);
	vec_push_u16_le(&avc_body, 0U);
	vec_push_u16_le(&avc_body, 0U);
	vec_push_u16_le(&avc_body, 4U);
	vec_push_u16_le(&avc_body, 4U);
	vec_push_u8(&avc_body, 22U);
	vec_push_u8(&avc_body, 100U);
	vec_push_bytes(&avc_body, raw_px, 4U);
	build_wire_to_surface_1(&gfx_seeds[5], 1U, 0x000BU, rect, avc_body.data, avc_body.len);
	build_delete_surface(&gfx_seeds[5], 1U);

	/* Fuzzes rdp_gfx_feed 50,000 times with 1..8 random byte mutations. */
	gfx = make_test_gfx(&owner, 1, 1);
	owner.codec_noop = 1;
	(void)rdp_gfx_feed(gfx, gfx_seeds[0].data, gfx_seeds[0].len);
	(void)rdp_gfx_feed(gfx, gfx_seeds[1].data, gfx_seeds[1].len);
	max_gfx_ns = 0;
	for (iter = 0U; iter < FUZZ_ITERS; iter++) {
		if ((iter & 255U) == 0U && iter != 0U) {
			rdp_gfx_free(gfx);
			owner_free(&owner);
			gfx = make_test_gfx(&owner, 1, 1);
			owner.codec_noop = 1;
			(void)rdp_gfx_feed(gfx, gfx_seeds[0].data, gfx_seeds[0].len);
			(void)rdp_gfx_feed(gfx, gfx_seeds[1].data, gfx_seeds[1].len);
		}

		/* Picks a seed and changes some of its bytes. */
		idx = (size_t)(next_rand(&rng) % 6U);
		slen = gfx_seeds[idx].len;
		if (slen > sizeof(mut))
			slen = sizeof(mut);

		/* Copies the message and flips bytes. */
		memcpy(mut, gfx_seeds[idx].data, slen);
		flips = 1U + (size_t)(next_rand(&rng) % 8U);
		for (k = 0U; k < flips; k++) {
			pos = (size_t)(next_rand(&rng) % slen);
			mut[pos] = (uint8_t)(next_rand(&rng) & 0xFFU);
		}

		/* One round in eight also cuts the message short. */
		cut_pick = next_rand(&rng);
		if ((cut_pick & 7U) == 0U && slen > 1U)
			slen = (size_t)(next_rand(&rng) % slen);

		/* Times the feed. */
		t0 = monotonic_ns();
		(void)rdp_gfx_feed(gfx, mut, slen);
		t1 = monotonic_ns();
		if (t1 - t0 > max_gfx_ns)
			max_gfx_ns = t1 - t0;
	}

	/* No message may take too long. */
	CHECK(max_gfx_ns < FUZZ_MAX_NS);

	/* Releases fuzzing pipeline and corpus vectors. */
	rdp_gfx_free(gfx);
	owner_free(&owner);
	vec_free(&avc_body);
	for (idx = 0U; idx < 6U; idx++)
		vec_free(&gfx_seeds[idx]);
}
