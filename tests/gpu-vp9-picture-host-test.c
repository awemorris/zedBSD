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
static void base_session(struct session *session);
static void base_picture(struct drv_gpu_vp9_picture *picture);
static void key_picture(struct drv_gpu_vp9_picture *picture);
static void accepted(const char *name, const struct drv_gpu_vp9_picture *picture, const struct session *session);
static void refused(const char *name, const struct drv_gpu_vp9_picture *picture, const struct session *session, const char *words);
static void test_check_format(void);
static void tile_range(struct session *session, uint32_t width, uint32_t least, uint32_t most);
static void test_check_tiles(void);
static void test_check_values(void);
static void segment_picture(struct drv_gpu_vp9_picture *picture, unsigned segment, uint32_t enabled, unsigned feature, int32_t value);
static void test_check_segments(void);
static void test_check_frame(void);
static void test_check_references(void);
static void sized_reference(struct drv_gpu_vp9_picture *picture, struct session *session, unsigned index, uint32_t width, uint32_t height);
static void only_size(const char *name, uint32_t width, uint32_t height, int usable);
static void test_check_scaling(void);
static void test_check_offsets(void);
static void test_check_intra_values(void);
static void test_slots_done(void);
static void test_computations(void);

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

/* A session of 4096x4096 with nine slots, of which 1 to 3 hold 640x360 pictures. */
static void
base_session(
	struct session *session)
{
	unsigned index;

	memset(session, 0, sizeof(*session));
	session->limits.min_width = 8U;
	session->limits.min_height = 8U;
	session->limits.session_width = 4096U;
	session->limits.session_height = 4096U;
	session->limits.slots = 9U;
	for (index = 1U; index <= 3U; index++) {
		session->slots[index].valid = 1U;
		session->slots[index].width = 640U;
		session->slots[index].height = 360U;
	}
}

/* An inter picture of 640x360 that the session above accepts. */
static void
base_picture(
	struct drv_gpu_vp9_picture *picture)
{
	unsigned index;

	memset(picture, 0, sizeof(*picture));
	picture->width = 640U;
	picture->height = 360U;
	picture->image_width = 4096U;
	picture->image_height = 4096U;
	picture->setup = 0;
	picture->range_bytes = 1000U;
	picture->flags = DRV_GPU_VP9_HAS_COLOR | DRV_GPU_VP9_HAS_FILTER;
	picture->bit_depth = 8U;
	picture->subsampling_x = 1U;
	picture->subsampling_y = 1U;
	picture->quantizer = 100U;
	picture->loop_level = 10U;
	for (index = 0U; index < 3U; index++) {
		picture->reference[index].slot = (int32_t)index + 1;
		picture->reference[index].width = 640U;
		picture->reference[index].height = 360U;
		picture->reference[index].image_width = 4096U;
		picture->reference[index].image_height = 4096U;
	}
	picture->header_offset = 10U;
	picture->compressed_offset = 30U;
	picture->tiles_offset = 100U;
}

/* A key frame of the base picture, which names no reference. */
static void
key_picture(
	struct drv_gpu_vp9_picture *picture)
{
	base_picture(picture);
	picture->flags |= DRV_GPU_VP9_KEY;
	picture->refresh = 0xffU;
}

/* The picture is accepted. */
static void
accepted(
	const char *name,
	const struct drv_gpu_vp9_picture *picture,
	const struct session *session)
{
	struct drv_gpu_vp9_picture copy;
	const char *reason;

	copy = *picture;
	reason = drv_gpu_vp9_picture_check(&copy, &session->limits, session->slots);
	if (reason != NULL)
		printf("  %s: refused with %s\n", name, reason);
	check(name, reason == NULL);
}

/* The picture is refused for the rule that names the given words, and left as it was. */
static void
refused(
	const char *name,
	const struct drv_gpu_vp9_picture *picture,
	const struct session *session,
	const char *words)
{
	struct drv_gpu_vp9_picture copy;
	const char *reason;
	int ok;

	copy = *picture;
	reason = drv_gpu_vp9_picture_check(&copy, &session->limits, session->slots);
	ok = reason != NULL && strncmp(reason, "VP9 ", 4U) == 0 && strstr(reason, words) != NULL;
	if (!ok)
		printf("  %s: got %s\n", name, reason == NULL ? "accepted" : reason);
	check(name, ok);
	check(name, memcmp(&copy, picture, sizeof(copy)) == 0);
}

