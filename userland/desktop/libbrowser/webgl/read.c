/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the picture back: readPixels, copyTexImage2D, copyTexSubImage2D and
 * the whole drawing buffer for the browser.  WebGL leaves a pixel outside what
 * is read as the page had it, where OpenGL ES writes zeros, so the layer asks
 * OpenGL ES only for the part of a rectangle that lies inside and puts it in
 * place itself.  A drawing buffer with antialiasing is read from its resolved
 * picture.  A page's framebuffer of floats or half floats is read as floats,
 * and a copy from it makes a level of its type.
 */

#include "webgl/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a pixel readPixels gives: RGBA of unsigned bytes, or of floats from a target of floats. */
#define READ_PIXEL_BYTES	4U
#define READ_FLOAT_PIXEL_BYTES	16U

/*
 * The part of a rectangle a call asks for that lies inside what is read: where
 * it starts, its size (0 by 0 when nothing lies inside), and how far into the
 * rectangle asked for it starts.
 */
struct read_area {
	GLint x;
	GLint y;
	GLsizei width;
	GLsizei height;
	GLsizei left;
	GLsizei below;
};

static int read_format_check(struct webgl_context *context, GLenum format, GLenum type);
static int read_internal_format(GLenum format);
static GLenum read_source_colour(struct webgl_context *context, const char *function);
static void read_clip(const struct webgl_context *context, GLint x, GLint y, GLsizei width, GLsizei height, struct read_area *area);
static int read_source_begin(struct webgl_context *context);
static void read_source_end(struct webgl_context *context, int layered);
static int read_area_pixels(struct webgl_context *context, const struct read_area *area, GLenum type, unsigned char *pixels);
static void read_failed(struct webgl_context *context);
static void read_opaque(unsigned char *pixels, size_t texels);
static int read_copy_check(struct webgl_context *context, const char *function, const struct webgl_texture *texture, GLenum target, GLint level, GLenum format, GLenum colour);

/*
 * Reads a rectangle of what is drawn to into the page's view, rows from the
 * bottom up, each aligned by the pack alignment.  Pixels outside, and the
 * bytes between rows, are left as they are.
 */
void
webgl_read_pixels(
	struct webgl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type,
	void *data,
	size_t count,
	GLenum element)
{
	struct read_area area;
	unsigned char *pixels;
	unsigned char *into;
	uint64_t required;
	uint64_t row;
	uint64_t unit;
	uint64_t stride;
	size_t texels;
	size_t wide;
	size_t pixel;
	GLsizei line;
	GLenum colour;
	GLenum source;
	GLenum wanted;
	int lost;
	int known;
	int begun;
	int failed;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* RGBA of unsigned bytes or of floats; which of the two what is read takes is checked below. */
	known = read_format_check(context, format, type);
	if (!known)
		return;

	/* A view of the type read, and a size that is not negative. */
	if (data == NULL) {
		webgl_error(context, "readPixels", GL_INVALID_VALUE, "no pixels");
		return;
	}
	if (width < 0 || height < 0) {
		webgl_error(context, "readPixels", GL_INVALID_VALUE, "the size is negative");
		return;
	}
	if (element != type) {
		webgl_error(context, "readPixels", GL_INVALID_OPERATION, "the view does not hold the type read");
		return;
	}

	/*
	 * Every row but the last is aligned.  A row is at most 2^35 bytes and there are fewer than 2^31; the rows before
	 * the last are multiplied out only when the view could hold them, so that nothing wraps.
	 */
	pixel = READ_PIXEL_BYTES;
	if (type == GL_FLOAT)
		pixel = READ_FLOAT_PIXEL_BYTES;
	row = (uint64_t)width * pixel;
	unit = (uint64_t)context->state.pack_alignment;
	stride = (row + unit - 1U) / unit * unit;
	required = 0U;
	if (width > 0 && height > 0) {
		if ((uint64_t)(height - 1) > (uint64_t)count / stride) {
			webgl_error(context, "readPixels", GL_INVALID_OPERATION, "the view is too short");
			return;
		}
		required = stride * (uint64_t)(height - 1) + row;
	}
	if ((uint64_t)count < required) {
		webgl_error(context, "readPixels", GL_INVALID_OPERATION, "the view is too short");
		return;
	}

	/* A framebuffer that can be read, with colour. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	colour = read_source_colour(context, "readPixels");
	if (colour == 0U)
		return;

	/* Floats and half floats are read as floats, everything else as unsigned bytes. */
	source = webgl_framebuffer_colour_type(context);
	wanted = GL_UNSIGNED_BYTE;
	if (source != GL_UNSIGNED_BYTE)
		wanted = GL_FLOAT;
	if (type != wanted) {
		webgl_error(context, "readPixels", GL_INVALID_OPERATION, "the type does not fit what is read");
		return;
	}

	/* The part that lies inside; nothing is read when there is none. */
	read_clip(context, x, y, width, height, &area);
	if (area.width == 0 || area.height == 0)
		return;

	/* The part is read into memory of the layer's own, tightly packed. */
	texels = (size_t)area.width * (size_t)area.height;
	pixels = NULL;
	if (texels <= SIZE_MAX / pixel)
		pixels = malloc(texels * pixel);
	if (pixels == NULL) {
		webgl_error(context, "readPixels", GL_OUT_OF_MEMORY, "no memory for the pixels");
		return;
	}
	failed = read_area_pixels(context, &area, type, pixels);
	if (failed) {
		free(pixels);
		webgl_error(context, "readPixels", GL_OUT_OF_MEMORY, "the pixels could not be read");
		return;
	}

	/* What has no alpha reads 1, whatever OpenGL ES keeps there. */
	if (colour == GL_RGB)
		read_opaque(pixels, texels);

	/* Each row of the part into its place of the view, whose length was checked against the whole rectangle. */
	wide = (size_t)area.width * pixel;
	for (line = 0; line < area.height; line++) {
		into = (unsigned char *)data + (size_t)(area.below + line) * (size_t)stride + (size_t)area.left * pixel;
		memcpy(into, pixels + (size_t)line * wide, wide);
	}
	free(pixels);
}

