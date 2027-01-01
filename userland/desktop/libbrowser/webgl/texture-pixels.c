/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * texImage2D and texSubImage2D with the page's bytes or with a picture: the
 * checks of the format and type, the bytes the pixels need, and the copy the
 * layer makes when the page asked for the rows to be turned over or the
 * colour to be multiplied by alpha, which OpenGL ES does not do.  The page's
 * bytes are read once into that copy.  Without either, OpenGL ES reads the
 * page's bytes itself, by the page's row alignment.  A picture is written as
 * bytes of the format and type, turned over and multiplied as it asks, and
 * then given like the page's bytes.  Floats and half floats are taken once
 * the page asked for their extensions; a picture's channels are then parts
 * of 255 as floats.  The depth formats are taken once the page asked for
 * depth textures: they make level 0 of a 2D texture with no pixels, and
 * nothing writes it after.
 */

#include "webgl/internal.h"

#include <stdlib.h>
#include <string.h>

/* The most bytes one level may take in OpenGL ES (webgl_texel_kept a texel). */
#define PIXELS_MOST_LEVEL_BYTES		(UINT64_C(1) << 30)

static void pixels_image(struct webgl_context *context, GLenum target, GLint level, GLint internal_format, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const struct webgl_bytes *bytes, const struct webgl_picture *picture);
static void pixels_sub_image(struct webgl_context *context, GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const struct webgl_bytes *bytes, const struct webgl_picture *picture);
static int pixels_source(const struct webgl_context *context, GLenum format, GLenum type, GLsizei width, GLsizei height, const struct webgl_bytes *bytes, const struct webgl_picture *picture, const void **source, unsigned char **copy);
static unsigned char *pixels_convert(const struct webgl_context *context, GLenum format, GLenum type, const struct webgl_picture *picture);
static void pixels_texel_write(unsigned char *texel, uint32_t colour, GLenum format, GLenum type, int multiply);
static int pixels_format_check(struct webgl_context *context, const char *function, GLenum format, GLenum type);
static int pixels_format_valid(const struct webgl_context *context, GLenum format);
static int pixels_type_valid(const struct webgl_context *context, GLenum type);
static int pixels_floating(GLenum type);
static int pixels_pair_valid(GLenum format, GLenum type);
static size_t pixels_channels(GLenum format);
static size_t pixels_texel_bytes(GLenum format, GLenum type);
static uint64_t pixels_required(GLsizei width, GLsizei height, size_t texel, GLint alignment);
static int pixels_view_check(struct webgl_context *context, const char *function, GLenum type, const struct webgl_bytes *bytes, uint64_t required);
static int pixels_needs_copy(const struct webgl_context *context);
static unsigned char *pixels_copy(const struct webgl_context *context, GLenum format, GLenum type, GLsizei width, GLsizei height, const void *data);
static void pixels_premultiply(unsigned char *pixels, size_t texels, GLenum format, GLenum type);
static void pixels_premultiply_bytes(unsigned char *texel, GLenum format);
static void pixels_premultiply_short(unsigned char *texel, GLenum type);
static void pixels_premultiply_float(unsigned char *texel, GLenum format, GLenum type);
static float pixels_channel_read(const unsigned char *at, GLenum type);
static void pixels_channel_write(unsigned char *at, GLenum type, float value);
static void pixels_texel_write_float(unsigned char *texel, uint32_t colour, GLenum format, GLenum type, int multiply);
static float pixels_half_to_float(uint16_t half);
static uint16_t pixels_float_to_half(float value);
static unsigned pixels_scale(unsigned colour, unsigned alpha, unsigned largest);

/*
 * Makes a level of the texture bound to an image target of the page's
 * bytes.  A null view gives zeros.
 */
void
webgl_tex_image_2d(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint internal_format,
	GLsizei width,
	GLsizei height,
	GLint border,
	GLenum format,
	GLenum type,
	const struct webgl_bytes *bytes)
{
	/* The bytes are turned over and multiplied as the unpack parameters ask. */
	pixels_image(context, target, level, internal_format, width, height, border, format, type, bytes, NULL);
}

/*
 * Replaces a rectangle of a level of the texture bound to an image target
 * with the page's bytes.
 */
void
webgl_tex_sub_image_2d(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type,
	const struct webgl_bytes *bytes)
{
	/* The bytes are turned over and multiplied as the unpack parameters ask. */
	pixels_sub_image(context, target, level, x, y, width, height, format, type, bytes, NULL);
}

/*
 * Makes a level of the texture bound to an image target of a picture, which
 * has the size of the picture.  The colours and rows follow the unpack
 * parameters unless the picture was settled when it was made.
 */
