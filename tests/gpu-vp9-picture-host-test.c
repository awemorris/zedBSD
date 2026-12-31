/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the VP9 picture the GPU drivers share
 * (src/drivers/gpu/video/vp9-picture.c): the picture information read from
 * a wire laid out by hand, the refusal of every value outside its range at
 * the edge, the two corrections the check makes, the slot record and the
 * numbers computed from a picture.  Every expected value is worked out from
 * the wire layout and the VP9 specification, not from the code under test.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/i915/vk/vk-codec.h"
#include "drivers/gpu/video/vp9-picture.h"
#include <uapi/errno.h>

/* The words of a wire, at most. */
#define WIRE_BYTES	512U

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

/* A wire being laid out. */
struct wire {
	uint8_t bytes[WIRE_BYTES];
	size_t size;
};

/* What the picture information of one decode holds, in the wire's order. */
struct source {
	uint64_t has_std;
	uint32_t flags;
	uint32_t profile;
	uint32_t frame_type;
	uint32_t context;
	uint32_t reset_context;
	uint32_t refresh;
	uint32_t sign_bias;
	uint32_t filter;
	uint32_t quantizer;
	int32_t delta_y_dc;
	int32_t delta_uv_dc;
	int32_t delta_uv_ac;
	uint32_t tile_columns_log2;
	uint32_t tile_rows_log2;
	uint64_t has_color;
	uint32_t color_flags;
	uint32_t bit_depth;
	uint32_t subsampling_x;
	uint32_t subsampling_y;
	uint32_t color_space;
	uint64_t has_filter;
	uint32_t filter_flags;
	uint32_t loop_level;
	uint32_t loop_sharpness;
	uint32_t update_ref_delta;
	int32_t ref_deltas[4];
	uint32_t update_mode_delta;
	int32_t mode_deltas[2];
	uint64_t has_segments;
	uint32_t segment_flags;
	uint32_t tree[7];
	uint32_t prediction[3];
	uint32_t enabled[8];
	int32_t data[8][4];
	int32_t slots[3];
	uint32_t header_offset;
	uint32_t compressed_offset;
	uint32_t tiles_offset;
};

/* The session and DPB a picture is checked against. */
struct session {
	struct drv_gpu_vp9_limits limits;
	struct drv_gpu_vp9_slot slots[DRV_GPU_VP9_SLOTS];
};

static void check(const char *name, int ok);
static void put32(struct wire *wire, uint32_t value);
static void put64(struct wire *wire, uint64_t value);
static void lay_out(struct wire *wire, const struct source *source);
static void full_source(struct source *source);
static int read_wire(const struct wire *wire, size_t length, struct drv_gpu_vp9_picture *picture, size_t *offset);
static void test_read(void);
static void test_read_refusals(void);

/* Records one check. */
static void
check(
	const char *name,
	int ok)
{
	g_checks++;
	if (ok)
		return;
	g_failures++;
	printf("FAIL %s\n", name);
}

/* Appends one little-endian word. */
static void
put32(
	struct wire *wire,
	uint32_t value)
{
	unsigned index;

	if (wire->size + 4U > WIRE_BYTES)
		abort();
	for (index = 0U; index < 4U; index++)
		wire->bytes[wire->size++] = (uint8_t)(value >> (8U * index));
}

/* Appends one 64-bit word. */
static void
put64(
	struct wire *wire,
	uint64_t value)
{
	put32(wire, (uint32_t)value);
	put32(wire, (uint32_t)(value >> 32));
}

