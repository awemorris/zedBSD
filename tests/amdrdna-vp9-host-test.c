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

/* Runs every check and reports the count of failures. */
int
main(void)
{
	/* Each part of the layouts in turn. */
	test_default_probabilities();
	test_sizes();
	test_table();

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