void
webgl_tex_image_picture(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint internal_format,
	GLenum format,
	GLenum type,
	const struct webgl_picture *picture)
{
	struct webgl_bytes none;

	/* The level, with the checks the page's bytes have; there are none of those. */
	memset(&none, 0, sizeof(none));
	pixels_image(context, target, level, internal_format, picture->width, picture->height, 0, format, type, &none, picture);
}

/*
 * Replaces a rectangle of a level of the texture bound to an image target
 * with a picture, whose size the rectangle has.
 */
void
webgl_tex_sub_image_picture(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint x,
	GLint y,
	GLenum format,
	GLenum type,
	const struct webgl_picture *picture)
{
	struct webgl_bytes none;

	/* The rectangle, with the checks the page's bytes have; there are none of those. */
	memset(&none, 0, sizeof(none));
	pixels_sub_image(context, target, level, x, y, picture->width, picture->height, format, type, &none, picture);
}

/*
 * The bytes one copy of a texel of a type takes in OpenGL ES: four channels
 * of floats or of half floats, two bytes of a depth of 16 bits, four of one of
 * 32, eight of a depth with a stencil (which are kept as a word each), else
 * four bytes (the packed shorts are kept as bytes).
 */
uint64_t
webgl_texel_kept(
	GLenum type)
{
	/* The float types keep their precision. */
	if (type == GL_FLOAT)
		return 16U;
	if (type == GL_HALF_FLOAT_OES)
		return 8U;

	/* The depths, which only depth textures give. */
	if (type == GL_UNSIGNED_SHORT)
		return 2U;
	if (type == GL_UNSIGNED_INT)
		return 4U;
	if (type == GL_UNSIGNED_INT_24_8)
		return 8U;

	/* Succeeded: RGBA8. */
	return 4U;
}

/*
 * Makes a level of the page's bytes, or of a picture (NULL for none), which
 * is made into bytes only once the call is known to be a right one.
 */
static void
pixels_image(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint internal_format,
	GLsizei width,
	GLsizei height,
	GLint border,
	GLenum format,
	GLenum type,
	const struct webgl_bytes *bytes,
	const struct webgl_picture *picture)
{
	struct webgl_texture *texture;
	const void *source;
	unsigned char *copy;
	uint64_t required;
	uint64_t kept;
	uint64_t wanted;
	size_t texel;
	int lost;
	int image;
	int valid;
	int given;
	int begun;
	int failed;
	int error;
	int depth;
	int was_depth;
	int is_depth;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* An image target, then the texture bound to it. */
	image = webgl_texture_image_target(target);
	if (!image) {
		webgl_error(context, "texImage2D", GL_INVALID_ENUM, "target is not a texture image target");
		return;
	}
	texture = webgl_texture_bound(context, target, "texImage2D");
	if (texture == NULL)
		return;

	/* The format and type WebGL 1 has, and an unsized internal format. */
	valid = pixels_format_check(context, "texImage2D", format, type);
	if (!valid)
		return;
	valid = pixels_format_valid(context, (GLenum)internal_format);
	if (!valid) {
		webgl_error(context, "texImage2D", GL_INVALID_VALUE, "internalformat is not an internal format");
		return;
	}

	/* The level, the size and the border. */
	valid = webgl_texture_image_check(context, "texImage2D", target, level, width, height, border);
	if (!valid)
		return;

	/* The format is the internal format, and the type goes with it. */
	if ((GLenum)internal_format != format) {
		webgl_error(context, "texImage2D", GL_INVALID_OPERATION, "format is not internalformat");
		return;
	}
	valid = pixels_pair_valid(format, type);
	if (!valid) {
		webgl_error(context, "texImage2D", GL_INVALID_OPERATION, "the type does not go with the format");
		return;
	}

	/* A depth level is level 0 of a 2D texture, given no pixels (a picture always has some). */
	given = picture != NULL || bytes->data != NULL;
	depth = webgl_depth_format(format);
	if (depth &&
	    (target != GL_TEXTURE_2D ||
	     level != 0 ||
	     given)) {
		webgl_error(context, "texImage2D", GL_INVALID_OPERATION, "a depth level is level 0 of a 2D texture with no pixels");
		return;
	}

	/* The page's bytes are enough for the size. */
	texel = pixels_texel_bytes(format, type);
	required = pixels_required(width, height, texel, context->state.unpack_alignment);
	if (bytes->data != NULL) {
		valid = pixels_view_check(context, "texImage2D", type, bytes, required);
		if (!valid)
			return;
	}

	/* A level that OpenGL ES could keep. */
	kept = (uint64_t)width * (uint64_t)height * webgl_texel_kept(type);
	if (kept > PIXELS_MOST_LEVEL_BYTES) {
		webgl_error(context, "texImage2D", GL_OUT_OF_MEMORY, "the level is too large");
		return;
	}

	/* What OpenGL ES is given: the page's bytes, a copy of them, or nothing (which gives zeros). */
	source = NULL;
	copy = NULL;
	if (required != 0U && given) {
		error = pixels_source(context, format, type, width, height, bytes, picture, &source, &copy);
		if (error != 0) {
			webgl_memory_refused(context, "texImage2D", "no memory for the pixels");
			return;
		}
	} else if (required != 0U && format == GL_LUMINANCE) {
		/* OpenGL ES leaves alpha 0 in a luminance level it was given nothing for, so it is given zeros of luminance. */
		copy = calloc((size_t)width * (size_t)height, texel);
		if (copy == NULL) {
			webgl_memory_refused(context, "texImage2D", "no memory for the pixels");
			return;
		}
		source = copy;
	}

	/* The level is given to OpenGL ES, whose errors are kept apart from this call's.  A copy has its rows one after another. */
	begun = webgl_context_begin(context);
	if (begun != 0) {
		free(copy);
		return;
	}

	/* The level's memory, counted before OpenGL ES lets the old level go. */
	wanted = webgl_texture_bytes_with(texture, target, level, width, height, type);
	error = webgl_texture_reserve(context, texture, wanted);
	if (error != 0) {
		free(copy);
		webgl_memory_refused(context, "texImage2D", "no memory for the level");
		return;
	}
	webgl_error_gather(context);
	if (copy != NULL)
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(target, level, (GLint)format, width, height, 0, format, type, source);
	failed = webgl_gl_failed();
	if (copy != NULL)
		glPixelStorei(GL_UNPACK_ALIGNMENT, context->state.unpack_alignment);
	free(copy);
	if (failed) {
		webgl_texture_settle(context, texture);
		webgl_error(context, "texImage2D", GL_OUT_OF_MEMORY, "no memory for the level");
		return;
	}

	/* The level is the texture's, and what was given stays in the recording until a submit. */
	was_depth = webgl_texture_depth(texture);
	webgl_texture_level_set(texture, target, level, width, height, format, type);
	webgl_texture_settle(context, texture);

	/* A texture that became one of depth, or is one no more, has its filters given again. */
	is_depth = webgl_texture_depth(texture);
	if (was_depth != is_depth)
		webgl_texture_filters_give(texture);
	webgl_context_spend(context, kept, 0U);
}

