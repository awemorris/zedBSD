/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies of a command encoder that name a texture: copyBufferToTexture,
 * copyTextureToBuffer and copyTextureToTexture, and the rules of a copy
 * between a texture and linear memory, which writeTexture shares.
 *
 * The shape of the region is checked by texture.c; here are the objects, their
 * usages, the aspects and the overlap of two regions of one texture.  A copy of
 * nothing is checked like any other and then not recorded.
 */

#include "webgpu/copy.h"

#include "webgpu/buffer.h"
#include "webgpu/encoder.h"
#include "webgpu/format.h"
#include "webgpu/texture-object.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* What a depth or stencil format's offset in a buffer steps by. */
#define WEBGPU_DEPTH_OFFSET_STEP	4U

static void webgpu_texel_copy_record(struct webgpu_encoder *encoder, struct webgpu_step *step, uint32_t texture_usage, uint32_t buffer_usage, const char *command);
static int webgpu_texel_buffer_check(const struct webgpu_device *device, const struct webgpu_buffer *buffer, uint32_t usage, char *text, size_t room);
static int webgpu_texture_place_check(const struct webgpu_device *device, struct webgpu_texture_place *place, const struct webgpu_extent *size, char *text, size_t room);
static int webgpu_textures_check(const struct webgpu_device *device, struct webgpu_step *step, char *text, size_t room);
static int webgpu_textures_pair_check(const struct webgpu_device *device, const struct webgpu_step *step, char *text, size_t room);
static int webgpu_textures_overlap(const struct webgpu_step *step);
static int webgpu_extent_empty(const struct webgpu_extent *size);

/*
 * Checks a copy between a texture and linear memory of available bytes: the
 * texture side, its usage (COPY_SRC or COPY_DST), the one aspect it names and
 * how the bytes lie.  aligned is 0 for the page's bytes of writeTexture, which
 * may start and step anywhere.
 *
 * 0 with the aspect in texture->aspects and the steps left out put into
 * layout, or EINVAL with what is wrong in text.
 */
int
webgpu_texel_check(
	const struct webgpu_device *device,
	struct webgpu_texture_place *texture,
	struct webgpu_layout *layout,
	const struct webgpu_extent *size,
	uint64_t available,
	uint32_t usage,
	int aligned,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	const struct webgpu_texture *object;
	uint32_t abilities;
	uint32_t needed_ability;
	uint32_t block_width;
	uint32_t block_height;
	uint32_t block_bytes;
	uint64_t needed;
	int error;

	/* The place in the texture. */
	error = webgpu_texture_place_check(device, texture, size, text, room);
	if (error != 0)
		return error;

	/* A multisampled texture has no bytes a copy can name. */
	object = texture->texture;
	if (object->shape.samples != 1) {
		snprintf(text, room, "a multisampled texture cannot be copied with a buffer");
		return EINVAL;
	}

	if ((object->shape.usage & usage) == 0) {
		snprintf(text, room, "the texture lacks the usage the copy needs");
		return EINVAL;
	}

	/* One aspect, since the bytes of two do not lie together. */
	if (texture->aspects != WEBGPU_ASPECT_COLOR && texture->aspects != WEBGPU_ASPECT_DEPTH && texture->aspects != WEBGPU_ASPECT_STENCIL) {
		snprintf(text, room, "the aspect must name one aspect of the texture");
		return EINVAL;
	}

	/* The blocks of the bytes of that aspect. */
	info = webgpu_format_info(object->shape.format);
	block_width = info->block_width;
	block_height = info->block_height;
	block_bytes = info->block_bytes;
	if (texture->aspects == WEBGPU_ASPECT_STENCIL)
		block_bytes = 1;

	/* The depth of a format may be copied only one way, or not at all. */
	if (texture->aspects == WEBGPU_ASPECT_DEPTH) {
		abilities = webgpu_format_abilities(object->shape.format, device->features);
		needed_ability = WEBGPU_CAN_COPY_DEPTH_IN;
		if (usage == WEBGPU_TEXTURE_COPY_SRC)
			needed_ability = WEBGPU_CAN_COPY_DEPTH_OUT;
		if ((abilities & needed_ability) == 0) {
			snprintf(text, room, "the depth of %s cannot be copied this way", info->name);
			return EINVAL;
		}

		block_bytes = info->depth_bytes;
	}

	/* A depth or stencil format's offset steps by 4 in a buffer. */
	if (aligned != 0 && info->aspects != WEBGPU_ASPECT_COLOR && (layout->offset % WEBGPU_DEPTH_OFFSET_STEP) != 0) {
		snprintf(text, room, "offset (%llu) is not a multiple of 4", (unsigned long long)layout->offset);
		return EINVAL;
	}

	/* How the bytes lie, and whether the memory holds them. */
	error = webgpu_copy_layout_check(layout, block_width, block_height, block_bytes, size, available, aligned, &needed, text, room);
	if (error != 0)
		return error;

	/* The steps the page left out are the least there can be. */
	if (layout->row_bytes == WEBGPU_WHOLE)
		layout->row_bytes = size->width / block_width * block_bytes;
	if (layout->rows == WEBGPU_WHOLE)
		layout->rows = size->height / block_height;

	/* Succeeded: the copy may be made. */
	return 0;
}

