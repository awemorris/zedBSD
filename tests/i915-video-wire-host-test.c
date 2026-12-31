/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the video wire of the i915 Vulkan executor: vk-video.c is
 * included, and its chain reader is fed records as libvulkan writes them and
 * records whose counts do not match their bytes.
 *
 * It checks that an encode picture with its reference lists is read whole,
 * that a list longer than the command is refused, and that H.265 parameter
 * sets stay apart from H.264's in the record and in a parameters object.
 * Run it with tests/i915-video-wire-host-test.sh.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/drivers/gpu/i915/vk/vk-video.c"

/* The structure types of the records. */
#define TYPE_ENCODE_PICTURE	1000038003U
#define TYPE_H265_ADD		1000187002U

/* The words of an H.265 sequence set of nothing but its ids, and more sets than H.264 has ids. */
#define H265_SPS_WORDS		46U
#define H265_MANY_SETS		40U

/* The bytes of an entry of each list of an encode picture: two of modifications, one of markings. */
#define MODIFICATION_BYTES	12U
#define MARKING_BYTES		20U

/* The wire bytes of one chain. */
struct wire {
	uint8_t bytes[65536];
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

/* Appends zero bytes to a wire. */
static void
put_zeros(
	struct wire *wire,
	size_t count)
{
	memset(wire->bytes + wire->length, 0, count);
	wire->length += count;
}

/*
 * Appends an encode picture record without slices, whose three lists have the
 * entries present names and say they have the ones counts names.
 */
static void
put_encode_picture(
	struct wire *wire,
	const uint64_t counts[3],
	const uint32_t present[3])
{
	unsigned index;

	/* The record, nothing chained after it, and no slice. */
	put64(wire, 1U);
	put32(wire, TYPE_ENCODE_PICTURE);
	put64(wire, 0U);
	put32(wire, 0U);
	put64(wire, 0U);

	/* The picture: its flags, set ids, IDR id, type, number, order count and temporal id. */
	put64(wire, 1U);
	for (index = 0U; index < 8U; index++)
		put32(wire, index + 1U);

	/* The reference lists: their flags and sizes, the two initial lists, then the three arrays. */
	put64(wire, 1U);
	for (index = 0U; index < 3U; index++)
		put32(wire, 0U);
	put_zeros(wire, 64U);
	for (index = 0U; index < 3U; index++) {
		put32(wire, (uint32_t)counts[index]);
		put64(wire, counts[index]);
		put_zeros(wire, (size_t)present[index] * (index < 2U ? MODIFICATION_BYTES : MARKING_BYTES));
	}

	/* No prefix NAL unit. */
	put32(wire, 0U);
}

/* Reads a wire's chain into a new record, which the caller frees, and reports whether it was refused. */
static struct i915_video_chain *
read_wire(
	const struct wire *wire,
	int *refused,
	size_t *offset)
{
	struct i915_wire_reader reader;
	struct i915_video_chain *chain;

	memset(&reader, 0, sizeof(reader));
	reader.base = wire->bytes;
	reader.size = wire->length;
	chain = calloc(1U, sizeof(*chain));
	if (chain == NULL)
		exit(1);
	i915_video_read_chain(&reader, chain, 0U);
	*refused = reader.error != 0;
	*offset = reader.offset;
	return chain;
}

/* The reference lists of an encode picture: the ones libvulkan writes, and each count that its bytes do not match. */
static void
test_lists(void)
{
	static const uint32_t none[3];
	static const uint32_t some[3] = { 2U, 1U, 3U };
	/* The counts past the command: one entry, all of them, and those whose bytes wrap around the address space. */
	static const uint64_t wrong[] = { 1U, UINT64_MAX, UINT64_MAX / 4U + 1U, UINT64_MAX / 12U + 1U, UINT64_MAX / 20U + 1U, 0x5555555555555554ULL };
	struct wire *wire;
	struct i915_video_chain *chain;
	uint64_t counts[3];
	size_t offset;
	unsigned list;
	unsigned index;
	int refused;

	wire = calloc(1U, sizeof(*wire));
	if (wire == NULL)
		exit(1);

	/* Lists with the entries they count. */
	for (list = 0U; list < 3U; list++)
		counts[list] = some[list];
	put_encode_picture(wire, counts, some);
	chain = read_wire(wire, &refused, &offset);
	check("lists taken", (uint64_t)refused, 0U);
	check("lists read whole", offset, wire->length);
	check("picture read", (uint64_t)chain->has_encode_picture, 1U);
	check("picture number", chain->picture_frame_num, 6U);
	i915_video_chain_free(chain);
	free(chain);

	/* The same command cut inside the two initial lists. */
	wire->length = 72U + 16U;
	chain = read_wire(wire, &refused, &offset);
	check("initial lists cut", (uint64_t)refused, 1U);
	i915_video_chain_free(chain);
	free(chain);

	/* Each list with a count its bytes do not match, the others empty. */
	for (list = 0U; list < 3U; list++) {
		for (index = 0U; index < sizeof(wrong) / sizeof(wrong[0]); index++) {
			memset(counts, 0, sizeof(counts));
			counts[list] = wrong[index];
			wire->length = 0U;
			put_encode_picture(wire, counts, none);

			/* One entry more than none ends in the words after it, so the command ends at the count. */
			if (index == 0U)
				wire->length -= 4U + (2U - list) * 12U;
			chain = read_wire(wire, &refused, &offset);
			check("list longer than the command", (uint64_t)refused, 1U);
			check("cursor inside the command", offset <= wire->length, 1U);
			i915_video_chain_free(chain);
			free(chain);
		}
	}
	free(wire);
}

/* H.265 sequence sets: read, freed, and offered to a parameters object of each codec. */
static void
test_h265_sets(void)
{
	static const uint32_t set_counts[] = { 1U, H265_MANY_SETS };
	struct i915_video_parameters *parameters;
	struct i915_video_h265_sps_node *held;
	struct i915_video_chain *chain;
	struct wire *wire;
	size_t offset;
	unsigned index;
	unsigned kept;
	int refused;
	int error;

	wire = calloc(1U, sizeof(*wire));
	if (wire == NULL)
		exit(1);
	for (index = 0U; index < 2U; index++) {
		/* The add record: no video set, the sequence sets, no picture set. */
		wire->length = 0U;
		put64(wire, 1U);
		put32(wire, TYPE_H265_ADD);
		put64(wire, 0U);
		put32(wire, 0U);
		put64(wire, 0U);
		put32(wire, set_counts[index]);
		put64(wire, set_counts[index]);
		put_zeros(wire, (size_t)set_counts[index] * H265_SPS_WORDS * 4U);
		put32(wire, 0U);
		put64(wire, 0U);

		/* Read whole, then freed with nothing taken. */
		chain = read_wire(wire, &refused, &offset);
		check("sets taken", (uint64_t)refused, 0U);
		check("sets read whole", offset, wire->length);
		i915_video_chain_free(chain);
		free(chain);

		/* An H.264 object takes none of them. */
		parameters = calloc(1U, sizeof(*parameters));
		if (parameters == NULL)
			exit(1);
		parameters->codec = I915_VIDEO_CODEC_H264;
		chain = read_wire(wire, &refused, &offset);
		error = i915_video_parameters_take(parameters, chain, 0);
		check("H.264 update", (uint64_t)error, 0U);
		check("H.264 object holds none", parameters->sps[0] == NULL, 1U);
		i915_video_chain_free(chain);
		free(chain);
		i915_video_parameters_free(parameters);

		/* An H.265 object keeps one of the sets, which all have one key. */
		parameters = calloc(1U, sizeof(*parameters));
		if (parameters == NULL)
			exit(1);
		parameters->codec = I915_VIDEO_CODEC_H265;
		parameters->max_sps = H265_MANY_SETS;
		chain = read_wire(wire, &refused, &offset);
		error = i915_video_h265_take(parameters, chain, 1);
		check("H.265 creation", (uint64_t)error, 0U);
		kept = 0U;
		for (held = parameters->h265_sps; held != NULL; held = held->next)
			kept++;
		check("H.265 object holds one", kept, 1U);
		i915_video_chain_free(chain);
		free(chain);
		i915_video_parameters_free(parameters);
	}
	free(wire);
}

/* Runs every part and reports. */
int
main(void)
{
	test_lists();
	test_h265_sets();

	/* The verdict. */
	if (g_failures != 0U) {
		printf("i915-video-wire: FAIL (%u of %u)\n", g_failures, g_checks);
		return 1;
	}
	printf("i915-video-wire: PASS (%u checks)\n", g_checks);
	return 0;
}
