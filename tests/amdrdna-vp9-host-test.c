/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the VP9 words the amdrdna driver gives the video engine
 * (src/drivers/gpu/amdrdna/vcn-format.c and vcn-vp9.inc): the default
 * probabilities, the sizes of the hidden DPB and of the decoder context,
 * the table of one picture, the decode message and its refusals, and the
 * indirect buffer that names the table.  Every expected value is worked
 * out from the layouts of the message and the tables, not from the code
 * under test.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-vcn.h"
#include "drivers/gpu/video/vp9-tables.h"

/* The bytes of a message buffer and of a table buffer the test gives, more than each needs. */
#define MESSAGE_ROOM	1024U
#define TABLE_ROOM	4096U

/* The byte a buffer is filled with to see what was written. */
#define UNTOUCHED	0xa5U

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

static void check(const char *name, int ok);
static void bytes_equal(const char *name, const uint8_t *got, const uint8_t *expected, size_t count);
static int all_value(const uint8_t *bytes, size_t count, uint8_t value);
static uint32_t crc32_of(const uint8_t *bytes, size_t count);
static void inter_frame(struct amdrdna_vcn_frame *frame);
static void inter_picture(struct drv_gpu_vp9_picture *picture);
static int write_message(uint8_t *message, size_t bytes, const struct amdrdna_vcn_frame *frame, const struct drv_gpu_vp9_picture *picture, uint32_t current, const uint32_t *references, uint8_t *table, size_t table_bytes);
static void test_default_probabilities(void);
static void test_sizes(void);
static void test_table(void);
static void put_words(uint8_t *bytes, size_t at, const uint32_t *words, size_t count);
static void test_message(void);
static void body_of(const struct drv_gpu_vp9_picture *picture, uint32_t current, const uint32_t *references, uint8_t *body);
static void check_references(const char *name, uint32_t flags, uint32_t current, const uint32_t *references, const uint8_t *map, const uint8_t *numbers);
static void test_body_references(void);
static void check_flag(const char *name, uint32_t flags, uint32_t header_offset, uint32_t expected);
static void test_body_flags(void);
static void test_body_fields(void);
static void test_body_levels(void);
static void refused(const char *name, size_t bytes, size_t table_bytes, uint32_t current, const uint32_t *references);
static void test_refusals(void);
static void test_run(void);

/* Runs every check and reports the count of failures. */
int
main(void)
{
	/* Each part of the layouts in turn. */
	test_default_probabilities();
	test_sizes();
	test_table();
	test_message();
	test_body_references();
	test_body_flags();
	test_body_fields();
	test_body_levels();
	test_refusals();
	test_run();

	/* The verdict. */
	printf("amdrdna-vp9-host-test: %d checks, %d failures: %s\n", g_checks, g_failures, g_failures == 0 ? "PASS" : "FAIL");
	return g_failures == 0 ? 0 : 1;
}

/* Records one check. */
static void
check(
	const char *name,
	int ok)
{
	/* Counts the check, and names a failed one. */
	g_checks++;
	if (!ok) {
		g_failures++;
		printf("FAIL: %s\n", name);
	}
}

/* Checks that two buffers hold the same bytes, naming the first that differs. */
static void
bytes_equal(
	const char *name,
	const uint8_t *got,
	const uint8_t *expected,
	size_t count)
{
	size_t at;

	/* Finds the first byte that differs. */
	for (at = 0U; at < count; at++) {
		if (got[at] != expected[at])
			break;
	}

	/* One check, with the place of a difference. */
	check(name, at == count);
	if (at != count)
		printf("  byte %zu is %u, expected %u\n", at, got[at], expected[at]);
}

/* Reports whether every one of the bytes has a value. */
static int
all_value(
	const uint8_t *bytes,
	size_t count,
	uint8_t value)
{
	size_t at;

	/* The first other byte ends the search. */
	for (at = 0U; at < count; at++) {
		if (bytes[at] != value)
			return 0;
	}

	/* Succeeded: every byte has the value. */
	return 1;
}

/* The CRC-32 of zlib (polynomial 0xedb88320, reflected). */
static uint32_t
crc32_of(
	const uint8_t *bytes,
	size_t count)
{
	uint32_t crc;
	size_t at;
	unsigned bit;

	/* A bit at a time, from all ones, inverted at the end. */
	crc = 0xffffffffU;
	for (at = 0U; at < count; at++) {
		crc ^= bytes[at];
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & 1U) != 0U) {
				crc = (crc >> 1) ^ 0xedb88320U;
			} else {
				crc >>= 1;
			}
		}
	}

	/* Succeeded: the check value. */
	return crc ^ 0xffffffffU;
}