/* Sets one field of a base picture and expects the outcome. */
#define ACCEPT(label, field, value) \
	do { \
		base_picture(&picture); \
		picture.field = (value); \
		accepted(label, &picture, &session); \
	} while (0)
#define REFUSE(label, field, value, words) \
	do { \
		base_picture(&picture); \
		picture.field = (value); \
		refused(label, &picture, &session, words); \
	} while (0)

/* The slot count, the format, the records and the frame's size. */
static void
test_check_format(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	base_picture(&picture);
	accepted("base", &picture, &session);

	/* The slot count comes first, even before a bad format. */
	base_picture(&picture);
	picture.profile = 1U;
	session.limits.slots = 0U;
	refused("no slots", &picture, &session, "slot count");
	session.limits.slots = 17U;
	refused("17 slots", &picture, &session, "slot count");
	session.limits.slots = 0xffffffffU;
	refused("slots all ones", &picture, &session, "slot count");
	session.limits.slots = 16U;
	refused("16 slots reach the profile", &picture, &session, "profile");
	base_session(&session);

	REFUSE("no colour", flags, DRV_GPU_VP9_HAS_FILTER, "colour");
	REFUSE("profile 1", profile, 1U, "profile");
	REFUSE("profile all ones", profile, 0xffffffffU, "profile");
	REFUSE("depth 10", bit_depth, 10U, "bit depth");
	REFUSE("depth 0", bit_depth, 0U, "bit depth");
	REFUSE("subsampling x", subsampling_x, 0U, "chroma");
	REFUSE("subsampling y", subsampling_y, 0U, "chroma");
	REFUSE("subsampling 2", subsampling_y, 2U, "chroma");
	REFUSE("no filter", flags, DRV_GPU_VP9_HAS_COLOR, "loop filter information");
	REFUSE("segmentation without segments", flags, DRV_GPU_VP9_HAS_COLOR | DRV_GPU_VP9_HAS_FILTER | DRV_GPU_VP9_SEGMENTATION, "segment information");
	ACCEPT("segmentation with segments", flags, DRV_GPU_VP9_HAS_COLOR | DRV_GPU_VP9_HAS_FILTER | DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_HAS_SEGMENTS);

	/* The size, against the smallest, the session and the output image. */
	key_picture(&picture);
	picture.width = 8U;
	picture.height = 8U;
	accepted("smallest size", &picture, &session);
	picture.width = 7U;
	refused("width 7", &picture, &session, "smaller");
	picture.width = 0U;
	refused("width 0", &picture, &session, "smaller");
	picture.width = 8U;
	picture.height = 7U;
	refused("height 7", &picture, &session, "smaller");

	key_picture(&picture);
	picture.width = 4096U;
	picture.height = 4096U;
	accepted("session size", &picture, &session);
	picture.width = 4097U;
	picture.image_width = 8192U;
	refused("width over the session", &picture, &session, "session");
	picture.width = 4096U;
	picture.height = 4097U;
	picture.image_height = 8192U;
	refused("height over the session", &picture, &session, "session");
	picture.width = 0xffffffffU;
	refused("width all ones", &picture, &session, "session");

	key_picture(&picture);
	picture.image_width = 640U;
	picture.image_height = 360U;
	accepted("image size", &picture, &session);
	picture.image_width = 639U;
	refused("width over the image", &picture, &session, "output image");
	picture.image_width = 640U;
	picture.image_height = 359U;
	refused("height over the image", &picture, &session, "output image");
}