/*
 * Replaces a rectangle with the page's bytes, or with a picture (NULL for
 * none), which is made into bytes only once the call is known to be a right
 * one.
 */
static void
pixels_sub_image(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type,
	const struct webgl_bytes *bytes,
	const struct webgl_picture *picture)
{
	const struct webgl_texture_level *made;
	struct webgl_texture *texture;
	const void *source;
	unsigned char *copy;
	uint64_t required;
	size_t texel;
	GLint levels;
	int lost;
	int image;
	int valid;
	int begun;
	int failed;
	int error;
	int depth;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* An image target, then the texture bound to it. */
	image = webgl_texture_image_target(target);
	if (!image) {
		webgl_error(context, "texSubImage2D", GL_INVALID_ENUM, "target is not a texture image target");
		return;
	}
	texture = webgl_texture_bound(context, target, "texSubImage2D");
	if (texture == NULL)
		return;

	/* The format and type WebGL 1 has. */
	valid = pixels_format_check(context, "texSubImage2D", format, type);
	if (!valid)
		return;

	/* A depth level is never written from the page. */
	depth = webgl_depth_format(format);
	if (depth) {
		webgl_error(context, "texSubImage2D", GL_INVALID_OPERATION, "a depth level is not written");
		return;
	}

	/* A level there can be, and a rectangle that starts inside it and is not negative. */
	levels = webgl_texture_level_count(context, target);
	if (level < 0 || level >= levels) {
		webgl_error(context, "texSubImage2D", GL_INVALID_VALUE, "level is not a level");
		return;
	}
	if (width < 0 || height < 0) {
		webgl_error(context, "texSubImage2D", GL_INVALID_VALUE, "the size is negative");
		return;
	}
	if (x < 0 || y < 0) {
		webgl_error(context, "texSubImage2D", GL_INVALID_VALUE, "the offset is negative");
		return;
	}

	/* A level that was made, holding the whole rectangle; the sum is of 64 bits, so that it cannot wrap. */
	made = webgl_texture_level_find(texture, target, level);
	if (made == NULL) {
		webgl_error(context, "texSubImage2D", GL_INVALID_OPERATION, "the level has no image");
		return;
	}
	if ((int64_t)x + (int64_t)width > (int64_t)made->width || (int64_t)y + (int64_t)height > (int64_t)made->height) {
		webgl_error(context, "texSubImage2D", GL_INVALID_VALUE, "the rectangle is past the end of the level");
		return;
	}

	/* The format and type the level was made with. */
	if (format != made->format || type != made->type) {
		webgl_error(context, "texSubImage2D", GL_INVALID_OPERATION, "the format or type is not the level's");
		return;
	}

	/* A picture, or bytes of the page's, enough for the rectangle. */
	if (picture == NULL && bytes->data == NULL) {
		webgl_error(context, "texSubImage2D", GL_INVALID_VALUE, "no pixels");
		return;
	}
	texel = pixels_texel_bytes(format, type);
	required = pixels_required(width, height, texel, context->state.unpack_alignment);
	if (picture == NULL) {
		valid = pixels_view_check(context, "texSubImage2D", type, bytes, required);
		if (!valid)
			return;
	}

	/* Nothing to write. */
	if (required == 0U)
		return;

	/* What OpenGL ES is given: the page's bytes or a copy of them. */
	error = pixels_source(context, format, type, width, height, bytes, picture, &source, &copy);
	if (error != 0) {
		webgl_memory_refused(context, "texSubImage2D", "no memory for the pixels");
		return;
	}

	/* The rectangle is given to OpenGL ES, whose errors are kept apart from this call's.  A copy has its rows one after another. */
	begun = webgl_context_begin(context);
	if (begun != 0) {
		free(copy);
		return;
	}
	webgl_error_gather(context);
	if (copy != NULL)
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexSubImage2D(target, level, x, y, width, height, format, type, source);
	failed = webgl_gl_failed();
	if (copy != NULL)
		glPixelStorei(GL_UNPACK_ALIGNMENT, context->state.unpack_alignment);
	free(copy);
	if (failed) {
		webgl_error(context, "texSubImage2D", GL_OUT_OF_MEMORY, "no memory for the pixels");
		return;
	}

	/* What was given stays in the recording until a submit. */
	webgl_context_spend(context, (uint64_t)width * (uint64_t)height * webgl_texel_kept(type), 0U);
}

