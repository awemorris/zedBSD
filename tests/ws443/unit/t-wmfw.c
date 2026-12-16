/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the CS35L56 firmware parsers: the program image, the tuning
 * image and the algorithm list arithmetic.
 *
 * Every image is built byte by byte here from the layouts the parsers
 * document, and every expected address is worked out by hand from the memory
 * map: the program memory is at 0x03800000 with 5 bytes per word, the packed
 * data memories at 0x02000000 (X) and 0x02C00000 (Y) with 3 bytes per word
 * rounded down to a word, and the unpacked data memories at 0x02800000 (X)
 * and 0x03400000 (Y) with 4 bytes per word.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include "cs35l56-wmfw.h"

#include "check.h"
#include "fake-kern.h"

/* The most bytes of an image a test builds. */
#define IMAGE_MAX	2048U

/* The most visits a recording visitor remembers. */
#define VISITS_MAX	16U

/* An image under construction. */
struct image {
	uint8_t bytes[IMAGE_MAX];
	size_t length;
};

/* What a recording visitor saw. */
struct visit {
	uint32_t type;
	uint32_t algorithm;
	uint32_t address;
	uint32_t first;
	size_t length;
};

/* The recording visitor's state: the visits and the call that fails. */
struct recorder {
	struct visit visits[VISITS_MAX];
	unsigned count;
	unsigned fail_at;
	int fail_value;
};

/* Stores a little endian number. */
static void
put_le(
	uint8_t *bytes,
	uint32_t value,
	unsigned width)
{
	unsigned index;

	/* The low byte first. */
	for (index = 0;
	     index < width;
	     index++)
		bytes[index] = (uint8_t)(value >> (8 * index));
}

/* Stores a big endian 32-bit number. */
static void
put_be32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The high byte first. */
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

/* Starts a program image with the given magic, core, version and header length. */
static void
wmfw_begin(
	struct image *image,
	const char *magic,
	uint8_t core,
	uint8_t version,
	uint32_t header_length)
{
	/* The header, the sizes and the footer: 40 bytes in all. */
	memset(image, 0, sizeof(*image));
	memcpy(image->bytes, magic, 4);
	put_le(image->bytes + 4, header_length, 4);
	image->bytes[8] = 1;
	image->bytes[10] = core;
	image->bytes[11] = version;
	image->length = 40;
}

/* A well-formed program image with no region. */
static void
wmfw_good(
	struct image *image)
{
	/* Core 4, version 3, header length 40. */
	wmfw_begin(image, "WMFW", 4, 3, 40);
}

/* Appends a region of a program image; the header may claim another length. */
static void
wmfw_region_claim(
	struct image *image,
	uint32_t offset,
	uint8_t type,
	const uint8_t *data,
	uint32_t length,
	uint32_t claimed)
{
	uint8_t *at;

	/* The offset takes three bytes, then the type, then the length. */
	at = image->bytes + image->length;
	put_le(at, offset, 3);
	at[3] = type;
	put_le(at + 4, claimed, 4);
	memcpy(at + 8, data, length);
	image->length += 8U + length;
}

/* Appends a region of a program image. */
static void
wmfw_region(
	struct image *image,
	uint32_t offset,
	uint8_t type,
	const uint8_t *data,
	uint32_t length)
{
	/* The claimed length is the real one. */
	wmfw_region_claim(image, offset, type, data, length, length);
}

/* Starts a tuning image with the given revision byte and header length. */
static void
bin_begin(
	struct image *image,
	uint8_t revision,
	uint32_t header_length)
{
	/* The header is 16 bytes, longer when the header length says so. */
	memset(image, 0, sizeof(*image));
	memcpy(image->bytes, "WMDR", 4);
	put_le(image->bytes + 4, header_length, 4);
	image->bytes[11] = revision;
	image->length = header_length < 16U ? 16U : header_length;
}

/* Appends a block of a tuning image, padded to a multiple of 4 bytes. */
static void
bin_block(
	struct image *image,
	uint32_t offset16,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset32,
	const uint8_t *data,
	uint32_t length)
{
	uint8_t *at;

	/* The 20-byte header, then the data, then zero padding. */
	at = image->bytes + image->length;
	put_le(at, offset16, 2);
	put_le(at + 2, type, 2);
	put_le(at + 4, algorithm, 4);
	put_le(at + 8, 1, 4);
	put_le(at + 12, offset32, 4);
	put_le(at + 16, length, 4);
	memcpy(at + 20, data, length);
	image->length += 20U + ((length + 3U) & ~3U);
}