/* The tile columns allowed at a width, and the rows. */
static void
tile_range(
	struct session *session,
	uint32_t width,
	uint32_t least,
	uint32_t most)
{
	static struct drv_gpu_vp9_picture picture;
	char name[64];

	key_picture(&picture);
	picture.width = width;
	picture.height = 64U;
	picture.image_width = width < 4096U ? 4096U : width;
	picture.tile_columns_log2 = least;
	snprintf(name, sizeof(name), "width %u columns %u", width, least);
	accepted(name, &picture, session);
	picture.tile_columns_log2 = most;
	snprintf(name, sizeof(name), "width %u columns %u", width, most);
	accepted(name, &picture, session);
	picture.tile_columns_log2 = most + 1U;
	snprintf(name, sizeof(name), "width %u columns %u", width, most + 1U);
	refused(name, &picture, session, "tile columns");
	if (least > 0U) {
		picture.tile_columns_log2 = least - 1U;
		snprintf(name, sizeof(name), "width %u columns %u", width, least - 1U);
		refused(name, &picture, session, "tile columns");
	}
}

static void
test_check_tiles(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	tile_range(&session, 8U, 0U, 0U);
	tile_range(&session, 255U, 0U, 0U);
	tile_range(&session, 256U, 0U, 0U);
	tile_range(&session, 511U, 0U, 1U);
	tile_range(&session, 512U, 0U, 1U);
	tile_range(&session, 1000U, 0U, 2U);
	tile_range(&session, 4096U, 0U, 4U);
	session.limits.session_width = 8192U;
	tile_range(&session, 4160U, 1U, 4U);
	base_session(&session);

	REFUSE("columns all ones", tile_columns_log2, 0xffffffffU, "tile columns");
	ACCEPT("rows 2", tile_rows_log2, 2U);
	REFUSE("rows 3", tile_rows_log2, 3U, "tile rows");
	REFUSE("rows all ones", tile_rows_log2, 0xffffffffU, "tile rows");
}

/* The header's numbers at the edges of their ranges. */
static void
test_check_values(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;
	char name[64];
	unsigned index;

	base_session(&session);
	ACCEPT("context 3", context, 3U);
	REFUSE("context 4", context, 4U, "frame context");
	REFUSE("context all ones", context, 0xffffffffU, "frame context");
	ACCEPT("reset context 3", reset_context, 3U);
	REFUSE("reset context 4", reset_context, 4U, "frame context");
	ACCEPT("refresh 0xff", refresh, 0xffU);
	REFUSE("refresh 0x100", refresh, 0x100U, "refresh");
	ACCEPT("sign bias 0xf", sign_bias, 0xfU);
	REFUSE("sign bias 0x10", sign_bias, 0x10U, "sign bias");
	ACCEPT("filter 4", filter, 4U);
	REFUSE("filter 5", filter, 5U, "interpolation");
	ACCEPT("quantizer 0", quantizer, 0U);
	ACCEPT("quantizer 255", quantizer, 255U);
	REFUSE("quantizer 256", quantizer, 256U, "quantizer out");
	REFUSE("quantizer all ones", quantizer, 0xffffffffU, "quantizer out");
	ACCEPT("delta y 15", delta_y_dc, 15);
	ACCEPT("delta y -15", delta_y_dc, -15);
	REFUSE("delta y 16", delta_y_dc, 16, "offset");
	REFUSE("delta y -16", delta_y_dc, -16, "offset");
	REFUSE("delta y least", delta_y_dc, INT32_MIN, "offset");
	ACCEPT("delta uv dc -15", delta_uv_dc, -15);
	REFUSE("delta uv dc 16", delta_uv_dc, 16, "offset");
	REFUSE("delta uv dc -16", delta_uv_dc, -16, "offset");
	ACCEPT("delta uv ac 15", delta_uv_ac, 15);
	REFUSE("delta uv ac 16", delta_uv_ac, 16, "offset");
	REFUSE("delta uv ac -16", delta_uv_ac, -16, "offset");
	ACCEPT("level 0", loop_level, 0U);
	ACCEPT("level 63", loop_level, 63U);
	REFUSE("level 64", loop_level, 64U, "level");
	REFUSE("level all ones", loop_level, 0xffffffffU, "level");
	ACCEPT("sharpness 7", loop_sharpness, 7U);
	REFUSE("sharpness 8", loop_sharpness, 8U, "sharpness");
	for (index = 0U; index < 4U; index++) {
		snprintf(name, sizeof(name), "reference delta %u", index);
		ACCEPT(name, loop_reference[index], 63);
		ACCEPT(name, loop_reference[index], -63);
		REFUSE(name, loop_reference[index], 64, "delta");
		REFUSE(name, loop_reference[index], -64, "delta");
	}
	for (index = 0U; index < 2U; index++) {
		snprintf(name, sizeof(name), "mode delta %u", index);
		ACCEPT(name, loop_mode[index], 63);
		ACCEPT(name, loop_mode[index], -63);
		REFUSE(name, loop_mode[index], 64, "delta");
		REFUSE(name, loop_mode[index], INT32_MIN, "delta");
	}
}