/* Records INVALID_ENUM for a format or a type WebGL 1 has not, and tells whether both are known. */
static int
pixels_format_check(
	struct webgl_context *context,
	const char *function,
	GLenum format,
	GLenum type)
{
	int valid;

	/* The unsized formats. */
	valid = pixels_format_valid(context, format);
	if (!valid) {
		webgl_error(context, function, GL_INVALID_ENUM, "format is not a format");
		return 0;
	}

	/* The types the context takes. */
	valid = pixels_type_valid(context, type);
	if (!valid) {
		webgl_error(context, function, GL_INVALID_ENUM, "type is not a type");
		return 0;
	}

	/* Succeeded: both are known. */
	return 1;
}

/* Tells whether a value is one of the unsized formats the context takes: WebGL 1's, and the depth ones once asked for. */
static int
pixels_format_valid(
	const struct webgl_context *context,
	GLenum format)
{
	/* The five of WebGL 1, then the extension's two. */
	switch (format) {
	case GL_ALPHA:
	case GL_RGB:
	case GL_RGBA:
	case GL_LUMINANCE:
	case GL_LUMINANCE_ALPHA:
		return 1;
	case GL_DEPTH_COMPONENT:
	case GL_DEPTH_STENCIL:
		return context->depth_textures;
	default:
		break;
	}

	/* Not one. */
	return 0;
}

/* Tells whether a value is a type of pixels the context takes: WebGL 1's, and those of the extensions the page asked for. */
static int
pixels_type_valid(
	const struct webgl_context *context,
	GLenum type)
{
	/* The bytes and the three packed shorts, then the extensions'. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
	case GL_UNSIGNED_SHORT_5_6_5:
	case GL_UNSIGNED_SHORT_4_4_4_4:
	case GL_UNSIGNED_SHORT_5_5_5_1:
		return 1;
	case GL_FLOAT:
		return context->float_textures;
	case GL_HALF_FLOAT_OES:
		return context->half_textures;
	case GL_UNSIGNED_SHORT:
	case GL_UNSIGNED_INT:
	case GL_UNSIGNED_INT_24_8:
		return context->depth_textures;
	default:
		break;
	}

	/* Not one. */
	return 0;
}

/* Tells whether a type is one of floats or half floats. */
static int
pixels_floating(
	GLenum type)
{
	/* The two. */
	if (type == GL_FLOAT || type == GL_HALF_FLOAT_OES)
		return 1;

	/* Not one. */
	return 0;
}