/*
 * Makes a level of the texture bound to an image target from a rectangle of
 * what is drawn to.  Pixels outside it are 0.
 */
void
webgl_copy_tex_image_2d(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLenum internal_format,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLint border)
{
	struct webgl_texture *texture;
	uint64_t kept;
	uint64_t wanted;
	GLenum colour;
	GLenum type;
	int lost;
	int image;
	int known;
	int valid;
	int begun;
	int layered;
	int failed;
	int error;
	int was_depth;
	int is_depth;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* An image target, then the texture bound to it. */
	image = webgl_texture_image_target(target);
	if (!image) {
		webgl_error(context, "copyTexImage2D", GL_INVALID_ENUM, "target is not a texture image target");
		return;
	}
	texture = webgl_texture_bound(context, target, "copyTexImage2D");
	if (texture == NULL)
		return;

	/* An unsized internal format, and a level, size and border of an image. */
	known = read_internal_format(internal_format);
	if (!known) {
		webgl_error(context, "copyTexImage2D", GL_INVALID_ENUM, "internalformat is not an internal format");
		return;
	}
	valid = webgl_texture_image_check(context, "copyTexImage2D", target, level, width, height, border);
	if (!valid)
		return;

	/* A framebuffer that can be read, whose colour has what the format asks. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	colour = read_source_colour(context, "copyTexImage2D");
	if (colour == 0U)
		return;
	valid = read_copy_check(context, "copyTexImage2D", texture, target, level, internal_format, colour);
	if (!valid)
		return;

	/* The level takes the type of what is read, and is one that OpenGL ES could keep. */
	type = webgl_framebuffer_colour_type(context);
	kept = (uint64_t)width * (uint64_t)height * webgl_texel_kept(type);
	if (kept > WEBGL_MOST_LEVEL_BYTES) {
		webgl_error(context, "copyTexImage2D", GL_OUT_OF_MEMORY, "the level is too large");
		return;
	}

	/* Its memory, counted before the old level goes. */
	wanted = webgl_texture_bytes_with(texture, target, level, width, height, type);
	error = webgl_texture_reserve(context, texture, wanted);
	if (error != 0) {
		webgl_memory_refused(context, "copyTexImage2D", "no memory for the level");
		return;
	}

	/* A level of no pixels is made empty; else OpenGL ES copies, and its errors are kept apart from this call's. */
	if (width == 0 || height == 0) {
		webgl_error_gather(context);
		glTexImage2D(target, level, (GLint)internal_format, width, height, 0, internal_format, type, NULL);
		failed = webgl_gl_failed();
	} else {
		layered = read_source_begin(context);
		glCopyTexImage2D(target, level, internal_format, x, y, width, height, 0);
		failed = webgl_gl_failed();
		read_source_end(context, layered);
	}
	if (failed) {
		webgl_texture_settle(context, texture);
		read_failed(context);
		webgl_error(context, "copyTexImage2D", GL_OUT_OF_MEMORY, "no memory for the level");
		return;
	}

	/* The level is the texture's, and what was copied stays in the recording until a submit. */
	was_depth = webgl_texture_depth(texture);
	webgl_texture_level_set(texture, target, level, width, height, internal_format, type);
	webgl_texture_settle(context, texture);

	/* A texture that was one of depth has the page's filters given again. */
	is_depth = webgl_texture_depth(texture);
	if (was_depth != is_depth)
		webgl_texture_filters_give(texture);
	webgl_context_spend(context, kept, 0U);
}

