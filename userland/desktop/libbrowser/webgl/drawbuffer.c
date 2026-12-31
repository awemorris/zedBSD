/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing buffer of a context: a framebuffer object of the layer's own
 * (never the default framebuffer of EGL), with antialiasing in a multisampled
 * one that is resolved into the picture's texture.  Its first contents are
 * transparent black (opaque black without alpha), depth 1 and stencil 0.
 */

#include "webgl/internal.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* The longest side and the most pixels of a drawing buffer, whatever the device allows. */
#define DRAWBUFFER_SIDE_MOST	8192U
#define DRAWBUFFER_AREA_MOST	16777216U

/* The samples of each pixel with antialiasing. */
#define DRAWBUFFER_SAMPLES	4

static uint32_t drawbuffer_side_limit(void);
static uint32_t drawbuffer_side(uint32_t side, uint32_t limit);
static uint64_t drawbuffer_bytes(const struct webgl_context *context, uint32_t width, uint32_t height);
static int drawbuffer_try(struct webgl_context *context, uint32_t width, uint32_t height, struct webgl_drawbuffer *drawbuffer);
static void drawbuffer_texture(const struct webgl_context *context, struct webgl_drawbuffer *drawbuffer);
static void drawbuffer_depth_stencil(const struct webgl_context *context, struct webgl_drawbuffer *drawbuffer);
static void drawbuffer_framebuffers(const struct webgl_context *context, struct webgl_drawbuffer *drawbuffer);
static int drawbuffer_complete(const struct webgl_drawbuffer *drawbuffer);

/*
 * Makes a drawing buffer of about a size: the sides are held to what the
 * device and the layer allow, and are halved, both of them, while they hold
 * too many pixels or the device has no memory for them.  0, or ENOMEM when
 * not even one pixel can be made, or when the process's GPU memory has no
 * room for a buffer of the size.  The bindings and the state are left as the
 * making used them.
 */
int
webgl_drawbuffer_make(
	struct webgl_context *context,
	uint32_t width,
	uint32_t height,
	struct webgl_drawbuffer *drawbuffer)
{
	uint32_t limit;
	uint64_t area;
	uint64_t bytes;
	int error;

	/* The sides within what can be made. */
	limit = drawbuffer_side_limit();
	width = drawbuffer_side(width, limit);
	height = drawbuffer_side(height, limit);

	/* Halved until it fits. */
	for (;;) {
		area = (uint64_t)width * (uint64_t)height;
		if (area <= DRAWBUFFER_AREA_MOST) {
			/* A size past the process's memory is refused, not made smaller. */
			bytes = drawbuffer_bytes(context, width, height);
			error = webgl_memory_take(context, bytes);
			if (error != 0)
				return ENOMEM;
			error = drawbuffer_try(context, width, height, drawbuffer);
			if (error == 0) {
				drawbuffer->taken = bytes;
				return 0;
			}
			webgl_memory_give(context, bytes);
		}

		/* Nothing smaller is left to try. */
		if (width == 1U && height == 1U)
			return ENOMEM;
		width = drawbuffer_side(width / 2U, limit);
		height = drawbuffer_side(height / 2U, limit);
	}
}

/*
 * Deletes a drawing buffer's objects and forgets their names.
 */
void
webgl_drawbuffer_release(
	struct webgl_drawbuffer *drawbuffer)
{
	/* A name of 0 is ignored. */
	glDeleteFramebuffers(1, &drawbuffer->framebuffer);
	glDeleteFramebuffers(1, &drawbuffer->resolve);
	glDeleteRenderbuffers(1, &drawbuffer->color_samples);
	glDeleteRenderbuffers(1, &drawbuffer->depth_stencil);
	glDeleteTextures(1, &drawbuffer->texture);
	memset(drawbuffer, 0, sizeof(*drawbuffer));
}

/*
 * Clears a drawing buffer to its first contents.  It changes the masks, the
 * clear values, the scissor test and the framebuffer binding.
 */
