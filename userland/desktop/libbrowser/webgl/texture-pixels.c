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
 * then given like the page's bytes.
 */

#include "webgl/internal.h"

#include <stdlib.h>
#include <string.h>

/* The most bytes one level may take in OpenGL ES, which keeps four a texel. */
#define PIXELS_MOST_LEVEL_BYTES		(UINT64_C(1) << 30)

/* The bytes of a texel OpenGL ES keeps of the unsized formats. */
#define PIXELS_KEPT_BYTES		4U

static void pixels_image(struct webgl_context *context, GLenum target, GLint level, GLint internal_format, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const struct webgl_bytes *bytes, int settled);
static void pixels_sub_image(struct webgl_context *context, GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const struct webgl_bytes *bytes, int settled);
static unsigned char *pixels_convert(const struct webgl_context *context, GLenum format, GLenum type, const struct webgl_picture *picture, struct webgl_bytes *bytes);
static void pixels_texel_write(unsigned char *texel, uint32_t colour, GLenum format, GLenum type, int multiply);
static int pixels_format_check(struct webgl_context *context, const char *function, GLenum format, GLenum type);
static int pixels_format_valid(GLenum format);
static int pixels_type_valid(GLenum type);
static int pixels_pair_valid(GLenum format, GLenum type);
static size_t pixels_texel_bytes(GLenum format, GLenum type);
static uint64_t pixels_required(GLsizei width, GLsizei height, size_t texel, GLint alignment);
static int pixels_view_check(struct webgl_context *context, const char *function, GLenum type, const struct webgl_bytes *bytes, uint64_t required);
static int pixels_needs_copy(const struct webgl_context *context);
static unsigned char *pixels_copy(const struct webgl_context *context, GLenum format, GLenum type, GLsizei width, GLsizei height, const void *data);
static void pixels_premultiply(unsigned char *pixels, size_t texels, GLenum format, GLenum type);
static void pixels_premultiply_bytes(unsigned char *texel, GLenum format);
static void pixels_premultiply_short(unsigned char *texel, GLenum type);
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
	pixels_image(context, target, level, internal_format, width, height, border, format, type, bytes, 0);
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
	pixels_sub_image(context, target, level, x, y, width, height, format, type, bytes, 0);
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
	struct webgl_bytes bytes;
	unsigned char *copy;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The picture as bytes of the format and type, in the page's row layout. */
	copy = pixels_convert(context, format, type, picture, &bytes);
	if (copy == NULL) {
		webgl_memory_refused(context, "texImage2D", "no memory for the pixels");
		return;
	}

	/* The level, with the checks the page's bytes have. */
	pixels_image(context, target, level, internal_format, picture->width, picture->height, 0, format, type, &bytes, 1);
	free(copy);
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
	struct webgl_bytes bytes;
	unsigned char *copy;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The picture as bytes of the format and type, in the page's row layout. */
	copy = pixels_convert(context, format, type, picture, &bytes);
	if (copy == NULL) {
		webgl_memory_refused(context, "texSubImage2D", "no memory for the pixels");
		return;
	}

	/* The rectangle, with the checks the page's bytes have. */
	pixels_sub_image(context, target, level, x, y, picture->width, picture->height, format, type, &bytes, 1);
	free(copy);
}