/* The recording visitor of a program image. */
static int
record_region(
	void *arg,
	uint32_t address,
	const uint8_t *data,
	size_t length)
{
	struct recorder *recorder;
	struct visit *visit;

	recorder = (struct recorder *)arg;
	if (recorder->count >= VISITS_MAX)
		return 99;
	visit = &recorder->visits[recorder->count];
	visit->type = 0;
	visit->algorithm = 0;
	visit->address = address;
	visit->first = data[0];
	visit->length = length;
	recorder->count++;
	if (recorder->fail_at != 0U && recorder->count == recorder->fail_at)
		return recorder->fail_value;
	return 0;
}

/* The recording visitor of a tuning image. */
static int
record_block(
	void *arg,
	uint32_t type,
	uint32_t algorithm,
	uint32_t offset,
	const uint8_t *data,
	size_t length)
{
	struct recorder *recorder;
	struct visit *visit;

	recorder = (struct recorder *)arg;
	if (recorder->count >= VISITS_MAX)
		return 99;
	visit = &recorder->visits[recorder->count];
	visit->type = type;
	visit->algorithm = algorithm;
	visit->address = offset;
	visit->first = data[0];
	visit->length = length;
	recorder->count++;
	if (recorder->fail_at != 0U && recorder->count == recorder->fail_at)
		return recorder->fail_value;
	return 0;
}

/* Parses a program image into a fresh recorder. */
static int
run_wmfw(
	const struct image *image,
	struct recorder *recorder)
{
	/* Starts with nothing seen and no failure. */
	memset(recorder, 0, sizeof(*recorder));
	return cs35l56_wmfw_parse(image->bytes, image->length, record_region, recorder);
}

/* Parses a tuning image into a fresh recorder. */
static int
run_bin(
	const struct image *image,
	struct recorder *recorder)
{
	/* Starts with nothing seen and no failure. */
	memset(recorder, 0, sizeof(*recorder));
	return cs35l56_bin_parse(image->bytes, image->length, record_block, recorder);
}

/* The data every region of a test carries: 12 bytes of 0xA1, 0xA2, ... */
static const uint8_t DATA[12] = {
	0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC
};

/* A program image with no region has nothing to visit. */
static void
test_wmfw_empty(void)
{
	struct image image;
	struct recorder rec;

	wmfw_good(&image);
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 0);
}

/* Every memory type is placed by its own formula. */
static void
test_wmfw_addresses(void)
{
	struct image image;
	struct recorder rec;

	wmfw_good(&image);

	/* PM: 0x03800000 + 5 * 0x10 = 0x03800050. */
	wmfw_region(&image, 0x10, 0x10, DATA, 8);
	/* XM packed: (0x02000000 + 3 * 5) & ~3 = 0x0200000C. */
	wmfw_region(&image, 5, 0x11, DATA, 4);
	/* XM packed: (0x02000000 + 3 * 3) & ~3 = 0x02000008. */
	wmfw_region(&image, 3, 0x11, DATA, 4);
	/* YM packed: (0x02C00000 + 3 * 7) & ~3 = 0x02C00014. */
	wmfw_region(&image, 7, 0x12, DATA, 4);
	/* XM unpacked: 0x02800000 + 4 * 0x100 = 0x02800400. */
	wmfw_region(&image, 0x100, 5, DATA, 12);
	/* YM unpacked: 0x03400000 + 4 * 3 = 0x0340000C. */
	wmfw_region(&image, 3, 6, DATA, 4);
	/* Absolute: the offset itself. */
	wmfw_region(&image, 0x123454, 0xF0, DATA, 4);
	/* The largest offset of the 24-bit field: 0x02800000 + 4 * 0xFFFFFF. */
	wmfw_region(&image, 0xFFFFFF, 5, DATA, 4);

	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 8);
	CHECK_EQ_U32(rec.visits[0].address, 0x03800050U);
	CHECK_EQ_U32(rec.visits[0].length, 8);
	CHECK_EQ_U32(rec.visits[1].address, 0x0200000CU);
	CHECK_EQ_U32(rec.visits[2].address, 0x02000008U);
	CHECK_EQ_U32(rec.visits[3].address, 0x02C00014U);
	CHECK_EQ_U32(rec.visits[4].address, 0x02800400U);
	CHECK_EQ_U32(rec.visits[4].length, 12);
	CHECK_EQ_U32(rec.visits[5].address, 0x0340000CU);
	CHECK_EQ_U32(rec.visits[6].address, 0x00123454U);
	CHECK_EQ_U32(rec.visits[7].address, 0x02800000U + 0x3FFFFFCU);
	CHECK_EQ_U32(rec.visits[0].first, 0xA1);
}

/* The data a visitor gets is the data after the region's header. */
static void
test_wmfw_data(void)
{
	struct image image;
	struct recorder rec;
	static const uint8_t first[4] = { 0x11, 0x22, 0x33, 0x44 };
	static const uint8_t second[8] = { 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC };

	wmfw_good(&image);
	wmfw_region(&image, 0, 5, first, 4);
	wmfw_region(&image, 1, 5, second, 8);
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 2);
	CHECK_EQ_U32(rec.visits[0].first, 0x11);
	CHECK_EQ_U32(rec.visits[1].first, 0x55);
	CHECK_EQ_U32(rec.visits[1].address, 0x02800004U);
	CHECK_EQ_U32(rec.visits[1].length, 8);
}