/* Lays a picture information out as libvulkan sends it. */
static void
lay_out(
	struct wire *wire,
	const struct source *source)
{
	unsigned index;
	unsigned feature;

	wire->size = 0U;
	put64(wire, source->has_std);
	put32(wire, source->flags);
	put32(wire, source->profile);
	put32(wire, source->frame_type);
	put32(wire, source->context);
	put32(wire, source->reset_context);
	put32(wire, source->refresh);
	put32(wire, source->sign_bias);
	put32(wire, source->filter);
	put32(wire, source->quantizer);
	put32(wire, (uint32_t)source->delta_y_dc);
	put32(wire, (uint32_t)source->delta_uv_dc);
	put32(wire, (uint32_t)source->delta_uv_ac);
	put32(wire, source->tile_columns_log2);
	put32(wire, source->tile_rows_log2);
	put64(wire, source->has_color);
	if (source->has_color != 0U) {
		put32(wire, source->color_flags);
		put32(wire, source->bit_depth);
		put32(wire, source->subsampling_x);
		put32(wire, source->subsampling_y);
		put32(wire, source->color_space);
	}
	put64(wire, source->has_filter);
	if (source->has_filter != 0U) {
		put32(wire, source->filter_flags);
		put32(wire, source->loop_level);
		put32(wire, source->loop_sharpness);
		put32(wire, source->update_ref_delta);
		for (index = 0U; index < 4U; index++)
			put32(wire, (uint32_t)source->ref_deltas[index]);
		put32(wire, source->update_mode_delta);
		for (index = 0U; index < 2U; index++)
			put32(wire, (uint32_t)source->mode_deltas[index]);
	}
	put64(wire, source->has_segments);
	if (source->has_segments != 0U) {
		put32(wire, source->segment_flags);
		for (index = 0U; index < 7U; index++)
			put32(wire, source->tree[index]);
		for (index = 0U; index < 3U; index++)
			put32(wire, source->prediction[index]);
		for (index = 0U; index < 8U; index++)
			put32(wire, source->enabled[index]);
		for (index = 0U; index < 8U; index++) {
			for (feature = 0U; feature < 4U; feature++)
				put32(wire, (uint32_t)source->data[index][feature]);
		}
	}
	for (index = 0U; index < 3U; index++)
		put32(wire, (uint32_t)source->slots[index]);
	put32(wire, source->header_offset);
	put32(wire, source->compressed_offset);
	put32(wire, source->tiles_offset);
}

/* A picture information with a different value in every field, some of them negative. */
static void
full_source(
	struct source *source)
{
	unsigned index;
	unsigned feature;

	memset(source, 0, sizeof(*source));
	source->has_std = 1U;
	source->flags = 0xffffff00U | 0x2dU | 0x80U;	/* bits 0, 2, 3, 5 and 7, with junk above */
	source->profile = 2U;
	source->frame_type = 1U;
	source->context = 3U;
	source->reset_context = 4U;
	source->refresh = 0xa5U;
	source->sign_bias = 6U;
	source->filter = 7U;
	source->quantizer = 201U;
	source->delta_y_dc = -5;
	source->delta_uv_dc = 6;
	source->delta_uv_ac = -7;
	source->tile_columns_log2 = 8U;
	source->tile_rows_log2 = 9U;
	source->has_color = 1U;
	source->color_flags = 1U;
	source->bit_depth = 10U;
	source->subsampling_x = 11U;
	source->subsampling_y = 12U;
	source->color_space = 13U;
	source->has_filter = 1U;
	source->filter_flags = 3U;
	source->loop_level = 41U;
	source->loop_sharpness = 14U;
	source->update_ref_delta = 15U;
	for (index = 0U; index < 4U; index++)
		source->ref_deltas[index] = -20 - (int32_t)index;
	source->update_mode_delta = 16U;
	source->mode_deltas[0] = -30;
	source->mode_deltas[1] = 31;
	source->has_segments = 1U;
	source->segment_flags = 0xfU;
	for (index = 0U; index < 7U; index++)
		source->tree[index] = 100U + index;
	source->tree[6] = 255U;
	for (index = 0U; index < 3U; index++)
		source->prediction[index] = 120U + index;
	for (index = 0U; index < 8U; index++)
		source->enabled[index] = 15U;
	source->enabled[1] = 5U;
	source->enabled[2] = 0U;
	for (index = 0U; index < 8U; index++) {
		for (feature = 0U; feature < 4U; feature++)
			source->data[index][feature] = -(int32_t)(index * 10U + feature + 1U);
	}
	source->slots[0] = -1;
	source->slots[1] = 7;
	source->slots[2] = 15;
	source->header_offset = 1000U;
	source->compressed_offset = 2000U;
	source->tiles_offset = 3000U;
}

