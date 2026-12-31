/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the copies of textures and of writeTexture on lavapipe:
 * buffer to texture to texture to buffer of every format a copy takes, in 2d,
 * 2d-array and 3d textures, a level at the edge included; offsets a 1 or 2
 * byte format cannot name in Vulkan; writeTexture of rows laid out in any way
 * and of more than one piece; the zeros of the parts a copy does not write;
 * copies within one texture, between blocks cut at the edge and between 2d
 * and 3d textures; and depth and stencil written one at a time.  The
 * validation layer watches the layouts and barriers.
 */

#include "browser-webgpu-run-test.h"
#include "browser-webgpu-run-page.h"

#include "webgpu/run-internal.h"

#include "webgpu/format.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The formats of one page, whose handles and buffers are bounded. */
#define FORMATS_A_PAGE		12U

/* The bytes of the buffers of one format's round trips. */
#define TRIP_BYTES		65536U

/* The side and levels of the textures of a round trip, and the level at the edge. */
#define TRIP_SIDE		16U
#define TRIP_LEVELS		4U
#define TRIP_EDGE		3U

/* The side of the large write, in rgba8unorm texels: 42 MiB. */
#define LARGE_WIDTH		3072U
#define LARGE_HEIGHT		3584U

/* A place in a texture as a copy names it. */
struct spot {
	struct webgpu_texture *texture;
	uint32_t level, x, y, z;
	enum webgpu_aspect aspect;
};

/* A format whose bytes go through a round trip: its aspect and blocks, and whether it may be 3d. */
struct trip {
	enum webgpu_format format;
	enum webgpu_aspect aspect;
	uint32_t block, bytes;
	int solid;
};

static void run_put_texel(enum webgpu_op op, struct webgpu_encoder *encoder, struct webgpu_client_buffer *buffer, uint64_t offset, uint32_t row_bytes, uint32_t rows, const struct spot *spot, uint32_t width, uint32_t height, uint32_t layers);
static void copy_across(struct webgpu_encoder *encoder, const struct spot *source, const struct spot *target, uint32_t width, uint32_t height, uint32_t layers);
static void write_texture(const struct spot *spot, const uint8_t *bytes, uint64_t size, uint64_t offset, uint32_t row_bytes, uint32_t rows, uint32_t width, uint32_t height, uint32_t layers);
static struct spot spot_of(struct webgpu_texture *texture, uint32_t level, uint32_t x, uint32_t y, uint32_t z);
static void fill(uint8_t *bytes, size_t size, uint32_t seed);
static int trip_list(struct trip *trips, uint32_t most);
static void trip_round(const struct trip *trip, uint32_t seed);
static void test_round_trips(void);
static void test_offsets(enum webgpu_format format, uint32_t texel, const uint64_t *offsets, uint32_t count);
static void test_union_layout(void);
static void test_write(void);
static void test_write_large(void);
static void test_partial(void);
static void test_within(void);
static void test_edge_blocks(void);
static void test_slices(int sliced);
static void test_stencil_only(enum webgpu_format format);

/* Runs the checks of copies and writeTexture. */
void
run_copy_checks(void)
{
	static const uint64_t narrow_offsets[4] = {1U, 2U, 3U, 6U};
	static const uint64_t pair_offsets[2] = {2U, 6U};

	test_round_trips();
	test_offsets(WEBGPU_FORMAT_R8UNORM, 1U, narrow_offsets, 4U);
	test_offsets(WEBGPU_FORMAT_RG8UNORM, 2U, pair_offsets, 2U);
	test_union_layout();
	test_write();
	test_write_large();
	test_partial();
	test_within();
	test_edge_blocks();
	test_slices(1);
	test_slices(0);
	test_stencil_only(WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8);
	test_stencil_only(WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8);
	webgpu_run_collect(1);
}

/* copyBufferToTexture or copyTextureToBuffer. */
static void
run_put_texel(
	enum webgpu_op op,
	struct webgpu_encoder *encoder,
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint32_t row_bytes,
	uint32_t rows,
	const struct spot *spot,
	uint32_t width,
	uint32_t height,
	uint32_t layers)
{
	struct webgpu_command_copy_texel command;

	memset(&command, 0, sizeof(command));
	command.encoder = encoder;
	command.buffer.buffer = (struct webgpu_buffer *)buffer->handle;
	command.buffer.layout.offset = offset;
	command.buffer.layout.row_bytes = row_bytes;
	command.buffer.layout.rows = rows;
	command.texture.texture = spot->texture;
	command.texture.level = spot->level;
	command.texture.origin.width = spot->x;
	command.texture.origin.height = spot->y;
	command.texture.origin.layers = spot->z;
	command.texture.aspect = spot->aspect;
	command.size.width = width;
	command.size.height = height;
	command.size.layers = layers;
	webgpu_client_put(page_client(), op, &command, sizeof(command), NULL, 0);
}