/* A frame of 1280 by 720 in a session of 1920 by 1080, its target of pitch 1280. */
static void
inter_frame(
	struct amdrdna_vcn_frame *frame)
{
	/* Numbers that are told apart in the message. */
	memset(frame, 0, sizeof(*frame));
	frame->handle = 0x11223344U;
	frame->serial = 7U;
	frame->width = 1280U;
	frame->height = 720U;
	frame->max_width = 1920U;
	frame->max_height = 1080U;
	frame->bitstream_bytes = 5000U;
	frame->dpb_bytes = 30081024U;
	frame->context_bytes = 10858496U;
	frame->target_bytes = 1382400U;
	frame->pitch = 1280U;
	frame->chroma_offset = 921600U;
}

/* An inter picture of 1280 by 720 that uses no optional part of the header. */
static void
inter_picture(
	struct drv_gpu_vp9_picture *picture)
{
	/* A plain inter picture, 8-bit 4:2:0, whose headers are 18 and 300 bytes. */
	memset(picture, 0, sizeof(*picture));
	picture->width = 1280U;
	picture->height = 720U;
	picture->bit_depth = 8U;
	picture->subsampling_x = 1U;
	picture->subsampling_y = 1U;
	picture->quantizer = 60U;
	picture->header_offset = 0U;
	picture->compressed_offset = 18U;
	picture->tiles_offset = 318U;
}

/* Writes the message of a picture decoded into a number with three reference numbers. */
static int
write_message(
	uint8_t *message,
	size_t bytes,
	const struct amdrdna_vcn_frame *frame,
	const struct drv_gpu_vp9_picture *picture,
	uint32_t current,
	const uint32_t *references,
	uint8_t *table,
	size_t table_bytes)
{
	struct amdrdna_vcn_vp9_decode vp9;
	int error;

	/* What the driver hands over for the picture. */
	vp9.picture = picture;
	vp9.current = current;
	vp9.references[0] = references[0];
	vp9.references[1] = references[1];
	vp9.references[2] = references[2];

	/* Writes the message and the table. */
	error = amdrdna_vcn_message_decode_vp9(message, bytes, frame, &vp9, table, table_bytes);

	/* Succeeded: the writer's report. */
	return error;
}

/* The default probabilities: their check values and the places of parts of them. */
static void
test_default_probabilities(void)
{
	static uint8_t bytes[AMDRDNA_VCN_VP9_DEFAULT_BYTES + 16U];
	const struct drv_gpu_vp9_probabilities *source;
	uint32_t sum;
	size_t at;

	/* Writes them over a filled buffer. */
	memset(bytes, (int)UNTOUCHED, sizeof(bytes));
	amdrdna_vcn_vp9_default_probabilities(bytes);
	source = &drv_gpu_vp9_default_probabilities;

	/* The check values of the whole table. */
	sum = 0U;
	for (at = 0U; at < AMDRDNA_VCN_VP9_DEFAULT_BYTES; at++)
		sum += bytes[at];
	check("default probabilities: CRC-32", crc32_of(bytes, AMDRDNA_VCN_VP9_DEFAULT_BYTES) == 0x0fadaaafU);
	check("default probabilities: byte sum", sum == 164588U);

	/* The unused head and tail, and nothing past the table. */
	check("default probabilities: first 32 bytes zero", all_value(bytes, 32U, 0U));
	check("default probabilities: from 2071 zero", all_value(bytes + 2071U, AMDRDNA_VCN_VP9_DEFAULT_BYTES - 2071U, 0U));
	check("default probabilities: nothing past the table", all_value(bytes + AMDRDNA_VCN_VP9_DEFAULT_BYTES, 16U, UNTOUCHED));

	/* The coefficients start at 32 and the two motion vector components at 2005 and 2038. */
	check("default probabilities: coefficient at 32", memcmp(bytes + 32U, source->coefficient[0][0][0][0][0], 3U) == 0);
	check("default probabilities: component 0 at 2005", bytes[2005] == source->motion_sign[0]);
	check("default probabilities: component 1 at 2038", bytes[2038] == source->motion_sign[1]);

	/* The parts between them, by the values of the specification's tables. */
	check("default probabilities: y mode at 1760", bytes[1760] == source->y_mode[0][0]);
	check("default probabilities: transform32 at 1990", bytes[1990] == 3U && bytes[1991] == 136U && bytes[1992] == 37U);
	check("default probabilities: transform8 at 2000", bytes[2000] == 100U && bytes[2001] == 66U);
}

