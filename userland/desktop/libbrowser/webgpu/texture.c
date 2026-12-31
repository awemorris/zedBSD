/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of a texture's creation, of its views, and of the regions of a
 * texture and a buffer that a copy names.
 *
 * Each check reports the first rule broken, in the order of the rules, with the
 * values in its text.
 */

#include "webgpu/texture.h"

#include <errno.h>
#include <stdio.h>

static int webgpu_texture_values_check(const struct webgpu_texture_shape *shape, uint32_t features, char *text, size_t room);
static int webgpu_texture_1d_check(const struct webgpu_texture_shape *shape, const struct webgpu_limits *limits, char *text, size_t room);
static int webgpu_texture_2d_check(const struct webgpu_texture_shape *shape, const struct webgpu_limits *limits, char *text, size_t room);
static int webgpu_texture_3d_check(const struct webgpu_texture_shape *shape, const struct webgpu_limits *limits, char *text, size_t room);
static int webgpu_texture_blocks_check(const struct webgpu_texture_shape *shape, char *text, size_t room);
static int webgpu_texture_multisample_check(const struct webgpu_texture_shape *shape, uint32_t features, char *text, size_t room);
static int webgpu_texture_usage_check(const struct webgpu_texture_shape *shape, uint32_t features, char *text, size_t room);
static int webgpu_texture_transient_check(const struct webgpu_texture_shape *shape, char *text, size_t room);
static int webgpu_texture_view_formats_check(const struct webgpu_texture_shape *shape, uint32_t features, char *text, size_t room);
static void webgpu_view_defaults(const struct webgpu_texture_shape *texture, struct webgpu_view_shape *view);
static enum webgpu_format webgpu_aspect_format(enum webgpu_format format, enum webgpu_aspect aspect);
static int webgpu_view_format_check(const struct webgpu_texture_shape *texture, const struct webgpu_view_shape *view, char *text, size_t room);
static int webgpu_view_range_check(const struct webgpu_texture_shape *texture, const struct webgpu_view_shape *view, char *text, size_t room);
static int webgpu_view_dimension_check(const struct webgpu_texture_shape *texture, const struct webgpu_view_shape *view, uint32_t features, char *text, size_t room);
static int webgpu_view_usage_check(const struct webgpu_texture_shape *texture, const struct webgpu_view_shape *view, uint32_t features, char *text, size_t room);
static uint32_t webgpu_level_length(uint32_t length, uint32_t level);
static uint32_t webgpu_block_round_up(uint32_t length, uint32_t block);
static int webgpu_copy_strides_check(const struct webgpu_layout *layout, uint32_t block_bytes, uint32_t blocks_wide, uint32_t blocks_high, uint32_t layers, int aligned, char *text, size_t room);
static int webgpu_copy_needed(const struct webgpu_layout *layout, uint32_t block_bytes, uint32_t blocks_wide, uint32_t blocks_high, uint32_t layers, uint64_t *needed);
static int webgpu_add(uint64_t first, uint64_t second, uint64_t *sum);
static int webgpu_multiply(uint64_t first, uint64_t second, uint64_t *product);

/*
 * Checks the description of a texture to be made, under the limits and the
 * features of a device.
 */