/*
 * Records copyBufferToTexture.
 */
void
webgpu_encoder_copy_buffer_to_texture(
	struct webgpu_encoder *encoder,
	const struct webgpu_buffer_place *source,
	const struct webgpu_texture_place *target,
	const struct webgpu_extent *size)
{
	struct webgpu_step step;
	int open;

	/* The state of the encoder decides first. */
	open = webgpu_recorder_open(&encoder->recorder);
	if (open == 0)
		return;

	/* The command as it will be recorded. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_COPY_BUFFER_TEXTURE;
	step.u.texel.buffer = *source;
	step.u.texel.texture = *target;
	step.u.texel.size = *size;

	/* The buffer is read and the texture written. */
	webgpu_texel_copy_record(encoder, &step, WEBGPU_TEXTURE_COPY_DST, WEBGPU_BUFFER_COPY_SRC, "copyBufferToTexture");
}

/*
 * Records copyTextureToBuffer.
 */
void
webgpu_encoder_copy_texture_to_buffer(
	struct webgpu_encoder *encoder,
	const struct webgpu_texture_place *source,
	const struct webgpu_buffer_place *target,
	const struct webgpu_extent *size)
{
	struct webgpu_step step;
	int open;

	/* The state of the encoder decides first. */
	open = webgpu_recorder_open(&encoder->recorder);
	if (open == 0)
		return;

	/* The command as it will be recorded. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_COPY_TEXTURE_BUFFER;
	step.u.texel.buffer = *target;
	step.u.texel.texture = *source;
	step.u.texel.size = *size;

	/* The texture is read and the buffer written. */
	webgpu_texel_copy_record(encoder, &step, WEBGPU_TEXTURE_COPY_SRC, WEBGPU_BUFFER_COPY_DST, "copyTextureToBuffer");
}

/*
 * Records copyTextureToTexture.
 */
void
webgpu_encoder_copy_texture(
	struct webgpu_encoder *encoder,
	const struct webgpu_texture_place *source,
	const struct webgpu_texture_place *target,
	const struct webgpu_extent *size)
{
	struct webgpu_step step;
	char text[WEBGPU_ERROR_ROOM];
	int open;
	int empty;
	int error;

	/* The state of the encoder decides first. */
	open = webgpu_recorder_open(&encoder->recorder);
	if (open == 0)
		return;

	/* The command as it will be recorded. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_COPY_TEXTURE;
	step.u.textures.source = *source;
	step.u.textures.target = *target;
	step.u.textures.size = *size;

	/* The rules of copyTextureToTexture. */
	error = webgpu_textures_check(encoder->recorder.object.device, &step, text, sizeof(text));
	if (error != 0) {
		webgpu_recorder_fail(&encoder->recorder, "copyTextureToTexture: %s", text);
		return;
	}

	/* A copy of nothing does nothing. */
	empty = webgpu_extent_empty(size);
	if (empty != 0)
		return;

	/* The list holds both textures and takes the command. */
	error = webgpu_steps_use(&encoder->steps, &source->texture->object);
	if (error == 0)
		error = webgpu_steps_use(&encoder->steps, &target->texture->object);
	if (error == 0)
		error = webgpu_steps_add(&encoder->steps, &step);
	if (error != 0)
		webgpu_recorder_fail(&encoder->recorder, "copyTextureToTexture: out of memory");
}