/* The bytes of the hidden DPB (pitch on 256, rows on 64, 9 pictures) and of the context. */
static void
test_sizes(void)
{
	/* A side below 64 takes the least pitch of 256. */
	check("dpb of 16x16", amdrdna_vcn_vp9_dpb_bytes(16U, 16U) == 256ULL * 64ULL * 3ULL / 2ULL * 9ULL);
	check("dpb of 1920x1080", amdrdna_vcn_vp9_dpb_bytes(1920U, 1080U) == 2048ULL * 1088ULL * 3ULL / 2ULL * 9ULL);
	check("dpb of 4096x2304", amdrdna_vcn_vp9_dpb_bytes(4096U, 2304U) == 127401984ULL);

	/* The context is of one size for every picture. */
	check("context", amdrdna_vcn_vp9_context_bytes() == 10858496ULL);
}

/* The table of one picture: nothing without segmentation, else the segments and their probabilities. */
static void
test_table(void)
{
	static const uint8_t tree[7] = { 11U, 12U, 13U, 14U, 15U, 16U, 17U };
	static const uint8_t prediction[3] = { 21U, 22U, 23U };
	static const uint32_t enabled[8] = { 0xfU, 0x1U, 0x2U, 0x4U, 0x8U, 0x3U, 0x0U, 0x7U };

	/* Segment s: quantizer 100 + s, filter -63 (0xc1), reference 3; a feature without its bit is 0. */
	static const uint8_t words[8][4] = {
		{ 100U, 0U, 0xc1U, 3U },
		{ 101U, 0U, 0U, 0U },
		{ 0U, 0U, 0xc1U, 0U },
		{ 0U, 0U, 0U, 3U },
		{ 0U, 0U, 0U, 0U },
		{ 105U, 0U, 0xc1U, 0U },
		{ 0U, 0U, 0U, 0U },
		{ 107U, 0U, 0xc1U, 3U },
	};
	static uint8_t message[MESSAGE_ROOM];
	static uint8_t table[TABLE_ROOM];
	static uint8_t expected[TABLE_ROOM];
	static const uint32_t references[3] = { 1U, 2U, 3U };
	struct amdrdna_vcn_frame frame;
	struct drv_gpu_vp9_picture picture;
	unsigned segment;
	int error;

	/* A picture whose segment record is filled but not in use. */
	inter_frame(&frame);
	inter_picture(&picture);
	memcpy(picture.tree_probability, tree, sizeof(tree));
	memcpy(picture.prediction_probability, prediction, sizeof(prediction));
	for (segment = 0U; segment < 8U; segment++) {
		picture.segment_enabled[segment] = enabled[segment];
		picture.segment_value[segment][0] = (int32_t)(100U + segment);
		picture.segment_value[segment][1] = -63;
		picture.segment_value[segment][2] = 3;
	}

	/* Without segmentation the whole table buffer is zero. */
	memset(table, (int)UNTOUCHED, sizeof(table));
	error = write_message(message, sizeof(message), &frame, &picture, 4U, references, table, sizeof(table));
	check("table without segmentation: accepted", error == 0);
	check("table without segmentation: zero", all_value(table, sizeof(table), 0U));

	/* With segmentation and absolute values: the words at 2304, the probabilities, the mode and the masks. */
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	memset(expected, 0, sizeof(expected));
	for (segment = 0U; segment < 8U; segment++) {
		memcpy(expected + 2304U + segment * 4U, words[segment], 4U);
		expected[2347U + segment] = (uint8_t)enabled[segment];
	}
	memcpy(expected + 2336U, tree, sizeof(tree));
	memcpy(expected + 2343U, prediction, sizeof(prediction));
	expected[2346] = 1U;
	memset(table, (int)UNTOUCHED, sizeof(table));
	error = write_message(message, sizeof(message), &frame, &picture, 4U, references, table, sizeof(table));
	check("table with segmentation: accepted", error == 0);
	bytes_equal("table with segmentation", table, expected, sizeof(table));

	/* Delta values: a negative quantizer takes its 16-bit form, and the mode byte is 0. */
	picture.flags = DRV_GPU_VP9_SEGMENTATION;
	picture.segment_value[1][0] = -255;
	expected[2304U + 4U] = 0x01U;
	expected[2304U + 5U] = 0xffU;
	expected[2346] = 0U;
	memset(table, (int)UNTOUCHED, sizeof(table));
	error = write_message(message, sizeof(message), &frame, &picture, 4U, references, table, sizeof(table));
	check("table with delta values: accepted", error == 0);
	bytes_equal("table with delta values", table, expected, sizeof(table));
}