/* Text, algorithm descriptions, empty regions and address 0 are skipped. */
static void
test_wmfw_skips(void)
{
	struct image image;
	struct recorder rec;

	wmfw_good(&image);
	wmfw_region(&image, 0, 0xFE, DATA, 12);
	wmfw_region(&image, 0, 0xFF, DATA, 12);
	wmfw_region(&image, 0, 0xF2, DATA, 12);
	/* An empty region. */
	wmfw_region(&image, 4, 5, DATA, 0);
	/* Absolute address 0. */
	wmfw_region(&image, 0, 0xF0, DATA, 4);
	/* One region that is written, so the skips did not lose the walk. */
	wmfw_region(&image, 2, 6, DATA, 4);

	fake_log_clear();
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 1);
	CHECK_EQ_U32(rec.visits[0].address, 0x03400008U);

	/* The text and the known types leave no line in the log. */
	CHECK_EQ_U32(fake_log_count("skipped"), 0);
}

/* A region of an unknown type is skipped and logged, a few times at most. */
static void
test_wmfw_unknown_type(void)
{
	struct image image;
	struct recorder rec;
	unsigned index;

	wmfw_good(&image);
	for (index = 0;
	     index < 6U;
	     index++)
		wmfw_region(&image, 0, 0x77, DATA, 4);
	wmfw_region(&image, 1, 6, DATA, 4);

	fake_log_clear();
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 1);
	CHECK_EQ_U32(rec.visits[0].address, 0x03400004U);
	CHECK_EQ_U32(fake_log_count("cs35l56: wmfw region of type 0x77 skipped"), 4);

	/* The count starts again at the next parse. */
	fake_log_clear();
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(fake_log_count("skipped"), 4);
}

/* The header decides whether the file is this amplifier's. */
static void
test_wmfw_header(void)
{
	struct image image;
	struct recorder rec;

	wmfw_begin(&image, "WMFX", 4, 3, 40);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "xMFW", 4, 3, 40);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "WMFW", 3, 3, 40);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "WMFW", 5, 3, 40);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "WMFW", 4, 2, 40);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "WMFW", 4, 4, 40);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "WMFW", 4, 3, 39);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_begin(&image, "WMFW", 4, 3, 41);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 0);

	/* A good header is accepted. */
	wmfw_good(&image);
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
}

/* A file too short for its header, a null file and a null visitor. */
static void
test_wmfw_short_and_null(void)
{
	struct image image;
	struct recorder rec;

	wmfw_good(&image);
	memset(&rec, 0, sizeof(rec));
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, 0, record_region, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, 12, record_region, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, 39, record_region, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, 40, record_region, &rec), 0);
	CHECK_EQ_INT(cs35l56_wmfw_parse(NULL, 40, record_region, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, 40, NULL, &rec), EINVAL);
}

/* A region whose header or data runs past the end of the file. */
static void
test_wmfw_truncated(void)
{
	struct image image;
	struct recorder rec;

	/* A region header cut after 7 bytes. */
	wmfw_good(&image);
	wmfw_region(&image, 0, 5, DATA, 4);
	image.length = 40U + 7U;
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 0);

	/* A region that claims one byte more than the file has. */
	wmfw_good(&image);
	wmfw_region_claim(&image, 0, 5, DATA, 4, 5);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 0);

	/* A claim of exactly the bytes that are there is fine. */
	wmfw_good(&image);
	wmfw_region_claim(&image, 0, 5, DATA, 4, 4);
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 1);

	/* A claim that would wrap a 32-bit sum. */
	wmfw_good(&image);
	wmfw_region_claim(&image, 0, 5, DATA, 4, 0xFFFFFFFFU);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_good(&image);
	wmfw_region_claim(&image, 0, 5, DATA, 4, 0xFFFFFFF8U);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);

	/* An exaggerated length on a skipped type is still refused. */
	wmfw_good(&image);
	wmfw_region_claim(&image, 0, 0xFF, DATA, 4, 1000);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_good(&image);
	wmfw_region_claim(&image, 0, 0x77, DATA, 4, 1000);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);

	/* Earlier regions were visited before the bad one was met. */
	wmfw_good(&image);
	wmfw_region(&image, 0, 5, DATA, 4);
	wmfw_region_claim(&image, 4, 5, DATA, 4, 9);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 1);
}