void
webgl_drawbuffer_clear(
	const struct webgl_context *context,
	const struct webgl_drawbuffer *drawbuffer)
{
	GLfloat alpha;

	/* Without alpha the buffer holds 1, which no later write changes. */
	alpha = 1.0f;
	if (context->attributes.alpha)
		alpha = 0.0f;

	/* Every pixel of every attachment, whatever the page set. */
	glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask(GL_TRUE);
	glStencilMask(~0U);
	glClearColor(0.0f, 0.0f, 0.0f, alpha);
	glClearDepthf(1.0f);
	glClearStencil(0);
	glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->framebuffer);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

	/* The resolved picture starts cleared too. */
	if (drawbuffer->resolve != 0U) {
		glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->resolve);
		glClear(GL_COLOR_BUFFER_BIT);
	}
}

/*
 * Resolves the multisampled picture into its texture, when there is one.  It
 * changes the scissor test and the framebuffer bindings.
 */
void
webgl_drawbuffer_resolve(
	const struct webgl_context *context)
{
	const struct webgl_drawbuffer *drawbuffer;
	GLint width;
	GLint height;

	/* Without antialiasing the page draws into the texture itself. */
	drawbuffer = &context->drawbuffer;
	if (drawbuffer->resolve == 0U)
		return;

	/* The whole picture, which the scissor would cut. */
	width = (GLint)drawbuffer->width;
	height = (GLint)drawbuffer->height;
	glDisable(GL_SCISSOR_TEST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, drawbuffer->framebuffer);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawbuffer->resolve);
	glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

/*
 * Reads away the errors OpenGL ES recorded.
 */
int
webgl_gl_failed(
	void)
{
	GLenum error;
	int failed;

	/* Each kind of error is recorded once, so the list is short. */
	failed = 0;
	error = glGetError();
	while (error != GL_NO_ERROR) {
		failed = 1;
		error = glGetError();
	}

	/* Succeeded: whether there was one. */
	return failed;
}

/* The longest side that can be made: the device's limits and the layer's own. */
static uint32_t
drawbuffer_side_limit(
	void)
{
	GLint viewport[2];
	GLint texture;
	GLint renderbuffer;
	uint32_t limit;

	/* The limits OpenGL ES tells. */
	texture = 0;
	renderbuffer = 0;
	memset(viewport, 0, sizeof(viewport));
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &texture);
	glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &renderbuffer);
	glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport);

	/* The smallest of them all. */
	limit = DRAWBUFFER_SIDE_MOST;
	if (texture > 0 && (uint32_t)texture < limit)
		limit = (uint32_t)texture;
	if (renderbuffer > 0 && (uint32_t)renderbuffer < limit)
		limit = (uint32_t)renderbuffer;
	if (viewport[0] > 0 && (uint32_t)viewport[0] < limit)
		limit = (uint32_t)viewport[0];
	if (viewport[1] > 0 && (uint32_t)viewport[1] < limit)
		limit = (uint32_t)viewport[1];

	/* Succeeded: the limit. */
	return limit;
}

/* A side of at least 1 and at most the limit. */
static uint32_t
drawbuffer_side(
	uint32_t side,
	uint32_t limit)
{
	/* A side of nothing is one pixel. */
	if (side == 0U)
		return 1U;
	if (side > limit)
		return limit;

	/* Succeeded: it fits. */
	return side;
}

/* The bytes of a drawing buffer of a size and of the images that show it. */
static uint64_t
drawbuffer_bytes(
	const struct webgl_context *context,
	uint32_t width,
	uint32_t height)
{
	uint64_t plane;
	uint64_t samples;
	uint64_t bytes;

	/* The picture's texture and the images, four bytes a pixel each. */
	plane = (uint64_t)width * (uint64_t)height * 4U;
	bytes = plane * (1U + WEBGL_IMAGES);
	samples = 1U;
	if (context->attributes.antialias)
		samples = DRAWBUFFER_SAMPLES;

	/* The depth and stencil, and the multisampled colour. */
	if (context->attributes.depth || context->attributes.stencil)
		bytes += plane * samples;
	if (context->attributes.antialias)
		bytes += plane * samples;

	/* Succeeded: the count. */
	return bytes;
}

/* Makes a drawing buffer of exactly a size and clears it; 0 or ENOMEM with nothing left. */
static int
drawbuffer_try(
	struct webgl_context *context,
	uint32_t width,
	uint32_t height,
	struct webgl_drawbuffer *drawbuffer)
{
	int failed;
	int complete;

	/* Errors seen from here on are the making's. */
	memset(drawbuffer, 0, sizeof(*drawbuffer));
	drawbuffer->width = width;
	drawbuffer->height = height;
	(void)webgl_gl_failed();

