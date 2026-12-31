/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the video chain reader of the GPU drivers' Vulkan executors:
 * the driver source the build names (TEST_SOURCE) is included, and its reader
 * is fed libvulkan's wire.
 *
 * It checks that a profile list in a command's chain is read whole, and that
 * one in a profile's own chain, directly or through a record there that
 * carries another, is refused.  Run it for every driver with
 * tests/gpu-video-profile-list-host-test.sh.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include TEST_SOURCE

/* The structure types of the wire (Vulkan 1.3 registry values). */
#define TYPE_PROFILE		1000023000U
#define TYPE_PROFILE_LIST	1000023013U
#define TYPE_DECODE_USAGE	1000024002U
#define TYPE_H264_PROFILE	1000040003U
#define TYPE_H264_CREATE	1000040004U
#define TYPE_H264_ADD		1000040005U
#define TYPE_H265_CREATE	1000187001U
#define TYPE_H265_ADD		1000187002U
#define TYPE_H265_PROFILE	1000187003U

/* What a profile's chain carries after its codec record. */
enum inner {
	INNER_NOTHING,
	INNER_LIST,
	INNER_ADD,
	INNER_LIST_IN_ADD
};

/* The wire bytes of one chain. */
struct wire {
	uint8_t bytes[4096];
	size_t length;
};

static unsigned g_checks;
static unsigned g_failures;

/*
 * The kernel's calls, the host's.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* Counts one check and reports the one that fails. */
static void
check(
	const char *label,
	uint64_t actual,
	uint64_t expected)
{
	g_checks++;
	if (actual != expected) {
		g_failures++;
		printf("FAIL %s: %llu, expected %llu\n", label, (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Appends a 32-bit word to a wire. */
static void
put32(
	struct wire *wire,
	uint32_t value)
{
	unsigned index;

	for (index = 0U; index < 4U; index++)
		wire->bytes[wire->length++] = (uint8_t)(value >> (8U * index));
}

/* Appends a 64-bit word to a wire. */
static void
put64(
	struct wire *wire,
	uint64_t value)
{
	put32(wire, (uint32_t)value);
	put32(wire, (uint32_t)(value >> 32));
}

static void put_profile(struct wire *wire, enum inner inner);

/* Appends a present profile list of two profiles, with nothing chained after it. */
static void
put_list(
	struct wire *wire,
	enum inner inner)
{
	put64(wire, 1U);
	put32(wire, TYPE_PROFILE_LIST);
	put64(wire, 0U);
	put32(wire, 2U);
	put64(wire, 2U);
	put_profile(wire, inner);
	put_profile(wire, INNER_NOTHING);
}

/* Appends a present parameters create record whose add record is empty and carries a list, or nothing. */
static void
put_create(
	struct wire *wire,
	int list)
{
	/* The create record: nothing chained after it, then its capacities. */
	put64(wire, 1U);
	put32(wire, TEST_H265 ? TYPE_H265_CREATE : TYPE_H264_CREATE);
	put64(wire, 0U);
	if (TEST_H265)
		put32(wire, 1U);
	put32(wire, 1U);
	put32(wire, 1U);

	/* The add record, its chain and no set. */
	put64(wire, 1U);
	put32(wire, TEST_H265 ? TYPE_H265_ADD : TYPE_H264_ADD);
	if (list)
		put_list(wire, INNER_NOTHING);
	else
		put64(wire, 0U);
	if (TEST_H265) {
		put32(wire, 0U);
		put64(wire, 0U);
	}
	put32(wire, 0U);
	put64(wire, 0U);
	put32(wire, 0U);
	put64(wire, 0U);
}

/* Appends a profile structure whose codec record is followed by the inner record. */
static void
put_profile(
	struct wire *wire,
	enum inner inner)
{
	/* The profile and its codec record, whose own chain comes first. */
	put32(wire, TYPE_PROFILE);
	put64(wire, 1U);
	put32(wire, TEST_H265 ? TYPE_H265_PROFILE : TYPE_H264_PROFILE);
	if (inner == INNER_LIST)
		put_list(wire, INNER_NOTHING);
	else if (inner == INNER_NOTHING)
		put64(wire, 0U);
	else
		put_create(wire, inner == INNER_LIST_IN_ADD);

	/* The codec record's fields: Main, and for H.264 progressive pictures. */
	put32(wire, TEST_H265 ? 1U : 77U);
	if (!TEST_H265)
		put32(wire, 0U);

	/* The profile's: decode, 8-bit 4:2:0. */
	put32(wire, TEST_H265 ? 2U : 1U);
	put32(wire, 2U);
	put32(wire, 1U);
	put32(wire, 1U);
}

/* Reads a wire's chain and checks whether it is taken whole or refused. */
static void
read_wire(
	const char *label,
	const struct wire *wire,
	int taken,
	uint32_t profiles)
{
	struct i915_wire_reader reader;
	struct TEST_CHAIN *chain;

	/* Reads it as a command's own chain. */
	memset(&reader, 0, sizeof(reader));
	reader.base = wire->bytes;
	reader.size = wire->length;
	chain = calloc(1U, sizeof(*chain));
	if (chain == NULL)
		exit(1);
	TEST_SETUP(chain);
	TEST_READ_CHAIN(&reader, chain, 0U);

	/* A chain taken is read to its end, with every profile of its list supported. */
	check(label, reader.error == 0, (uint64_t)taken);
	if (taken) {
		check(label, reader.offset, wire->length);
		check(label, chain->profile_count, profiles);
		check(label, chain->profiles_supported != 0, profiles != 0U);
	}
	TEST_CHAIN_FREE(chain);
	free(chain);
}

/* Runs every case and reports. */
int
main(void)
{
	struct wire wire;

	/* A list alone, and one with a usage record before it in the chain. */
	wire.length = 0U;
	put_list(&wire, INNER_NOTHING);
	read_wire("one list", &wire, 1, 2U);
	wire.length = 0U;
	put64(&wire, 1U);
	put32(&wire, TYPE_DECODE_USAGE);
	put_list(&wire, INNER_NOTHING);
	put32(&wire, 0U);
	read_wire("a list after a usage record", &wire, 1, 2U);

	/* A create record with an add record of nothing. */
	wire.length = 0U;
	put_create(&wire, 0);
	read_wire("a create record", &wire, 1, 0U);

	/* A list in a profile's chain: directly, and inside the add record of a create. */
	wire.length = 0U;
	put_list(&wire, INNER_LIST);
	read_wire("a list in a profile", &wire, 0, 0U);
	wire.length = 0U;
	put_list(&wire, INNER_LIST_IN_ADD);
	read_wire("a list in a profile's add record", &wire, 0, 0U);

	/* The verdict. */
	if (g_failures != 0U) {
		printf("%s: FAIL (%u of %u)\n", TEST_NAME, g_failures, g_checks);
		return 1;
	}
	printf("%s: PASS (%u checks)\n", TEST_NAME, g_checks);
	return 0;
}