/* A base picture that segments, with one feature on in one segment. */
static void
segment_picture(
	struct drv_gpu_vp9_picture *picture,
	unsigned segment,
	uint32_t enabled,
	unsigned feature,
	int32_t value)
{
	base_picture(picture);
	picture->flags |= DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_HAS_SEGMENTS;
	picture->segment_enabled[segment] = enabled;
	picture->segment_value[segment][feature] = value;
}

/* The segment features and their values. */
static void
test_check_segments(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	segment_picture(&picture, 0U, 0xfU, 0U, 0);
	accepted("all features", &picture, &session);
	segment_picture(&picture, 0U, 0x10U, 0U, 0);
	refused("feature 4", &picture, &session, "feature");
	segment_picture(&picture, 7U, 0x80000000U, 0U, 0);
	refused("feature 31 in the last segment", &picture, &session, "feature");

	segment_picture(&picture, 7U, 1U, 0U, 255);
	accepted("quantizer 255", &picture, &session);
	segment_picture(&picture, 7U, 1U, 0U, -255);
	accepted("quantizer -255", &picture, &session);
	segment_picture(&picture, 7U, 1U, 0U, 256);
	refused("quantizer 256", &picture, &session, "segment quantizer");
	segment_picture(&picture, 7U, 1U, 0U, -256);
	refused("quantizer -256", &picture, &session, "segment quantizer");

	segment_picture(&picture, 3U, 2U, 1U, 63);
	accepted("filter 63", &picture, &session);
	segment_picture(&picture, 3U, 2U, 1U, -63);
	accepted("filter -63", &picture, &session);
	segment_picture(&picture, 3U, 2U, 1U, 64);
	refused("filter 64", &picture, &session, "segment loop filter");
	segment_picture(&picture, 3U, 2U, 1U, -64);
	refused("filter -64", &picture, &session, "segment loop filter");

	segment_picture(&picture, 1U, 4U, 2U, 0);
	accepted("reference 0", &picture, &session);
	segment_picture(&picture, 1U, 4U, 2U, 3);
	accepted("reference 3", &picture, &session);
	segment_picture(&picture, 1U, 4U, 2U, 4);
	refused("reference 4", &picture, &session, "segment reference");
	segment_picture(&picture, 1U, 4U, 2U, -1);
	refused("reference -1", &picture, &session, "segment reference");

	/* Absolute values are not negative. */
	segment_picture(&picture, 2U, 1U, 0U, 0);
	picture.flags |= DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	accepted("absolute quantizer 0", &picture, &session);
	picture.segment_value[2][0] = -1;
	refused("absolute quantizer -1", &picture, &session, "segment quantizer");
	segment_picture(&picture, 2U, 2U, 1U, 0);
	picture.flags |= DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	accepted("absolute filter 0", &picture, &session);
	picture.segment_value[2][1] = -1;
	refused("absolute filter -1", &picture, &session, "segment loop filter");

	/* A feature that is off is not read. */
	segment_picture(&picture, 4U, 8U, 0U, 100000);
	accepted("value of an off feature", &picture, &session);
}