/* Writes little-endian words at a byte offset of an expected buffer. */
static void
put_words(
	uint8_t *bytes,
	size_t at,
	const uint32_t *words,
	size_t count)
{
	size_t index;

	/* Each word from its least significant byte. */
	for (index = 0U; index < count; index++) {
		bytes[at + index * 4U] = (uint8_t)words[index];
		bytes[at + index * 4U + 1U] = (uint8_t)(words[index] >> 8);
		bytes[at + index * 4U + 2U] = (uint8_t)(words[index] >> 16);
		bytes[at + index * 4U + 3U] = (uint8_t)(words[index] >> 24);
	}
}

/* The header, the three index entries, the decode body and the dynamic DPB's body of one message. */
static void
test_message(void)
{
	/* The header of 40 bytes with three bodies in 496 bytes, then the three entries. */
	static const uint32_t header[18] = {
		40U, 496U, 3U, 1U, 0x11223344U, 7U,
		2U, 72U, 188U, 0U,
		0x0eU, 376U, 120U, 0U,
		0x10U, 260U, 116U, 0U,
	};
	static uint8_t message[MESSAGE_ROOM];
	static uint8_t table[TABLE_ROOM];
	static uint8_t expected[MESSAGE_ROOM];
	static const uint32_t references[3] = { 1U, 2U, 3U };
	struct amdrdna_vcn_frame frame;
	struct drv_gpu_vp9_picture picture;
	const uint8_t *decode;
	uint32_t word;
	int error;

	/* A 1280 by 720 inter picture in a session of 1920 by 1080. */
	inter_frame(&frame);
	inter_picture(&picture);
	memset(message, (int)UNTOUCHED, sizeof(message));
	error = write_message(message, sizeof(message), &frame, &picture, 4U, references, table, sizeof(table));
	check("message: accepted", error == 0);
	check("message: zero past 496 bytes", all_value(message + 496U, sizeof(message) - 496U, 0U));

	/* The header and the entries. */
	memset(expected, 0, sizeof(expected));
	put_words(expected, 0U, header, 18U);
	bytes_equal("message: header and index", message, expected, 72U);

	/* The decode body's fields, at 72: stream 0x11, the flags, the sizes and the pitches. */
	decode = message + 72U;
	memset(expected, 0, sizeof(expected));
	word = 0x11U;
	put_words(expected, 0U, &word, 1U);
	word = 9U;
	put_words(expected, 4U, &word, 1U);
	word = 1280U;
	put_words(expected, 8U, &word, 1U);
	word = 720U;
	put_words(expected, 12U, &word, 1U);
	word = 5000U;
	put_words(expected, 16U, &word, 1U);
	word = 30081024U;
	put_words(expected, 20U, &word, 1U);
	word = 1382400U;
	put_words(expected, 24U, &word, 1U);
	word = 10858496U;
	put_words(expected, 36U, &word, 1U);
	word = AMDRDNA_VCN_SESSION_CONTEXT_BYTES;
	put_words(expected, 40U, &word, 1U);
	word = 2048U;
	put_words(expected, 72U, &word, 1U);
	word = 1088U;
	put_words(expected, 76U, &word, 1U);
	word = 1280U;
	put_words(expected, 100U, &word, 1U);
	word = 640U;
	put_words(expected, 104U, &word, 1U);
	word = 921600U;
	put_words(expected, 144U, &word, 1U);
	put_words(expected, 148U, &word, 1U);
	word = 1024U;
	put_words(expected, 164U, &word, 1U);
	bytes_equal("message: decode body", decode, expected, 188U);

	/* The dynamic DPB at 260: the planes of the session's largest picture, not the frame's. */
	memset(expected, 0, sizeof(expected));
	word = 2048U;
	put_words(expected, 4U, &word, 1U);
	word = 1088U;
	put_words(expected, 8U, &word, 1U);
	word = 2228224U;
	put_words(expected, 12U, &word, 1U);
	word = 1024U;
	put_words(expected, 16U, &word, 1U);
	word = 544U;
	put_words(expected, 20U, &word, 1U);
	word = 1114112U;
	put_words(expected, 24U, &word, 1U);
	expected[28] = 9U;
	expected[46] = 64U;
	bytes_equal("message: dynamic DPB", message + 260U, expected, 116U);
}