/* A region has to be whole words at a word address. */
static void
test_wmfw_alignment(void)
{
	struct image image;
	struct recorder rec;

	/* A length of 3. */
	wmfw_good(&image);
	wmfw_region(&image, 0, 5, DATA, 3);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	/* A length of 6, 5 and 2. */
	wmfw_good(&image);
	wmfw_region(&image, 0, 5, DATA, 6);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_good(&image);
	wmfw_region(&image, 0, 0x10, DATA, 5);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_good(&image);
	wmfw_region(&image, 0, 6, DATA, 2);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);

	/* PM word 1 is at 0x03800005: not a word address. */
	wmfw_good(&image);
	wmfw_region(&image, 1, 0x10, DATA, 4);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	/* PM word 4 is at 0x03800014: a word address. */
	wmfw_good(&image);
	wmfw_region(&image, 4, 0x10, DATA, 4);
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.visits[0].address, 0x03800014U);
	/* An absolute address that is not a word address. */
	wmfw_good(&image);
	wmfw_region(&image, 0x1002, 0xF0, DATA, 4);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_good(&image);
	wmfw_region(&image, 0x1001, 0xF0, DATA, 4);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);
	wmfw_good(&image);
	wmfw_region(&image, 0x1003, 0xF0, DATA, 4);
	CHECK_EQ_INT(run_wmfw(&image, &rec), EINVAL);

	/* A bad length of an empty-address region is not looked at: it is skipped first. */
	wmfw_good(&image);
	wmfw_region(&image, 0, 0xF0, DATA, 3);
	CHECK_EQ_INT(run_wmfw(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 0);
}

/* A visitor's error stops the walk and is the result. */
static void
test_wmfw_visitor_error(void)
{
	struct image image;
	struct recorder rec;

	wmfw_good(&image);
	wmfw_region(&image, 0, 5, DATA, 4);
	wmfw_region(&image, 1, 5, DATA, 4);
	wmfw_region(&image, 2, 5, DATA, 4);
	memset(&rec, 0, sizeof(rec));
	rec.fail_at = 2;
	rec.fail_value = 7;
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, image.length, record_region, &rec), 7);
	CHECK_EQ_U32(rec.count, 2);

	/* The first call can fail too. */
	memset(&rec, 0, sizeof(rec));
	rec.fail_at = 1;
	rec.fail_value = 5;
	CHECK_EQ_INT(cs35l56_wmfw_parse(image.bytes, image.length, record_region, &rec), 5);
	CHECK_EQ_U32(rec.count, 1);
}

/* Each block type of a tuning image is passed on with its type. */
static void
test_bin_types(void)
{
	struct image image;
	struct recorder rec;

	bin_begin(&image, 1, 16);
	bin_block(&image, 0x0020, 0x0005, 0x1111, 0, DATA, 4);
	bin_block(&image, 0x0024, 0x0006, 0x2222, 0, DATA + 4, 8);
	bin_block(&image, 0x0028, 0x0010, 0x3333, 0, DATA + 8, 4);
	bin_block(&image, 0x002C, 0x0011, 0x4444, 0, DATA, 4);
	bin_block(&image, 0x0030, 0x0012, 0x5555, 0, DATA, 4);
	bin_block(&image, 0x1234, 0xF000, 0x6666, 0, DATA, 4);
	bin_block(&image, 0x0000, 0xF405, 0x7777, 0x12345678U, DATA, 4);
	bin_block(&image, 0x0000, 0xF406, 0x8888, 0x00010002U, DATA, 4);
	bin_block(&image, 0x0000, 0xF411, 0x9999, 0x00000100U, DATA, 4);
	bin_block(&image, 0x0000, 0xF412, 0xAAAA, 0x00000200U, DATA, 4);

	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 10);
	CHECK_EQ_U32(rec.visits[0].type, 0x05);
	CHECK_EQ_U32(rec.visits[0].algorithm, 0x1111);
	CHECK_EQ_U32(rec.visits[0].address, 0x20);
	CHECK_EQ_U32(rec.visits[0].length, 4);
	CHECK_EQ_U32(rec.visits[1].type, 0x06);
	CHECK_EQ_U32(rec.visits[1].algorithm, 0x2222);
	CHECK_EQ_U32(rec.visits[1].address, 0x24);
	CHECK_EQ_U32(rec.visits[1].length, 8);
	CHECK_EQ_U32(rec.visits[1].first, 0xA5);
	CHECK_EQ_U32(rec.visits[2].type, 0x10);
	CHECK_EQ_U32(rec.visits[2].algorithm, 0x3333);
	CHECK_EQ_U32(rec.visits[2].first, 0xA9);
	CHECK_EQ_U32(rec.visits[3].type, 0x11);
	CHECK_EQ_U32(rec.visits[4].type, 0x12);
	CHECK_EQ_U32(rec.visits[4].algorithm, 0x5555);
	CHECK_EQ_U32(rec.visits[5].type, 0xF0);
	CHECK_EQ_U32(rec.visits[5].algorithm, 0x6666);
	CHECK_EQ_U32(rec.visits[5].address, 0x1234);
	CHECK_EQ_U32(rec.visits[6].type, 0x05);
	CHECK_EQ_U32(rec.visits[6].algorithm, 0x7777);
	CHECK_EQ_U32(rec.visits[6].address, 0x12345678U);
	CHECK_EQ_U32(rec.visits[7].type, 0x06);
	CHECK_EQ_U32(rec.visits[7].address, 0x00010002U);
	CHECK_EQ_U32(rec.visits[8].type, 0x11);
	CHECK_EQ_U32(rec.visits[8].algorithm, 0x9999);
	CHECK_EQ_U32(rec.visits[8].address, 0x100);
	CHECK_EQ_U32(rec.visits[9].type, 0x12);
	CHECK_EQ_U32(rec.visits[9].address, 0x200);
}