/* The output slot and the frame type. */
static void
test_check_frame(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	ACCEPT("output slot 0", setup, 0);
	ACCEPT("output slot 8", setup, 8);
	REFUSE("output slot 9", setup, 9, "output slot");
	REFUSE("output slot -1", setup, -1, "output slot");
	REFUSE("output slot least", setup, INT32_MIN, "output slot");

	key_picture(&picture);
	accepted("key", &picture, &session);
	picture.refresh = 0xfeU;
	refused("key not refreshing all", &picture, &session, "refreshing");
	picture.refresh = 0xffU;
	picture.flags |= DRV_GPU_VP9_INTRA_ONLY;
	refused("key and intra only", &picture, &session, "both");

	/* An intra picture names no reference, so nothing of them is checked. */
	base_picture(&picture);
	picture.flags |= DRV_GPU_VP9_INTRA_ONLY;
	picture.reference[0].slot = -100;
	picture.reference[1].slot = 100;
	picture.reference[2].width = 0U;
	accepted("intra only ignores the references", &picture, &session);
}

/* The references of an inter picture. */
static void
test_check_references(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;
	unsigned index;
	char name[64];

	base_session(&session);
	for (index = 0U; index < 3U; index++) {
		snprintf(name, sizeof(name), "reference %u", index);
		REFUSE(name, reference[index].slot, -1, "slot out of range");
		REFUSE(name, reference[index].slot, 9, "slot out of range");
		REFUSE(name, reference[index].slot, INT32_MIN, "slot out of range");
		REFUSE(name, reference[index].slot, INT32_MAX, "slot out of range");
		REFUSE(name, reference[index].slot, 4, "holds no picture");
		REFUSE(name, reference[index].width, 0U, "without a size");
		REFUSE(name, reference[index].height, 0U, "without a size");
		REFUSE(name, reference[index].width, 641U, "differs");
		REFUSE(name, reference[index].height, 359U, "differs");
		REFUSE(name, reference[index].image_width, 639U, "larger than its image");
		REFUSE(name, reference[index].image_height, 359U, "larger than its image");
		ACCEPT(name, reference[index].image_width, 640U);
	}
	REFUSE("reference is the output", setup, 2, "output slot");

	/* A slot that records a size over the session. */
	base_picture(&picture);
	session.slots[1].width = 4097U;
	picture.reference[0].width = 4097U;
	picture.reference[0].image_width = 8192U;
	refused("reference over the session width", &picture, &session, "larger than the session");
	base_session(&session);
	base_picture(&picture);
	session.slots[1].height = 4097U;
	picture.reference[0].height = 4097U;
	picture.reference[0].image_height = 8192U;
	refused("reference over the session height", &picture, &session, "larger than the session");
	base_session(&session);
}

/* A reference of one size, in slot 1, against a 640x360 frame. */
static void
sized_reference(
	struct drv_gpu_vp9_picture *picture,
	struct session *session,
	unsigned index,
	uint32_t width,
	uint32_t height)
{
	int32_t slot;

	slot = picture->reference[index].slot;
	session->slots[slot].width = width;
	session->slots[slot].height = height;
	picture->reference[index].width = width;
	picture->reference[index].height = height;
}

/* Whether a single reference of the given size passes, the two others being unusable. */
static void
only_size(
	const char *name,
	uint32_t width,
	uint32_t height,
	int usable)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	base_picture(&picture);
	sized_reference(&picture, &session, 0U, width, height);
	sized_reference(&picture, &session, 1U, 4096U, 4096U);
	sized_reference(&picture, &session, 2U, 4096U, 4096U);
	if (usable)
		accepted(name, &picture, &session);
	else
		refused(name, &picture, &session, "scaled");
}

