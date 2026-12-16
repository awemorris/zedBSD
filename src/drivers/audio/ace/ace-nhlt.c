/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The endpoint table parser of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include "ace-nhlt.h"

/*
 * The layout of the endpoint table, in bytes from the start of the table.
 *
 * The table begins with the 36-byte header every ACPI table has, whose
 * signature is at 0 and whose total length is the 32-bit value at 4.  The
 * byte after the header is the number of endpoints, and the endpoints follow
 * one after another, each as long as its own first field says.  An endpoint
 * starts with its length (32 bits), then the link type, the instance, a
 * 16-bit vendor, device and revision, a 32-bit subsystem, the device type,
 * the direction and the virtual bus identifier (one byte each), and ends
 * the fixed part with the 32-bit size of the device specific data that
 * follows.
 *
 * Value(s) referenced: Linux 7.1 include/sound/intel-nhlt.h (struct
 * nhlt_acpi_table, struct nhlt_endpoint, struct nhlt_specific_cfg).
 */
#define NHLT_HEADER_BYTES	36U
#define NHLT_LENGTH_OFFSET	4U
#define NHLT_COUNT_OFFSET	36U
#define NHLT_FIRST_OFFSET	37U
#define NHLT_EP_LENGTH		0U
#define NHLT_EP_LINK_TYPE	4U
#define NHLT_EP_DEVICE_TYPE	16U
#define NHLT_EP_DIRECTION	17U
#define NHLT_EP_VIRTUAL_BUS	18U
#define NHLT_EP_CAPS_SIZE	19U
#define NHLT_EP_FIXED_BYTES	23U

/* The signature an endpoint table carries in its header. */
#define NHLT_SIGNATURE "NHLT"

static uint32_t nhlt_read32(const uint8_t *bytes);

/*
 * Lists the endpoints of an endpoint table.
 *
 * Every endpoint is walked by its own length.  The device specific data and
 * the format list that follow the fixed part of an endpoint are not read;
 * only the data's size is checked to lie inside the endpoint.
 */
int
ace_nhlt_parse(
	const uint8_t *table,
	size_t length,
	struct ace_nhlt_endpoint *eps,
	unsigned max,
	unsigned *count)
{
	const uint8_t *endpoint;
	uint64_t limit;
	uint64_t position;
	uint64_t remaining;
	uint64_t endpoint_length;
	uint64_t caps_size;
	unsigned endpoint_count;
	unsigned index;
	int different;

	/* Refuses missing arguments. */
	if (count == NULL)
		return EINVAL;

	/* An error reports no endpoints. */
	*count = 0;
	if (table == NULL)
		return EINVAL;
	if (eps == NULL && max != 0)
		return EINVAL;

	/* A table too short to hold the header and the endpoint count is truncated. */
	if (length < NHLT_FIRST_OFFSET)
		return EINVAL;

	/* A table of another signature is not an endpoint table. */
	different = kern_memcmp(table, NHLT_SIGNATURE, 4U);
	if (different != 0)
		return EINVAL;

	/* The header's own length bounds the endpoints; it cannot exceed the bytes given. */
	limit = nhlt_read32(table + NHLT_LENGTH_OFFSET);
	if (limit < NHLT_FIRST_OFFSET)
		return EINVAL;
	if (limit > (uint64_t)length)
		return EINVAL;

	/* Every endpoint takes at least its fixed part, so the count cannot exceed what the length holds. */
	endpoint_count = table[NHLT_COUNT_OFFSET];
	if ((uint64_t)endpoint_count * NHLT_EP_FIXED_BYTES > limit - NHLT_FIRST_OFFSET)
		return EINVAL;

	/* Walks the endpoints, each by its own length. */
	position = NHLT_FIRST_OFFSET;
	for (index = 0;
	     index < endpoint_count;
	     index++) {
		/* The fixed part must lie inside the table. */
		remaining = limit - position;
		if (remaining < NHLT_EP_FIXED_BYTES)
			return EINVAL;
		endpoint = table + position;

		/* The endpoint's length must cover its fixed part and stay inside the table. */
		endpoint_length = nhlt_read32(endpoint + NHLT_EP_LENGTH);
		if (endpoint_length < NHLT_EP_FIXED_BYTES)
			return EINVAL;
		if (endpoint_length > remaining)
			return EINVAL;

		/* The device specific data the fixed part announces must lie inside the endpoint. */
		caps_size = nhlt_read32(endpoint + NHLT_EP_CAPS_SIZE);
		if (NHLT_EP_FIXED_BYTES + caps_size > endpoint_length)
			return EINVAL;

		/* Copies the endpoint out while there is room; the rest are only counted. */
		if (index < max) {
			eps[index].reserved = 0;
			eps[index].link_type = endpoint[NHLT_EP_LINK_TYPE];
			eps[index].device_type = endpoint[NHLT_EP_DEVICE_TYPE];
			eps[index].direction = endpoint[NHLT_EP_DIRECTION];
			eps[index].virtual_bus = endpoint[NHLT_EP_VIRTUAL_BUS];
		}

		/* Moves to the endpoint after this one. */
		position += endpoint_length;
	}

	/* Reports every endpoint of the table, stored or not. */
	*count = endpoint_count;

	/* Succeeded: the table is well formed. */
	return 0;
}

/*
 * Tells whether a parsed endpoint list holds a digital-microphone capture
 * endpoint.
 */
unsigned
ace_nhlt_has_dmic(
	const struct ace_nhlt_endpoint *eps,
	unsigned count)
{
	unsigned index;

	/* One entry of the PDM link that captures is enough. */
	for (index = 0;
	     index < count;
	     index++) {
		if (eps[index].link_type == ACE_NHLT_LINK_PDM &&
		    eps[index].direction == ACE_NHLT_DIR_CAPTURE)
			return 1U;
	}

	/* No such endpoint. */
	return 0U;
}

/*
 * Reads a 32-bit little-endian value from the table.
 */
static uint32_t
nhlt_read32(
	const uint8_t *bytes)
{
	uint32_t value;

	/* Assembles the value from its four bytes, lowest first. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;

	/* Reports the assembled value. */
	return value;
}
