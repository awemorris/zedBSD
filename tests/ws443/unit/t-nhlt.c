/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the endpoint table parser.
 *
 * The table is written out byte by byte: a 36-byte header, the endpoint
 * count, a digital-microphone endpoint (28 bytes, with 4 bytes of device
 * specific data and no formats) and a serial-port endpoint (24 bytes), 89
 * bytes in all.  The error cases change single bytes of it, at the offsets
 * noted below.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ace-nhlt.h"

#include "check.h"
#include "fake-kern.h"

/* The offsets of the fields the error cases change. */
#define OFFSET_LENGTH 4U
#define OFFSET_COUNT 36U
#define OFFSET_EP0 37U
#define OFFSET_EP0_CAPS 56U
#define OFFSET_EP1 65U
#define OFFSET_EP1_CAPS 84U

/*
 * The table: header, count 2, the microphone endpoint, the serial-port
 * endpoint.
 */
static const uint8_t table_bytes[89] = {
	/* The header: signature, length 89, revision, checksum, identifiers. */
	'N', 'H', 'L', 'T', 0x59, 0x00, 0x00, 0x00,
	0x00, 0x00, 'Z', 'E', 'D', 'B', 'S', 'D',
	'T', 'E', 'S', 'T', 'T', 'B', 'L', 0x00,
	0x01, 0x00, 0x00, 0x00, 'T', 'E', 'S', 'T',
	0x01, 0x00, 0x00, 0x00,
	/* The endpoint count. */
	0x02,
	/* Endpoint 0: length 28, link type 2, instance 0, vendor 0x8086, device 0, revision 0, subsystem 0, device type 1, direction 1, bus 0, 4 bytes of data, no formats. */
	0x1C, 0x00, 0x00, 0x00, 0x02, 0x00, 0x86, 0x80,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0xAA,
	0xBB, 0xCC, 0xDD, 0x00,
	/* Endpoint 1: length 24, link type 3, instance 0, vendor 0x8086, device 0, revision 0, subsystem 0, device type 4, direction 0, bus 1, no data, no formats. */
	0x18, 0x00, 0x00, 0x00, 0x03, 0x00, 0x86, 0x80,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00
};

static uint8_t work[200];

/*
 * Copies the table into the work buffer, with filler bytes after it.
 */
static void
start(void)
{
	memset(work, 0xEE, sizeof(work));
	memcpy(work, table_bytes, sizeof(table_bytes));
}

static void
test_table(void)
{
	struct ace_nhlt_endpoint eps[4];
	unsigned count;

	/* Both endpoints are listed, with the fields of each. */
	start();
	memset(eps, 0xFF, sizeof(eps));
	count = 99;
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, eps, 4, &count), 0);
	CHECK_EQ_U32(count, 2);
	CHECK_EQ_U32(eps[0].link_type, 2);
	CHECK_EQ_U32(eps[0].device_type, 1);
	CHECK_EQ_U32(eps[0].direction, 1);
	CHECK_EQ_U32(eps[0].virtual_bus, 0);
	CHECK_EQ_U32(eps[1].link_type, 3);
	CHECK_EQ_U32(eps[1].device_type, 4);
	CHECK_EQ_U32(eps[1].direction, 0);
	CHECK_EQ_U32(eps[1].virtual_bus, 1);

	/* Entries beyond the room are counted and not stored. */
	memset(eps, 0xFF, sizeof(eps));
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, eps, 1, &count), 0);
	CHECK_EQ_U32(count, 2);
	CHECK_EQ_U32(eps[0].link_type, 2);
	CHECK_EQ_U32(eps[1].link_type, 0xFFFFFFFFU);

	/* No room at all still counts. */
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, NULL, 0, &count), 0);
	CHECK_EQ_U32(count, 2);

	/* Bytes after the table, which the header's length leaves out, are not read. */
	CHECK_EQ_INT(ace_nhlt_parse(work, 120, eps, 4, &count), 0);
	CHECK_EQ_U32(count, 2);

	/* A table with no endpoint. */
	work[OFFSET_COUNT] = 0;
	work[OFFSET_LENGTH] = 37;
	CHECK_EQ_INT(ace_nhlt_parse(work, 37, eps, 4, &count), 0);
	CHECK_EQ_U32(count, 0);
}

/*
 * Parses the work buffer and checks that the answer is EINVAL with a count
 * of zero.
 */
static void
expect_invalid(
	size_t length)
{
	struct ace_nhlt_endpoint eps[4];
	unsigned count;

	count = 99;
	CHECK_EQ_INT(ace_nhlt_parse(work, length, eps, 4, &count), EINVAL);
	CHECK_EQ_U32(count, 0);
}