	/* The objects, then the framebuffers that hold them. */
	drawbuffer_texture(context, drawbuffer);
	drawbuffer_depth_stencil(context, drawbuffer);
	drawbuffer_framebuffers(context, drawbuffer);
	complete = drawbuffer_complete(drawbuffer);
	failed = webgl_gl_failed();

	/* The first clear is the first use of the memory, which may also run out. */
	if (complete && !failed) {
		webgl_drawbuffer_clear(context, drawbuffer);
		failed = webgl_gl_failed();
	}

	/* What was made goes when any part failed. */
	if (!complete || failed) {
		webgl_drawbuffer_release(drawbuffer);
		(void)webgl_gl_failed();
		return ENOMEM;
	}

	/* Succeeded: a drawing buffer. */
	return 0;
}

/* Makes the picture's texture, on the first unit. */
static void
drawbuffer_texture(
	const struct webgl_context *context,
	struct webgl_drawbuffer *drawbuffer)
{
	GLsizei width;
	GLsizei height;

	width = (GLsizei)drawbuffer->width;
	height = (GLsizei)drawbuffer->height;

	/* RGBA8, immutable where OpenGL ES 3 can make it so. */
	glActiveTexture(GL_TEXTURE0);
	glGenTextures(1, &drawbuffer->texture);
	glBindTexture(GL_TEXTURE_2D, drawbuffer->texture);
	if (context->three)
		glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
	else
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

	/* Sampled pixel for pixel. */
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

/* Makes the one renderbuffer that is both depth and stencil, when either was asked for. */
static void
drawbuffer_depth_stencil(
	const struct webgl_context *context,
	struct webgl_drawbuffer *drawbuffer)
{
	GLsizei width;
	GLsizei height;

	/* Neither was asked for. */
	if (!context->attributes.depth && !context->attributes.stencil)
		return;

	width = (GLsizei)drawbuffer->width;
	height = (GLsizei)drawbuffer->height;

	/* Packed 24 bits of depth and 8 of stencil, of the picture's samples. */
	glGenRenderbuffers(1, &drawbuffer->depth_stencil);
	glBindRenderbuffer(GL_RENDERBUFFER, drawbuffer->depth_stencil);
	if (context->attributes.antialias)
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, DRAWBUFFER_SAMPLES, GL_DEPTH24_STENCIL8, width, height);
	else
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
}

/* Makes the framebuffer the page draws into and, with antialiasing, the one it is resolved into. */
static void
drawbuffer_framebuffers(
	const struct webgl_context *context,
	struct webgl_drawbuffer *drawbuffer)
{
	GLsizei width;
	GLsizei height;

	width = (GLsizei)drawbuffer->width;
	height = (GLsizei)drawbuffer->height;

	/* The multisampled colour of the page's framebuffer. */
	if (context->attributes.antialias) {
		glGenRenderbuffers(1, &drawbuffer->color_samples);
		glBindRenderbuffer(GL_RENDERBUFFER, drawbuffer->color_samples);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, DRAWBUFFER_SAMPLES, GL_RGBA8, width, height);
	}

	/* The page's framebuffer: the texture itself, or the samples. */
	glGenFramebuffers(1, &drawbuffer->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->framebuffer);
	if (context->attributes.antialias)
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, drawbuffer->color_samples);
	else
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, drawbuffer->texture, 0);

	/* Its depth and stencil, one renderbuffer on both points. */
	if (drawbuffer->depth_stencil != 0U) {
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, drawbuffer->depth_stencil);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, drawbuffer->depth_stencil);
	}

	/* The framebuffer that receives the resolved picture. */
	if (context->attributes.antialias) {
		glGenFramebuffers(1, &drawbuffer->resolve);
		glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->resolve);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, drawbuffer->texture, 0);
	}
}

/* Tells whether the framebuffers are complete. */
static int
drawbuffer_complete(
	const struct webgl_drawbuffer *drawbuffer)
{
	GLenum status;

	/* The page's. */
	glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->framebuffer);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE)
		return 0;

	/* The resolved picture's. */
	if (drawbuffer->resolve != 0U) {
		glBindFramebuffer(GL_FRAMEBUFFER, drawbuffer->resolve);
		status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		if (status != GL_FRAMEBUFFER_COMPLETE)
			return 0;
	}

	/* Succeeded: both can be drawn into. */
	return 1;
}