/* Tells whether a type goes with a format: the depths with their own alone; 5_6_5 has no alpha, and the other two have it. */
static int
pixels_pair_valid(
	GLenum format,
	GLenum type)
{
	/* Depth is shorts or integers, depth with stencil the packed integers. */
	if (format == GL_DEPTH_COMPONENT) {
		if (type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT)
			return 1;
		return 0;
	}
	if (format == GL_DEPTH_STENCIL) {
		if (type == GL_UNSIGNED_INT_24_8)
			return 1;
		return 0;
	}

	/* The bytes, floats and half floats go with every colour format, the depth types with none. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
	case GL_FLOAT:
	case GL_HALF_FLOAT_OES:
		return 1;
	case GL_UNSIGNED_SHORT:
	case GL_UNSIGNED_INT:
	case GL_UNSIGNED_INT_24_8:
		return 0;
	case GL_UNSIGNED_SHORT_5_6_5:
		if (format == GL_RGB)
			return 1;
		break;
	default:
		if (format == GL_RGBA)
			return 1;
		break;
	}

	/* They do not. */
	return 0;
}

/* The channels of a format. */
static size_t
pixels_channels(
	GLenum format)
{
	/* More than one. */
	switch (format) {
	case GL_RGBA:
		return 4U;
	case GL_RGB:
		return 3U;
	case GL_LUMINANCE_ALPHA:
		return 2U;
	default:
		break;
	}

	/* Succeeded: one channel. */
	return 1U;
}

/* The bytes one texel of the page's takes. */
static size_t
pixels_texel_bytes(
	GLenum format,
	GLenum type)
{
	size_t channels;

	/* A byte, a half or a float a channel. */
	channels = pixels_channels(format);
	if (type == GL_UNSIGNED_BYTE)
		return channels;
	if (type == GL_HALF_FLOAT_OES)
		return channels * 2U;
	if (type == GL_FLOAT)
		return channels * 4U;

	/* Succeeded: a packed short. */
	return 2U;
}

/* The bytes a rectangle of pixels takes from the first byte to the last: every row but the last is aligned. */
static uint64_t
pixels_required(
	GLsizei width,
	GLsizei height,
	size_t texel,
	GLint alignment)
{
	uint64_t row;
	uint64_t unit;
	uint64_t aligned;

	/* Nothing is read of an empty rectangle. */
	if (width <= 0 || height <= 0)
		return 0U;

	/* A row and its length rounded up to the alignment. */
	row = (uint64_t)width * (uint64_t)texel;
	unit = (uint64_t)alignment;
	aligned = (row + unit - 1U) / unit * unit;

	/* Succeeded: the rows before the last one, and the last one. */
	return aligned * (uint64_t)(height - 1) + row;
}

/* Records INVALID_OPERATION for a view that does not hold the type or is too short, and tells whether it serves. */
static int
pixels_view_check(
	struct webgl_context *context,
	const char *function,
	GLenum type,
	const struct webgl_bytes *bytes,
	uint64_t required)
{
	GLenum element;

	/* Bytes are read from bytes, packed shorts and half floats from shorts, floats from floats. */
	element = GL_UNSIGNED_BYTE;
	if (type != GL_UNSIGNED_BYTE)
		element = GL_UNSIGNED_SHORT;
	if (type == GL_FLOAT)
		element = GL_FLOAT;
	if (bytes->element != element) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the view does not hold the type");
		return 0;
	}

	/* Long enough. */
	if ((uint64_t)bytes->count < required) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the view is too short");
		return 0;
	}

	/* Succeeded: it serves. */
	return 1;
}

/* Tells whether the page asked for something that OpenGL ES does not do to its pixels. */
static int
pixels_needs_copy(
	const struct webgl_context *context)
{
	/* Rows turned over, or colour multiplied by alpha. */
	if (context->state.unpack_flip_y)
		return 1;
	if (context->state.unpack_premultiply_alpha)
		return 1;

	/* Neither. */
	return 0;
}

/*
 * Copies a rectangle of the page's pixels into rows one after another, the
 * last row first when the page asked for that, and the colour multiplied by
 * alpha when it asked for that.  The caller frees the copy; NULL without
 * memory.
 */
static unsigned char *
pixels_copy(
	const struct webgl_context *context,
	GLenum format,
	GLenum type,
	GLsizei width,
	GLsizei height,
	const void *data)
{
	const unsigned char *source;
	unsigned char *copy;
	size_t texel;
	size_t row;
	size_t stride;
	size_t unit;
	GLsizei line;
	GLsizei from;

	/* The rows of the page's are aligned, the copy's are not. */
	texel = pixels_texel_bytes(format, type);
	row = (size_t)width * texel;
	unit = (size_t)context->state.unpack_alignment;
	stride = (row + unit - 1U) / unit * unit;
	copy = malloc(row * (size_t)height);
	if (copy == NULL)
		return NULL;

	/* Each row, from the other end when turned over. */
	source = data;
	for (line = 0; line < height; line++) {
		from = line;
		if (context->state.unpack_flip_y)
			from = height - 1 - line;
		memcpy(copy + (size_t)line * row, source + (size_t)from * stride, row);
	}

	/* The colour of each texel of the copy. */
	if (context->state.unpack_premultiply_alpha)
		pixels_premultiply(copy, (size_t)width * (size_t)height, format, type);

	/* Succeeded: the copy. */
	return copy;
}

