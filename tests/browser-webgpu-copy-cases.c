/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the copies of WebGPU's device layer that name a texture:
 * between a buffer and a texture both ways, between textures, writeTexture,
 * resolveQuerySet, the submit of commands naming destroyed textures and query
 * sets, and the same through the command stream.
 *
 * The bytes a depth or stencil aspect may move, and which way, are those of the
 * table of the specification's depth-stencil formats.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/copy.h"
#include "webgpu/encoder.h"
#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	2000

/* The largest number a page's offset can be. */
#define HUGE_OFFSET	9007199254740992ULL

/* The largest 32-bit word. */
#define HUGE_WORD	4294967295U

/* Short names of what the checks ask for. */
#define BOTH_WAYS	(WEBGPU_TEXTURE_COPY_SRC | WEBGPU_TEXTURE_COPY_DST)
#define BOTH_SIDES	(WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST)

/* One row of the depth-stencil table: the words of the refusal each way, NULL when the copy is allowed. */
struct aspect_case {
	enum webgpu_format format;
	enum webgpu_aspect aspect;
	const char *into;
	const char *out;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

static struct webgpu_device *open_device(uint64_t token, uint32_t features, int compatibility);
static struct webgpu_buffer *make_buffer(struct webgpu_device *device, uint64_t size, uint32_t usage);
static struct webgpu_texture *make_texture(struct webgpu_device *device, enum webgpu_dimension dimension, enum webgpu_format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t samples, uint32_t usage);
static struct webgpu_query_set *make_query_set(struct webgpu_device *device, uint32_t count);
static struct webgpu_encoder *make_encoder(struct webgpu_device *device);
static struct webgpu_commands *finish(struct webgpu_encoder *encoder);
static void release(struct webgpu_object *object);
static int errors_are(size_t count, const char *text);
static void expect(const char *label, struct webgpu_encoder *encoder, const char *refusal, size_t steps);
static struct webgpu_buffer_place place_buffer(struct webgpu_buffer *buffer, uint64_t offset, uint32_t row_bytes, uint32_t rows);
static struct webgpu_texture_place place_texture(struct webgpu_texture *texture, uint32_t level, uint32_t x, uint32_t y, uint32_t layer, enum webgpu_aspect aspect);
static struct webgpu_extent extent(uint32_t width, uint32_t height, uint32_t layers);
static void check_buffer_side(void);
static void check_texture_side(void);
static void check_layout_numbers(void);
static void check_aspects(void);
static void check_compatibility(void);
static void check_between_textures(void);
static void check_overlap(void);
static void check_write(void);
static void check_resolve(void);
static void check_destroyed_submit(void);
static void check_copy_stream(void);
static void check_copy_memory(void);
static void run_copy_scenario(void);
static void stream_flush(void *context, struct webgpu_chunk *chunks, int failed);

/*
 * Runs the checks of the copies.
 */
void
test_copy_cases(
	void)
{
	/* Each rule in turn. */
	check_buffer_side();
	check_texture_side();
	check_layout_numbers();
	check_aspects();
	check_compatibility();
	check_between_textures();
	check_overlap();
	check_write();
	check_resolve();
	check_destroyed_submit();
	check_copy_stream();
	check_copy_memory();
}

/* Prepares one open device of a token with features, and no replies kept. */
static struct webgpu_device *
open_device(
	uint64_t token,
	uint32_t features,
	int compatibility)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_device *device;

	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	device = (struct webgpu_device *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.features = features;
	descriptor.compatibility = compatibility;
	webgpu_device_open(&fixture.session, device, token, token, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* Makes a buffer of a device. */
static struct webgpu_buffer *
make_buffer(
	struct webgpu_device *device,
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_buffer *buffer;

	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (object == NULL)
		return NULL;

	buffer = (struct webgpu_buffer *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	webgpu_buffer_create(device, buffer, &descriptor);
	return buffer;
}

/* Makes a texture of a device as createTexture does. */
static struct webgpu_texture *
make_texture(
	struct webgpu_device *device,
	enum webgpu_dimension dimension,
	enum webgpu_format format,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint32_t levels,
	uint32_t samples,
	uint32_t usage)
{
	struct webgpu_texture_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_texture *texture;

	object = webgpu_object_make(WEBGPU_KIND_TEXTURE);
	if (object == NULL)
		return NULL;

	texture = (struct webgpu_texture *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.shape.size.width = width;
	descriptor.shape.size.height = height;
	descriptor.shape.size.layers = layers;
	descriptor.shape.levels = levels;
	descriptor.shape.samples = samples;
	descriptor.shape.usage = usage;
	descriptor.shape.dimension = dimension;
	descriptor.shape.format = format;
	webgpu_texture_create(device, texture, &descriptor);
	return texture;
}

/* Makes an occlusion query set of a device. */
static struct webgpu_query_set *
make_query_set(
	struct webgpu_device *device,
	uint32_t count)
{
	struct webgpu_query_set_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_query_set *query_set;

	object = webgpu_object_make(WEBGPU_KIND_QUERY_SET);
	if (object == NULL)
		return NULL;

	query_set = (struct webgpu_query_set *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.type = WEBGPU_QUERY_OCCLUSION;
	descriptor.count = count;
	webgpu_query_set_create(device, query_set, &descriptor);
	return query_set;
}

/* Makes a command encoder of a device. */
static struct webgpu_encoder *
make_encoder(
	struct webgpu_device *device)
{
	struct webgpu_object *object;
	struct webgpu_encoder *encoder;

	object = webgpu_object_make(WEBGPU_KIND_ENCODER);
	if (object == NULL)
		return NULL;

	encoder = (struct webgpu_encoder *)object;
	webgpu_encoder_create(device, encoder, NULL);
	return encoder;
}

/* Finishes an encoder into a new command buffer. */
static struct webgpu_commands *
finish(
	struct webgpu_encoder *encoder)
{
	struct webgpu_object *object;
	struct webgpu_commands *commands;

	object = webgpu_object_make(WEBGPU_KIND_COMMANDS);
	if (object == NULL)
		return NULL;

	commands = (struct webgpu_commands *)object;
	webgpu_encoder_finish(encoder, commands, NULL);
	return commands;
}

/* Releases the page's hold of an object. */
static void
release(
	struct webgpu_object *object)
{
	webgpu_object_release(object);
}

/* Tells whether there are exactly count validation errors, each with text in its message; forgets them. */
static int
errors_are(
	size_t count,
	const char *text)
{
	const struct webgpu_reply *reply;
	size_t index;
	int is;

	is = 1;
	if (fixture.reply_count != count)
		is = 0;

	for (index = 0; is != 0 && index < count; index++) {
		reply = &fixture.replies[index];
		if (reply->kind != WEBGPU_REPLY_ERROR || reply->error != WEBGPU_ERROR_VALIDATION)
			is = 0;
		else if (text != NULL && (reply->text == NULL || strstr(reply->text, text) == NULL))
			is = 0;
	}

	test_forget_replies(&fixture);
	return is;
}

/* Finishes an encoder, checks the words of its refusal (NULL: none) and the steps, and lets both go. */
static void
expect(
	const char *label,
	struct webgpu_encoder *encoder,
	const char *refusal,
	size_t steps)
{
	struct webgpu_commands *commands;
	int is;

	commands = finish(encoder);
	if (refusal == NULL) {
		is = errors_are(0, NULL);
		if (commands->object.invalid != 0 || commands->steps.steps.count != steps)
			is = 0;
	} else {
		is = errors_are(1, refusal);
		if (commands->object.invalid == 0)
			is = 0;
	}

	test_check(label, is != 0);
	release(&commands->object);
	release(&encoder->recorder.object);
}

/* A buffer's side of a copy. */
static struct webgpu_buffer_place
place_buffer(
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint32_t row_bytes,
	uint32_t rows)
{
	struct webgpu_buffer_place place;

	memset(&place, 0, sizeof(place));
	place.buffer = buffer;
	place.layout.offset = offset;
	place.layout.row_bytes = row_bytes;
	place.layout.rows = rows;
	return place;
}

/* A texture's side of a copy. */
static struct webgpu_texture_place
place_texture(
	struct webgpu_texture *texture,
	uint32_t level,
	uint32_t x,
	uint32_t y,
	uint32_t layer,
	enum webgpu_aspect aspect)
{
	struct webgpu_texture_place place;

	memset(&place, 0, sizeof(place));
	place.texture = texture;
	place.level = level;
	place.origin.width = x;
	place.origin.height = y;
	place.origin.layers = layer;
	place.aspect = aspect;
	return place;
}

/* A size of a copy. */
static struct webgpu_extent
extent(
	uint32_t width,
	uint32_t height,
	uint32_t layers)
{
	struct webgpu_extent size;

	size.width = width;
	size.height = height;
	size.layers = layers;
	return size;
}

/* The buffer's side of copies with a texture: validity, usage, the row steps and the room. */
static void
check_buffer_side(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_texture *texture;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *read_only;
	struct webgpu_buffer *write_only;
	struct webgpu_buffer *foreign;
	struct webgpu_buffer_place from;
	struct webgpu_texture_place to;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	other = open_device(2, 0, 0);
	texture = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	buffer = make_buffer(device, 1024, BOTH_SIDES);
	read_only = make_buffer(device, 1024, WEBGPU_BUFFER_COPY_SRC);
	write_only = make_buffer(device, 1024, WEBGPU_BUFFER_COPY_DST);
	foreign = make_buffer(other, 1024, BOTH_SIDES);
	test_forget_replies(&fixture);
	to = place_texture(texture, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	size = extent(4, 4, 1);

	from = place_buffer(buffer, 0, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("a whole copy into a texture", encoder, NULL, 1);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture_to_buffer(encoder, &to, &from, &size);
	expect("a whole copy out of a texture", encoder, NULL, 1);

	from = place_buffer(write_only, 0, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("a buffer without COPY_SRC", encoder, "the buffer lacks the usage", 0);
	from = place_buffer(read_only, 0, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture_to_buffer(encoder, &to, &from, &size);
	expect("a buffer without COPY_DST", encoder, "the buffer lacks the usage", 0);
	from = place_buffer(foreign, 0, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("a buffer of another device", encoder, "buffer cannot be used", 0);

	/* The recorded copy needs bytesPerRow a multiple of 256, and a value for a second row. */
	from = place_buffer(buffer, 0, 128, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("bytesPerRow not a multiple of 256", encoder, "multiple of 256", 0);
	from = place_buffer(buffer, 0, WEBGPU_WHOLE, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("several rows without bytesPerRow", encoder, "bytesPerRow is needed", 0);

	/* One row needs no bytesPerRow; the step holds the least it could be. */
	size = extent(4, 1, 1);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("one row without bytesPerRow", encoder, NULL, 1);

	/* The offset steps by the block, and the bytes end inside the buffer. */
	size = extent(4, 4, 1);
	from = place_buffer(buffer, 2, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("an offset between blocks", encoder, "multiple of the block size", 0);
	from = place_buffer(buffer, 240, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("the last byte is in the buffer", encoder, NULL, 1);
	from = place_buffer(buffer, 244, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &from, &to, &size);
	expect("the last row is past the buffer", encoder, "the copy needs", 0);

	release(&buffer->object);
	release(&read_only->object);
	release(&write_only->object);
	release(&foreign->object);
	release(&texture->object);
	release(&device->object);
	release(&other->object);
	test_close(&fixture);
}

/* The texture's side: validity, usage, samples, level, range and blocks. */
static void
check_texture_side(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_texture *texture;
	struct webgpu_texture *unread;
	struct webgpu_texture *multisampled;
	struct webgpu_texture *foreign;
	struct webgpu_texture *compressed;
	struct webgpu_texture *depth;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_place memory;
	struct webgpu_texture_place place;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, WEBGPU_FEATURE_COMPRESSION_BC, 0);
	other = open_device(2, 0, 0);
	texture = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 2, 2, 1, BOTH_WAYS);
	unread = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 1, WEBGPU_TEXTURE_COPY_DST);
	multisampled = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, BOTH_WAYS | WEBGPU_TEXTURE_RENDER_ATTACHMENT);
	foreign = make_texture(other, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 1, BOTH_WAYS);
	compressed = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 8, 8, 1, 4, 1, BOTH_WAYS);
	depth = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH16UNORM, 8, 8, 1, 1, 1, BOTH_WAYS);
	buffer = make_buffer(device, 4096, BOTH_SIDES);
	test_forget_replies(&fixture);
	memory = place_buffer(buffer, 0, 256, 8);
	size = extent(4, 4, 1);

	place = place_texture(foreign, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a texture of another device", encoder, "the texture cannot be used", 0);
	place = place_texture(unread, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture_to_buffer(encoder, &place, &memory, &size);
	expect("a texture without COPY_SRC", encoder, "the texture lacks the usage", 0);
	place = place_texture(multisampled, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	size = extent(8, 8, 1);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a multisampled texture", encoder, "multisampled", 0);

	size = extent(4, 4, 1);
	place = place_texture(texture, 2, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a level past the last", encoder, "mipLevel", 0);
	place = place_texture(texture, 1, 4, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a range past the level", encoder, "outside the level", 0);
	place = place_texture(texture, 1, 0, 0, 1, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("the last level and layer", encoder, NULL, 1);
	place = place_texture(texture, 0, 0, 0, 2, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a layer past the last", encoder, "outside the level", 0);
	place = place_texture(texture, 0, HUGE_WORD, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("an origin that would wrap", encoder, "outside the level", 0);

	/* A compressed level smaller than its blocks is copied at its physical size. */
	place = place_texture(compressed, 3, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a small compressed level", encoder, NULL, 1);
	place = place_texture(compressed, 0, 2, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("an origin inside a block", encoder, "multiples", 0);

	/* A depth texture is copied whole. */
	place = place_texture(depth, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("part of a depth texture", encoder, "copied whole", 0);

	/* A copy of nothing is checked and not recorded. */
	size = extent(0, 4, 1);
	place = place_texture(texture, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a copy of no texel", encoder, NULL, 0);
	size = extent(0, 0, 0);
	place = place_texture(texture, 0, 0, 0, 9, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a copy of no texel outside the texture", encoder, "outside the level", 0);

	release(&buffer->object);
	release(&texture->object);
	release(&unread->object);
	release(&multisampled->object);
	release(&foreign->object);
	release(&compressed->object);
	release(&depth->object);
	release(&device->object);
	release(&other->object);
	test_close(&fixture);
}

/* Offsets and steps of the largest words and numbers, none of which may wrap. */
static void
check_layout_numbers(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_place memory;
	struct webgpu_texture_place place;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	texture = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 4, 1, 1, BOTH_WAYS);
	buffer = make_buffer(device, 4096, BOTH_SIDES);
	place = place_texture(texture, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	size = extent(4, 4, 4);

	memory = place_buffer(buffer, HUGE_OFFSET, 256, 4);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("an offset of 2^53", encoder, "the copy needs", 0);
	memory = place_buffer(buffer, 0, HUGE_WORD - 255U, HUGE_WORD - 1U);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("steps of the largest words", encoder, "fit in 64 bits", 0);
	memory = place_buffer(buffer, 0, 256, 3);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("fewer rows than the copy", encoder, "rowsPerImage", 0);
	memory = place_buffer(buffer, 0, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("several images without rowsPerImage", encoder, "rowsPerImage is needed", 0);

	release(&buffer->object);
	release(&texture->object);
	release(&device->object);
	test_close(&fixture);
}

/* The depth-stencil table: each format, each aspect, each way. */
static void
check_aspects(
	void)
{
	static const struct aspect_case cases[] = {
		{WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_ALL, NULL, NULL},
		{WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, NULL, NULL},
		{WEBGPU_FORMAT_STENCIL8, WEBGPU_ASPECT_DEPTH_ONLY, "no such aspect", "no such aspect"},
		{WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_ASPECT_ALL, NULL, NULL},
		{WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_ASPECT_STENCIL_ONLY, "no such aspect", "no such aspect"},
		{WEBGPU_FORMAT_DEPTH16UNORM, WEBGPU_ASPECT_DEPTH_ONLY, NULL, NULL},
		{WEBGPU_FORMAT_DEPTH24PLUS, WEBGPU_ASPECT_ALL, "cannot be copied this way", "cannot be copied this way"},
		{WEBGPU_FORMAT_DEPTH24PLUS, WEBGPU_ASPECT_STENCIL_ONLY, "no such aspect", "no such aspect"},
		{WEBGPU_FORMAT_DEPTH24PLUS, WEBGPU_ASPECT_DEPTH_ONLY, "cannot be copied this way", "cannot be copied this way"},
		{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_ALL, "one aspect", "one aspect"},
		{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, NULL, NULL},
		{WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, WEBGPU_ASPECT_DEPTH_ONLY, "cannot be copied this way", "cannot be copied this way"},
		{WEBGPU_FORMAT_DEPTH32FLOAT, WEBGPU_ASPECT_ALL, "cannot be copied this way", NULL},
		{WEBGPU_FORMAT_DEPTH32FLOAT, WEBGPU_ASPECT_STENCIL_ONLY, "no such aspect", "no such aspect"},
		{WEBGPU_FORMAT_DEPTH32FLOAT, WEBGPU_ASPECT_DEPTH_ONLY, "cannot be copied this way", NULL},
		{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_ALL, "one aspect", "one aspect"},
		{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_STENCIL_ONLY, NULL, NULL},
		{WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8, WEBGPU_ASPECT_DEPTH_ONLY, "cannot be copied this way", NULL}
	};
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_place memory;
	struct webgpu_texture_place place;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;
	const struct aspect_case *item;
	size_t index;
	size_t recorded;

	test_open(&fixture);
	fixture.session.features |= WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8;
	device = open_device(1, WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8, 0);
	buffer = make_buffer(device, 4096, BOTH_SIDES);
	memory = place_buffer(buffer, 0, 256, WEBGPU_WHOLE);
	size = extent(4, 4, 1);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		item = &cases[index];
		texture = make_texture(device, WEBGPU_DIMENSION_2D, item->format, 4, 4, 1, 1, 1, BOTH_WAYS);
		place = place_texture(texture, 0, 0, 0, 0, item->aspect);
		recorded = 1;

		encoder = make_encoder(device);
		webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
		expect("an aspect copied into a texture", encoder, item->into, recorded);
		encoder = make_encoder(device);
		webgpu_encoder_copy_texture_to_buffer(encoder, &place, &memory, &size);
		expect("an aspect copied out of a texture", encoder, item->out, recorded);
		release(&texture->object);
	}

	/* A depth or stencil offset steps by 4, even where a texel is one or two bytes. */
	texture = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH16UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	place = place_texture(texture, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	memory = place_buffer(buffer, 2, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &place, &size);
	expect("a depth offset of 2", encoder, "multiple of 4", 0);
	release(&texture->object);
	texture = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_STENCIL8, 4, 4, 1, 1, 1, BOTH_WAYS);
	place = place_texture(texture, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	memory = place_buffer(buffer, 1, 256, WEBGPU_WHOLE);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture_to_buffer(encoder, &place, &memory, &size);
	expect("a stencil offset of 1", encoder, "multiple of 4", 0);
	release(&texture->object);

	release(&buffer->object);
	release(&device->object);
	test_close(&fixture);
}

/* What a device without the core feature refuses of compressed and multisampled textures. */
static void
check_compatibility(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *source;
	struct webgpu_texture *target;
	struct webgpu_texture *many;
	struct webgpu_texture *many_target;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_place memory;
	struct webgpu_texture_place from;
	struct webgpu_texture_place to;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, WEBGPU_FEATURE_COMPRESSION_BC, 1);
	source = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 8, 8, 1, 1, 1, BOTH_WAYS | WEBGPU_TEXTURE_TEXTURE_BINDING);
	target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BC1_RGBA_UNORM, 8, 8, 1, 1, 1, BOTH_WAYS | WEBGPU_TEXTURE_TEXTURE_BINDING);
	many = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, BOTH_WAYS | WEBGPU_TEXTURE_RENDER_ATTACHMENT);
	many_target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, BOTH_WAYS | WEBGPU_TEXTURE_RENDER_ATTACHMENT);
	buffer = make_buffer(device, 4096, BOTH_SIDES);
	memory = place_buffer(buffer, 0, 256, WEBGPU_WHOLE);
	from = place_texture(source, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	size = extent(8, 8, 1);

	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &to, &size);
	expect("into a compressed texture without core", encoder, NULL, 1);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture_to_buffer(encoder, &from, &memory, &size);
	expect("out of a compressed texture without core", encoder, "without the core feature", 0);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("between compressed textures without core", encoder, "without the core feature", 0);
	from = place_texture(many, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(many_target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("between multisampled textures without core", encoder, "without the core feature", 0);

	release(&source->object);
	release(&target->object);
	release(&many->object);
	release(&many_target->object);
	release(&buffer->object);
	release(&device->object);
	test_close(&fixture);
}

/* The rules between two textures. */
static void
check_between_textures(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *linear;
	struct webgpu_texture *encoded;
	struct webgpu_texture *swapped;
	struct webgpu_texture *unread;
	struct webgpu_texture *unwritten;
	struct webgpu_texture *many;
	struct webgpu_texture *many_target;
	struct webgpu_texture *depth;
	struct webgpu_texture *depth_target;
	struct webgpu_texture_place from;
	struct webgpu_texture_place to;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	linear = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 1, BOTH_WAYS);
	encoded = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM_SRGB, 8, 8, 1, 1, 1, BOTH_WAYS);
	swapped = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_BGRA8UNORM, 8, 8, 1, 1, 1, BOTH_WAYS);
	unread = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 1, WEBGPU_TEXTURE_COPY_DST);
	unwritten = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 1, WEBGPU_TEXTURE_COPY_SRC);
	many = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, BOTH_WAYS | WEBGPU_TEXTURE_RENDER_ATTACHMENT);
	many_target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 1, 1, 4, BOTH_WAYS | WEBGPU_TEXTURE_RENDER_ATTACHMENT);
	depth = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 8, 8, 1, 1, 1, BOTH_WAYS);
	depth_target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8, 8, 8, 1, 1, 1, BOTH_WAYS);
	size = extent(8, 8, 1);

	from = place_texture(linear, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(encoded, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("formats that differ by -srgb", encoder, NULL, 1);
	to = place_texture(swapped, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("formats that differ by more", encoder, "cannot be copied to", 0);
	to = place_texture(unwritten, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("a destination without COPY_DST", encoder, "no COPY_DST", 0);
	to = place_texture(linear, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	from = place_texture(unread, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("a source without COPY_SRC", encoder, "no COPY_SRC", 0);
	from = place_texture(many, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("different sample counts", encoder, "sample counts differ", 0);
	to = place_texture(many_target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("between multisampled textures with core", encoder, NULL, 1);

	from = place_texture(depth, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(depth_target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("both aspects of a depth-stencil texture", encoder, NULL, 1);
	from = place_texture(depth, 0, 0, 0, 0, WEBGPU_ASPECT_STENCIL_ONLY);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("only the stencil between textures", encoder, "all the aspects", 0);

	release(&linear->object);
	release(&encoded->object);
	release(&swapped->object);
	release(&unread->object);
	release(&unwritten->object);
	release(&many->object);
	release(&many_target->object);
	release(&depth->object);
	release(&depth_target->object);
	release(&device->object);
	test_close(&fixture);
}

/* A copy within one texture: levels and layers apart, layers meeting, and a 3d level. */
static void
check_overlap(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *layered;
	struct webgpu_texture *volume;
	struct webgpu_texture_place from;
	struct webgpu_texture_place to;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	layered = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 4, 2, 1, BOTH_WAYS);
	volume = make_texture(device, WEBGPU_DIMENSION_3D, WEBGPU_FORMAT_RGBA8UNORM, 8, 8, 8, 2, 1, BOTH_WAYS);
	size = extent(4, 4, 2);

	from = place_texture(layered, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(layered, 1, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("one level into another", encoder, NULL, 1);
	to = place_texture(layered, 0, 0, 0, 2, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("layers next to each other", encoder, NULL, 1);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &to, &from, &size);
	expect("layers next to each other, backwards", encoder, NULL, 1);
	to = place_texture(layered, 0, 4, 4, 1, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("one layer in common", encoder, "overlap", 0);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &to, &from, &size);
	expect("one layer in common, backwards", encoder, "overlap", 0);

	from = place_texture(volume, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(volume, 0, 0, 0, 4, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("a 3d level is one subresource", encoder, "overlap", 0);
	to = place_texture(volume, 1, 0, 0, 0, WEBGPU_ASPECT_ALL);
	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	expect("two 3d levels", encoder, NULL, 1);

	release(&layered->object);
	release(&volume->object);
	release(&device->object);
	test_close(&fixture);
}

/* writeTexture: its refusals, what reaches the backend, and a backend that fails. */
static void
check_write(
	void)
{
	static const uint8_t bytes[64];
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_texture *unwritten;
	struct webgpu_texture *destroyed;
	struct webgpu_texture_write write;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	texture = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, WEBGPU_TEXTURE_COPY_DST);
	unwritten = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, WEBGPU_TEXTURE_COPY_SRC);
	destroyed = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, WEBGPU_TEXTURE_COPY_DST);
	webgpu_texture_destroy(destroyed);
	test_forget_replies(&fixture);

	/* The page's bytes need no alignment: three rows of 16, 8 apart, then 3 bytes on. */
	memset(&write, 0, sizeof(write));
	write.target = place_texture(texture, 0, 0, 1, 0, WEBGPU_ASPECT_ALL);
	write.layout.offset = 3;
	write.layout.row_bytes = 20;
	write.layout.rows = WEBGPU_WHOLE;
	write.size = extent(4, 3, 1);
	write.bytes = 59;
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a write reaches the backend", errors_are(0, NULL) != 0 && fixture.null.texture_writes == 1);
	test_check("with the rows filled in", fixture.null.written.layout.row_bytes == 20 && fixture.null.written.layout.rows == 3);
	test_check("and the aspect decided", fixture.null.written.target.aspects == WEBGPU_ASPECT_COLOR);

	/* The data ends with the last texel of the last row, and no earlier. */
	write.bytes = 58;
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("data one byte short", errors_are(1, "writeTexture") != 0 && fixture.null.texture_writes == 1);
	write.bytes = 59;

	write.target.texture = unwritten;
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a texture without COPY_DST", errors_are(1, "lacks the usage") != 0);
	write.target.texture = destroyed;
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a destroyed texture", errors_are(1, "destroyed") != 0);
	write.target.texture = texture;
	write.size = extent(4, 4, 1);
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a range past the texture", errors_are(1, "outside the level") != 0 && fixture.null.texture_writes == 1);

	/* Nothing to write is not passed on. */
	write.size = extent(0, 0, 1);
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a write of no texel", errors_are(0, NULL) != 0 && fixture.null.texture_writes == 1);

	/* A write the backend cannot do raises an error. */
	write.size = extent(4, 3, 1);
	null_fail(&fixture.null, NULL_WRITE_TEXTURE, 1, EIO);
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a failing write raises", fixture.reply_count == 1);
	test_forget_replies(&fixture);

	webgpu_device_lose(device, 0, "gone");
	test_forget_replies(&fixture);
	write.bytes = 0;
	webgpu_queue_write_texture(device, &write, bytes);
	test_check("a lost device writes and raises nothing", fixture.reply_count == 0 && fixture.null.texture_writes == 1);

	release(&texture->object);
	release(&unwritten->object);
	release(&destroyed->object);
	release(&device->object);
	test_close(&fixture);
}

/* The rules of resolveQuerySet. */
static void
check_resolve(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_query_set *query_set;
	struct webgpu_query_set *foreign;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *unusable;
	struct webgpu_encoder *encoder;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	other = open_device(2, 0, 0);
	query_set = make_query_set(device, 4);
	foreign = make_query_set(other, 4);
	buffer = make_buffer(device, 512, WEBGPU_BUFFER_QUERY_RESOLVE);
	unusable = make_buffer(device, 512, WEBGPU_BUFFER_COPY_DST);
	test_forget_replies(&fixture);

	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 0, 4, buffer, 256);
	expect("all the queries", encoder, NULL, 1);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 3, 0, buffer, 0);
	expect("no query is not recorded", encoder, NULL, 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, foreign, 0, 1, buffer, 0);
	expect("a query set of another device", encoder, "query set cannot be used", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 0, 1, unusable, 0);
	expect("a destination without QUERY_RESOLVE", encoder, "QUERY_RESOLVE", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 4, 0, buffer, 0);
	expect("firstQuery at the count", encoder, "firstQuery", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 3, 2, buffer, 0);
	expect("queries past the end", encoder, "past the end", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 1, HUGE_WORD, buffer, 0);
	expect("a count that would wrap", encoder, "past the end", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 0, 1, buffer, 128);
	expect("an offset not a multiple of 256", encoder, "multiple of 256", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 0, 1, buffer, 512);
	expect("values past the buffer", encoder, "outside the destination", 0);
	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 0, 1, buffer, HUGE_OFFSET);
	expect("an offset of 2^53", encoder, "outside the destination", 0);

	release(&query_set->object);
	release(&foreign->object);
	release(&buffer->object);
	release(&unusable->object);
	release(&device->object);
	release(&other->object);
	test_close(&fixture);
}

/* A texture or a query set destroyed after recording refuses the submit. */
static void
check_destroyed_submit(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *source;
	struct webgpu_texture *target;
	struct webgpu_query_set *query_set;
	struct webgpu_buffer *buffer;
	struct webgpu_texture_place from;
	struct webgpu_texture_place to;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	source = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	query_set = make_query_set(device, 2);
	buffer = make_buffer(device, 512, WEBGPU_BUFFER_QUERY_RESOLVE);
	from = place_texture(source, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	to = place_texture(target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	size = extent(4, 4, 1);

	encoder = make_encoder(device);
	webgpu_encoder_copy_texture(encoder, &from, &to, &size);
	commands = finish(encoder);
	webgpu_texture_destroy(target);
	test_forget_replies(&fixture);
	webgpu_queue_submit(device, &commands, 1);
	test_check("a destroyed texture refuses the submit", errors_are(1, "destroyed") != 0 && fixture.null.serial == 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_encoder_resolve_queries(encoder, query_set, 0, 2, buffer, 0);
	commands = finish(encoder);
	webgpu_query_set_destroy(query_set);
	test_forget_replies(&fixture);
	webgpu_queue_submit(device, &commands, 1);
	test_check("a destroyed query set refuses the submit", errors_are(1, "destroyed") != 0 && fixture.null.serial == 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	release(&source->object);
	release(&target->object);
	release(&query_set->object);
	release(&buffer->object);
	release(&device->object);
	test_close(&fixture);
}

/* The copies and writeTexture through the command stream. */
static void
check_copy_stream(
	void)
{
	struct webgpu_client client;
	struct webgpu_device *device;
	struct webgpu_texture *source;
	struct webgpu_texture *target;
	struct webgpu_query_set *query_set;
	struct webgpu_buffer *buffer;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	struct webgpu_command_copy_texel texel;
	struct webgpu_command_copy_texture between;
	struct webgpu_command_resolve resolve;
	struct webgpu_command_write_texture write;
	struct webgpu_command_finish end;
	const struct webgpu_step *step;

	test_open(&fixture);
	device = open_device(1, 0, 0);
	source = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	query_set = make_query_set(device, 2);
	buffer = make_buffer(device, 4096, BOTH_SIDES | WEBGPU_BUFFER_QUERY_RESOLVE);
	encoder = make_encoder(device);
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_client_init(&client, stream_flush, &fixture);

	memset(&texel, 0, sizeof(texel));
	texel.encoder = encoder;
	texel.buffer = place_buffer(buffer, 0, 256, WEBGPU_WHOLE);
	texel.texture = place_texture(source, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	texel.size = extent(4, 4, 1);
	webgpu_client_put(&client, WEBGPU_OP_COPY_BUFFER_TEXTURE, &texel, sizeof(texel), NULL, 0);
	webgpu_client_put(&client, WEBGPU_OP_COPY_TEXTURE_BUFFER, &texel, sizeof(texel), NULL, 0);

	memset(&between, 0, sizeof(between));
	between.encoder = encoder;
	between.source = texel.texture;
	between.target = place_texture(target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
	between.size = texel.size;
	webgpu_client_put(&client, WEBGPU_OP_COPY_TEXTURE, &between, sizeof(between), NULL, 0);

	memset(&resolve, 0, sizeof(resolve));
	resolve.encoder = encoder;
	resolve.query_set = query_set;
	resolve.target = buffer;
	resolve.count = 2;
	webgpu_client_put(&client, WEBGPU_OP_RESOLVE_QUERIES, &resolve, sizeof(resolve), NULL, 0);

	memset(&end, 0, sizeof(end));
	end.encoder = encoder;
	end.commands = commands;
	webgpu_client_put(&client, WEBGPU_OP_ENCODER_FINISH, &end, sizeof(end), NULL, 0);

	memset(&write, 0, sizeof(write));
	write.device = device;
	write.write.target = texel.texture;
	write.write.layout.row_bytes = 16;
	write.write.layout.rows = WEBGPU_WHOLE;
	write.write.size = texel.size;
	write.data.bytes = malloc(64);
	write.data.size = 64;
	if (write.data.bytes != NULL)
		memset(write.data.bytes, 7, 64);
	webgpu_client_put(&client, WEBGPU_OP_WRITE_TEXTURE, &write, sizeof(write), NULL, 0);
	webgpu_client_flush(&client);

	test_check("the stream raises nothing", errors_are(0, NULL) != 0);
	test_check("the stream recorded four commands", commands->object.invalid == 0 && commands->steps.steps.count == 4);
	if (commands->steps.steps.count == 4) {
		step = wb_vector_at(&commands->steps.steps, 1);
		test_check("the second is out of the texture", step->kind == WEBGPU_STEP_COPY_TEXTURE_BUFFER);
		step = wb_vector_at(&commands->steps.steps, 3);
		test_check("the fourth is the resolve", step->kind == WEBGPU_STEP_RESOLVE_QUERIES && step->u.resolve.count == 2);
	}

	test_check("the write reached the backend with the block's size", fixture.null.texture_writes == 1 && fixture.null.written.bytes == 64);

	webgpu_client_release_object(&client, &commands->object);
	webgpu_client_release_object(&client, &encoder->recorder.object);
	webgpu_client_flush(&client);
	webgpu_client_finish(&client);
	release(&source->object);
	release(&target->object);
	release(&query_set->object);
	release(&buffer->object);
	release(&device->object);
	test_close(&fixture);
}

/* Runs the chunks of the stream on the spot. */
static void
stream_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct test_fixture *run;
	struct webgpu_chunk *next;

	run = context;
	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&run->session, chunks);
	}

	if (failed != 0)
		webgpu_session_lose(&run->session, "the client failed");
}

/* Fails each allocation in turn through copies and their submit; nothing may leak or crash. */
static void
check_copy_memory(
	void)
{
	long countdown;
	int pending;

	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		test_open(&fixture);
		test_allocation_fail(countdown);
		run_copy_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_close(&fixture);
		if (pending != 0)
			return;
	}

	test_check("the copy sweep reaches its end", 0);
}

/* Records each copy, finishes and submits; every step may fail for want of memory. */
static void
run_copy_scenario(
	void)
{
	struct webgpu_device *device;
	struct webgpu_texture *source;
	struct webgpu_texture *target;
	struct webgpu_query_set *query_set;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_place memory;
	struct webgpu_texture_place from;
	struct webgpu_texture_place to;
	struct webgpu_extent size;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	device = open_device(1, 0, 0);
	if (device == NULL)
		return;

	source = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	target = make_texture(device, WEBGPU_DIMENSION_2D, WEBGPU_FORMAT_RGBA8UNORM, 4, 4, 1, 1, 1, BOTH_WAYS);
	query_set = make_query_set(device, 2);
	buffer = make_buffer(device, 4096, BOTH_SIDES | WEBGPU_BUFFER_QUERY_RESOLVE);
	encoder = make_encoder(device);
	size = extent(4, 4, 1);
	if (encoder != NULL && source != NULL && target != NULL && query_set != NULL && buffer != NULL) {
		memory = place_buffer(buffer, 0, 256, WEBGPU_WHOLE);
		from = place_texture(source, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
		to = place_texture(target, 0, 0, 0, 0, WEBGPU_ASPECT_ALL);
		webgpu_encoder_copy_buffer_to_texture(encoder, &memory, &from, &size);
		webgpu_encoder_copy_texture(encoder, &from, &to, &size);
		webgpu_encoder_copy_texture_to_buffer(encoder, &to, &memory, &size);
		webgpu_encoder_resolve_queries(encoder, query_set, 0, 2, buffer, 0);
		commands = finish(encoder);
		if (commands != NULL) {
			webgpu_queue_submit(device, &commands, 1);
			release(&commands->object);
		}
	}

	if (encoder != NULL)
		release(&encoder->recorder.object);
	if (source != NULL)
		release(&source->object);
	if (target != NULL)
		release(&target->object);
	if (query_set != NULL)
		release(&query_set->object);
	if (buffer != NULL)
		release(&buffer->object);
	release(&device->object);
}