/* Writes a picture's message and copies out its VP9 body (120 bytes at 376). */
static void
body_of(
	const struct drv_gpu_vp9_picture *picture,
	uint32_t current,
	const uint32_t *references,
	uint8_t *body)
{
	static uint8_t message[MESSAGE_ROOM];
	static uint8_t table[TABLE_ROOM];
	struct amdrdna_vcn_frame frame;
	int error;

	/* The message of the picture. */
	inter_frame(&frame);
	error = write_message(message, sizeof(message), &frame, picture, current, references, table, sizeof(table));
	check("body: accepted", error == 0);
	memcpy(body, message + 376U, 120U);
}

/* Checks the current number, the reference map and the reference numbers of one picture. */
static void
check_references(
	const char *name,
	uint32_t flags,
	uint32_t current,
	const uint32_t *references,
	const uint8_t *map,
	const uint8_t *numbers)
{
	struct drv_gpu_vp9_picture picture;
	uint8_t body[120];

	inter_picture(&picture);
	picture.flags = flags;
	body_of(&picture, current, references, body);

	/* The current number, the eight of the map and the three references. */
	check(name, body[6] == current);
	bytes_equal(name, body + 83U, map, 8U);
	bytes_equal(name, body + 91U, numbers, 3U);
}

/* The reference map of key, inter and intra-only pictures. */
static void
test_body_references(void)
{
	static const uint32_t unused[3] = { 200U, 2U, 0x7fU };
	static const uint32_t three[3] = { 1U, 5U, 8U };
	static const uint32_t two[3] = { 3U, 3U, 0U };
	static const uint32_t one[3] = { 6U, 6U, 6U };
	static const uint8_t none[3] = { 0x7fU, 0x7fU, 0x7fU };
	static const uint8_t three_numbers[3] = { 1U, 5U, 8U };
	static const uint8_t two_numbers[3] = { 3U, 3U, 0U };
	static const uint8_t one_numbers[3] = { 6U, 6U, 6U };
	static const uint8_t key_map[8] = { 0U, 1U, 3U, 4U, 5U, 6U, 7U, 8U };
	static const uint8_t three_map[8] = { 1U, 5U, 8U, 0U, 2U, 3U, 6U, 7U };
	static const uint8_t two_map[8] = { 3U, 0U, 2U, 4U, 5U, 6U, 7U, 8U };
	static const uint8_t one_map[8] = { 6U, 1U, 2U, 3U, 4U, 5U, 7U, 8U };
	static const uint8_t intra_map[8] = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U };

	/* A key or intra-only picture names no reference, whatever numbers it is given. */
	check_references("references: key", DRV_GPU_VP9_KEY, 2U, unused, key_map, none);
	check_references("references: intra-only", DRV_GPU_VP9_INTRA_ONLY, 8U, unused, intra_map, none);

	/* An inter picture: three different, two alike, three alike. */
	check_references("references: three", 0U, 4U, three, three_map, three_numbers);
	check_references("references: two alike", 0U, 1U, two, two_map, two_numbers);
	check_references("references: one", 0U, 0U, one, one_map, one_numbers);
}

/* Checks the flags word of an inter picture with the given flags and header place. */
static void
check_flag(
	const char *name,
	uint32_t flags,
	uint32_t header_offset,
	uint32_t expected)
{
	static const uint32_t references[3] = { 1U, 2U, 3U };
	struct drv_gpu_vp9_picture picture;
	uint8_t body[120];
	uint32_t word;

	inter_picture(&picture);
	picture.flags = flags;
	picture.header_offset = header_offset;
	picture.compressed_offset = header_offset + 18U;
	picture.tiles_offset = header_offset + 318U;
	body_of(&picture, 4U, references, body);

	/* The word at the start of the body. */
	word = (uint32_t)body[0] | ((uint32_t)body[1] << 8) | ((uint32_t)body[2] << 16) | ((uint32_t)body[3] << 24);
	check(name, word == expected);
	if (word != expected)
		printf("  flags 0x%x, expected 0x%x\n", word, expected);
}