/* Multiplies the colour of each texel by its alpha; a format without alpha or without colour has nothing to do. */
static void
pixels_premultiply(
	unsigned char *pixels,
	size_t texels,
	GLenum format,
	GLenum type)
{
	size_t texel;
	size_t index;

	/* Only the formats with both colour and alpha. */
	if (format != GL_RGBA && format != GL_LUMINANCE_ALPHA)
		return;

	/* Each texel, by the way its channels are laid out. */
	texel = pixels_texel_bytes(format, type);
	for (index = 0U; index < texels; index++) {
		if (type == GL_UNSIGNED_BYTE)
			pixels_premultiply_bytes(pixels + index * texel, format);
		else if (type == GL_FLOAT || type == GL_HALF_FLOAT_OES)
			pixels_premultiply_float(pixels + index * texel, format, type);
		else
			pixels_premultiply_short(pixels + index * texel, type);
	}
}

/* Multiplies the colour of a texel of bytes, whose alpha is its last byte. */
static void
pixels_premultiply_bytes(
	unsigned char *texel,
	GLenum format)
{
	unsigned colours;
	unsigned channel;
	unsigned alpha;

	/* Three colours before the alpha, or one. */
	colours = 3U;
	if (format == GL_LUMINANCE_ALPHA)
		colours = 1U;
	alpha = texel[colours];

	/* Each colour as a part of 255. */
	for (channel = 0U; channel < colours; channel++)
		texel[channel] = (unsigned char)pixels_scale(texel[channel], alpha, 255U);
}

/* Multiplies the colour of a packed short texel, its low byte first. */
static void
pixels_premultiply_short(
	unsigned char *texel,
	GLenum type)
{
	unsigned value;
	unsigned alpha;
	unsigned red;
	unsigned green;
	unsigned blue;

	/* The texel as a number, as OpenGL ES reads it. */
	value = (unsigned)texel[0] | ((unsigned)texel[1] << 8);

	/* Four bits each: the colours as parts of 15.  Five bits each with one of alpha: the colour stays or goes. */
	if (type == GL_UNSIGNED_SHORT_4_4_4_4) {
		alpha = value & 15U;
		red = pixels_scale((value >> 12) & 15U, alpha, 15U);
		green = pixels_scale((value >> 8) & 15U, alpha, 15U);
		blue = pixels_scale((value >> 4) & 15U, alpha, 15U);
		value = (red << 12) | (green << 8) | (blue << 4) | alpha;
	} else if ((value & 1U) == 0U) {
		value = 0U;
	}

	/* The texel back, its low byte first. */
	texel[0] = (unsigned char)(value & 255U);
	texel[1] = (unsigned char)(value >> 8);
}

/* Multiplies the colour of a texel of floats or half floats, whose alpha is its last channel. */
static void
pixels_premultiply_float(
	unsigned char *texel,
	GLenum format,
	GLenum type)
{
	size_t colours;
	size_t channel;
	size_t width;
	float alpha;
	float value;

	/* Three colours before the alpha, or one. */
	colours = 3U;
	if (format == GL_LUMINANCE_ALPHA)
		colours = 1U;
	width = 4U;
	if (type == GL_HALF_FLOAT_OES)
		width = 2U;
	alpha = pixels_channel_read(texel + colours * width, type);

	/* Each colour times it, neither rounded to a byte nor clamped. */
	for (channel = 0U; channel < colours; channel++) {
		value = pixels_channel_read(texel + channel * width, type);
		pixels_channel_write(texel + channel * width, type, value * alpha);
	}
}

/* Reads a float or half float channel, wherever it is aligned. */
static float
pixels_channel_read(
	const unsigned char *at,
	GLenum type)
{
	uint16_t half;
	float value;

	/* A half float is widened. */
	if (type == GL_HALF_FLOAT_OES) {
		memcpy(&half, at, sizeof(half));
		value = pixels_half_to_float(half);
		return value;
	}

	/* Succeeded: the float. */
	memcpy(&value, at, sizeof(value));
	return value;
}

/* Writes a float or half float channel, wherever it is aligned. */
static void
pixels_channel_write(
	unsigned char *at,
	GLenum type,
	float value)
{
	uint16_t half;

	/* A half float is narrowed. */
	if (type == GL_HALF_FLOAT_OES) {
		half = pixels_float_to_half(value);
		memcpy(at, &half, sizeof(half));
		return;
	}

	memcpy(at, &value, sizeof(value));
}