/* The 16-bit offset of the short forms is not mixed up with the long one. */
static void
test_bin_offset_fields(void)
{
	struct image image;
	struct recorder rec;

	/* A short block ignores the long offset field. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x0040, 0x0005, 0x1, 0xDEAD0000U, DATA, 4);
	/* A long block ignores the short offset field. */
	bin_block(&image, 0xBEEF, 0xF405, 0x2, 0x00000044U, DATA, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 2);
	CHECK_EQ_U32(rec.visits[0].address, 0x40);
	CHECK_EQ_U32(rec.visits[1].address, 0x44);
}

/* Text, metadata, unknown types, empty blocks and absolute offset 0 are skipped. */
static void
test_bin_skips(void)
{
	struct image image;
	struct recorder rec;

	bin_begin(&image, 1, 16);
	bin_block(&image, 0, 0xFE00, 1, 0, DATA, 8);
	bin_block(&image, 0, 0xFF00, 1, 0, DATA, 8);
	bin_block(&image, 0, 0xFC00, 1, 0, DATA, 8);
	bin_block(&image, 0, 0xF000, 1, 0, DATA, 8);
	bin_block(&image, 0x10, 0x0005, 1, 0, DATA, 0);
	bin_block(&image, 0x10, 0x0099, 1, 0, DATA, 4);
	bin_block(&image, 0x10, 0x0007, 1, 0, DATA, 4);
	bin_block(&image, 0x50, 0x0006, 1, 0, DATA, 4);

	fake_log_clear();
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 1);
	CHECK_EQ_U32(rec.visits[0].type, 6);
	CHECK_EQ_U32(rec.visits[0].address, 0x50);
	CHECK_EQ_U32(fake_log_count("cs35l56: tuning block of type 0x99 skipped"), 1);
	CHECK_EQ_U32(fake_log_count("cs35l56: tuning block of type 0x7 skipped"), 1);
	CHECK_EQ_U32(fake_log_count("skipped"), 2);
}

/* The log of unknown blocks is bounded. */
static void
test_bin_unknown_log_limit(void)
{
	struct image image;
	struct recorder rec;
	unsigned index;

	bin_begin(&image, 1, 16);
	for (index = 0;
	     index < 7U;
	     index++)
		bin_block(&image, 0x10, 0x0099, 1, 0, DATA, 4);
	fake_log_clear();
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 0);
	CHECK_EQ_U32(fake_log_count("skipped"), 4);
}

/* The next block starts at the next multiple of 4 after the data. */
static void
test_bin_padding(void)
{
	struct image image;
	struct recorder rec;
	static const uint8_t odd[8] = { 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58 };
	static const uint8_t last[4] = { 0x61, 0x62, 0x63, 0x64 };
	unsigned length;

	/* Data of 1, 2, 3, 5, 6, 7 bytes, each followed by a block of 4. */
	for (length = 1; length <= 7U; length++) {
		if (length == 4U)
			continue;
		bin_begin(&image, 1, 16);
		bin_block(&image, 0x10, 0x0005, 1, 0, odd, length);
		bin_block(&image, 0x20, 0x0006, 2, 0, last, 4);
		CHECK_EQ_INT(run_bin(&image, &rec), 0);
		CHECK_EQ_U32(rec.count, 2);
		CHECK_EQ_U32(rec.visits[0].length, length);
		CHECK_EQ_U32(rec.visits[1].type, 6);
		CHECK_EQ_U32(rec.visits[1].address, 0x20);
		CHECK_EQ_U32(rec.visits[1].first, 0x61);
	}

	/* Missing padding after the last block is not an error. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x10, 0x0005, 1, 0, odd, 5);
	image.length -= 3;
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 1);
	CHECK_EQ_U32(rec.visits[0].length, 5);
}

/* The header's length says where the blocks start. */
static void
test_bin_header_length(void)
{
	struct image image;
	struct recorder rec;

	/* A header of 24 bytes: the 8 extra bytes are not a block. */
	bin_begin(&image, 1, 24);
	memset(image.bytes + 16, 0xEE, 8);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 1);
	CHECK_EQ_U32(rec.visits[0].address, 0x30);

	/* Shorter than the fixed part. */
	bin_begin(&image, 1, 15);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	bin_begin(&image, 1, 0);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);

	/* Longer than the file. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	put_le(image.bytes + 4, (uint32_t)image.length + 1U, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	put_le(image.bytes + 4, 0xFFFFFFFFU, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);

	/* Exactly the file: no block at all. */
	put_le(image.bytes + 4, (uint32_t)image.length, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 0);
}