int
webgpu_texture_check(
	const struct webgpu_texture_shape *shape,
	const struct webgpu_limits *limits,
	uint32_t features,
	char *text,
	size_t room)
{
	int error;

	/* The format, the usage and the counts by themselves. */
	error = webgpu_texture_values_check(shape, features, text, room);
	if (error != 0)
		return error;

	/* The size under the limits of the dimension. */
	switch (shape->dimension) {
	case WEBGPU_DIMENSION_1D:
		error = webgpu_texture_1d_check(shape, limits, text, room);
		break;
	case WEBGPU_DIMENSION_2D:
		error = webgpu_texture_2d_check(shape, limits, text, room);
		break;
	default:
		error = webgpu_texture_3d_check(shape, limits, text, room);
		break;
	}

	if (error != 0)
		return error;

	/* The blocks of the format and the number of levels. */
	error = webgpu_texture_blocks_check(shape, text, room);
	if (error != 0)
		return error;

	/* What four samples add. */
	error = webgpu_texture_multisample_check(shape, features, text, room);
	if (error != 0)
		return error;

	/* What the usage asks of the format. */
	error = webgpu_texture_usage_check(shape, features, text, room);
	if (error != 0)
		return error;

	/* The formats it may be viewed in. */
	error = webgpu_texture_view_formats_check(shape, features, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the texture may be made. */
	return 0;
}

/*
 * Puts the defaults of a view of a texture that webgpu_texture_check accepted
 * into view, and checks it.
 *
 * On a refusal view is left as it was.
 */
int
webgpu_view_resolve(
	const struct webgpu_texture_shape *texture,
	struct webgpu_view_shape *view,
	uint32_t features,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	struct webgpu_view_shape resolved;
	int error;

	/* The dimension and the aspect must be ones there are. */
	if (view->dimension > WEBGPU_VIEW_3D) {
		snprintf(text, room, "the view dimension (%d) is unknown", (int)view->dimension);
		return EINVAL;
	}

	if (view->aspect > WEBGPU_ASPECT_DEPTH_ONLY) {
		snprintf(text, room, "the aspect (%d) is unknown", (int)view->aspect);
		return EINVAL;
	}

	/* A texture without a format has no views. */
	info = webgpu_format_info(texture->format);
	if (info == NULL) {
		snprintf(text, room, "the texture has no format");
		return EINVAL;
	}

	/* Fills in what was left out. */
	resolved = *view;
	webgpu_view_defaults(texture, &resolved);

	/* The aspect and the format. */
	error = webgpu_view_format_check(texture, &resolved, text, room);
	if (error != 0)
		return error;

	/* The levels and the layers, and then their number for the dimension. */
	error = webgpu_view_range_check(texture, &resolved, text, room);
	if (error != 0)
		return error;
	error = webgpu_view_dimension_check(texture, &resolved, features, text, room);
	if (error != 0)
		return error;

	/* The usage of the view. */
	error = webgpu_view_usage_check(texture, &resolved, features, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the view holds its defaults. */
	*view = resolved;
	return 0;
}

/*
 * Reports the size of one level of a texture: the logical size, or with
 * physical not 0 the size rounded up to whole blocks.
 */
void
webgpu_level_size(
	const struct webgpu_texture_shape *shape,
	uint32_t level,
	int physical,
	struct webgpu_extent *size)
{
	const struct webgpu_format_info *info;

	/* A 1d texture's height and a 2d texture's layers are not divided. */
	size->width = webgpu_level_length(shape->size.width, level);
	size->height = shape->size.height;
	if (shape->dimension != WEBGPU_DIMENSION_1D)
		size->height = webgpu_level_length(shape->size.height, level);
	size->layers = shape->size.layers;
	if (shape->dimension == WEBGPU_DIMENSION_3D)
		size->layers = webgpu_level_length(shape->size.layers, level);

	/* The logical size is asked for. */
	if (physical == 0)
		return;

	/* The physical size covers whole blocks. */
	info = webgpu_format_info(shape->format);
	if (info == NULL)
		return;

	size->width = webgpu_block_round_up(size->width, info->block_width);
	size->height = webgpu_block_round_up(size->height, info->block_height);
}

/*
 * Reports how many levels a texture of a size can have.
 */
uint32_t
webgpu_level_most(
	enum webgpu_dimension dimension,
	const struct webgpu_extent *size)
{
	uint32_t largest;
	uint32_t levels;

	/* A 1d texture has one level. */
	if (dimension == WEBGPU_DIMENSION_1D)
		return 1;

	/* The longest side halves to the last level; only a 3d one has a depth. */
	largest = size->width;
	if (size->height > largest)
		largest = size->height;
	if (dimension == WEBGPU_DIMENSION_3D && size->layers > largest)
		largest = size->layers;

	/* Counts the halvings down to one. */
	for (levels = 0; largest > 0; levels++)
		largest >>= 1;

	/* The number of levels. */
	return levels;
}

/*
 * Checks a region of one level of a texture that a copy names.
 *
 * The level must exist, the origin and size must be whole blocks inside the
 * physical size of the level, and a depth, stencil or multisampled texture is
 * copied whole in width and height (any layers of it).
 */
int
webgpu_copy_place_check(
	const struct webgpu_texture_shape *shape,
	uint32_t level,
	const struct webgpu_extent *origin,
	const struct webgpu_extent *size,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	struct webgpu_extent bounds;
	int whole;

	/* The format gives the blocks. */
	info = webgpu_format_info(shape->format);
	if (info == NULL) {
		snprintf(text, room, "the texture has no format");
		return EINVAL;
	}

	/* A level there is. */
	if (level >= shape->levels) {
		snprintf(text, room, "mipLevel (%u) is not below the level count (%u)", level, shape->levels);
		return EINVAL;
	}

	/* The origin and the size are whole blocks. */
	if (origin->width % info->block_width != 0 ||
	    origin->height % info->block_height != 0 ||
	    size->width % info->block_width != 0 ||
	    size->height % info->block_height != 0) {
		snprintf(text, room, "origin (%u, %u) and size (%u by %u) are not multiples of the %ux%u blocks of %s",
			 origin->width, origin->height, size->width, size->height, info->block_width, info->block_height,
			 info->name);
		return EINVAL;
	}

	/* Inside the level, counted in 64 bits so that no sum wraps. */
	webgpu_level_size(shape, level, 1, &bounds);
	if ((uint64_t)origin->width + size->width > bounds.width ||
	    (uint64_t)origin->height + size->height > bounds.height ||
	    (uint64_t)origin->layers + size->layers > bounds.layers) {
		snprintf(text, room, "the copy (origin %u, %u, %u and size %u by %u by %u) is outside the level (%u by %u by %u)",
			 origin->width, origin->height, origin->layers, size->width, size->height, size->layers, bounds.width,
			 bounds.height, bounds.layers);
		return EINVAL;
	}

	/* A depth, stencil or multisampled texture takes its whole width and height. */
	whole = 0;
	if (info->aspects != WEBGPU_ASPECT_COLOR || shape->samples > 1)
		whole = 1;
	if (!whole)
		return 0;

	if (origin->width != 0 ||
	    origin->height != 0 ||
	    size->width != bounds.width ||
	    size->height != bounds.height) {
		snprintf(text, room, "a depth, stencil or multisampled texture is copied whole: %u by %u at %u, %u of %u by %u",
			 size->width, size->height, origin->width, origin->height, bounds.width, bounds.height);
		return EINVAL;
	}

	/* Succeeded: the whole width and height. */
	return 0;
}

/*
 * Checks how the bytes of a copy of size texels lie in a buffer of available
 * bytes, and reports the bytes it needs from the offset.
 *
 * aligned is 0 for a write from the program's own memory, which may start and
 * step anywhere.  A depth or stencil format's offset is also checked against 4
 * by the caller.
 */
int
webgpu_copy_layout_check(
	const struct webgpu_layout *layout,
	uint32_t block_width,
	uint32_t block_height,
	uint32_t block_bytes,
	const struct webgpu_extent *size,
	uint64_t available,
	int aligned,
	uint64_t *needed,
	char *text,
	size_t room)
{
	uint64_t bytes;
	uint64_t end;
	uint32_t blocks_wide;
	uint32_t blocks_high;
	int error;

	/* A format with no bytes to a block cannot be copied. */
	if (block_width == 0 || block_height == 0 || block_bytes == 0) {
		snprintf(text, room, "the format cannot be copied");
		return EINVAL;
	}

	/* The size is made of whole blocks. */
	if (size->width % block_width != 0) {
		snprintf(text, room, "width (%u) is not a multiple of the block width (%u)", size->width, block_width);
		return EINVAL;
	}

	if (size->height % block_height != 0) {
		snprintf(text, room, "height (%u) is not a multiple of the block height (%u)", size->height, block_height);
		return EINVAL;
	}

	/* The copy counted in blocks. */
	blocks_wide = size->width / block_width;
	blocks_high = size->height / block_height;

	/* The offset and the steps between rows and images. */
	error = webgpu_copy_strides_check(layout, block_bytes, blocks_wide, blocks_high, size->layers, aligned, text, room);
	if (error != 0)
		return error;

	/* The bytes the copy takes. */
	error = webgpu_copy_needed(layout, block_bytes, blocks_wide, blocks_high, size->layers, &bytes);
	if (error != 0) {
		snprintf(text, room, "the bytes of the copy do not fit in 64 bits");
		return error;
	}

	/* The buffer holds them from the offset. */
	error = webgpu_add(layout->offset, bytes, &end);
	if (error != 0 || end > available) {
		snprintf(text, room, "the copy needs %llu bytes from offset %llu, and the buffer holds %llu",
			 (unsigned long long)bytes, (unsigned long long)layout->offset, (unsigned long long)available);
		return EINVAL;
	}

	/* Succeeded: the caller learns the bytes the copy takes. */
	*needed = bytes;
	return 0;
}

/* Checks the format, the usage and the counts of a texture by themselves. */
static int
webgpu_texture_values_check(
	const struct webgpu_texture_shape *shape,
	uint32_t features,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	int allowed;

	/* The format must be one the device may use. */
	info = webgpu_format_info(shape->format);
	if (info == NULL) {
		snprintf(text, room, "there is no such texture format");
		return EINVAL;
	}

	allowed = webgpu_format_allowed(shape->format, features);
	if (!allowed) {
		snprintf(text, room, "the format %s needs a feature that is not enabled", info->name);
		return EINVAL;
	}

	/* Some usage, and only known ones. */
	if (shape->usage == 0) {
		snprintf(text, room, "usage is 0");
		return EINVAL;
	}

	if ((shape->usage & ~(uint32_t)WEBGPU_TEXTURE_USAGES) != 0) {
		snprintf(text, room, "usage (0x%x) has unknown bits", shape->usage);
		return EINVAL;
	}

	/* No side, level or sample count is zero. */
	if (shape->size.width == 0 ||
	    shape->size.height == 0 ||
	    shape->size.layers == 0) {
		snprintf(text, room, "size (%u by %u by %u) has a zero", shape->size.width, shape->size.height, shape->size.layers);
		return EINVAL;
	}

	if (shape->levels == 0) {
		snprintf(text, room, "mipLevelCount is 0");
		return EINVAL;
	}

	if (shape->samples != 1 && shape->samples != 4) {
		snprintf(text, room, "sampleCount (%u) is not 1 or 4", shape->samples);
		return EINVAL;
	}

	/* The dimension is one of the three. */
	if (shape->dimension != WEBGPU_DIMENSION_1D &&
	    shape->dimension != WEBGPU_DIMENSION_2D &&
	    shape->dimension != WEBGPU_DIMENSION_3D) {
		snprintf(text, room, "the texture dimension (%d) is unknown", (int)shape->dimension);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the size and the kind of a 1d texture. */
static int
webgpu_texture_1d_check(
	const struct webgpu_texture_shape *shape,
	const struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;

	/* One row, within the 1d limit. */
	if (shape->size.width > limits->max_texture_dimension_1d) {
		snprintf(text, room, "width (%u) is larger than maxTextureDimension1D (%u)", shape->size.width,
			 limits->max_texture_dimension_1d);
		return EINVAL;
	}

	if (shape->size.height != 1) {
		snprintf(text, room, "a 1d texture has a height of %u, not 1", shape->size.height);
		return EINVAL;
	}

	if (shape->size.layers != 1) {
		snprintf(text, room, "a 1d texture has %u layers, not 1", shape->size.layers);
		return EINVAL;
	}

	/* Neither samples nor levels. */
	if (shape->samples != 1) {
		snprintf(text, room, "a 1d texture cannot have a sampleCount of %u", shape->samples);
		return EINVAL;
	}

	if (shape->levels != 1) {
		snprintf(text, room, "a 1d texture cannot have a mipLevelCount of %u", shape->levels);
		return EINVAL;
	}

	/* Only a color format of single texels, and nothing draws into it. */
	info = webgpu_format_info(shape->format);
	if (info->block_width != 1 || info->aspects != WEBGPU_ASPECT_COLOR) {
		snprintf(text, room, "a 1d texture cannot be %s", info->name);
		return EINVAL;
	}

	if ((shape->usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) != 0) {
		snprintf(text, room, "a 1d texture cannot be a RENDER_ATTACHMENT");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the size of a 2d texture. */
static int
webgpu_texture_2d_check(
	const struct webgpu_texture_shape *shape,
	const struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	/* Each side within the 2d limit, the layers within theirs. */
	if (shape->size.width > limits->max_texture_dimension_2d) {
		snprintf(text, room, "width (%u) is larger than maxTextureDimension2D (%u)", shape->size.width,
			 limits->max_texture_dimension_2d);
		return EINVAL;
	}

	if (shape->size.height > limits->max_texture_dimension_2d) {
		snprintf(text, room, "height (%u) is larger than maxTextureDimension2D (%u)", shape->size.height,
			 limits->max_texture_dimension_2d);
		return EINVAL;
	}

	if (shape->size.layers > limits->max_texture_array_layers) {
		snprintf(text, room, "depthOrArrayLayers (%u) is larger than maxTextureArrayLayers (%u)", shape->size.layers,
			 limits->max_texture_array_layers);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks the size and the kind of a 3d texture. */
static int
webgpu_texture_3d_check(
	const struct webgpu_texture_shape *shape,
	const struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint32_t most;

	/* All three sides within the 3d limit. */
	most = limits->max_texture_dimension_3d;
	if (shape->size.width > most ||
	    shape->size.height > most ||
	    shape->size.layers > most) {
		snprintf(text, room, "size (%u by %u by %u) is larger than maxTextureDimension3D (%u)", shape->size.width,
			 shape->size.height, shape->size.layers, most);
		return EINVAL;
	}

	/* No samples. */
	if (shape->samples != 1) {
		snprintf(text, room, "a 3d texture cannot have a sampleCount of %u", shape->samples);
		return EINVAL;
	}

	/* Only a color format of single texels. */
	info = webgpu_format_info(shape->format);
	if (info->block_width != 1 || info->aspects != WEBGPU_ASPECT_COLOR) {
		snprintf(text, room, "a 3d texture cannot be %s", info->name);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks that the size holds whole blocks and that the levels exist. */
static int
webgpu_texture_blocks_check(
	const struct webgpu_texture_shape *shape,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint32_t most;

	/* A compressed texture is made of whole blocks. */
	info = webgpu_format_info(shape->format);
	if (shape->size.width % info->block_width != 0) {
		snprintf(text, room, "width (%u) is not a multiple of the block width of %s (%u)", shape->size.width,
			 info->name, info->block_width);
		return EINVAL;
	}

	if (shape->size.height % info->block_height != 0) {
		snprintf(text, room, "height (%u) is not a multiple of the block height of %s (%u)", shape->size.height,
			 info->name, info->block_height);
		return EINVAL;
	}

	/* No more levels than halving the size gives. */
	most = webgpu_level_most(shape->dimension, &shape->size);
	if (shape->levels > most) {
		snprintf(text, room, "mipLevelCount (%u) is more than the %u a texture of this size has", shape->levels, most);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks what four samples ask of a texture. */
static int
webgpu_texture_multisample_check(
	const struct webgpu_texture_shape *shape,
	uint32_t features,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint32_t abilities;

	/* A texture of one sample asks nothing more. */
	if (shape->samples == 1)
		return 0;

	/* One level, one layer, drawn into and never stored into. */
	if (shape->levels != 1) {
		snprintf(text, room, "a multisampled texture cannot have a mipLevelCount of %u", shape->levels);
		return EINVAL;
	}

	if (shape->size.layers != 1) {
		snprintf(text, room, "a multisampled texture cannot have %u layers", shape->size.layers);
		return EINVAL;
	}

	if ((shape->usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) == 0) {
		snprintf(text, room, "a multisampled texture needs the RENDER_ATTACHMENT usage");
		return EINVAL;
	}

	if ((shape->usage & WEBGPU_TEXTURE_STORAGE_BINDING) != 0) {
		snprintf(text, room, "a multisampled texture cannot have the STORAGE_BINDING usage");
		return EINVAL;
	}

	/* The format must be one the device multisamples. */
	info = webgpu_format_info(shape->format);
	abilities = webgpu_format_abilities(shape->format, features);
	if ((abilities & WEBGPU_CAN_MULTISAMPLE) == 0) {
		snprintf(text, room, "the format %s cannot be multisampled on this device", info->name);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks that the format can do what the usage asks. */
static int
webgpu_texture_usage_check(
	const struct webgpu_texture_shape *shape,
	uint32_t features,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint32_t abilities;
	int error;

	/* Finds what the format can do on the device. */
	info = webgpu_format_info(shape->format);
	abilities = webgpu_format_abilities(shape->format, features);

	/* Drawing needs a renderable format. */
	if ((shape->usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) != 0 && (abilities & WEBGPU_CAN_RENDER) == 0) {
		snprintf(text, room, "the format %s cannot be a RENDER_ATTACHMENT", info->name);
		return EINVAL;
	}

	/* Storing needs a format that can be stored into. */
	if ((shape->usage & WEBGPU_TEXTURE_STORAGE_BINDING) != 0 && (abilities & WEBGPU_CAN_STORE) == 0) {
		snprintf(text, room, "the format %s cannot be a STORAGE_BINDING", info->name);
		return EINVAL;
	}

	/* A transient attachment has rules of its own. */
	if ((shape->usage & WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT) != 0) {
		error = webgpu_texture_transient_check(shape, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Checks a transient attachment: only drawn into, one 2d level and layer, viewed in its own format. */
static int
webgpu_texture_transient_check(
	const struct webgpu_texture_shape *shape,
	char *text,
	size_t room)
{
	/* The usage is exactly the two bits. */
	if (shape->usage != (WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT | WEBGPU_TEXTURE_RENDER_ATTACHMENT)) {
		snprintf(text, room, "usage (0x%x) with TRANSIENT_ATTACHMENT must be TRANSIENT_ATTACHMENT | RENDER_ATTACHMENT",
			 shape->usage);
		return EINVAL;
	}

	/* It is viewed in no other format. */
	if (shape->view_format_count != 0) {
		snprintf(text, room, "a TRANSIENT_ATTACHMENT texture cannot have viewFormats");
		return EINVAL;
	}

	/* One 2d image. */
	if (shape->dimension != WEBGPU_DIMENSION_2D) {
		snprintf(text, room, "a TRANSIENT_ATTACHMENT texture is 2d");
		return EINVAL;
	}

	if (shape->levels != 1) {
		snprintf(text, room, "a TRANSIENT_ATTACHMENT texture cannot have a mipLevelCount of %u", shape->levels);
		return EINVAL;
	}

	if (shape->size.layers != 1) {
		snprintf(text, room, "a TRANSIENT_ATTACHMENT texture cannot have %u layers", shape->size.layers);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks each of the formats a texture may be viewed in. */
static int
webgpu_texture_view_formats_check(
	const struct webgpu_texture_shape *shape,
	uint32_t features,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	const struct webgpu_format_info *view_info;
	enum webgpu_format view;
	uint32_t index;
	int allowed;
	int views;

	/* The texture's own format is named in the refusals. */
	info = webgpu_format_info(shape->format);

	/* Each must be usable and differ from the texture's by -srgb at most. */
	for (index = 0; index < shape->view_format_count; index++) {
		view = shape->view_formats[index];
		view_info = webgpu_format_info(view);
		if (view_info == NULL) {
			snprintf(text, room, "viewFormats has a value that is not a format");
			return EINVAL;
		}

		allowed = webgpu_format_allowed(view, features);
		if (!allowed) {
			snprintf(text, room, "viewFormats has %s, which needs a feature that is not enabled", view_info->name);
			return EINVAL;
		}

		views = webgpu_format_views(shape->format, view);
		if (!views) {
			snprintf(text, room, "viewFormats has %s, which differs from the texture's %s by more than -srgb",
				 view_info->name, info->name);
			return EINVAL;
		}

		/* A compatibility device views a texture in its own format only. */
		if (view != shape->format && (features & WEBGPU_FEATURE_CORE) == 0) {
			snprintf(text, room, "viewFormats has %s, which differs from the texture's %s without the core feature",
				 view_info->name, info->name);
			return EINVAL;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Puts in the values of a view that were left out. */
static void
webgpu_view_defaults(
	const struct webgpu_texture_shape *texture,
	struct webgpu_view_shape *view)
{
	uint32_t layers;

	/* Only a 2d texture has array layers. */
	layers = 1;
	if (texture->dimension == WEBGPU_DIMENSION_2D)
		layers = texture->size.layers;

	/* The view takes the dimension of the texture, an array when it has layers. */
	if (view->dimension == WEBGPU_VIEW_DEFAULT) {
		view->dimension = WEBGPU_VIEW_2D;
		if (texture->dimension == WEBGPU_DIMENSION_1D)
			view->dimension = WEBGPU_VIEW_1D;
		else if (texture->dimension == WEBGPU_DIMENSION_3D)
			view->dimension = WEBGPU_VIEW_3D;
		else if (layers != 1)
			view->dimension = WEBGPU_VIEW_2D_ARRAY;
	}

	/* The rest of the levels; none when the base is past them, which is refused. */
	if (view->levels == WEBGPU_WHOLE) {
		view->levels = 0;
		if (view->base_level < texture->levels)
			view->levels = texture->levels - view->base_level;
	}

	/* One layer, six for a cube, the rest for an array. */
	if (view->layers == WEBGPU_WHOLE) {
		view->layers = 1;
		if (view->dimension == WEBGPU_VIEW_CUBE) {
			view->layers = 6;
		} else if (view->dimension == WEBGPU_VIEW_2D_ARRAY || view->dimension == WEBGPU_VIEW_CUBE_ARRAY) {
			view->layers = 0;
			if (view->base_layer < layers)
				view->layers = layers - view->base_layer;
		}
	}

	/* The format of the aspect, else the texture's. */
	if (view->format == WEBGPU_FORMAT_NONE)
		view->format = webgpu_aspect_format(texture->format, view->aspect);

	/* The usage of the texture. */
	if (view->usage == 0)
		view->usage = texture->usage;
}

/* Reports the format that one aspect of a texture's format is viewed in. */
static enum webgpu_format
webgpu_aspect_format(
	enum webgpu_format format,
	enum webgpu_aspect aspect)
{
	/* Only the combined formats have other forms for their aspects. */
	if (aspect == WEBGPU_ASPECT_STENCIL_ONLY &&
	    (format == WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8 || format == WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8))
		return WEBGPU_FORMAT_STENCIL8;
	if (aspect == WEBGPU_ASPECT_DEPTH_ONLY && format == WEBGPU_FORMAT_DEPTH24PLUS_STENCIL8)
		return WEBGPU_FORMAT_DEPTH24PLUS;
	if (aspect == WEBGPU_ASPECT_DEPTH_ONLY && format == WEBGPU_FORMAT_DEPTH32FLOAT_STENCIL8)
		return WEBGPU_FORMAT_DEPTH32FLOAT;

	/* The format itself. */
	return format;
}

/* Checks that the aspect is in the texture's format and the format suits it. */
static int
webgpu_view_format_check(
	const struct webgpu_texture_shape *texture,
	const struct webgpu_view_shape *view,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	const struct webgpu_format_info *view_info;
	enum webgpu_format expected;
	uint32_t index;

	/* The aspects the texture's format holds. */
	info = webgpu_format_info(texture->format);

	/* The aspect must be one the format holds. */
	if (view->aspect == WEBGPU_ASPECT_DEPTH_ONLY && (info->aspects & WEBGPU_ASPECT_DEPTH) == 0) {
		snprintf(text, room, "the format %s has no depth aspect", info->name);
		return EINVAL;
	}

	if (view->aspect == WEBGPU_ASPECT_STENCIL_ONLY && (info->aspects & WEBGPU_ASPECT_STENCIL) == 0) {
		snprintf(text, room, "the format %s has no stencil aspect", info->name);
		return EINVAL;
	}

	/* A format there is not cannot be viewed in. */
	view_info = webgpu_format_info(view->format);
	if (view_info == NULL) {
		snprintf(text, room, "the view format is unknown");
		return EINVAL;
	}

	/* One aspect is viewed in its own format. */
	if (view->aspect != WEBGPU_ASPECT_ALL) {
		expected = webgpu_aspect_format(texture->format, view->aspect);
		if (view->format != expected) {
			snprintf(text, room, "the view format %s is not the one of the aspect of %s", view_info->name, info->name);
			return EINVAL;
		}

		/* Succeeded. */
		return 0;
	}

	/* The whole texture is viewed in its format or one of viewFormats. */
	if (view->format == texture->format)
		return 0;

	for (index = 0; index < texture->view_format_count; index++) {
		if (view->format == texture->view_formats[index])
			return 0;
	}

	/* No format of the texture's list matched. */
	snprintf(text, room, "the view format %s is not the texture's %s or one of its viewFormats", view_info->name, info->name);
	return EINVAL;
}

/* Checks that the levels and layers of a view are in the texture. */
static int
webgpu_view_range_check(
	const struct webgpu_texture_shape *texture,
	const struct webgpu_view_shape *view,
	char *text,
	size_t room)
{
	uint32_t layers;

	/* At least one level, all of them in the texture. */
	if (view->base_level >= texture->levels) {
		snprintf(text, room, "the base mipLevel (%u) is not below the level count (%u)", view->base_level, texture->levels);
		return EINVAL;
	}

	if (view->levels == 0) {
		snprintf(text, room, "mipLevelCount is 0");
		return EINVAL;
	}

	if ((uint64_t)view->base_level + view->levels > texture->levels) {
		snprintf(text, room, "mipLevel range (%u and %u more) is past the %u levels", view->base_level, view->levels,
			 texture->levels);
		return EINVAL;
	}

	/* The same for the array layers; only a 2d texture has more than one. */
	layers = 1;
	if (texture->dimension == WEBGPU_DIMENSION_2D)
		layers = texture->size.layers;

	if (view->base_layer >= layers) {
		snprintf(text, room, "the base arrayLayer (%u) is not below the layer count (%u)", view->base_layer, layers);
		return EINVAL;
	}

	if (view->layers == 0) {
		snprintf(text, room, "arrayLayerCount is 0");
		return EINVAL;
	}

	if ((uint64_t)view->base_layer + view->layers > layers) {
		snprintf(text, room, "arrayLayer range (%u and %u more) is past the %u layers", view->base_layer, view->layers, layers);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks that the dimension of a view suits the texture and its layers. */
static int
webgpu_view_dimension_check(
	const struct webgpu_texture_shape *texture,
	const struct webgpu_view_shape *view,
	uint32_t features,
	char *text,
	size_t room)
{
	enum webgpu_dimension wanted;
	int cube;

	/* A multisampled texture is viewed in 2d only. */
	if (texture->samples > 1 && view->dimension != WEBGPU_VIEW_2D) {
		snprintf(text, room, "a multisampled texture is viewed in 2d only");
		return EINVAL;
	}

	/* Each view dimension is of one texture dimension. */
	wanted = WEBGPU_DIMENSION_2D;
	if (view->dimension == WEBGPU_VIEW_1D)
		wanted = WEBGPU_DIMENSION_1D;
	else if (view->dimension == WEBGPU_VIEW_3D)
		wanted = WEBGPU_DIMENSION_3D;

	if (texture->dimension != wanted) {
		snprintf(text, room, "the view dimension does not suit the dimension of the texture");
		return EINVAL;
	}

	/* A 2d view has one layer. */
	if (view->dimension == WEBGPU_VIEW_2D && view->layers != 1) {
		snprintf(text, room, "a 2d view needs an arrayLayerCount of 1, not %u", view->layers);
		return EINVAL;
	}

	/* The rest is for cubes. */
	cube = 0;
	if (view->dimension == WEBGPU_VIEW_CUBE || view->dimension == WEBGPU_VIEW_CUBE_ARRAY)
		cube = 1;
	if (!cube)
		return 0;

	/* A cube is six layers, an array of cubes a multiple of six. */
	if (view->dimension == WEBGPU_VIEW_CUBE && view->layers != 6) {
		snprintf(text, room, "a cube view needs an arrayLayerCount of 6, not %u", view->layers);
		return EINVAL;
	}

	if (view->dimension == WEBGPU_VIEW_CUBE_ARRAY && view->layers % 6 != 0) {
		snprintf(text, room, "a cube-array view needs a multiple of 6 layers, not %u", view->layers);
		return EINVAL;
	}

	/* The faces are square. */
	if (texture->size.width != texture->size.height) {
		snprintf(text, room, "a cube view needs a square texture: width %u, height %u", texture->size.width,
			 texture->size.height);
		return EINVAL;
	}

	/* A compatibility device has no arrays of cubes. */
	if (view->dimension == WEBGPU_VIEW_CUBE_ARRAY && (features & WEBGPU_FEATURE_CORE) == 0) {
		snprintf(text, room, "cube-array views need the core feature");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Checks that the usage of a view is the texture's and suits its format. */
static int
webgpu_view_usage_check(
	const struct webgpu_texture_shape *texture,
	const struct webgpu_view_shape *view,
	uint32_t features,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint32_t abilities;

	/* Only usages the texture has. */
	if ((view->usage & ~texture->usage) != 0) {
		snprintf(text, room, "the view usage (0x%x) has bits the texture's usage (0x%x) lacks", view->usage, texture->usage);
		return EINVAL;
	}

	/* A transient attachment is viewed with all of its usage. */
	if ((texture->usage & WEBGPU_TEXTURE_TRANSIENT_ATTACHMENT) != 0 && view->usage != texture->usage) {
		snprintf(text, room, "the view usage (0x%x) of a TRANSIENT_ATTACHMENT texture must be its usage (0x%x)", view->usage,
			 texture->usage);
		return EINVAL;
	}

	/* Finds what the view's format can do on the device. */
	info = webgpu_format_info(view->format);
	abilities = webgpu_format_abilities(view->format, features);

	/* The view's own format must be able to do it. */
	if ((view->usage & WEBGPU_TEXTURE_RENDER_ATTACHMENT) != 0 && (abilities & WEBGPU_CAN_RENDER) == 0) {
		snprintf(text, room, "the view format %s cannot be a RENDER_ATTACHMENT", info->name);
		return EINVAL;
	}

	if ((view->usage & WEBGPU_TEXTURE_STORAGE_BINDING) != 0 && (abilities & WEBGPU_CAN_STORE) == 0) {
		snprintf(text, room, "the view format %s cannot be a STORAGE_BINDING", info->name);
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Reports the length of a side at a level: halved level times, at least one. */
static uint32_t
webgpu_level_length(
	uint32_t length,
	uint32_t level)
{
	/* A shift of 32 or more is not defined, and leaves nothing anyway. */
	if (level >= 32)
		return 1;

	length >>= level;
	if (length == 0)
		return 1;

	/* The halved length. */
	return length;
}

/* Rounds a length up to whole blocks, staying within 32 bits. */
static uint32_t
webgpu_block_round_up(
	uint32_t length,
	uint32_t block)
{
	uint64_t rounded;

	rounded = ((uint64_t)length + block - 1U) / block * block;
	if (rounded > UINT32_MAX)
		return UINT32_MAX;

	/* The length in whole blocks. */
	return (uint32_t)rounded;
}

/* Checks the offset and the steps between the rows and images of a copy. */
static int
webgpu_copy_strides_check(
	const struct webgpu_layout *layout,
	uint32_t block_bytes,
	uint32_t blocks_wide,
	uint32_t blocks_high,
	uint32_t layers,
	int aligned,
	char *text,
	size_t room)
{
	uint64_t last;

	/* A copy by the device starts at a block and steps by 256 bytes. */
	if (aligned != 0 && layout->offset % block_bytes != 0) {
		snprintf(text, room, "offset (%llu) is not a multiple of the block size (%u)", (unsigned long long)layout->offset,
			 block_bytes);
		return EINVAL;
	}

	if (aligned != 0 && layout->row_bytes != WEBGPU_WHOLE && layout->row_bytes % 256U != 0) {
		snprintf(text, room, "bytesPerRow (%u) is not a multiple of 256", layout->row_bytes);
		return EINVAL;
	}

	/* The steps given hold a row and the rows of an image. */
	last = (uint64_t)blocks_wide * block_bytes;
	if (layout->row_bytes != WEBGPU_WHOLE && layout->row_bytes < last) {
		snprintf(text, room, "bytesPerRow (%u) is less than the %llu bytes of a row", layout->row_bytes,
			 (unsigned long long)last);
		return EINVAL;
	}

	if (layout->rows != WEBGPU_WHOLE && layout->rows < blocks_high) {
		snprintf(text, room, "rowsPerImage (%u) is less than the %u rows of the copy", layout->rows, blocks_high);
		return EINVAL;
	}

	/* Several rows or images need their steps. */
	if (layout->row_bytes == WEBGPU_WHOLE && (blocks_high > 1 || layers > 1)) {
		snprintf(text, room, "bytesPerRow is needed for a copy of several rows or images");
		return EINVAL;
	}

	if (layout->rows == WEBGPU_WHOLE && layers > 1) {
		snprintf(text, room, "rowsPerImage is needed for a copy of several images");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Counts the bytes of a copy from its offset: the whole images before the last
 * one, then the rows before the last row of it, then that row.  The strides
 * have passed webgpu_copy_strides_check, so a step left out is never used.
 */
static int
webgpu_copy_needed(
	const struct webgpu_layout *layout,
	uint32_t block_bytes,
	uint32_t blocks_wide,
	uint32_t blocks_high,
	uint32_t layers,
	uint64_t *needed)
{
	uint64_t total;
	uint64_t images;
	uint64_t rows;
	uint64_t last;
	int error;

	total = 0;

	/* The images before the last one, each of rows of row_bytes. */
	if (layers > 1) {
		images = (uint64_t)layout->row_bytes * layout->rows;
		error = webgpu_multiply(images, layers - 1U, &total);
		if (error != 0)
			return error;
	}

	/* The rows of the last image, when it has any. */
	if (layers > 0 && blocks_high > 0) {
		if (blocks_high > 1) {
			rows = (uint64_t)layout->row_bytes * (blocks_high - 1U);
			error = webgpu_add(total, rows, &total);
			if (error != 0)
				return error;
		}

		last = (uint64_t)blocks_wide * block_bytes;
		error = webgpu_add(total, last, &total);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	*needed = total;
	return 0;
}

/* Adds two numbers; EINVAL when the sum does not fit in 64 bits. */
static int
webgpu_add(
	uint64_t first,
	uint64_t second,
	uint64_t *sum)
{
	/* The sum would pass the largest number. */
	if (first > UINT64_MAX - second)
		return EINVAL;

	*sum = first + second;

	/* Succeeded. */
	return 0;
}

/* Multiplies two numbers; EINVAL when the product does not fit in 64 bits. */
static int
webgpu_multiply(
	uint64_t first,
	uint64_t second,
	uint64_t *product)
{
	/* The product would pass the largest number. */
	if (second != 0 && first > UINT64_MAX / second)
		return EINVAL;

	*product = first * second;

	/* Succeeded. */
	return 0;
}