/* The float a half float's bits stand for: subnormals, infinities and NaN included. */
static float
pixels_half_to_float(
	uint16_t half)
{
	uint32_t sign;
	uint32_t exponent;
	uint32_t mantissa;
	uint32_t bits;
	float value;

	/* The three parts. */
	sign = (uint32_t)(half & 0x8000U) << 16;
	exponent = ((uint32_t)half >> 10) & 31U;
	mantissa = (uint32_t)half & 0x3ffU;

	/* Infinity and NaN, a normal number, a subnormal one made normal, or zero. */
	bits = sign;
	if (exponent == 31U) {
		bits |= 0x7f800000U | (mantissa << 13);
	} else if (exponent != 0U) {
		bits |= ((exponent + 112U) << 23) | (mantissa << 13);
	} else if (mantissa != 0U) {
		for (exponent = 113U; (mantissa & 0x400U) == 0U; exponent--)
			mantissa <<= 1;
		bits |= (exponent << 23) | ((mantissa & 0x3ffU) << 13);
	}

	/* Succeeded: the float of those bits. */
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* The half float nearest a float, ties to the even one: too large a one is infinity, too small a one zero. */
static uint16_t
pixels_float_to_half(
	float value)
{
	uint32_t bits;
	uint32_t sign;
	uint32_t exponent;
	uint32_t mantissa;
	uint32_t half;
	uint32_t rest;
	uint32_t middle;
	uint32_t shift;

	/* The three parts. */
	memcpy(&bits, &value, sizeof(bits));
	sign = (bits >> 16) & 0x8000U;
	exponent = (bits >> 23) & 0xffU;
	mantissa = bits & 0x7fffffU;

	/* Infinity and NaN, then what is past the largest half. */
	if (exponent == 0xffU) {
		half = 0x7c00U;
		if (mantissa != 0U)
			half = 0x7e00U;
		return (uint16_t)(sign | half);
	}
	if (exponent >= 143U)
		return (uint16_t)(sign | 0x7c00U);

	/* A normal half drops 13 bits of mantissa; a subnormal one more, from the mantissa with its leading 1. */
	if (exponent >= 113U) {
		shift = 13U;
		half = ((exponent - 112U) << 10) | (mantissa >> shift);
	} else {
		if (exponent < 102U)
			return (uint16_t)sign;
		mantissa |= 0x800000U;
		shift = 126U - exponent;
		half = mantissa >> shift;
	}

	/* The dropped bits round it, a carry going into the exponent. */
	rest = mantissa & ((1U << shift) - 1U);
	middle = 1U << (shift - 1U);
	if (rest > middle || (rest == middle && (half & 1U) != 0U))
		half++;

	/* Succeeded: the half. */
	return (uint16_t)(sign | half);
}

/* A colour as a part of the largest, multiplied by an alpha of the same range and rounded. */
static unsigned
pixels_scale(
	unsigned colour,
	unsigned alpha,
	unsigned largest)
{
	/* Succeeded: the nearest part. */
	return (colour * alpha + largest / 2U) / largest;
}

/*
 * Gives what OpenGL ES is given for the pixels of a call: *source is the
 * page's bytes, or *copy, rows one after another, of a picture or of bytes
 * the page asked to be changed.  The caller frees *copy, which is NULL when
 * there is none.  Returns -1 without memory.
 */
static int
pixels_source(
	const struct webgl_context *context,
	GLenum format,
	GLenum type,
	GLsizei width,
	GLsizei height,
	const struct webgl_bytes *bytes,
	const struct webgl_picture *picture,
	const void **source,
	unsigned char **copy)
{
	unsigned char *made;
	int needed;

	/* The page's bytes as they are. */
	needed = pixels_needs_copy(context);
	if (picture == NULL && !needed) {
		*source = bytes->data;
		*copy = NULL;
		return 0;
	}

	/* A copy of the picture, or of the bytes. */
	if (picture != NULL)
		made = pixels_convert(context, format, type, picture);
	else
		made = pixels_copy(context, format, type, width, height, bytes->data);
	if (made == NULL)
		return -1;

	/* Succeeded: the copy is what is given. */
	*source = made;
	*copy = made;
	return 0;
}

/*
 * Writes a picture as bytes of a format and type, rows one after another: the
 * last row first and the colours multiplied by alpha when the page's unpack
 * parameters ask, or as the picture was settled.  A picture without pixels
 * gives zeros.  The caller has checked that the picture, which is not empty,
 * is the size of a level, and frees the copy; NULL without memory.
 */
static unsigned char *
pixels_convert(
	const struct webgl_context *context,
	GLenum format,
	GLenum type,
	const struct webgl_picture *picture)
{
	unsigned char *copy;
	unsigned char *out;
	const uint32_t *row;
	size_t texel;
	size_t stride;
	GLsizei line;
	GLsizei from;
	GLsizei column;
	int flip;
	int multiply;

	/* What the page asks for, which a settled picture does not look at. */
	flip = context->state.unpack_flip_y;
	multiply = context->state.unpack_premultiply_alpha;
	if (picture->settled) {
		flip = 0;
		multiply = picture->multiplied;
	}

	/* The copy, zeros for a transparent picture. */
	texel = pixels_texel_bytes(format, type);
	stride = (size_t)picture->width * texel;
	copy = calloc((size_t)picture->height, stride);
	if (copy == NULL)
		return NULL;
	if (picture->pixels == NULL)
		return copy;

	/* Each pixel of each row, from the other end when turned over. */
	for (line = 0; line < picture->height; line++) {
		from = line;
		if (flip)
			from = picture->height - 1 - line;
		row = picture->pixels + (size_t)from * (size_t)picture->width;
		out = copy + (size_t)line * stride;
		for (column = 0; column < picture->width; column++)
			pixels_texel_write(out + (size_t)column * texel, row[column], format, type, multiply);
	}

	/* Succeeded: the copy. */
	return copy;
}

/*
 * Writes one texel of an 0xAARRGGBB colour: the channels the format has, the
 * upper bits of each for a packed short (its low byte first), or each as a
 * part of 255 for floats and half floats.
 */
static void
pixels_texel_write(
	unsigned char *texel,
	uint32_t colour,
	GLenum format,
	GLenum type,
	int multiply)
{
	unsigned alpha;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned value;
	int floating;

	/* Floats and half floats are written apart, so that their products are not rounded to bytes. */
	floating = pixels_floating(type);
	if (floating) {
		pixels_texel_write_float(texel, colour, format, type, multiply);
		return;
	}

	/* The channels, multiplied by alpha when asked. */
	alpha = (colour >> 24) & 255U;
	red = (colour >> 16) & 255U;
	green = (colour >> 8) & 255U;
	blue = colour & 255U;
	if (multiply) {
		red = pixels_scale(red, alpha, 255U);
		green = pixels_scale(green, alpha, 255U);
		blue = pixels_scale(blue, alpha, 255U);
	}

	/* A packed short. */
	if (type != GL_UNSIGNED_BYTE) {
		if (type == GL_UNSIGNED_SHORT_5_6_5)
			value = ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3);
		else if (type == GL_UNSIGNED_SHORT_4_4_4_4)
			value = ((red >> 4) << 12) | ((green >> 4) << 8) | ((blue >> 4) << 4) | (alpha >> 4);
		else
			value = ((red >> 3) << 11) | ((green >> 3) << 6) | ((blue >> 3) << 1) | (alpha >> 7);
		texel[0] = (unsigned char)(value & 255U);
		texel[1] = (unsigned char)(value >> 8);
		return;
	}

	/* One byte a channel: luminance takes the red. */
	switch (format) {
	case GL_RGBA:
		texel[0] = (unsigned char)red;
		texel[1] = (unsigned char)green;
		texel[2] = (unsigned char)blue;
		texel[3] = (unsigned char)alpha;
		break;
	case GL_RGB:
		texel[0] = (unsigned char)red;
		texel[1] = (unsigned char)green;
		texel[2] = (unsigned char)blue;
		break;
	case GL_LUMINANCE_ALPHA:
		texel[0] = (unsigned char)red;
		texel[1] = (unsigned char)alpha;
		break;
	case GL_ALPHA:
		texel[0] = (unsigned char)alpha;
		break;
	default:
		texel[0] = (unsigned char)red;
		break;
	}
}