/* The magic and the revision decide whether the file is a tuning image. */
static void
test_bin_header(void)
{
	struct image image;
	struct recorder rec;
	uint8_t revision;

	/* Revisions 1 to 3 are taken, 0 and 4 and above are not. */
	for (revision = 0; revision < 8U; revision++) {
		bin_begin(&image, revision, 16);
		bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
		if (revision >= 1U && revision <= 3U)
			CHECK_EQ_INT(run_bin(&image, &rec), 0);
		else
			CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	}

	/* The other bytes of the revision word are not looked at. */
	bin_begin(&image, 2, 16);
	image.bytes[8] = 9;
	image.bytes[9] = 9;
	image.bytes[10] = 9;
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), 0);

	/* The magic, each byte. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	image.bytes[0] = 'X';
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	image.bytes[0] = 'W';
	image.bytes[1] = 'X';
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	image.bytes[1] = 'M';
	image.bytes[2] = 'X';
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	image.bytes[2] = 'D';
	image.bytes[3] = 'X';
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	image.bytes[3] = 'R';
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
}

/* A file that is only a header, a null file and a null visitor. */
static void
test_bin_short_and_null(void)
{
	struct image image;
	struct recorder rec;

	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	memset(&rec, 0, sizeof(rec));
	CHECK_EQ_INT(cs35l56_bin_parse(image.bytes, 0, record_block, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_bin_parse(image.bytes, 15, record_block, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_bin_parse(image.bytes, 16, record_block, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_bin_parse(NULL, 36, record_block, &rec), EINVAL);
	CHECK_EQ_INT(cs35l56_bin_parse(image.bytes, image.length, NULL, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 0);
}

/* A block cut short, or claiming more than the file has. */
static void
test_bin_truncated(void)
{
	struct image image;
	struct recorder rec;

	/* A block header cut after 19 bytes. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	image.length = 16U + 19U;
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);

	/* A block header of exactly 20 bytes with no data and length 0 is fine. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 0);
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	CHECK_EQ_U32(rec.count, 0);

	/* A claim of one byte more than there is. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	put_le(image.bytes + 16 + 16, 5, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 0);

	/* A claim of exactly what there is, then of absurd sizes. */
	put_le(image.bytes + 16 + 16, 4, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), 0);
	put_le(image.bytes + 16 + 16, 0xFFFFFFFFU, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	put_le(image.bytes + 16 + 16, 0xFFFFFFF0U, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);

	/* A bad second block after a good first one: the first is visited. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	bin_block(&image, 0x34, 0x0005, 1, 0, DATA, 4);
	put_le(image.bytes + 16 + 24 + 16, 100, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
	CHECK_EQ_U32(rec.count, 1);

	/* An unknown or text block with an exaggerated length is refused too. */
	bin_begin(&image, 1, 16);
	bin_block(&image, 0, 0xFE00, 1, 0, DATA, 4);
	put_le(image.bytes + 16 + 16, 50, 4);
	CHECK_EQ_INT(run_bin(&image, &rec), EINVAL);
}

/* A visitor's error stops the walk and is the result. */
static void
test_bin_visitor_error(void)
{
	struct image image;
	struct recorder rec;

	bin_begin(&image, 1, 16);
	bin_block(&image, 0x30, 0x0005, 1, 0, DATA, 4);
	bin_block(&image, 0x34, 0x0005, 1, 0, DATA, 4);
	bin_block(&image, 0x38, 0x0005, 1, 0, DATA, 4);
	memset(&rec, 0, sizeof(rec));
	rec.fail_at = 2;
	rec.fail_value = 11;
	CHECK_EQ_INT(cs35l56_bin_parse(image.bytes, image.length, record_block, &rec), 11);
	CHECK_EQ_U32(rec.count, 2);
}

/* The header of the algorithm list: where each field is and its limits. */
static void
test_alg_header(void)
{
	uint8_t header[40];
	struct cs35l56_alg firmware;
	uint32_t count;

	memset(header, 0, sizeof(header));
	put_be32(header + 12, 0x00123456U);
	put_be32(header + 20, 0x00000A0BU);
	put_be32(header + 28, 0x00000C0DU);
	put_be32(header + 36, 3);
	put_be32(header + 16, 0x11111111U);
	put_be32(header + 24, 0x22222222U);
	put_be32(header + 32, 0x33333333U);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, &count), 0);
	CHECK_EQ_U32(firmware.id, 0x123456U);
	CHECK_EQ_U32(firmware.xm_base, 0xA0BU);
	CHECK_EQ_U32(firmware.ym_base, 0xC0DU);
	CHECK_EQ_U32(count, 3);

	/* The limits of the count. */
	put_be32(header + 36, 1);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, &count), 0);
	CHECK_EQ_U32(count, 1);
	put_be32(header + 36, 1024);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, &count), 0);
	CHECK_EQ_U32(count, 1024);
	put_be32(header + 36, 0);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, &count), EINVAL);
	put_be32(header + 36, 1025);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, &count), EINVAL);
	put_be32(header + 36, 0xFFFFFFFFU);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, &count), EINVAL);

	/* Null arguments. */
	put_be32(header + 36, 1);
	CHECK_EQ_INT(cs35l56_alg_header_parse(NULL, &firmware, &count), EINVAL);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, NULL, &count), EINVAL);
	CHECK_EQ_INT(cs35l56_alg_header_parse(header, &firmware, NULL), EINVAL);
}