/*
 * Copies a rectangle of what is drawn to into a level of the texture bound to
 * an image target.  Pixels outside what is read leave the level as it was.
 */
void
webgl_copy_tex_sub_image_2d(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLint to_x,
	GLint to_y,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height)
{
	const struct webgl_texture_level *made;
	struct webgl_texture *texture;
	struct read_area area;
	GLenum colour;
	GLint levels;
	int lost;
	int image;
	int valid;
	int begun;
	int layered;
	int failed;
	int depth;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* An image target, then the texture bound to it. */
	image = webgl_texture_image_target(target);
	if (!image) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_ENUM, "target is not a texture image target");
		return;
	}
	texture = webgl_texture_bound(context, target, "copyTexSubImage2D");
	if (texture == NULL)
		return;

	/* A level there can be, and a rectangle that starts inside it and is not negative. */
	levels = webgl_texture_level_count(context, target);
	if (level < 0 || level >= levels) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_VALUE, "level is not a level");
		return;
	}
	if (width < 0 || height < 0) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_VALUE, "the size is negative");
		return;
	}
	if (to_x < 0 || to_y < 0) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_VALUE, "the offset is negative");
		return;
	}

	/* A level that was made, holding the whole rectangle; the sum is of 64 bits, so that it cannot wrap. */
	made = webgl_texture_level_find(texture, target, level);
	if (made == NULL) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_OPERATION, "the level has no image");
		return;
	}

	/* A depth level takes nothing from what is drawn to. */
	depth = webgl_depth_format(made->format);
	if (depth) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_OPERATION, "a depth level is not copied into");
		return;
	}
	if ((int64_t)to_x + (int64_t)width > (int64_t)made->width || (int64_t)to_y + (int64_t)height > (int64_t)made->height) {
		webgl_error(context, "copyTexSubImage2D", GL_INVALID_VALUE, "the rectangle is past the end of the level");
		return;
	}

	/* A framebuffer that can be read, whose colour has what the level's format asks. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	colour = read_source_colour(context, "copyTexSubImage2D");
	if (colour == 0U)
		return;
	valid = read_copy_check(context, "copyTexSubImage2D", texture, target, level, made->format, colour);
	if (!valid)
		return;

	/* The part that lies inside what is read goes to the same place of the rectangle written. */
	read_clip(context, x, y, width, height, &area);
	if (area.width == 0 || area.height == 0)
		return;

	/* OpenGL ES copies it, its errors kept apart from this call's. */
	layered = read_source_begin(context);
	glCopyTexSubImage2D(target, level, to_x + area.left, to_y + area.below, area.x, area.y, area.width, area.height);
	failed = webgl_gl_failed();
	read_source_end(context, layered);
	if (failed) {
		read_failed(context);
		webgl_error(context, "copyTexSubImage2D", GL_OUT_OF_MEMORY, "no memory for the pixels");
		return;
	}

	/* What was copied stays in the recording until a submit. */
	webgl_context_spend(context, (uint64_t)area.width * (uint64_t)area.height * webgl_texel_kept(made->type), 0U);
}

/*
 * Reads the whole drawing buffer for the browser, the lowest row first.  The
 * page's state, errors and picture are left as they are.
 */