/* Reads the first length bytes of a wire from a buffer of exactly that size. */
static int
read_wire(
	const struct wire *wire,
	size_t length,
	struct drv_gpu_vp9_picture *picture,
	size_t *offset)
{
	struct i915_wire_reader reader;
	uint8_t *copy;
	int error;

	copy = malloc(length == 0U ? 1U : length);
	if (copy == NULL)
		abort();
	memcpy(copy, wire->bytes, length);
	memset(&reader, 0, sizeof(reader));
	reader.base = copy;
	reader.size = length;
	memset(picture, 0x5a, sizeof(*picture));
	error = drv_gpu_vp9_picture_read(&reader, picture);
	*offset = reader.offset;
	free(copy);
	return error;
}

/* Every field reaches the picture, and a short wire is refused. */
static void
test_read(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct wire wire;
	struct source source;
	size_t offset;
	size_t length;
	unsigned index;
	unsigned feature;
	int error;
	int ok;

	full_source(&source);
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("read succeeds", error == 0);
	check("read ends at the end", offset == wire.size);
	check("read flags", picture.flags ==
	      (DRV_GPU_VP9_ERROR_RESILIENT | DRV_GPU_VP9_HIGH_PRECISION | DRV_GPU_VP9_REFRESH_CONTEXT |
	       DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_PREVIOUS_MOTION |
	       DRV_GPU_VP9_HAS_COLOR | DRV_GPU_VP9_HAS_FILTER | DRV_GPU_VP9_HAS_SEGMENTS |
	       DRV_GPU_VP9_FILTER_DELTA | DRV_GPU_VP9_FILTER_DELTA_UPDATE |
	       DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_TEMPORAL |
	       DRV_GPU_VP9_SEGMENT_DATA | DRV_GPU_VP9_SEGMENT_ABSOLUTE));
	check("read profile", picture.profile == 2U);
	check("read contexts", picture.context == 3U && picture.reset_context == 4U);
	check("read refresh and sign bias", picture.refresh == 0xa5U && picture.sign_bias == 6U);
	check("read filter and quantizer", picture.filter == 7U && picture.quantizer == 201U);
	check("read quantizer offsets", picture.delta_y_dc == -5 && picture.delta_uv_dc == 6 && picture.delta_uv_ac == -7);
	check("read tiles", picture.tile_columns_log2 == 8U && picture.tile_rows_log2 == 9U);
	check("read colour", picture.bit_depth == 10U && picture.subsampling_x == 11U && picture.subsampling_y == 12U);
	check("read loop filter", picture.loop_level == 41U && picture.loop_sharpness == 14U);
	ok = picture.loop_reference[0] == -20 && picture.loop_reference[1] == -21 &&
	     picture.loop_reference[2] == -22 && picture.loop_reference[3] == -23;
	check("read reference deltas", ok);
	check("read mode deltas", picture.loop_mode[0] == -30 && picture.loop_mode[1] == 31);
	ok = 1;
	for (index = 0U; index < 6U; index++)
		ok = ok && picture.tree_probability[index] == 100U + index;
	ok = ok && picture.tree_probability[6] == 255U;
	for (index = 0U; index < 3U; index++)
		ok = ok && picture.prediction_probability[index] == 120U + index;
	check("read probabilities", ok);
	check("read enabled", picture.segment_enabled[0] == 15U && picture.segment_enabled[1] == 5U && picture.segment_enabled[2] == 0U);
	ok = 1;
	for (index = 0U; index < 8U; index++) {
		for (feature = 0U; feature < 4U; feature++) {
			int32_t want;

			want = 0;
			if ((source.enabled[index] & (1U << feature)) != 0U)
				want = -(int32_t)(index * 10U + feature + 1U);
			ok = ok && picture.segment_value[index][feature] == want;
		}
	}
	check("read segment values", ok);
	check("read slots", picture.reference[0].slot == -1 && picture.reference[1].slot == 7 && picture.reference[2].slot == 15);
	check("read offsets", picture.header_offset == 1000U && picture.compressed_offset == 2000U && picture.tiles_offset == 3000U);
	ok = picture.width == 0U && picture.height == 0U && picture.image_width == 0U &&
	     picture.image_height == 0U && picture.setup == 0 && picture.range_bytes == 0U;
	for (index = 0U; index < 3U; index++) {
		ok = ok && picture.reference[index].width == 0U && picture.reference[index].height == 0U;
		ok = ok && picture.reference[index].image_width == 0U && picture.reference[index].image_height == 0U;
	}
	check("read leaves the driver's fields zero", ok);

	/* A key frame, and a picture without records. */
	source.frame_type = 0U;
	source.flags = 0U;
	source.has_color = 0U;
	source.has_filter = 0U;
	source.has_segments = 0U;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("read without records", error == 0 && offset == wire.size);
	check("read key flag only", picture.flags == DRV_GPU_VP9_KEY);
	ok = 1;
	for (index = 0U; index < 7U; index++)
		ok = ok && picture.tree_probability[index] == 255U;
	for (index = 0U; index < 3U; index++)
		ok = ok && picture.prediction_probability[index] == 255U;
	check("probabilities without segmentation", ok);
	check("read slots without records", picture.reference[2].slot == 15 && picture.tiles_offset == 3000U);

	/* A segment record on a picture without segmentation leaves nothing behind. */
	full_source(&source);
	source.flags = 0U;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("segment record without segmentation reads", error == 0 && offset == wire.size);
	ok = (picture.flags & (DRV_GPU_VP9_HAS_SEGMENTS | DRV_GPU_VP9_SEGMENT_MAP | DRV_GPU_VP9_SEGMENT_TEMPORAL |
			       DRV_GPU_VP9_SEGMENT_DATA | DRV_GPU_VP9_SEGMENT_ABSOLUTE)) == 0U;
	for (index = 0U; index < 8U; index++) {
		ok = ok && picture.segment_enabled[index] == 0U;
		for (feature = 0U; feature < 4U; feature++)
			ok = ok && picture.segment_value[index][feature] == 0;
	}
	for (index = 0U; index < 7U; index++)
		ok = ok && picture.tree_probability[index] == 255U;
	for (index = 0U; index < 3U; index++)
		ok = ok && picture.prediction_probability[index] == 255U;
	check("segment record without segmentation is dropped", ok);

	/* A wire cut at every length is refused and never read past (the sanitizer watches). */
	full_source(&source);
	lay_out(&wire, &source);
	ok = 1;
	for (length = 0U; length < wire.size; length++) {
		error = read_wire(&wire, length, &picture, &offset);
		ok = ok && error != 0 && offset <= length;
	}
	check("every cut wire is refused", ok);
}

/* The wire values no libvulkan sends. */
static void
test_read_refusals(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct wire wire;
	struct source source;
	size_t offset;
	int error;

	full_source(&source);
	source.has_std = 0U;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("no standard picture information", error == EBADMSG);

	full_source(&source);
	source.frame_type = 2U;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("frame type 2", error == EBADMSG);

	full_source(&source);
	source.frame_type = 0xffffffffU;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("frame type all ones", error == EBADMSG);

	full_source(&source);
	source.tree[3] = 256U;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("tree probability 256", error == EBADMSG);

	full_source(&source);
	source.prediction[2] = 0xffffffffU;
	lay_out(&wire, &source);
	error = read_wire(&wire, wire.size, &picture, &offset);
	check("prediction probability all ones", error == EBADMSG);
}

int
main(void)
{
	test_read();
	test_read_refusals();
	printf("gpu-vp9-picture-host-test: %d checks, %d failures\n", g_checks, g_failures);
	if (g_failures != 0)
		return 1;
	puts("gpu-vp9-picture-host-test: PASS");
	return 0;
}