/* Each bit of the flags word on its own, over the inter picture's "not key" bit (bit 1). */
static void
test_body_flags(void)
{
	static const uint32_t references[3] = { 1U, 2U, 3U };
	struct drv_gpu_vp9_picture picture;
	uint8_t body[120];

	check_flag("flags: inter", 0U, 0U, 1U << 1);
	check_flag("flags: error resilient", DRV_GPU_VP9_ERROR_RESILIENT, 0U, (1U << 1) | (1U << 2));
	check_flag("flags: intra-only", DRV_GPU_VP9_INTRA_ONLY, 0U, (1U << 1) | (1U << 3));
	check_flag("flags: high precision", DRV_GPU_VP9_HIGH_PRECISION, 0U, (1U << 1) | (1U << 4));
	check_flag("flags: refresh context", DRV_GPU_VP9_REFRESH_CONTEXT, 0U, (1U << 1) | (1U << 5));
	check_flag("flags: parallel", DRV_GPU_VP9_PARALLEL, 0U, (1U << 1) | (1U << 6));
	check_flag("flags: segmentation", DRV_GPU_VP9_SEGMENTATION, 0U, (1U << 1) | (1U << 7));
	check_flag("flags: map", DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_MAP, 0U, (1U << 1) | (1U << 7) | (1U << 8));
	check_flag("flags: temporal", DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_TEMPORAL, 0U, (1U << 1) | (1U << 7) | (1U << 9));
	check_flag("flags: data", DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_SEGMENT_DATA, 0U, (1U << 1) | (1U << 7) | (1U << 10));
	check_flag("flags: map without segmentation",
	    DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_TEMPORAL | DRV_GPU_VP9_SEGMENT_DATA, 0U, 1U << 1);
	check_flag("flags: filter delta", DRV_GPU_VP9_FILTER_DELTA, 0U, (1U << 1) | (1U << 11));
	check_flag("flags: delta update", DRV_GPU_VP9_FILTER_DELTA_UPDATE, 0U, (1U << 1) | (1U << 12));
	check_flag("flags: previous motion", DRV_GPU_VP9_PREVIOUS_MOTION, 0U, (1U << 1) | (1U << 13));
	check_flag("flags: header offset", 0U, 16U, (1U << 1) | (1U << 15));
	check_flag("flags: others",
	    DRV_GPU_VP9_SHOW | DRV_GPU_VP9_HAS_COLOR | DRV_GPU_VP9_HAS_FILTER | DRV_GPU_VP9_HAS_SEGMENTS | DRV_GPU_VP9_SEGMENT_ABSOLUTE,
	    0U, 1U << 1);

	/* A key picture has no "not key" bit. */
	inter_picture(&picture);
	picture.flags = DRV_GPU_VP9_KEY;
	body_of(&picture, 4U, references, body);
	check("flags: key", body[0] == 0U && body[1] == 0U && body[2] == 0U && body[3] == 0U);
}

/* The whole VP9 body of one inter picture, field by field. */
static void
test_body_fields(void)
{
	static const uint32_t references[3] = { 1U, 2U, 3U };
	static const uint8_t map[8] = { 1U, 2U, 3U, 0U, 5U, 6U, 7U, 8U };
	struct drv_gpu_vp9_picture picture;
	uint8_t body[120];
	uint8_t expected[120];
	uint32_t word;
	unsigned segment;
	unsigned index;

	/* Values that are told apart; the headers start at 16. */
	inter_picture(&picture);
	picture.context = 2U;
	picture.reset_context = 3U;
	picture.filter = 4U;
	picture.quantizer = 200U;
	picture.delta_y_dc = -15;
	picture.delta_uv_dc = -7;
	picture.delta_uv_ac = 15;
	picture.tile_columns_log2 = 2U;
	picture.tile_rows_log2 = 1U;
	picture.loop_level = 40U;
	picture.loop_sharpness = 5U;
	picture.sign_bias = (1U << 1) | (1U << 3);
	picture.header_offset = 16U;
	picture.compressed_offset = 34U;
	picture.tiles_offset = 334U;
	body_of(&picture, 4U, references, body);

	/* The flags: not key, and a header that does not start the range. */
	memset(expected, 0, sizeof(expected));
	word = (1U << 1) | (1U << 15);
	put_words(expected, 0U, &word, 1U);
	expected[4] = 2U;
	expected[5] = 3U;
	expected[6] = 4U;
	expected[7] = 4U;
	expected[8] = 40U;
	expected[9] = 5U;

	/* Without deltas every level is the frame's, but an intra block's second mode. */
	for (segment = 0U; segment < 8U; segment++) {
		for (index = 0U; index < 8U; index++)
			expected[10U + segment * 8U + index] = 40U;
		expected[10U + segment * 8U + 1U] = 0U;
	}

	/* The quantizer and its deltas, -15 being 0xf1 and -7 0xf9. */
	expected[74] = 200U;
	expected[75] = 0xf1U;
	expected[76] = 15U;
	expected[77] = 0xf9U;
	expected[78] = 2U;
	expected[79] = 1U;
	expected[82] = 1U;
	memcpy(expected + 83U, map, sizeof(map));
	expected[91] = 1U;
	expected[92] = 2U;
	expected[93] = 3U;
	expected[94] = 1U;
	expected[96] = 1U;

	/* The header's place and the two headers' bytes. */
	word = 16U;
	put_words(expected, 104U, &word, 1U);
	word = 300U;
	put_words(expected, 108U, &word, 1U);
	word = 18U;
	put_words(expected, 112U, &word, 1U);
	bytes_equal("body: fields", body, expected, sizeof(body));

	/* The other ends of the deltas. */
	picture.delta_y_dc = 15;
	picture.delta_uv_dc = -15;
	body_of(&picture, 4U, references, body);
	check("body: delta 15 and -15", body[75] == 15U && body[77] == 0xf1U);

	/* A header at the range's start. */
	picture.header_offset = 0U;
	picture.compressed_offset = 18U;
	picture.tiles_offset = 318U;
	body_of(&picture, 4U, references, body);
	check("body: header at 0", body[104] == 0U && body[108] == 44U && body[109] == 1U && body[112] == 18U);
}