static void
test_errors(void)
{
	struct ace_nhlt_endpoint eps[4];
	unsigned count;

	/* A table too short for the header and the count. */
	start();
	expect_invalid(0);
	expect_invalid(10);
	expect_invalid(36);

	/* A table shorter than its header says, a header length too small, and a wrong signature. */
	expect_invalid(88);
	start();
	work[OFFSET_LENGTH] = 36;
	expect_invalid(89);
	start();
	work[0] = 'X';
	expect_invalid(89);

	/* A count the length cannot hold: three endpoints take 69 bytes, 52 remain. */
	start();
	work[OFFSET_COUNT] = 3;
	expect_invalid(89);
	start();
	work[OFFSET_COUNT] = 0xFF;
	expect_invalid(89);

	/* A count of two with the second endpoint cut off by the table's end. */
	start();
	work[OFFSET_LENGTH] = 80;
	expect_invalid(89);

	/* An endpoint of length 0, shorter than its fixed part, and running past the end. */
	start();
	work[OFFSET_EP0] = 0;
	expect_invalid(89);
	start();
	work[OFFSET_EP0] = 22;
	expect_invalid(89);
	start();
	work[OFFSET_EP1] = 25;
	expect_invalid(89);
	start();
	work[OFFSET_EP1 + 3] = 0xFF;
	expect_invalid(89);

	/* An endpoint of length 0xFFFFFFFF, which wraps in 32-bit arithmetic when anything is added. */
	start();
	work[OFFSET_EP0 + 0] = 0xFF;
	work[OFFSET_EP0 + 1] = 0xFF;
	work[OFFSET_EP0 + 2] = 0xFF;
	work[OFFSET_EP0 + 3] = 0xFF;
	expect_invalid(89);

	/* Device specific data larger than its endpoint: 5 bytes fit in 28, 6 do not, and a size that wraps in 32 bits. */
	start();
	work[OFFSET_EP0_CAPS] = 5;
	count = 99;
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, eps, 4, &count), 0);
	CHECK_EQ_U32(count, 2);
	work[OFFSET_EP0_CAPS] = 6;
	expect_invalid(89);
	start();
	work[OFFSET_EP1_CAPS] = 0xF0;
	work[OFFSET_EP1_CAPS + 1] = 0xFF;
	work[OFFSET_EP1_CAPS + 2] = 0xFF;
	work[OFFSET_EP1_CAPS + 3] = 0xFF;
	expect_invalid(89);

	/* A table of one endpoint that is exactly its fixed part (23 bytes) is accepted. */
	start();
	work[OFFSET_COUNT] = 1;
	work[OFFSET_LENGTH] = 60;
	work[OFFSET_EP0] = 23;
	work[OFFSET_EP0_CAPS] = 0;
	count = 99;
	CHECK_EQ_INT(ace_nhlt_parse(work, 60, eps, 4, &count), 0);
	CHECK_EQ_U32(count, 1);
	CHECK_EQ_U32(eps[0].link_type, 2);

	/* Missing arguments. */
	start();
	CHECK_EQ_INT(ace_nhlt_parse(NULL, 89, eps, 4, &count), EINVAL);
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, NULL, 4, &count), EINVAL);
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, eps, 4, NULL), EINVAL);
}

/* The digital-microphone test picks the PDM link's capture endpoint and nothing else. */
static void
test_has_dmic(void)
{
	struct ace_nhlt_endpoint eps[3];
	unsigned count;

	/* The table's microphone is a PDM capture endpoint; its serial port is not. */
	start();
	CHECK_EQ_INT(ace_nhlt_parse(work, 89, eps, 3, &count), 0);
	CHECK_EQ_U32(ace_nhlt_has_dmic(eps, count), 1);
	CHECK_EQ_U32(ace_nhlt_has_dmic(eps + 1, 1), 0);

	/* The same endpoint playing, or on another link, is no microphone. */
	eps[0].direction = 0;
	CHECK_EQ_U32(ace_nhlt_has_dmic(eps, count), 0);
	eps[0].direction = 1;
	eps[0].link_type = 3;
	CHECK_EQ_U32(ace_nhlt_has_dmic(eps, count), 0);

	/* The microphone found after other endpoints counts. */
	eps[2] = eps[1];
	eps[1] = eps[0];
	eps[1].link_type = 2;
	CHECK_EQ_U32(ace_nhlt_has_dmic(eps, 3), 1);
	CHECK_EQ_U32(ace_nhlt_has_dmic(eps, 1), 0);

	/* No endpoints. */
	CHECK_EQ_U32(ace_nhlt_has_dmic(NULL, 0), 0);
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "table", test_table },
	{ "errors", test_errors },
	{ "has_dmic", test_has_dmic }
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
			fprintf(stderr, "t-nhlt: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}