/* copyTextureToTexture. */
static void
copy_across(
	struct webgpu_encoder *encoder,
	const struct spot *source,
	const struct spot *target,
	uint32_t width,
	uint32_t height,
	uint32_t layers)
{
	struct webgpu_command_copy_texture command;

	memset(&command, 0, sizeof(command));
	command.encoder = encoder;
	command.source.texture = source->texture;
	command.source.level = source->level;
	command.source.origin.width = source->x;
	command.source.origin.height = source->y;
	command.source.origin.layers = source->z;
	command.source.aspect = source->aspect;
	command.target.texture = target->texture;
	command.target.level = target->level;
	command.target.origin.width = target->x;
	command.target.origin.height = target->y;
	command.target.origin.layers = target->z;
	command.target.aspect = target->aspect;
	command.size.width = width;
	command.size.height = height;
	command.size.layers = layers;
	webgpu_client_put(page_client(), WEBGPU_OP_COPY_TEXTURE, &command, sizeof(command), NULL, 0);
}

/* writeTexture of some bytes, which the command takes a copy of. */
static void
write_texture(
	const struct spot *spot,
	const uint8_t *bytes,
	uint64_t size,
	uint64_t offset,
	uint32_t row_bytes,
	uint32_t rows,
	uint32_t width,
	uint32_t height,
	uint32_t layers)
{
	struct webgpu_command_write_texture command;
	uint8_t *copy;

	copy = malloc((size_t)size);
	if (copy == NULL)
		abort();
	memcpy(copy, bytes, (size_t)size);
	memset(&command, 0, sizeof(command));
	command.device = page_device_made();
	command.write.target.texture = spot->texture;
	command.write.target.level = spot->level;
	command.write.target.origin.width = spot->x;
	command.write.target.origin.height = spot->y;
	command.write.target.origin.layers = spot->z;
	command.write.target.aspect = spot->aspect;
	command.write.layout.offset = offset;
	command.write.layout.row_bytes = row_bytes;
	command.write.layout.rows = rows;
	command.write.size.width = width;
	command.write.size.height = height;
	command.write.size.layers = layers;
	command.data.bytes = copy;
	command.data.size = size;
	webgpu_client_put(page_client(), WEBGPU_OP_WRITE_TEXTURE, &command, sizeof(command), NULL, 0);
}

/* A place of every aspect. */
static struct spot
spot_of(
	struct webgpu_texture *texture,
	uint32_t level,
	uint32_t x,
	uint32_t y,
	uint32_t z)
{
	struct spot spot;

	spot.texture = texture;
	spot.level = level;
	spot.x = x;
	spot.y = y;
	spot.z = z;
	spot.aspect = WEBGPU_ASPECT_ALL;

	return spot;
}

/* Bytes that differ from place to place. */
static void
fill(
	uint8_t *bytes,
	size_t size,
	uint32_t seed)
{
	size_t index;
	uint32_t state;

	state = seed * 2654435761U + 1U;
	for (index = 0U; index < size; index++) {
		state = state * 1103515245U + 12345U;
		bytes[index] = (uint8_t)(state >> 16);
	}
}

/* Lists every format a copy to and from a buffer takes, with its aspect. */
static int
trip_list(
	struct trip *trips,
	uint32_t most)
{
	static const struct trip depth[4] = {
		{WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_ALL, 1U, 1U, 0},
		{WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_ASPECT_ALL, 1U, 2U, 0},
		{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, 1U, 1U, 0},
		{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, 1U, 1U, 0}
	};
	const struct webgpu_format_info *info;
	enum webgpu_format format;
	uint32_t count;
	uint32_t index;

	/* The color formats, the compressed ones only in 2d. */
	count = 0U;
	for (format = WEBGPU_FORMAT_R8UNORM; format < WEBGPU_FORMAT_COUNT && count < most; format++) {
		info = webgpu_format_info(format);
		if (info->block_bytes == 0U)
			continue;
		trips[count].format = format;
		trips[count].aspect = WEBGPU_ASPECT_ALL;
		trips[count].block = info->block_width;
		trips[count].bytes = info->block_bytes;
		trips[count].solid = info->block_width == 1U;
		count++;
	}

	/* The depth and stencil aspects whose bytes go both ways. */
	for (index = 0U; index < 4U && count < most; index++) {
		trips[count] = depth[index];
		count++;
	}

	return (int)count;
}