/*
 * Makes a level of the page's bytes, or of bytes already turned over and
 * multiplied as they are to be (settled).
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
	int settled)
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
	int needed;
	int begun;
	int failed;
	int error;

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
	valid = pixels_format_valid((GLenum)internal_format);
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

	/* The page's bytes are enough for the size. */
	texel = pixels_texel_bytes(format, type);
	required = pixels_required(width, height, texel, context->state.unpack_alignment);
	if (bytes->data != NULL) {
		valid = pixels_view_check(context, "texImage2D", type, bytes, required);
		if (!valid)
			return;
	}

	/* A level that OpenGL ES could keep. */
	kept = (uint64_t)width * (uint64_t)height * PIXELS_KEPT_BYTES;
	if (kept > PIXELS_MOST_LEVEL_BYTES) {
		webgl_error(context, "texImage2D", GL_OUT_OF_MEMORY, "the level is too large");
		return;
	}

	/* What OpenGL ES is given: the page's bytes, a copy of them, or nothing (which gives zeros). */
	source = NULL;
	copy = NULL;
	needed = pixels_needs_copy(context);
	if (settled)
		needed = 0;
	if (required != 0U && bytes->data != NULL) {
		source = bytes->data;
		if (needed) {
			copy = pixels_copy(context, format, type, width, height, bytes->data);
			if (copy == NULL) {
				webgl_memory_refused(context, "texImage2D", "no memory for the pixels");
				return;
			}
			source = copy;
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

	/* The level's memory, counted before OpenGL ES lets the old level go. */
	wanted = webgl_texture_bytes_with(texture, target, level, width, height);
	error = webgl_texture_reserve(context, texture, wanted);
	if (error != 0) {
		free(copy);
		webgl_memory_refused(context, "texImage2D", "no memory for the level");
		return;
	}

	/* The level is given to OpenGL ES, whose errors are kept apart from this call's.  A copy has its rows one after another. */
	begun = webgl_context_begin(context);
	if (begun != 0) {
		webgl_texture_settle(context, texture);
		free(copy);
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
	webgl_texture_level_set(texture, target, level, width, height, format, type);
	webgl_texture_settle(context, texture);
	webgl_context_spend(context, kept);
}

/* Replaces a rectangle with the page's bytes, or with bytes already as they are to be (settled). */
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
	int settled)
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
	int needed;
	int begun;
	int failed;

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

	/* Bytes of the page's, enough for the rectangle. */
	if (bytes->data == NULL) {
		webgl_error(context, "texSubImage2D", GL_INVALID_VALUE, "no pixels");
		return;
	}
	texel = pixels_texel_bytes(format, type);
	required = pixels_required(width, height, texel, context->state.unpack_alignment);
	valid = pixels_view_check(context, "texSubImage2D", type, bytes, required);
	if (!valid)
		return;

	/* Nothing to write. */
	if (required == 0U)
		return;

	/* What OpenGL ES is given: the page's bytes or a copy of them. */
	source = bytes->data;
	copy = NULL;
	needed = pixels_needs_copy(context);
	if (settled)
		needed = 0;
	if (needed) {
		copy = pixels_copy(context, format, type, width, height, bytes->data);
		if (copy == NULL) {
			webgl_error(context, "texSubImage2D", GL_OUT_OF_MEMORY, "no memory for the pixels");
			return;
		}
		source = copy;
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
	webgl_context_spend(context, (uint64_t)width * (uint64_t)height * PIXELS_KEPT_BYTES);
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

	/* The five unsized formats. */
	valid = pixels_format_valid(format);
	if (!valid) {
		webgl_error(context, function, GL_INVALID_ENUM, "format is not a format");
		return 0;
	}

	/* The four types. */
	valid = pixels_type_valid(type);
	if (!valid) {
		webgl_error(context, function, GL_INVALID_ENUM, "type is not a type");
		return 0;
	}

	/* Succeeded: both are known. */
	return 1;
}

/* Tells whether a value is one of the unsized formats of WebGL 1. */
static int
pixels_format_valid(
	GLenum format)
{
	/* The five of them. */
	switch (format) {
	case GL_ALPHA:
	case GL_RGB:
	case GL_RGBA:
	case GL_LUMINANCE:
	case GL_LUMINANCE_ALPHA:
		return 1;
	default:
		break;
	}

	/* Not one. */
	return 0;
}

/* Tells whether a value is one of the types of pixels of WebGL 1. */
static int
pixels_type_valid(
	GLenum type)
{
	/* The bytes and the three packed shorts. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
	case GL_UNSIGNED_SHORT_5_6_5:
	case GL_UNSIGNED_SHORT_4_4_4_4:
	case GL_UNSIGNED_SHORT_5_5_5_1:
		return 1;
	default:
		break;
	}

	/* Not one. */
	return 0;
}

/* Tells whether a type goes with a format: 5_6_5 has no alpha, and the other two have it. */
static int
pixels_pair_valid(
	GLenum format,
	GLenum type)
{
	/* The bytes go with every format. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
		return 1;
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

/* The bytes one texel of the page's takes. */
static size_t
pixels_texel_bytes(
	GLenum format,
	GLenum type)
{
	/* A packed short. */
	if (type != GL_UNSIGNED_BYTE)
		return 2U;

	/* One byte a channel. */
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

	/* Bytes are read from bytes, packed shorts from shorts. */
	element = GL_UNSIGNED_BYTE;
	if (type != GL_UNSIGNED_BYTE)
		element = GL_UNSIGNED_SHORT;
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
 * Writes a picture as bytes of a format and type, rows aligned as the page's
 * unpack alignment says: the last row first and the colours multiplied by
 * alpha when the page's unpack parameters ask, or as the picture was settled.
 * A picture without pixels gives zeros.  *bytes describes the copy, which the
 * caller frees; NULL without memory.
 */
static unsigned char *
pixels_convert(
	const struct webgl_context *context,
	GLenum format,
	GLenum type,
	const struct webgl_picture *picture,
	struct webgl_bytes *bytes)
{
	unsigned char *copy;
	unsigned char *out;
	const uint32_t *row;
	size_t texel;
	size_t stride;
	size_t unit;
	size_t size;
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

	/* The copy, zeros for a transparent picture; an empty picture still has a place. */
	texel = pixels_texel_bytes(format, type);
	unit = (size_t)context->state.unpack_alignment;
	stride = ((size_t)picture->width * texel + unit - 1U) / unit * unit;
	size = stride * (size_t)picture->height;
	copy = calloc(size + 1U, 1U);
	if (copy == NULL)
		return NULL;
	bytes->data = copy;
	bytes->count = size;
	bytes->element = GL_UNSIGNED_BYTE;
	if (type != GL_UNSIGNED_BYTE)
		bytes->element = GL_UNSIGNED_SHORT;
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
 * upper bits of each for a packed short (its low byte first).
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