/* Checks a copy between a buffer and a texture and records it. */
static void
webgpu_texel_copy_record(
	struct webgpu_encoder *encoder,
	struct webgpu_step *step,
	uint32_t texture_usage,
	uint32_t buffer_usage,
	const char *command)
{
	const struct webgpu_device *device;
	const struct webgpu_format_info *info;
	struct webgpu_buffer *buffer;
	char text[WEBGPU_ERROR_ROOM];
	int empty;
	int error;

	/* The buffer side, then the texture side and the bytes of the buffer. */
	device = encoder->recorder.object.device;
	buffer = step->u.texel.buffer.buffer;
	error = webgpu_texel_buffer_check(device, buffer, buffer_usage, text, sizeof(text));
	if (error == 0)
		error = webgpu_texel_check(device, &step->u.texel.texture, &step->u.texel.buffer.layout, &step->u.texel.size, buffer->size, texture_usage, 1, text, sizeof(text));
	if (error != 0) {
		webgpu_recorder_fail(&encoder->recorder, "%s: %s", command, text);
		return;
	}

	/* A compatibility device does not copy a compressed texture into a buffer. */
	info = webgpu_format_info(step->u.texel.texture.texture->shape.format);
	if (texture_usage == WEBGPU_TEXTURE_COPY_SRC && (device->features & WEBGPU_FEATURE_CORE) == 0 && info->block_width != 1) {
		webgpu_recorder_fail(&encoder->recorder, "%s: compressed textures cannot be copied without the core feature", command);
		return;
	}

	/* A copy of nothing does nothing. */
	empty = webgpu_extent_empty(&step->u.texel.size);
	if (empty != 0)
		return;

	/* The list holds the buffer and the texture and takes the command. */
	error = webgpu_steps_use(&encoder->steps, &buffer->object);
	if (error == 0)
		error = webgpu_steps_use(&encoder->steps, &step->u.texel.texture.texture->object);
	if (error == 0)
		error = webgpu_steps_add(&encoder->steps, step);
	if (error != 0)
		webgpu_recorder_fail(&encoder->recorder, "%s: out of memory", command);
}

