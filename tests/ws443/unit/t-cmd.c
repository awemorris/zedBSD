/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the SoundWire command words.  Every expected value is worked
 * out by hand from the word layout (synchronisation tag in bit 31, operation
 * in bits 30:28, device number in bits 27:24, address in bits 23:8, data in
 * bits 7:0; acknowledge in bit 0, negative acknowledge in bit 1, data in
 * bits 15:8 of a response) and from the address paging (page 1 holds address
 * bits 30:23, page 2 bits 22:15, the wire carries the low 15 bits with bit 15
 * set).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"

/* A word value that no function writes, to show an output is untouched. */
#define SENTINEL 0x5A5A5A5AU

static void
test_build(void)
{
	uint32_t word;

	/* A read of device 1 at 0x0050: op 2, no data, no sync tag. */
	word = SENTINEL;
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 1, 0x50, 0xFF, 0, &word), 0);
	CHECK_EQ_U32(word, 0x21005000U);

	/* A read ignores the data byte and takes no tag when not asked. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 0, 0, 0, 0, &word), 0);
	CHECK_EQ_U32(word, 0x20000000U);

	/* A write of device 11 at the top address, with the sync tag. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_WRITE, 11, 0xFFFF, 0xA5, 1, &word), 0);
	CHECK_EQ_U32(word, 0xBBFFFFA5U);

	/* A broadcast frame control write, as the bank switch sends it. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_WRITE, 15, 0x60, 0x0B, 1, &word), 0);
	CHECK_EQ_U32(word, 0xBF00600BU);

	/* Every assignable device number is accepted. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_WRITE, 1, 0, 0, 0, &word), 0);
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_WRITE, 11, 0, 0, 0, &word), 0);
	CHECK_EQ_U32(word, 0x3B000000U);
}

static void
test_build_errors(void)
{
	uint32_t word;
	unsigned dev;

	/* Device numbers 12 to 14 and everything above 15 are refused. */
	for (dev = 12; dev <= 14; dev++) {
		word = SENTINEL;
		CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, dev, 0, 0, 0, &word), EINVAL);
		CHECK_EQ_U32(word, SENTINEL);
	}
	word = SENTINEL;
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 16, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 255, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 0xFFFFFFFFU, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_U32(word, SENTINEL);

	/* An address above 16 bits is refused. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 1, 0x10000, 0, 0, &word), EINVAL);
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 1, 0xFFFFFFFFU, 0, 0, &word), EINVAL);
	CHECK_EQ_U32(word, SENTINEL);

	/* Operations other than read and write are reserved. */
	CHECK_EQ_INT(sdw_cmd_build((enum sdw_cmd_op)0, 1, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_INT(sdw_cmd_build((enum sdw_cmd_op)1, 1, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_INT(sdw_cmd_build((enum sdw_cmd_op)4, 1, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_INT(sdw_cmd_build((enum sdw_cmd_op)7, 1, 0, 0, 0, &word), EINVAL);
	CHECK_EQ_U32(word, SENTINEL);

	/* A missing output is refused. */
	CHECK_EQ_INT(sdw_cmd_build(SDW_CMD_OP_READ, 1, 0, 0, 0, NULL), EINVAL);
}

static void
test_result(void)
{
	static const uint32_t good[4] = { 0x0101U, 0x0201U, 0xFF01U, 0x8001U };
	uint32_t mixed[8];
	uint8_t data[8];
	unsigned index;

	/* Four acknowledged reads give their data bytes in order. */
	memset(data, 0, sizeof(data));
	CHECK_EQ_INT(sdw_cmd_result(good, 4, data), 0);
	CHECK_EQ_U32(data[0], 0x01U);
	CHECK_EQ_U32(data[1], 0x02U);
	CHECK_EQ_U32(data[2], 0xFFU);
	CHECK_EQ_U32(data[3], 0x80U);
	CHECK_EQ_U32(data[4], 0x00U);

	/* The caller may not want the data. */
	CHECK_EQ_INT(sdw_cmd_result(good, 4, NULL), 0);

	/* A single word is a batch. */
	CHECK_EQ_INT(sdw_cmd_result(good, 1, data), 0);

	/* A refusal in the last word is an I/O error. */
	for (index = 0; index < 8; index++)
		mixed[index] = 0x0001U;
	mixed[7] = 0x0002U;
	CHECK_EQ_INT(sdw_cmd_result(mixed, 8, data), EIO);

	/* A word with both bits set is a refusal. */
	mixed[7] = 0x0003U;
	CHECK_EQ_INT(sdw_cmd_result(mixed, 8, data), EIO);

	/* A word with neither bit is no answer. */
	mixed[7] = 0x0001U;
	mixed[3] = 0x0000U;
	CHECK_EQ_INT(sdw_cmd_result(mixed, 8, data), ENODATA);

	/* A refusal outranks a missing answer, whichever comes first. */
	mixed[3] = 0x0000U;
	mixed[5] = 0x0002U;
	CHECK_EQ_INT(sdw_cmd_result(mixed, 8, data), EIO);
	mixed[3] = 0x0002U;
	mixed[5] = 0x0000U;
	CHECK_EQ_INT(sdw_cmd_result(mixed, 8, data), EIO);

	/* A bad count or a missing array is refused. */
	CHECK_EQ_INT(sdw_cmd_result(good, 0, data), EINVAL);
	CHECK_EQ_INT(sdw_cmd_result(good, 9, data), EINVAL);
	CHECK_EQ_INT(sdw_cmd_result(NULL, 1, data), EINVAL);
}

static void
test_page_split(void)
{
	uint8_t page1;
	uint8_t page2;
	uint16_t wire;
	int paged;

	/* The last unpaged address goes on the wire as it is. */
	paged = 7;
	CHECK_EQ_INT(sdw_cmd_page_split(0x7FFF, &page1, &page2, &wire, &paged), 0);
	CHECK_EQ_INT(paged, 0);
	CHECK_EQ_U32(wire, 0x7FFFU);

	/* The first paged address: page 2 is 1, the wire is 0x8000. */
	CHECK_EQ_INT(sdw_cmd_page_split(0x8000, &page1, &page2, &wire, &paged), 0);
	CHECK_EQ_INT(paged, 1);
	CHECK_EQ_U32(page1, 0x00U);
	CHECK_EQ_U32(page2, 0x01U);
	CHECK_EQ_U32(wire, 0x8000U);

	/* 0x1741C = 2 * 0x8000 + 0x741C. */
	CHECK_EQ_INT(sdw_cmd_page_split(0x1741C, &page1, &page2, &wire, &paged), 0);
	CHECK_EQ_INT(paged, 1);
	CHECK_EQ_U32(page1, 0x00U);
	CHECK_EQ_U32(page2, 0x02U);
	CHECK_EQ_U32(wire, 0xF41CU);

	/* 0x12345678 = 0x24 * 2^23 + 0x68 * 2^15 + 0x5678. */
	CHECK_EQ_INT(sdw_cmd_page_split(0x12345678U, &page1, &page2, &wire, &paged), 0);
	CHECK_EQ_INT(paged, 1);
	CHECK_EQ_U32(page1, 0x24U);
	CHECK_EQ_U32(page2, 0x68U);
	CHECK_EQ_U32(wire, 0xD678U);

	/* The highest address: page 1 is 0x8F, page 2 is 0xFF. */
	CHECK_EQ_INT(sdw_cmd_page_split(0x47FFFFFFU, &page1, &page2, &wire, &paged), 0);
	CHECK_EQ_INT(paged, 1);
	CHECK_EQ_U32(page1, 0x8FU);
	CHECK_EQ_U32(page2, 0xFFU);
	CHECK_EQ_U32(wire, 0xFFFFU);

	/* The first address beyond the register space is refused. */
	page1 = 0x11;
	CHECK_EQ_INT(sdw_cmd_page_split(0x48000000U, &page1, &page2, &wire, &paged), EINVAL);
	CHECK_EQ_INT(sdw_cmd_page_split(0xFFFFFFFFU, &page1, &page2, &wire, &paged), EINVAL);
	CHECK_EQ_U32(page1, 0x11U);

	/* A missing output is refused. */
	CHECK_EQ_INT(sdw_cmd_page_split(0, NULL, &page2, &wire, &paged), EINVAL);
	CHECK_EQ_INT(sdw_cmd_page_split(0, &page1, NULL, &wire, &paged), EINVAL);
	CHECK_EQ_INT(sdw_cmd_page_split(0, &page1, &page2, NULL, &paged), EINVAL);
	CHECK_EQ_INT(sdw_cmd_page_split(0, &page1, &page2, &wire, NULL), EINVAL);
}

static void
test_identity(void)
{
	static const uint8_t cs42l43[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };
	static const uint8_t other[6] = { 0x2F, 0x12, 0x34, 0x56, 0x78, 0x9A };
	struct sdw_devid devid;
	struct sdw_adr adr;

	/* The identification bytes of the codec: version 3, 01fa:4243. */
	CHECK_EQ_INT(sdw_devid_decode(cs42l43, &devid), 0);
	CHECK_EQ_U32(devid.version, 3);
	CHECK_EQ_U32(devid.unique, 0);
	CHECK_EQ_U32(devid.manufacturer, 0x01FAU);
	CHECK_EQ_U32(devid.part, 0x4243U);
	CHECK_EQ_U32(devid.class_code, 1);

	/* Every field takes its own bytes. */
	CHECK_EQ_INT(sdw_devid_decode(other, &devid), 0);
	CHECK_EQ_U32(devid.version, 2);
	CHECK_EQ_U32(devid.unique, 0xF);
	CHECK_EQ_U32(devid.manufacturer, 0x1234U);
	CHECK_EQ_U32(devid.part, 0x5678U);
	CHECK_EQ_U32(devid.class_code, 0x9AU);

	/* The firmware's address value of the codec. */
	CHECK_EQ_INT(sdw_adr_decode(0x3001FA424301ULL, &adr), 0);
	CHECK_EQ_U32(adr.link, 0);
	CHECK_EQ_U32(adr.version, 3);
	CHECK_EQ_U32(adr.unique, 0);
	CHECK_EQ_U32(adr.manufacturer, 0x01FAU);
	CHECK_EQ_U32(adr.part, 0x4243U);
	CHECK_EQ_U32(adr.class_code, 1);

	/* The link number is bits 51:48 and the bits above it are ignored. */
	CHECK_EQ_INT(sdw_adr_decode(0xFFF52F123456789AULL, &adr), 0);
	CHECK_EQ_U32(adr.link, 5);
	CHECK_EQ_U32(adr.version, 2);
	CHECK_EQ_U32(adr.unique, 0xF);
	CHECK_EQ_U32(adr.manufacturer, 0x1234U);
	CHECK_EQ_U32(adr.part, 0x5678U);
	CHECK_EQ_U32(adr.class_code, 0x9AU);

	/* A missing argument is refused. */
	CHECK_EQ_INT(sdw_devid_decode(NULL, &devid), EINVAL);
	CHECK_EQ_INT(sdw_devid_decode(cs42l43, NULL), EINVAL);
	CHECK_EQ_INT(sdw_adr_decode(0, NULL), EINVAL);
}

typedef void (*test_function_t)(void);

struct test_case {
	const char *name;
	test_function_t run;
};

static const struct test_case cases[] = {
	{ "build", test_build },
	{ "build-errors", test_build_errors },
	{ "result", test_result },
	{ "page-split", test_page_split },
	{ "identity", test_identity }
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
			fprintf(stderr, "t-cmd: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