/* The loop filter's levels with deltas and segments, at the frame level 40 (delta multiplier 2). */
static void
test_body_levels(void)
{
	/*
	 * The levels of a segment of level L are: intra L+2, last L-4 and L+6,
	 * golden and alternate L-6 and L+4; the deltas are doubled, and the
	 * result kept in 0 to 63.  Segment 1 is at 40+10, segment 2 at 40-63
	 * (kept at 0), segment 3 at 40+40 (kept at 63); the others at 40.
	 */
	static const uint8_t level_40[8] = { 42U, 0U, 36U, 46U, 34U, 44U, 34U, 44U };
	static const uint8_t level_50[8] = { 52U, 0U, 46U, 56U, 44U, 54U, 44U, 54U };
	static const uint8_t level_0[8] = { 2U, 0U, 0U, 6U, 0U, 4U, 0U, 4U };
	static const uint8_t level_63[8] = { 63U, 0U, 59U, 63U, 57U, 63U, 57U, 63U };
	static const uint32_t references[3] = { 1U, 2U, 3U };
	struct drv_gpu_vp9_picture picture;
	uint8_t body[120];
	uint8_t expected[64];
	unsigned segment;

	/* Loop deltas of the references 1, 0, -1, -1 and of the modes -2, 3; the segments' values are added. */
	inter_picture(&picture);
	picture.flags = DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_FILTER_DELTA;
	picture.loop_level = 40U;
	picture.loop_reference[0] = 1;
	picture.loop_reference[1] = 0;
	picture.loop_reference[2] = -1;
	picture.loop_reference[3] = -1;
	picture.loop_mode[0] = -2;
	picture.loop_mode[1] = 3;
	picture.segment_enabled[1] = 1U << DRV_GPU_VP9_FEATURE_FILTER;
	picture.segment_enabled[2] = 1U << DRV_GPU_VP9_FEATURE_FILTER;
	picture.segment_enabled[3] = 1U << DRV_GPU_VP9_FEATURE_FILTER;
	picture.segment_value[1][DRV_GPU_VP9_FEATURE_FILTER] = 10;
	picture.segment_value[2][DRV_GPU_VP9_FEATURE_FILTER] = -63;
	picture.segment_value[3][DRV_GPU_VP9_FEATURE_FILTER] = 40;
	body_of(&picture, 4U, references, body);

	/* The 64 bytes at 10. */
	for (segment = 0U; segment < 8U; segment++)
		memcpy(expected + segment * 8U, level_40, 8U);
	memcpy(expected + 1U * 8U, level_50, 8U);
	memcpy(expected + 2U * 8U, level_0, 8U);
	memcpy(expected + 3U * 8U, level_63, 8U);
	bytes_equal("body: loop levels", body + 10U, expected, sizeof(expected));
}