/* The scaling limits and the replacement of references that cannot be scaled. */
static void
test_check_scaling(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;
	const char *reason;
	int ok;

	only_size("twice the width", 1280U, 360U, 1);
	only_size("over twice the width", 1281U, 360U, 0);
	only_size("twice the height", 640U, 720U, 1);
	only_size("over twice the height", 640U, 721U, 0);
	only_size("a sixteenth of the width", 40U, 360U, 1);
	only_size("under a sixteenth of the width", 39U, 360U, 0);
	only_size("a sixteenth of the height", 640U, 23U, 1);
	only_size("under a sixteenth of the height", 640U, 22U, 0);
	only_size("no usable reference", 4096U, 4096U, 0);

	/* The first cannot be scaled: it takes the place of the second. */
	base_session(&session);
	base_picture(&picture);
	sized_reference(&picture, &session, 0U, 1281U, 360U);
	sized_reference(&picture, &session, 1U, 320U, 180U);
	picture.reference[1].image_width = 333U;
	reason = drv_gpu_vp9_picture_check(&picture, &session.limits, session.slots);
	ok = reason == NULL && memcmp(&picture.reference[0], &picture.reference[1], sizeof(picture.reference[0])) == 0;
	ok = ok && picture.reference[0].slot == 2 && picture.reference[2].slot == 3 && picture.reference[2].width == 640U;
	check("first reference replaced", ok);

	/* Only the last can be scaled: it takes both places. */
	base_session(&session);
	base_picture(&picture);
	sized_reference(&picture, &session, 0U, 4000U, 4000U);
	sized_reference(&picture, &session, 1U, 3000U, 3000U);
	sized_reference(&picture, &session, 2U, 640U, 360U);
	reason = drv_gpu_vp9_picture_check(&picture, &session.limits, session.slots);
	ok = reason == NULL && picture.reference[0].slot == 3 && picture.reference[1].slot == 3 && picture.reference[2].slot == 3;
	ok = ok && picture.reference[0].width == 640U && picture.reference[1].width == 640U;
	check("two references replaced", ok);

	/* A picture refused after the references keeps them as they were. */
	base_session(&session);
	base_picture(&picture);
	sized_reference(&picture, &session, 0U, 1281U, 360U);
	picture.header_offset = 30U;
	refused("replacement waits for acceptance", &picture, &session, "offsets");

	/*
	 * Sides near the top of 32 bits (no driver makes such a session): the
	 * products of the limits must not wrap.  2 * 0x90000000 >= 0xa0000000
	 * and 0x90000000 <= 16 * 0xa0000000, so the reference can be scaled.
	 */
	base_session(&session);
	base_picture(&picture);
	session.limits.session_width = 0xffffffffU;
	picture.width = 0x90000000U;
	picture.image_width = 0xffffffffU;
	picture.tile_columns_log2 = 20U;
	sized_reference(&picture, &session, 0U, 0xa0000000U, 360U);
	sized_reference(&picture, &session, 1U, 0xa0000000U, 360U);
	sized_reference(&picture, &session, 2U, 0xa0000000U, 360U);
	picture.reference[0].image_width = 0xffffffffU;
	picture.reference[1].image_width = 0xffffffffU;
	picture.reference[2].image_width = 0xffffffffU;
	accepted("limits do not wrap", &picture, &session);
}

/* The order and the lengths of the bitstream's parts. */
static void
test_check_offsets(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	ACCEPT("tiles one before the end", tiles_offset, 999U);
	REFUSE("tiles at the end", tiles_offset, 1000U, "outside");
	REFUSE("header at the compressed header", header_offset, 30U, "order");
	REFUSE("header after the compressed header", header_offset, 31U, "order");
	REFUSE("compressed at the tiles", compressed_offset, 100U, "order");
	REFUSE("header all ones", header_offset, 0xffffffffU, "order");
	REFUSE("empty range", range_bytes, 0U, "outside");

	base_picture(&picture);
	picture.header_offset = 0U;
	picture.compressed_offset = 255U;
	picture.tiles_offset = 300U;
	accepted("uncompressed header 255", &picture, &session);
	picture.compressed_offset = 256U;
	refused("uncompressed header 256", &picture, &session, "uncompressed");

	base_picture(&picture);
	picture.range_bytes = 70000U;
	picture.header_offset = 0U;
	picture.compressed_offset = 10U;
	picture.tiles_offset = 65545U;
	accepted("compressed header 65535", &picture, &session);
	picture.tiles_offset = 65546U;
	refused("compressed header 65536", &picture, &session, "compressed header too long");

	base_picture(&picture);
	picture.range_bytes = 0xffffffffU;
	picture.header_offset = 0U;
	picture.compressed_offset = 0xfffffffdU;
	picture.tiles_offset = 0xfffffffeU;
	refused("offsets near the top", &picture, &session, "uncompressed");
}