/* The bytes of an entry of the algorithm list. */
static void
test_alg_entry(void)
{
	uint8_t entry[24];
	struct cs35l56_alg alg;

	memset(entry, 0, sizeof(entry));
	put_be32(entry + 0, 0x0001ABCDU);
	put_be32(entry + 4, 0x11111111U);
	put_be32(entry + 8, 0x00000123U);
	put_be32(entry + 12, 0x22222222U);
	put_be32(entry + 16, 0x00000456U);
	put_be32(entry + 20, 0x33333333U);
	cs35l56_alg_entry_parse(entry, &alg);
	CHECK_EQ_U32(alg.id, 0x1ABCDU);
	CHECK_EQ_U32(alg.xm_base, 0x123U);
	CHECK_EQ_U32(alg.ym_base, 0x456U);
}

/* The address of a block of an algorithm, by memory type. */
static void
test_alg_resolve(void)
{
	struct cs35l56_alg algs[3];
	uint32_t address;

	algs[0].id = 0xAA;
	algs[0].xm_base = 0x10;
	algs[0].ym_base = 0x21;
	algs[1].id = 0xBB;
	algs[1].xm_base = 0x11;
	algs[1].ym_base = 0x22;
	/* A second algorithm with the same identifier: the first one wins. */
	algs[2].id = 0xAA;
	algs[2].xm_base = 0x99;
	algs[2].ym_base = 0x99;

	/* XM unpacked: 0x02800000 + 4 * 0x11 + 8 = 0x0280004C. */
	address = 0;
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x05, 0xBB, 8, 4, &address), 0);
	CHECK_EQ_U32(address, 0x0280004CU);
	/* XM unpacked of the first: 0x02800000 + 4 * 0x10 = 0x02800040. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x05, 0xAA, 0, 4, &address), 0);
	CHECK_EQ_U32(address, 0x02800040U);
	/* YM unpacked: 0x03400000 + 4 * 0x21 = 0x03400084. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x06, 0xAA, 0, 4, &address), 0);
	CHECK_EQ_U32(address, 0x03400084U);
	/* YM unpacked of the second: 0x03400000 + 4 * 0x22 + 0x10 = 0x03400098. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x06, 0xBB, 0x10, 4, &address), 0);
	CHECK_EQ_U32(address, 0x03400098U);
	/* XM packed: (0x02000000 + 3 * 0x11) & ~3 = 0x02000030, plus 1. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x11, 0xBB, 1, 4, &address), 0);
	CHECK_EQ_U32(address, 0x02000031U);
	/* XM packed with nothing rounded: (0x02000000 + 3 * 0x10) = 0x02000030. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x11, 0xAA, 0, 4, &address), 0);
	CHECK_EQ_U32(address, 0x02000030U);
	/* YM packed: (0x02C00000 + 3 * 0x21) & ~3 = 0x02C00060. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x12, 0xAA, 0, 4, &address), 0);
	CHECK_EQ_U32(address, 0x02C00060U);
	/* YM packed of the second: (0x02C00000 + 3 * 0x22) & ~3 = 0x02C00064. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0x12, 0xBB, 2, 4, &address), 0);
	CHECK_EQ_U32(address, 0x02C00066U);

	/* An absolute block needs no algorithm. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 3, 0xF0, 0x12345, 0x00112234U, 4, &address), 0);
	CHECK_EQ_U32(address, 0x00112234U);
	CHECK_EQ_INT(cs35l56_alg_resolve(NULL, 0, 0xF0, 0, 0x1000, 4, &address), 0);
	CHECK_EQ_U32(address, 0x1000U);
}

/* Blocks that have no place. */
static void
test_alg_resolve_missing(void)
{
	struct cs35l56_alg algs[1];
	uint32_t address;

	algs[0].id = 0xAA;
	algs[0].xm_base = 0x10;
	algs[0].ym_base = 0x20;
	address = 0x5A5A5A5AU;

	/* Program memory has no algorithm data. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x10, 0xAA, 0, 4, &address), ENOENT);
	/* An algorithm the firmware does not have. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x05, 0xAB, 0, 4, &address), ENOENT);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x11, 0xA9, 0, 4, &address), ENOENT);
	/* An empty list. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 0, 0x05, 0xAA, 0, 4, &address), ENOENT);
	/* A type with no memory. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x77, 0xAA, 0, 4, &address), ENOENT);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x00, 0xAA, 0, 4, &address), ENOENT);
	CHECK_EQ_U32(address, 0x5A5A5A5AU);

	/* Null arguments. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x05, 0xAA, 0, 4, NULL), EINVAL);
	CHECK_EQ_INT(cs35l56_alg_resolve(NULL, 1, 0x05, 0xAA, 0, 4, &address), EINVAL);
}

/* A block that would end beyond the 32-bit space. */
static void
test_alg_resolve_overflow(void)
{
	struct cs35l56_alg algs[1];
	uint32_t address;

	algs[0].id = 0xAA;
	algs[0].xm_base = 0xFFFFFFFFU;
	algs[0].ym_base = 0x00000010U;

	/* The last word fits, one byte more does not. */
	address = 0;
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0xF0, 0, 0xFFFFFFFCU, 4, &address), 0);
	CHECK_EQ_U32(address, 0xFFFFFFFCU);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0xF0, 0, 0xFFFFFFFCU, 5, &address), EOVERFLOW);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0xF0, 0, 0xFFFFFFFCU, 8, &address), EOVERFLOW);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0xF0, 0, 0xFFFFFFFFU, 2, &address), EOVERFLOW);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0xF0, 0, 0x80000000U, 0x80000000U, &address), 0);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0xF0, 0, 0x80000000U, 0x80000001U, &address), EOVERFLOW);

	/* A base that puts the algorithm beyond the space. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x05, 0xAA, 0, 4, &address), EOVERFLOW);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x11, 0xAA, 0, 4, &address), EOVERFLOW);

	/* An offset that reaches the end exactly: 0x03400000 + 4 * 0x10 + off. */
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x06, 0xAA, 0xFCBFFFBCU, 4, &address), 0);
	CHECK_EQ_U32(address, 0xFFFFFFFCU);
	CHECK_EQ_INT(cs35l56_alg_resolve(algs, 1, 0x06, 0xAA, 0xFCBFFFBDU, 4, &address), EOVERFLOW);
}