/* Checks that a message is refused and that neither buffer is written. */
static void
refused(
	const char *name,
	size_t bytes,
	size_t table_bytes,
	uint32_t current,
	const uint32_t *references)
{
	static uint8_t message[MESSAGE_ROOM];
	static uint8_t table[TABLE_ROOM];
	struct amdrdna_vcn_frame frame;
	struct drv_gpu_vp9_picture picture;
	int error;

	inter_frame(&frame);
	inter_picture(&picture);
	picture.flags = DRV_GPU_VP9_SEGMENTATION;
	memset(message, (int)UNTOUCHED, sizeof(message));
	memset(table, (int)UNTOUCHED, sizeof(table));
	error = write_message(message, bytes, &frame, &picture, current, references, table, table_bytes);

	/* EINVAL, and both buffers as they were. */
	check(name, error == EINVAL);
	check(name, all_value(message, sizeof(message), UNTOUCHED));
	check(name, all_value(table, sizeof(table), UNTOUCHED));
}

/* Every refusal of the message writer, and the least sizes it accepts. */
static void
test_refusals(void)
{
	static const uint32_t good[3] = { 1U, 2U, 3U };
	static const uint32_t past[3] = { 1U, 9U, 3U };
	static const uint32_t absent[3] = { 0x7fU, 2U, 3U };
	static const uint32_t current_first[3] = { 4U, 2U, 3U };
	static const uint32_t current_last[3] = { 1U, 2U, 4U };
	static uint8_t message[MESSAGE_ROOM];
	static uint8_t table[TABLE_ROOM];
	struct amdrdna_vcn_frame frame;
	struct drv_gpu_vp9_picture picture;
	int error;

	refused("refused: message of 495 bytes", 495U, TABLE_ROOM, 4U, good);
	refused("refused: table of 2559 bytes", MESSAGE_ROOM, 2559U, 4U, good);
	refused("refused: current 9", MESSAGE_ROOM, TABLE_ROOM, 9U, good);
	refused("refused: current 127", MESSAGE_ROOM, TABLE_ROOM, 0x7fU, good);
	refused("refused: reference 9", MESSAGE_ROOM, TABLE_ROOM, 4U, past);
	refused("refused: absent reference", MESSAGE_ROOM, TABLE_ROOM, 4U, absent);
	refused("refused: reference is current (first)", MESSAGE_ROOM, TABLE_ROOM, 4U, current_first);
	refused("refused: reference is current (last)", MESSAGE_ROOM, TABLE_ROOM, 4U, current_last);

	/* The message of 496 bytes and the table of 2560 bytes are enough. */
	inter_frame(&frame);
	inter_picture(&picture);
	memset(message, (int)UNTOUCHED, sizeof(message));
	memset(table, (int)UNTOUCHED, sizeof(table));
	error = write_message(message, 496U, &frame, &picture, 4U, good, table, 2560U);
	check("least sizes: accepted", error == 0);
	check("least sizes: nothing past", all_value(message + 496U, sizeof(message) - 496U, UNTOUCHED)
	    && all_value(table + 2560U, sizeof(table) - 2560U, UNTOUCHED));
}

/* The indirect buffer of a VP9 picture differs only in the last buffer's kind. */
static void
test_run(void)
{
	static const struct amdrdna_vcn_buffers buffers = {
		0x100000000ULL, 0x200001000ULL, 0x300002000ULL, 0x400003000ULL,
		0x500004000ULL, 0x600005000ULL, 0x700006000ULL, 0x800007000ULL,
	};
	uint32_t scaling[AMDRDNA_VCN_DECODE_RUN_WORDS];
	uint32_t probabilities[AMDRDNA_VCN_DECODE_RUN_WORDS];
	unsigned scaling_count;
	unsigned probabilities_count;
	unsigned at;
	unsigned differences;

	memset(scaling, 0, sizeof(scaling));
	memset(probabilities, 0, sizeof(probabilities));
	scaling_count = amdrdna_vcn_decode_run(scaling, &buffers);
	probabilities_count = amdrdna_vcn_decode_run_probabilities(probabilities, &buffers);
	check("run: as many words", scaling_count == probabilities_count && scaling_count == AMDRDNA_VCN_DECODE_RUN_WORDS);

	/* Eight buffers of 6 words; the command value of the eighth is word 47. */
	differences = 0U;
	for (at = 0U; at < AMDRDNA_VCN_DECODE_RUN_WORDS; at++) {
		if (scaling[at] != probabilities[at])
			differences++;
	}
	check("run: one word differs", differences == 1U);
	check("run: the scaling table's kind", scaling[47] == (0x204U << 1));
	check("run: the probability table's kind", probabilities[47] == (0x004U << 1));
	check("run: the same address", probabilities[43] == 0x00007000U && probabilities[45] == 0x00000008U);
}