/* The segment reference values of an intra picture, and what an inter picture keeps. */
static void
test_check_intra_values(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;
	const char *reason;

	base_session(&session);
	segment_picture(&picture, 5U, 4U, 2U, 2);
	picture.segment_value[6][2] = 3;
	reason = drv_gpu_vp9_picture_check(&picture, &session.limits, session.slots);
	check("inter keeps the segment reference", reason == NULL && picture.segment_value[5][2] == 2);

	segment_picture(&picture, 5U, 5U, 2U, 2);
	picture.segment_value[5][0] = 7;
	picture.flags |= DRV_GPU_VP9_INTRA_ONLY;
	reason = drv_gpu_vp9_picture_check(&picture, &session.limits, session.slots);
	check("intra only clears the segment reference", reason == NULL && picture.segment_value[5][2] == 0 && picture.segment_value[5][0] == 7);

	segment_picture(&picture, 0U, 4U, 2U, 3);
	picture.flags |= DRV_GPU_VP9_KEY;
	picture.refresh = 0xffU;
	reason = drv_gpu_vp9_picture_check(&picture, &session.limits, session.slots);
	check("key clears the segment reference", reason == NULL && picture.segment_value[0][2] == 0);
}

/* The slot record. */
static void
test_slots_done(void)
{
	static struct drv_gpu_vp9_picture picture;
	static struct session session;

	base_session(&session);
	base_picture(&picture);
	picture.setup = 5;
	picture.width = 800U;
	picture.height = 600U;
	picture.refresh = 4U;
	drv_gpu_vp9_slots_done(session.slots, &picture);
	check("slot published", session.slots[5].valid == 1U && session.slots[5].width == 800U && session.slots[5].height == 600U);
	check("other slots kept", session.slots[1].valid == 1U && session.slots[1].width == 640U);
	picture.refresh = 0U;
	drv_gpu_vp9_slots_done(session.slots, &picture);
	check("slot without refresh is invalid", session.slots[5].valid == 0U);
}