/*
 * One format: in each dimension, a buffer to a texture, that to a second one,
 * and that back into a buffer, at level 0 and at a level of the edge.
 */
static void
trip_round(
	const struct trip *trip,
	uint32_t seed)
{
	static uint8_t source_bytes[TRIP_BYTES];
	static uint8_t back_bytes[TRIP_BYTES];
	struct webgpu_texture *first;
	struct webgpu_texture *second;
	struct webgpu_client_buffer *source;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot from;
	struct spot to;
	uint64_t offsets[6];
	uint32_t widths[6];
	uint32_t images[6];
	uint32_t depth;
	uint32_t level;
	uint32_t side;
	uint32_t rows;
	uint32_t row;
	uint32_t image;
	uint32_t dimensions;
	uint32_t dimension;
	uint32_t count;
	uint32_t index;
	uint32_t wrong;
	uint32_t usage;
	uint64_t offset;
	int differs;
	int read;

	/* The buffers of the page's round, filled once. */
	source = make_buffer(TRIP_BYTES, WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
	target = make_buffer(TRIP_BYTES, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	fill(source_bytes, TRIP_BYTES, seed);
	write_buffer(source, 0U, source_bytes, TRIP_BYTES);
	usage = WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST;

	/* 2d, 2d-array and 3d, at two levels each. */
	encoder = make_encoder();
	offset = 0U;
	count = 0U;
	dimensions = 2U;
	if (trip->solid)
		dimensions = 3U;
	for (dimension = 0U; dimension < dimensions; dimension++) {
		depth = 3U;
		if (dimension == 0U)
			depth = 1U;
		if (dimension == 2U) {
			first = make_texture(WEBGPU_DIMENSION_3D, trip->format, TRIP_SIDE, TRIP_SIDE, depth, TRIP_LEVELS, 1U, usage, WEBGPU_FORMAT_NONE);
			second = make_texture(WEBGPU_DIMENSION_3D, trip->format, TRIP_SIDE, TRIP_SIDE, depth, TRIP_LEVELS, 1U, usage, WEBGPU_FORMAT_NONE);
		} else {
			first = make_texture(WEBGPU_DIMENSION_2D, trip->format, TRIP_SIDE, TRIP_SIDE, depth, TRIP_LEVELS, 1U, usage, WEBGPU_FORMAT_NONE);
			second = make_texture(WEBGPU_DIMENSION_2D, trip->format, TRIP_SIDE, TRIP_SIDE, depth, TRIP_LEVELS, 1U, usage, WEBGPU_FORMAT_NONE);
		}
		for (level = 0U; level <= TRIP_EDGE; level += TRIP_EDGE) {
			side = TRIP_SIDE >> level;
			side = (side + trip->block - 1U) / trip->block * trip->block;
			images[count] = depth;
			if (dimension == 2U && level == TRIP_EDGE)
				images[count] = 1U;
			widths[count] = side / trip->block * trip->bytes;
			offsets[count] = offset;
			rows = side / trip->block;
			from = spot_of(first, level, 0U, 0U, 0U);
			from.aspect = trip->aspect;
			to = spot_of(second, level, 0U, 0U, 0U);
			to.aspect = trip->aspect;
			run_put_texel(WEBGPU_OP_COPY_BUFFER_TEXTURE, encoder, source, offset, 256U, rows, &from, side, side, images[count]);
			from.aspect = WEBGPU_ASPECT_ALL;
			to.aspect = WEBGPU_ASPECT_ALL;
			copy_across(encoder, &from, &to, side, side, images[count]);
			to.aspect = trip->aspect;
			run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, offset, 256U, rows, &to, side, side, images[count]);
			offset += (uint64_t)256U * rows * images[count];
			count++;
		}
	}
	submit(encoder);
	expect_done("a round trip of a format");
	read = read_buffer(target, back_bytes);
	run_check(read, "the round trip is read");

	/* Every row of every image as it went in. */
	wrong = 0U;
	for (index = 0U; read && index < count; index++) {
		rows = widths[index] / trip->bytes;
		for (image = 0U; image < images[index]; image++) {
			for (row = 0U; row < rows; row++) {
				offset = offsets[index] + (uint64_t)256U * (image * rows + row);
				differs = memcmp(source_bytes + offset, back_bytes + offset, widths[index]);
				if (differs != 0)
					wrong++;
			}
		}
	}
	if (wrong != 0U)
		printf("round trip of format %u: %u rows differ\n", (unsigned)trip->format, wrong);
	run_check(read && wrong == 0U, "a round trip gives the bytes back");
}

/* Every format in turn, some a page. */
static void
test_round_trips(void)
{
	static struct trip trips[WEBGPU_FORMAT_COUNT];
	int count;
	int index;
	int ready;

	count = trip_list(trips, WEBGPU_FORMAT_COUNT);
	ready = 0;
	for (index = 0; index < count; index++) {
		if (index % (int)FORMATS_A_PAGE == 0) {
			if (ready)
				page_finish();
			ready = page_begin_with("https://trip.example", WEBGPU_FEATURE_COMPRESSION_BC | WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8);
			if (!ready)
				return;
		}
		trip_round(&trips[index], (uint32_t)index);
	}
	if (ready)
		page_finish();
}

/*
 * Buffer offsets Vulkan cannot name, both ways: two layers of three rows of 5
 * texels, and the bytes between the rows of the destination left as they were.
 */
static void
test_offsets(
	enum webgpu_format format,
	uint32_t texel,
	const uint64_t *offsets,
	uint32_t count)
{
	static uint8_t source_bytes[2048];
	static uint8_t expected[2048];
	static uint8_t back_bytes[2048];
	struct webgpu_texture *texture;
	struct webgpu_client_buffer *source;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot spot;
	uint64_t at;
	uint32_t index;
	uint32_t image;
	uint32_t row;
	int read;
	int differs;
	int ready;

	ready = page_begin("https://offsets.example");
	if (!ready)
		return;
	for (index = 0U; index < count; index++) {
		texture = make_texture(WEBGPU_DIMENSION_2D, format, 5U, 3U, 2U, 1U, 1U, WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
		source = make_buffer(2048U, WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
		target = make_buffer(2048U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
		fill(source_bytes, 2048U, index + 40U);
		write_buffer(source, 0U, source_bytes, 2048U);
		memset(expected, 0xab, sizeof(expected));
		write_buffer(target, 0U, expected, 2048U);
		spot = spot_of(texture, 0U, 0U, 0U, 0U);
		encoder = make_encoder();
		run_put_texel(WEBGPU_OP_COPY_BUFFER_TEXTURE, encoder, source, offsets[index], 256U, 3U, &spot, 5U, 3U, 2U);
		run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, offsets[index], 256U, 3U, &spot, 5U, 3U, 2U);
		submit(encoder);
		expect_done("copies at an offset Vulkan cannot name");

		/* The rows where they were, the rest untouched. */
		for (image = 0U; image < 2U; image++) {
			for (row = 0U; row < 3U; row++) {
				at = offsets[index] + 256U * (image * 3U + row);
				memcpy(expected + at, source_bytes + at, 5U * texel);
			}
		}
		read = read_buffer(target, back_bytes);
		differs = 1;
		if (read)
			differs = memcmp(back_bytes, expected, sizeof(expected));
		run_check(differs == 0, "an offset copy gives the rows back and leaves the rest");
	}
	page_finish();
}

/*
 * A texture a dispatch reads as sampled and storage at once stays in one
 * layout, and a copy after it takes that layout.
 */
static void
test_union_layout(void)
{
	static const char *reading =
		"@group(0) @binding(0) var a: texture_2d<f32>;\n"
		"@group(0) @binding(1) var b: texture_storage_2d<rgba8unorm, read>;\n"
		"@group(0) @binding(2) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"	out[0] = u32(textureLoad(a, vec2<u32>(0u, 0u), 0).r * 255.0 + 0.5) + u32(textureLoad(b, vec2<u32>(0u, 0u)).g * 255.0 + 0.5) * 1000u;\n"
		"}\n";
	static uint8_t bytes[64];
	static uint8_t back_bytes[1024];
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_client_buffer *target;
	struct webgpu_client_buffer *out;
	struct webgpu_compute_pipeline *reader;
	struct webgpu_object *resources[3];
	struct webgpu_group *group;
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct spot spot;
	uint32_t row;
	uint32_t wrong;
	int differs;
	int read;
	int ready;

	ready = page_begin("https://union.example");
	if (!ready)
		return;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 1U, 1U, 1U,
			       WEBGPU_TEXTURE_STORAGE_BINDING | WEBGPU_TEXTURE_TEXTURE_BINDING | WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST,
			       WEBGPU_FORMAT_NONE);
	view = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_ALL, 0U, 0U, WEBGPU_WHOLE);
	fill(bytes, sizeof(bytes), 7U);
	spot = spot_of(texture, 0U, 0U, 0U, 0U);
	write_texture(&spot, bytes, sizeof(bytes), 0U, 16U, 4U, 4U, 4U, 1U);
	out = make_buffer(4U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(1024U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	reader = make_pipeline(reading, NULL, "", NULL, 0);
	resources[0] = &view->object;
	resources[1] = &view->object;
	resources[2] = (struct webgpu_object *)out->handle;
	group = resource_group(reader, 0U, resources, 3U);

	encoder = make_encoder();
	pass = begin_pass(encoder);
	set_pipeline(pass, reader);
	set_group(pass, 0, group, NULL, 0);
	dispatch(pass, 1U, 1U);
	end_pass(pass);
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 4U, &spot, 4U, 4U, 1U);
	submit(encoder);
	expect_done("a copy after a dispatch that read the texture two ways");
	read = read_buffer(target, back_bytes);
	wrong = 0U;
	for (row = 0U; read && row < 4U; row++) {
		differs = memcmp(back_bytes + 256U * row, bytes + 16U * row, 16U);
		if (differs != 0)
			wrong++;
	}
	run_check(read && wrong == 0U, "the copy reads what was written");
	page_finish();
}

/*
 * writeTexture of rows tight, padded to lengths no copy of a buffer takes, and
 * of 256, from an offset, into layers, and of a stencil's bytes.
 */
static void
test_write(void)
{
	static const uint32_t strides[4] = {20U, 27U, 260U, 512U};
	static uint8_t bytes[8192];
	static uint8_t back_bytes[2048];
	struct webgpu_texture *texture;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot spot;
	uint32_t index;
	uint32_t image;
	uint32_t row;
	uint32_t wrong;
	uint64_t at;
	int differs;
	int read;
	int ready;

	ready = page_begin("https://write.example");
	if (!ready)
		return;

	/* Each stride, into two layers of 5 by 3. */
	for (index = 0U; index < 4U; index++) {
		texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 5U, 3U, 2U, 1U, 1U,
				       WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
		target = make_buffer(2048U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
		fill(bytes, sizeof(bytes), index + 60U);
		spot = spot_of(texture, 0U, 0U, 0U, 0U);
		write_texture(&spot, bytes, 3U + strides[index] * 3U * 2U, 3U, strides[index], 3U, 5U, 3U, 2U);
		encoder = make_encoder();
		run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 3U, &spot, 5U, 3U, 2U);
		submit(encoder);
		expect_done("writeTexture of rows of some stride");
		read = read_buffer(target, back_bytes);
		wrong = 0U;
		for (image = 0U; read && image < 2U; image++) {
			for (row = 0U; row < 3U; row++) {
				at = 3U + (uint64_t)strides[index] * (image * 3U + row);
				differs = memcmp(back_bytes + 256U * (image * 3U + row), bytes + at, 20U);
				if (differs != 0)
					wrong++;
			}
		}
		run_check(read && wrong == 0U, "writeTexture puts each row where it goes");
	}

	/* The bytes of a stencil, three texels to a row. */
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_STENCIL8, 3U, 2U, 1U, 1U, 1U, WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	target = make_buffer(512U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	fill(bytes, sizeof(bytes), 70U);
	spot = spot_of(texture, 0U, 0U, 0U, 0U);
	write_texture(&spot, bytes, 6U, 0U, 3U, 2U, 3U, 2U, 1U);
	encoder = make_encoder();
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 2U, &spot, 3U, 2U, 1U);
	submit(encoder);
	expect_done("writeTexture of a stencil");
	read = read_buffer(target, back_bytes);
	wrong = 0U;
	for (row = 0U; read && row < 2U; row++) {
		differs = memcmp(back_bytes + 256U * row, bytes + 3U * row, 3U);
		if (differs != 0)
			wrong++;
	}
	run_check(read && wrong == 0U, "a stencil's bytes are written");
	page_finish();
}

/* A writeTexture of more than a piece holds, in one image. */
static void
test_write_large(void)
{
	struct webgpu_texture *texture;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot spot;
	uint8_t *bytes;
	uint8_t *back_bytes;
	uint64_t size;
	int read;
	int differs;
	int ready;

	ready = page_begin("https://large.example");
	if (!ready)
		return;
	size = (uint64_t)LARGE_WIDTH * LARGE_HEIGHT * 4U;
	bytes = malloc((size_t)size);
	back_bytes = malloc((size_t)size);
	if (bytes == NULL || back_bytes == NULL)
		abort();
	fill(bytes, (size_t)size, 90U);
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, LARGE_WIDTH, LARGE_HEIGHT, 1U, 1U, 1U,
			       WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	target = make_buffer(size, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	spot = spot_of(texture, 0U, 0U, 0U, 0U);
	write_texture(&spot, bytes, size, 0U, LARGE_WIDTH * 4U, LARGE_HEIGHT, LARGE_WIDTH, LARGE_HEIGHT, 1U);
	encoder = make_encoder();
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, LARGE_WIDTH * 4U, LARGE_HEIGHT, &spot, LARGE_WIDTH, LARGE_HEIGHT, 1U);
	submit(encoder);
	expect_done("a writeTexture of more than a piece");
	read = read_buffer(target, back_bytes);
	differs = 1;
	if (read)
		differs = memcmp(back_bytes, bytes, (size_t)size);
	run_check(differs == 0, "the large write is read back");
	free(bytes);
	free(back_bytes);
	page_finish();
}

/*
 * A write of part of a level leaves zeros round it, and writes that cover all
 * of their parts zero nothing first.
 */
static void
test_partial(void)
{
	static uint8_t bytes[256];
	static uint8_t expected[2048];
	static uint8_t back_bytes[2048];
	struct webgpu_texture *texture;
	struct webgpu_texture *whole;
	struct webgpu_client_buffer *source;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot spot;
	uint64_t clears;
	uint32_t row;
	uint32_t wrong;
	int read;
	int differs;
	int ready;

	ready = page_begin("https://partial.example");
	if (!ready)
		return;

	/* 2 by 2 texels at the corner of layer 1 and at (2, 2) of it. */
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 2U, 1U, 1U,
			       WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	target = make_buffer(2048U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	fill(bytes, sizeof(bytes), 11U);
	expect_done("the texture and buffer are made");
	clears = page_run()->zero_clears;
	spot = spot_of(texture, 0U, 0U, 0U, 1U);
	write_texture(&spot, bytes, 16U, 0U, 8U, 2U, 2U, 2U, 1U);
	spot = spot_of(texture, 0U, 2U, 2U, 1U);
	write_texture(&spot, bytes + 16, 16U, 0U, 8U, 2U, 2U, 2U, 1U);
	spot = spot_of(texture, 0U, 0U, 0U, 0U);
	encoder = make_encoder();
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 4U, &spot, 4U, 4U, 2U);
	submit(encoder);
	expect_done("a partial write and a read of the whole");
	run_check(page_run()->zero_clears == clears + 2U, "the part written in part and the one only read are zeroed");
	memset(expected, 0, sizeof(expected));
	for (row = 0U; row < 2U; row++) {
		memcpy(expected + 256U * (4U + row), bytes + 8U * row, 8U);
		memcpy(expected + 256U * (4U + 2U + row) + 8U, bytes + 16U + 8U * row, 8U);
	}
	read = read_buffer(target, back_bytes);
	wrong = 0U;
	for (row = 0U; read && row < 8U; row++) {
		differs = memcmp(back_bytes + 256U * row, expected + 256U * row, 16U);
		if (differs != 0)
			wrong++;
	}
	run_check(read && wrong == 0U, "what a partial write leaves is zero");

	/* Whole writes, by writeTexture and by a copy, zero nothing. */
	whole = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 2U, 2U, 1U,
			     WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	source = make_buffer(2048U, WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
	expect_done("the textures and buffers are made");
	clears = page_run()->zero_clears;
	spot = spot_of(whole, 0U, 0U, 0U, 0U);
	write_texture(&spot, bytes, 128U, 0U, 16U, 4U, 4U, 4U, 2U);
	spot = spot_of(whole, 1U, 0U, 0U, 0U);
	encoder = make_encoder();
	run_put_texel(WEBGPU_OP_COPY_BUFFER_TEXTURE, encoder, source, 0U, 256U, 2U, &spot, 2U, 2U, 2U);
	submit(encoder);
	expect_done("whole writes of every part");
	run_check(page_run()->zero_clears == clears, "whole writes zero nothing first");
	page_finish();
}

/* Level 0 to level 1 and layer 0 to layer 1 of one texture. */
static void
test_within(void)
{
	static uint8_t bytes[256];
	static uint8_t back_bytes[4096];
	struct webgpu_texture *texture;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot source;
	struct spot spot;
	uint32_t row;
	uint32_t wrong;
	int differs;
	int read;
	int ready;

	ready = page_begin("https://within.example");
	if (!ready)
		return;
	texture = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 2U, 2U, 1U,
			       WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	target = make_buffer(4096U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	fill(bytes, sizeof(bytes), 13U);
	source = spot_of(texture, 0U, 0U, 0U, 0U);
	write_texture(&source, bytes, 64U, 0U, 16U, 4U, 4U, 4U, 1U);
	encoder = make_encoder();
	spot = spot_of(texture, 1U, 0U, 0U, 0U);
	copy_across(encoder, &source, &spot, 2U, 2U, 1U);
	spot = spot_of(texture, 0U, 0U, 0U, 1U);
	copy_across(encoder, &source, &spot, 4U, 4U, 1U);
	spot = spot_of(texture, 1U, 0U, 0U, 0U);
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 2U, &spot, 2U, 2U, 1U);
	spot = spot_of(texture, 0U, 0U, 0U, 1U);
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 1024U, 256U, 4U, &spot, 4U, 4U, 1U);
	submit(encoder);
	expect_done("copies within one texture");
	read = read_buffer(target, back_bytes);
	wrong = 0U;
	for (row = 0U; read && row < 4U; row++) {
		differs = memcmp(back_bytes + 1024U + 256U * row, bytes + 16U * row, 16U);
		if (differs != 0)
			wrong++;
		differs = 0;
		if (row < 2U)
			differs = memcmp(back_bytes + 256U * row, bytes + 16U * row, 8U);
		if (differs != 0)
			wrong++;
	}
	run_check(read && wrong == 0U, "the level and the layer hold the copies");
	page_finish();
}

/*
 * BC1 between levels cut differently at their edges: the 2 by 2 level of one
 * texture into a block of the first level of another, and back.
 */
static void
test_edge_blocks(void)
{
	static uint8_t bytes[64];
	static uint8_t back_bytes[1024];
	struct webgpu_texture *small;
	struct webgpu_texture *large;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot source;
	struct spot spot;
	int differs;
	int read;
	int ready;

	ready = page_begin_with("https://edge.example", WEBGPU_FEATURE_COMPRESSION_BC);
	if (!ready)
		return;
	small = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 16U, 16U, 1U, 4U, 1U,
			     WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	large = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 16U, 16U, 1U, 1U, 1U,
			     WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	target = make_buffer(1024U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	fill(bytes, sizeof(bytes), 17U);
	source = spot_of(small, 3U, 0U, 0U, 0U);
	write_texture(&source, bytes, 8U, 0U, 8U, 1U, 4U, 4U, 1U);
	encoder = make_encoder();
	spot = spot_of(large, 0U, 4U, 8U, 0U);
	copy_across(encoder, &source, &spot, 4U, 4U, 1U);
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 1U, &spot, 4U, 4U, 1U);

	/* Back into the small level, from the large one's block. */
	copy_across(encoder, &spot, &source, 4U, 4U, 1U);
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 512U, 256U, 1U, &source, 4U, 4U, 1U);
	submit(encoder);
	expect_done("copies of blocks at different edges");
	read = read_buffer(target, back_bytes);
	differs = 1;
	if (read)
		differs = memcmp(back_bytes, bytes, 8U);
	if (differs == 0)
		differs = memcmp(back_bytes + 512, bytes, 8U);
	run_check(differs == 0, "the block goes across and back");
	page_finish();
}

/*
 * The layers of a 2d array into the slices of a 3d texture, with
 * VK_KHR_maintenance1 and without it.
 */
static void
test_slices(
	int sliced)
{
	static uint8_t bytes[256];
	static uint8_t back_bytes[4096];
	struct webgpu_texture *array;
	struct webgpu_texture *solid;
	struct webgpu_client_buffer *target;
	struct webgpu_encoder *encoder;
	struct spot source;
	struct spot spot;
	uint32_t image;
	uint32_t row;
	uint32_t wrong;
	int differs;
	int read;
	int ready;

	ready = page_begin("https://slices.example");
	if (!ready)
		return;

	/* The device was made and its thread waits; what the extension allows is taken away for it. */
	if (sliced == 0)
		page_run()->sliced_views = 0U;
	array = make_texture(WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 3U, 1U, 1U,
			     WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	solid = make_texture(WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 4U, 4U, 4U, 1U, 1U,
			     WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	target = make_buffer(4096U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	fill(bytes, sizeof(bytes), 19U);
	source = spot_of(array, 0U, 0U, 0U, 0U);
	write_texture(&source, bytes, 192U, 0U, 16U, 4U, 4U, 4U, 3U);
	encoder = make_encoder();
	spot = spot_of(solid, 0U, 0U, 0U, 1U);
	copy_across(encoder, &source, &spot, 4U, 4U, 3U);
	spot = spot_of(solid, 0U, 0U, 0U, 0U);
	run_put_texel(WEBGPU_OP_COPY_TEXTURE_BUFFER, encoder, target, 0U, 256U, 4U, &spot, 4U, 4U, 4U);
	submit(encoder);
	expect_done("layers copied into slices");
	read = read_buffer(target, back_bytes);
	wrong = 0U;
	for (image = 1U; read && image < 4U; image++) {
		for (row = 0U; row < 4U; row++) {
			differs = memcmp(back_bytes + 256U * (image * 4U + row), bytes + 64U * (image - 1U) + 16U * row, 16U);
			if (differs != 0)
				wrong++;
		}
	}
	run_check(read && wrong == 0U, "the slices hold the layers");
	page_finish();
}

/*
 * Writing only the stencil of a depth and stencil texture zeros the depth
 * first; a dispatch then reads the depth as zeros and the stencil as written.
 */
static void
test_stencil_only(
	enum webgpu_format format)
{
	static const char *depth =
		"@group(0) @binding(0) var t: texture_depth_2d;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	out[id.x] = bitcast<u32>(textureLoad(t, vec2<u32>(id.x % 4u, id.x / 4u), 0));\n"
		"}\n";
	static const char *stencil =
		"@group(0) @binding(0) var t: texture_2d<u32>;\n"
		"@group(0) @binding(1) var<storage, read_write> out: array<u32>;\n"
		"@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id: vec3<u32>) {\n"
		"	out[16u + id.x] = textureLoad(t, vec2<u32>(id.x % 4u, id.x / 4u), 0).r;\n"
		"}\n";
	static uint8_t bytes[16];
	static uint32_t words[32];
	struct webgpu_texture *texture;
	struct webgpu_view *views[2];
	struct webgpu_client_buffer *out;
	struct webgpu_client_buffer *target;
	struct webgpu_compute_pipeline *readers[2];
	struct webgpu_object *resources[2];
	struct webgpu_group *groups[2];
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	struct spot spot;
	uint64_t clears;
	uint32_t index;
	uint32_t wrong;
	int read;
	int ready;

	ready = page_begin_with("https://stencil.example", WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8);
	if (!ready)
		return;
	texture = make_texture(WEBGPU_DIMENSION_2D, format, 4U, 4U, 1U, 1U, 1U,
			       WEBGPU_TEXTURE_TEXTURE_BINDING | WEBGPU_TEXTURE_COPY_DST, WEBGPU_FORMAT_NONE);
	views[0] = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_DEPTH_ONLY, 0U, 0U, WEBGPU_WHOLE);
	views[1] = make_view(texture, WEBGPU_FORMAT_NONE, WEBGPU_VIEW_DEFAULT, WEBGPU_ASPECT_STENCIL_ONLY, 0U, 0U, WEBGPU_WHOLE);
	out = make_buffer(128U, WEBGPU_BUFFER_STORAGE | WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(128U, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	readers[0] = make_pipeline(depth, NULL, "", NULL, 0);
	readers[1] = make_pipeline(stencil, NULL, "", NULL, 0);
	for (index = 0U; index < 2U; index++) {
		resources[0] = &views[index]->object;
		resources[1] = (struct webgpu_object *)out->handle;
		groups[index] = resource_group(readers[index], 0U, resources, 2U);
	}
	expect_done("a depth and stencil texture and its readers");

	clears = page_run()->zero_clears;
	for (index = 0U; index < sizeof(bytes); index++)
		bytes[index] = (uint8_t)(200U + index);
	spot = spot_of(texture, 0U, 0U, 0U, 0U);
	spot.aspect = WEBGPU_ASPECT_STENCIL_ONLY;
	write_texture(&spot, bytes, sizeof(bytes), 0U, 4U, 4U, 4U, 4U, 1U);

	/* Depth in one pass, stencil in the next. */
	encoder = make_encoder();
	for (index = 0U; index < 2U; index++) {
		pass = begin_pass(encoder);
		set_pipeline(pass, readers[index]);
		set_group(pass, 0, groups[index], NULL, 0);
		dispatch(pass, 16U, 1U);
		end_pass(pass);
	}
	copy_buffer(encoder, out, 0, target, 0, 128U);
	submit(encoder);
	expect_done("the depth and the stencil are read");
	run_check(page_run()->zero_clears == clears + 1U, "writing one aspect zeros the part once");
	read = read_buffer(target, words);
	wrong = 0U;
	for (index = 0U; read && index < 16U; index++) {
		if (words[index] != 0U || words[16U + index] != 200U + index)
			wrong++;
	}
	run_check(read && wrong == 0U, "the depth is zero and the stencil as written");
	page_finish();
}