/* The control lookup is not in this part. */
static void
test_control_find(void)
{
	struct image image;
	uint32_t address;

	wmfw_good(&image);
	CHECK_EQ_INT(cs35l56_wmfw_control_find(image.bytes, image.length, 1, "x", &address),
		     ENOSYS);
}

/* The cases of the test, run one after the other. */
static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "wmfw-empty", test_wmfw_empty },
	{ "wmfw-addresses", test_wmfw_addresses },
	{ "wmfw-data", test_wmfw_data },
	{ "wmfw-skips", test_wmfw_skips },
	{ "wmfw-unknown-type", test_wmfw_unknown_type },
	{ "wmfw-header", test_wmfw_header },
	{ "wmfw-short-and-null", test_wmfw_short_and_null },
	{ "wmfw-truncated", test_wmfw_truncated },
	{ "wmfw-alignment", test_wmfw_alignment },
	{ "wmfw-visitor-error", test_wmfw_visitor_error },
	{ "bin-types", test_bin_types },
	{ "bin-offset-fields", test_bin_offset_fields },
	{ "bin-skips", test_bin_skips },
	{ "bin-unknown-log-limit", test_bin_unknown_log_limit },
	{ "bin-padding", test_bin_padding },
	{ "bin-header-length", test_bin_header_length },
	{ "bin-header", test_bin_header },
	{ "bin-short-and-null", test_bin_short_and_null },
	{ "bin-truncated", test_bin_truncated },
	{ "bin-visitor-error", test_bin_visitor_error },
	{ "alg-header", test_alg_header },
	{ "alg-entry", test_alg_entry },
	{ "alg-resolve", test_alg_resolve },
	{ "alg-resolve-missing", test_alg_resolve_missing },
	{ "alg-resolve-overflow", test_alg_resolve_overflow },
	{ "control-find", test_control_find }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-wmfw: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	if (failed == 0)
		printf("t-wmfw: all passed\n");
	return failed;
}