int
webgl_read_picture(
	struct webgl_context *context,
	unsigned char *rgba,
	size_t bytes)
{
	const struct webgl_drawbuffer *drawbuffer;
	uint64_t texels;
	int lost;
	int begun;
	int failed;

	/* A lost context has no picture. */
	lost = webgl_context_lost(context);
	if (lost)
		return EIO;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return begun;

	/* Room for every pixel of the drawing buffer. */
	drawbuffer = &context->drawbuffer;
	texels = (uint64_t)drawbuffer->width * (uint64_t)drawbuffer->height;
	if ((uint64_t)bytes < texels * READ_PIXEL_BYTES)
		return EINVAL;

	/* The drawing buffer, resolved when it is antialiased, is read as the layer's own call. */
	webgl_state_layer_begin(context);
	if (drawbuffer->resolve != 0U) {
		webgl_drawbuffer_resolve(context);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, drawbuffer->resolve);
	} else {
		glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->framebuffer);
	}
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, (GLsizei)drawbuffer->width, (GLsizei)drawbuffer->height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	failed = webgl_gl_failed();
	glPixelStorei(GL_PACK_ALIGNMENT, context->state.pack_alignment);
	webgl_state_layer_end(context);
	if (failed) {
		read_failed(context);
		return EIO;
	}

	/* A drawing buffer without alpha reads 1. */
	if (!context->attributes.alpha)
		read_opaque(rgba, (size_t)texels);

	/* Succeeded: the picture is read. */
	return 0;
}

/* Whether readPixels may take a format and type; else records INVALID_OPERATION for a pair there is, INVALID_ENUM for none. */
static int
read_format_check(
	struct webgl_context *context,
	GLenum format,
	GLenum type)
{
	/* The two pairs read, of which what is read takes one. */
	if (format == GL_RGBA && (type == GL_UNSIGNED_BYTE || type == GL_FLOAT))
		return 1;

	/* A format readPixels may name in some pair. */
	if (format != GL_ALPHA && format != GL_RGB && format != GL_RGBA) {
		webgl_error(context, "readPixels", GL_INVALID_ENUM, "format is not a format of readPixels");
		return 0;
	}

	/* A type readPixels may name in some pair. */
	if (type != GL_UNSIGNED_BYTE &&
	    type != GL_UNSIGNED_SHORT_5_6_5 &&
	    type != GL_UNSIGNED_SHORT_4_4_4_4 &&
	    type != GL_UNSIGNED_SHORT_5_5_5_1 &&
	    type != GL_FLOAT) {
		webgl_error(context, "readPixels", GL_INVALID_ENUM, "type is not a type of readPixels");
		return 0;
	}

	/* Both are known, but do not make a pair read. */
	webgl_error(context, "readPixels", GL_INVALID_OPERATION, "only RGBA of unsigned bytes or floats is read");
	return 0;
}

/* Tells whether a value is one of the unsized formats a level can be copied into. */
static int
read_internal_format(
	GLenum format)
{
	/* The five of WebGL 1. */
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

/* The colour format of what is read (GL_RGBA or GL_RGB); 0 with the error recorded when nothing can be read.  The context is current. */
static GLenum
read_source_colour(
	struct webgl_context *context,
	const char *function)
{
	GLenum colour;
	int usable;

	/* A complete framebuffer. */
	usable = webgl_framebuffer_usable(context, function);
	if (!usable)
		return 0U;

	/* With colour. */
	colour = webgl_framebuffer_colour(context);
	if (colour == 0U) {
		webgl_error(context, function, GL_INVALID_OPERATION, "there is no colour to read");
		return 0U;
	}

	/* Succeeded: the colour read. */
	return colour;
}

/* Gives the part of a rectangle that lies inside what is read; the sums are of 64 bits, so that they cannot wrap. */
static void
read_clip(
	const struct webgl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	struct read_area *area)
{
	GLsizei most_wide;
	GLsizei most_high;
	int64_t left;
	int64_t bottom;
	int64_t right;
	int64_t top;

	/* The size of what is drawn to, and the rectangle cut to it. */
	webgl_framebuffer_extent(context, &most_wide, &most_high);
	left = x;
	if (left < 0)
		left = 0;
	bottom = y;
	if (bottom < 0)
		bottom = 0;
	right = (int64_t)x + (int64_t)width;
	if (right > (int64_t)most_wide)
		right = most_wide;
	top = (int64_t)y + (int64_t)height;
	if (top > (int64_t)most_high)
		top = most_high;

	/* Nothing of it lies inside. */
	memset(area, 0, sizeof(*area));
	if (right <= left || top <= bottom)
		return;

	/* The part, and how far into the rectangle it starts: fewer than the rectangle's sides, since some of it lies inside. */
	area->x = (GLint)left;
	area->y = (GLint)bottom;
	area->width = (GLsizei)(right - left);
	area->height = (GLsizei)(top - bottom);
	area->left = (GLsizei)(left - (int64_t)x);
	area->below = (GLsizei)(bottom - (int64_t)y);
}

/*
 * Readies the read of what is drawn to, keeping the page's errors.  The
 * drawing buffer with antialiasing is resolved and its resolved picture is
 * read, which the end undoes; tells the end whether it must.
 */
static int
read_source_begin(
	struct webgl_context *context)
{
	/* What is bound can be read as it is. */
	if (context->bindings.framebuffer != NULL || context->drawbuffer.resolve == 0U) {
		webgl_error_gather(context);
		return 0;
	}

	/* The samples are resolved, as the layer's own drawing. */
	webgl_state_layer_begin(context);
	webgl_drawbuffer_resolve(context);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, context->drawbuffer.resolve);

	/* Succeeded: the end puts the page's state back. */
	return 1;
}