/* Checks the buffer of a copy with a texture: valid, and made for its side of the copy. */
static int
webgpu_texel_buffer_check(
	const struct webgpu_device *device,
	const struct webgpu_buffer *buffer,
	uint32_t usage,
	char *text,
	size_t room)
{
	int usable;

	/* A valid buffer of the encoder's device. */
	usable = webgpu_object_usable(&buffer->object, device);
	if (usable == 0) {
		snprintf(text, room, "the buffer cannot be used with this encoder");
		return EINVAL;
	}

	if ((buffer->usage & usage) == 0) {
		snprintf(text, room, "the buffer lacks the usage the copy needs");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks a region of a texture that a copy names, and puts the aspects its word means into the place. */
static int
webgpu_texture_place_check(
	const struct webgpu_device *device,
	struct webgpu_texture_place *place,
	const struct webgpu_extent *size,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	const struct webgpu_texture *texture;
	int usable;
	int error;

	/* A valid texture of the encoder's device. */
	texture = place->texture;
	usable = webgpu_object_usable(&texture->object, device);
	if (usable == 0) {
		snprintf(text, room, "the texture cannot be used with this device");
		return EINVAL;
	}

	/* The level, the blocks and the range. */
	error = webgpu_copy_place_check(&texture->shape, place->level, &place->origin, size, text, room);
	if (error != 0)
		return error;

	/* The aspects the page's word names, of those the format has. */
	info = webgpu_format_info(texture->shape.format);
	place->aspects = info->aspects;
	if (place->aspect == WEBGPU_ASPECT_STENCIL_ONLY)
		place->aspects &= WEBGPU_ASPECT_STENCIL;
	if (place->aspect == WEBGPU_ASPECT_DEPTH_ONLY)
		place->aspects &= WEBGPU_ASPECT_DEPTH;

	if (place->aspects == 0) {
		snprintf(text, room, "the format %s has no such aspect", info->name);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the two sides of a copy between textures and their pairing. */
static int
webgpu_textures_check(
	const struct webgpu_device *device,
	struct webgpu_step *step,
	char *text,
	size_t room)
{
	const struct webgpu_texture *source;
	const struct webgpu_texture *target;
	int error;

	/* The source and its usage. */
	error = webgpu_texture_place_check(device, &step->u.textures.source, &step->u.textures.size, text, room);
	if (error != 0)
		return error;

	source = step->u.textures.source.texture;
	if ((source->shape.usage & WEBGPU_TEXTURE_COPY_SRC) == 0) {
		snprintf(text, room, "the source has no COPY_SRC usage");
		return EINVAL;
	}

	/* The destination and its usage. */
	error = webgpu_texture_place_check(device, &step->u.textures.target, &step->u.textures.size, text, room);
	if (error != 0)
		return error;

	target = step->u.textures.target.texture;
	if ((target->shape.usage & WEBGPU_TEXTURE_COPY_DST) == 0) {
		snprintf(text, room, "the destination has no COPY_DST usage");
		return EINVAL;
	}

	/* What the two ask of each other. */
	error = webgpu_textures_pair_check(device, step, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the copy may be recorded. */
	return 0;
}

/* Checks what a copy between textures asks of the two textures together. */
static int
webgpu_textures_pair_check(
	const struct webgpu_device *device,
	const struct webgpu_step *step,
	char *text,
	size_t room)
{
	const struct webgpu_texture *source;
	const struct webgpu_texture *target;
	const struct webgpu_format_info *source_info;
	const struct webgpu_format_info *target_info;
	int overlap;

	/* The two textures and what is known of their formats. */
	source = step->u.textures.source.texture;
	target = step->u.textures.target.texture;
	source_info = webgpu_format_info(source->shape.format);
	target_info = webgpu_format_info(target->shape.format);

	/* The same number of samples, and formats that differ at most by -srgb. */
	if (source->shape.samples != target->shape.samples) {
		snprintf(text, room, "the sample counts differ (%u and %u)", source->shape.samples, target->shape.samples);
		return EINVAL;
	}

	if (source_info->unencoded != target_info->unencoded) {
		snprintf(text, room, "%s cannot be copied to %s", source_info->name, target_info->name);
		return EINVAL;
	}

	/* Every aspect goes, on both sides. */
	if (step->u.textures.source.aspects != source_info->aspects || step->u.textures.target.aspects != target_info->aspects) {
		snprintf(text, room, "a copy between textures names all the aspects");
		return EINVAL;
	}

	/* A texture cannot be read and written in the same place. */
	overlap = webgpu_textures_overlap(step);
	if (overlap != 0) {
		snprintf(text, room, "the source and the destination overlap in one texture");
		return EINVAL;
	}

	/* A compatibility device copies neither compressed nor multisampled textures this way. */
	if ((device->features & WEBGPU_FEATURE_CORE) == 0 && (source_info->block_width != 1 || source->shape.samples != 1)) {
		snprintf(text, room, "compressed and multisampled textures cannot be copied without the core feature");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether the two sides of a copy name a subresource of one texture in common. */
static int
webgpu_textures_overlap(
	const struct webgpu_step *step)
{
	const struct webgpu_texture_place *source;
	const struct webgpu_texture_place *target;
	uint32_t layers;

	/* The two places. */
	source = &step->u.textures.source;
	target = &step->u.textures.target;

	/* Different textures or levels share nothing. */
	if (source->texture != target->texture || source->level != target->level)
		return 0;

	/* Only a 2d texture has layers to keep apart; a level of the others is one subresource. */
	if (source->texture->shape.dimension != WEBGPU_DIMENSION_2D)
		return 1;

	/* Two ranges of layers meet when each starts before the other ends. */
	layers = step->u.textures.size.layers;
	if ((uint64_t)source->origin.layers >= (uint64_t)target->origin.layers + layers)
		return 0;
	if ((uint64_t)target->origin.layers >= (uint64_t)source->origin.layers + layers)
		return 0;

	/* They share a layer. */
	return 1;
}

/* Tells whether a size has no texels. */
static int
webgpu_extent_empty(
	const struct webgpu_extent *size)
{
	/* Any side of zero leaves nothing. */
	if (size->width == 0 || size->height == 0 || size->layers == 0)
		return 1;

	/* There are texels. */
	return 0;
}