/* The segment quantizer, the loop filter level and the scale factor. */
static void
test_computations(void)
{
	static struct drv_gpu_vp9_picture picture;

	base_picture(&picture);
	check("quantizer without a feature", drv_gpu_vp9_segment_quantizer(&picture, 3U) == 100U);
	segment_picture(&picture, 3U, 1U, 0U, 20);
	check("quantizer added", drv_gpu_vp9_segment_quantizer(&picture, 3U) == 120U);
	check("quantizer of another segment", drv_gpu_vp9_segment_quantizer(&picture, 2U) == 100U);
	picture.segment_value[3][0] = -150;
	check("quantizer cut at 0", drv_gpu_vp9_segment_quantizer(&picture, 3U) == 0U);
	picture.quantizer = 200U;
	picture.segment_value[3][0] = 100;
	check("quantizer cut at 255", drv_gpu_vp9_segment_quantizer(&picture, 3U) == 255U);
	picture.flags |= DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	picture.segment_value[3][0] = 30;
	check("quantizer absolute", drv_gpu_vp9_segment_quantizer(&picture, 3U) == 30U);
	picture.segment_enabled[3] = 2U;
	check("quantizer with another feature only", drv_gpu_vp9_segment_quantizer(&picture, 3U) == 200U);

	/* A frame level of zero stays zero whatever the segment adds. */
	segment_picture(&picture, 3U, 2U, 1U, 20);
	picture.loop_level = 0U;
	check("level 0", drv_gpu_vp9_loop_level(&picture, 3U, 1U, 0U) == 0U);

	/* Without deltas. */
	picture.loop_level = 20U;
	check("level of another segment", drv_gpu_vp9_loop_level(&picture, 0U, 1U, 0U) == 20U);
	picture.segment_value[3][1] = 10;
	check("level added", drv_gpu_vp9_loop_level(&picture, 3U, 1U, 0U) == 30U);
	picture.segment_value[3][1] = -30;
	check("level cut at 0", drv_gpu_vp9_loop_level(&picture, 3U, 1U, 0U) == 0U);
	picture.loop_level = 60U;
	picture.segment_value[3][1] = 20;
	check("level cut at 63", drv_gpu_vp9_loop_level(&picture, 3U, 1U, 0U) == 63U);
	picture.flags |= DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	picture.segment_value[3][1] = 5;
	check("level absolute", drv_gpu_vp9_loop_level(&picture, 3U, 1U, 0U) == 5U);

	/* With deltas. */
	base_picture(&picture);
	picture.loop_reference[0] = 1;
	picture.loop_reference[1] = 2;
	picture.loop_reference[2] = -3;
	picture.loop_reference[3] = 4;
	picture.loop_mode[0] = 5;
	picture.loop_mode[1] = -6;
	picture.loop_level = 31U;
	picture.flags |= DRV_GPU_VP9_FILTER_DELTA_UPDATE;
	check("an update alone adds nothing", drv_gpu_vp9_loop_level(&picture, 0U, 1U, 0U) == 31U);
	picture.flags |= DRV_GPU_VP9_FILTER_DELTA;
	check("31 intra mode 0", drv_gpu_vp9_loop_level(&picture, 0U, 0U, 0U) == 32U);
	check("31 intra takes no mode delta", drv_gpu_vp9_loop_level(&picture, 0U, 0U, 1U) == 32U);
	check("31 last mode 0", drv_gpu_vp9_loop_level(&picture, 0U, 1U, 0U) == 38U);
	check("31 last mode 1", drv_gpu_vp9_loop_level(&picture, 0U, 1U, 1U) == 27U);
	check("31 golden mode 0", drv_gpu_vp9_loop_level(&picture, 0U, 2U, 0U) == 33U);
	check("31 altref mode 1", drv_gpu_vp9_loop_level(&picture, 0U, 3U, 1U) == 29U);
	picture.loop_level = 32U;
	check("32 intra is scaled by 2", drv_gpu_vp9_loop_level(&picture, 0U, 0U, 0U) == 34U);
	check("32 last mode 0", drv_gpu_vp9_loop_level(&picture, 0U, 1U, 0U) == 46U);
	check("32 last mode 1", drv_gpu_vp9_loop_level(&picture, 0U, 1U, 1U) == 24U);

	/* The segment changes the level, and the shift stays that of the frame's level. */
	picture.flags |= DRV_GPU_VP9_SEGMENTATION | DRV_GPU_VP9_HAS_SEGMENTS;
	picture.segment_enabled[2] = 2U;
	picture.segment_value[2][1] = 10;
	picture.loop_level = 31U;
	check("segment over 31 keeps shift 0", drv_gpu_vp9_loop_level(&picture, 2U, 1U, 0U) == 48U);
	picture.flags |= DRV_GPU_VP9_SEGMENT_ABSOLUTE;
	picture.loop_level = 40U;
	check("segment under 32 keeps shift 1", drv_gpu_vp9_loop_level(&picture, 2U, 1U, 0U) == 24U);

	/* The deltas are cut to the range. */
	base_picture(&picture);
	picture.flags |= DRV_GPU_VP9_FILTER_DELTA;
	picture.loop_level = 63U;
	picture.loop_reference[0] = 63;
	check("delta cut at 63", drv_gpu_vp9_loop_level(&picture, 0U, 0U, 0U) == 63U);
	picture.loop_level = 1U;
	picture.loop_reference[0] = -63;
	check("delta cut at 0", drv_gpu_vp9_loop_level(&picture, 0U, 0U, 0U) == 0U);

	check("scale of the same side", drv_gpu_vp9_scale(640U, 640U) == 16384U);
	check("scale of half", drv_gpu_vp9_scale(320U, 640U) == 8192U);
	check("scale of twice", drv_gpu_vp9_scale(1280U, 640U) == 32768U);
	check("scale of a side 0", drv_gpu_vp9_scale(640U, 0U) == 0U);
}

int
main(void)
{
	test_read();
	test_read_refusals();
	test_check_format();
	test_check_tiles();
	test_check_values();
	test_check_segments();
	test_check_frame();
	test_check_references();
	test_check_scaling();
	test_check_offsets();
	test_check_intra_values();
	test_slots_done();
	test_computations();
	printf("gpu-vp9-picture-host-test: %d checks, %d failures\n", g_checks, g_failures);
	if (g_failures != 0)
		return 1;
	puts("gpu-vp9-picture-host-test: PASS");
	return 0;
}