/* Puts back what the begin of a read changed. */
static void
read_source_end(
	struct webgl_context *context,
	int layered)
{
	/* Only a resolve changed the page's state. */
	if (layered)
		webgl_state_layer_end(context);
}

/* Reads a part of what is drawn to into tightly packed RGBA of a type; nonzero when OpenGL ES could not. */
static int
read_area_pixels(
	struct webgl_context *context,
	const struct read_area *area,
	GLenum type,
	unsigned char *pixels)
{
	int layered;
	int failed;

	/* Rows one after another, and the page's alignment put back after. */
	layered = read_source_begin(context);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(area->x, area->y, area->width, area->height, GL_RGBA, type, pixels);
	failed = webgl_gl_failed();
	glPixelStorei(GL_PACK_ALIGNMENT, context->state.pack_alignment);
	read_source_end(context, layered);
	if (failed) {
		read_failed(context);
		return 1;
	}

	/* Succeeded: the pixels are read. */
	return 0;
}

/*
 * Finds out whether a reading failed because the device is gone.  OpenGL ES
 * submits and waits for a reading, and reports a wait that ran out as it
 * reports a want of memory; a flush tells the two apart, so that the page
 * learns of a loss from the call that met it and not from the next picture.
 */
static void
read_failed(
	struct webgl_context *context)
{
	/* The flush marks the session lost when the device takes nothing more. */
	(void)webgl_session_flush(context->session);
}

/* Writes alpha 1 into each pixel of RGBA bytes. */
static void
read_opaque(
	unsigned char *pixels,
	size_t texels)
{
	size_t index;

	/* The fourth byte of each. */
	for (index = 0U; index < texels; index++)
		pixels[index * READ_PIXEL_BYTES + 3U] = 255U;
}

/*
 * Checks a copy into a level: what is read has the parts the format asks,
 * and is not the level written.  Records the error and tells whether it may
 * be copied.
 */
static int
read_copy_check(
	struct webgl_context *context,
	const char *function,
	const struct webgl_texture *texture,
	GLenum target,
	GLint level,
	GLenum format,
	GLenum colour)
{
	const struct webgl_framebuffer *framebuffer;
	const struct webgl_attachment *attachment;
	int alpha;

	/* Alpha cannot be copied from what has none. */
	alpha = 0;
	if (format == GL_ALPHA || format == GL_LUMINANCE_ALPHA || format == GL_RGBA)
		alpha = 1;
	if (alpha && colour != GL_RGBA) {
		webgl_error(context, function, GL_INVALID_OPERATION, "what is read has no alpha");
		return 0;
	}

	/* The drawing buffer is no texture of the page's. */
	if (context->bindings.framebuffer == NULL)
		return 1;

	/* A level cannot be copied into itself. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	attachment = &framebuffer->places[WEBGL_PLACE_COLOR];
	if (attachment->object == &texture->object && attachment->face == target && attachment->level == level) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the level is what is read");
		return 0;
	}

	/* Succeeded: it may be copied. */
	return 1;
}