/* Writes one texel of floats or half floats of an 0xAARRGGBB colour, each channel a part of 255; luminance takes the red. */
static void
pixels_texel_write_float(
	unsigned char *texel,
	uint32_t colour,
	GLenum format,
	GLenum type,
	int multiply)
{
	float values[4];
	float alpha;
	float red;
	float green;
	float blue;
	size_t channels;
	size_t index;
	size_t width;

	/* The channels, multiplied by alpha when asked. */
	alpha = (float)((colour >> 24) & 255U) / 255.0f;
	red = (float)((colour >> 16) & 255U) / 255.0f;
	green = (float)((colour >> 8) & 255U) / 255.0f;
	blue = (float)(colour & 255U) / 255.0f;
	if (multiply) {
		red *= alpha;
		green *= alpha;
		blue *= alpha;
	}

	/* The channels of the format, in its order. */
	channels = pixels_channels(format);
	values[0] = red;
	values[1] = green;
	values[2] = blue;
	values[3] = alpha;
	if (format == GL_LUMINANCE_ALPHA)
		values[1] = alpha;
	if (format == GL_ALPHA)
		values[0] = alpha;

	/* Each written. */
	width = 4U;
	if (type == GL_HALF_FLOAT_OES)
		width = 2U;
	for (index = 0U; index < channels; index++)
		pixels_channel_write(texel + index * width, type, values[index]);
}
