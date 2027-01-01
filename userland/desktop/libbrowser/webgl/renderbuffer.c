/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The renderbuffers a page makes.  OpenGL ES leaves new storage as the memory
 * was, which may be another program's picture, so the layer clears every
 * storage it makes: colour to 0, depth to 1 and stencil to 0.
 */

#include "webgl/internal.h"

#include <string.h>

static struct webgl_renderbuffer *renderbuffer_bound(struct webgl_context *context, GLenum target, const char *function);
static uint64_t renderbuffer_texel_bytes(const struct webgl_context *context, GLenum format);
static int renderbuffer_clear(GLuint name, GLenum format);

/*
 * Makes a renderbuffer for the page, with one hold; a lost context's has no GL
 * name.  NULL when there is no memory.
 */
struct webgl_object *
webgl_create_renderbuffer(
	struct webgl_context *context)
{
	struct webgl_object *object;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object OpenGL ES knows nothing of. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_RENDERBUFFER, sizeof(struct webgl_renderbuffer));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The name of OpenGL ES's renderbuffer. */
	name = 0U;
	glGenRenderbuffers(1, &name);
	if (name == 0U) {
		webgl_error(context, "createRenderbuffer", GL_OUT_OF_MEMORY, "no memory for a renderbuffer");
		return NULL;
	}

	/* The object the page holds, with no storage; without memory the name goes back. */
	object = webgl_object_make(context, WEBGL_RENDERBUFFER, sizeof(struct webgl_renderbuffer), name);
	if (object == NULL) {
		glDeleteRenderbuffers(1, &name);
		webgl_error(context, "createRenderbuffer", GL_OUT_OF_MEMORY, "no memory for a renderbuffer");
		return NULL;
	}

	/* Succeeded: a renderbuffer. */
	return object;
}

/*
 * Deletes a renderbuffer: the binding and the framebuffer in use let it go,
 * and OpenGL ES's renderbuffer goes at once unless another framebuffer of the
 * page's still has it.  The object stays while it is held.
 */
void
webgl_delete_renderbuffer(
	struct webgl_context *context,
	struct webgl_object *renderbuffer)
{
	struct webgl_renderbuffer *deleted;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing, and neither does deleting nothing or again. */
	lost = webgl_context_lost(context);
	if (lost)
		return;
	if (renderbuffer == NULL)
		return;
	if (renderbuffer->deleted)
		return;
	usable = webgl_object_check(context, renderbuffer, WEBGL_RENDERBUFFER, "deleteRenderbuffer");
	if (!usable)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A hold of this call's own keeps the object while its holders let go. */
	webgl_object_retain(renderbuffer);

	/* The binding lets it go, in OpenGL ES too: its name may outlive this call. */
	if (context->bindings.renderbuffer == renderbuffer) {
		context->bindings.renderbuffer = NULL;
		webgl_object_drop(renderbuffer);
		glBindRenderbuffer(GL_RENDERBUFFER, 0U);
	}

	/* The framebuffer in use lets it go. */
	webgl_framebuffer_forget(context, renderbuffer);
	renderbuffer->deleted = 1;

	/* OpenGL ES's renderbuffer goes now, unless a framebuffer the page is not using holds it. */
	deleted = (struct webgl_renderbuffer *)renderbuffer;
	if (deleted->attached == 0U) {
		glDeleteRenderbuffers(1, &renderbuffer->name);
		renderbuffer->name = 0U;
		deleted->bytes = 0U;
		webgl_memory_give(context, deleted->taken);
		deleted->taken = 0U;
	}
	webgl_object_drop(renderbuffer);
}

/*
 * Tells whether an object is a renderbuffer of this context that was bound
 * once and not deleted.
 */
int
webgl_is_renderbuffer(
	struct webgl_context *context,
	const struct webgl_object *renderbuffer)
{
	const struct webgl_renderbuffer *bound;
	int lost;

	/* A lost context has no renderbuffers. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* A renderbuffer of this context that is still there. */
	if (renderbuffer == NULL)
		return 0;
	if (renderbuffer->context != context)
		return 0;
	if (renderbuffer->kind != WEBGL_RENDERBUFFER)
		return 0;
	if (renderbuffer->deleted)
		return 0;

	/* One that was never bound is not a renderbuffer yet. */
	bound = (const struct webgl_renderbuffer *)renderbuffer;
	if (!bound->bound_once)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}

/*
 * Binds a renderbuffer, or none.
 */
void
webgl_bind_renderbuffer(
	struct webgl_context *context,
	GLenum target,
	struct webgl_object *renderbuffer)
{
	struct webgl_renderbuffer *bound;
	GLuint name;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The one target. */
	if (target != GL_RENDERBUFFER) {
		webgl_error(context, "bindRenderbuffer", GL_INVALID_ENUM, "target is not RENDERBUFFER");
		return;
	}

	/* A renderbuffer of this context. */
	if (renderbuffer != NULL) {
		usable = webgl_object_check(context, renderbuffer, WEBGL_RENDERBUFFER, "bindRenderbuffer");
		if (!usable)
			return;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The new one is held before the old one is let go, so that binding the same one again keeps it. */
	name = 0U;
	if (renderbuffer != NULL) {
		bound = (struct webgl_renderbuffer *)renderbuffer;
		bound->bound_once = 1;
		webgl_object_retain(renderbuffer);
		name = renderbuffer->name;
	}
	webgl_object_drop(context->bindings.renderbuffer);
	context->bindings.renderbuffer = renderbuffer;
	glBindRenderbuffer(GL_RENDERBUFFER, name);
}

/*
 * Gives the bound renderbuffer storage of a format and size, cleared.  When
 * OpenGL ES cannot make it or clear it, the renderbuffer is left without
 * storage, so that nothing uncleared is ever shown.
 */
void
webgl_renderbuffer_storage(
	struct webgl_context *context,
	GLenum target,
	GLenum internal_format,
	GLsizei width,
	GLsizei height)
{
	struct webgl_renderbuffer *renderbuffer;
	GLenum kept;
	uint64_t texel;
	uint64_t wanted;
	uint64_t grown;
	int lost;
	int begun;
	int failed;
	int error;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target, a format of WebGL 1 or of an extension that is on, and a size the device has. */
	if (target != GL_RENDERBUFFER) {
		webgl_error(context, "renderbufferStorage", GL_INVALID_ENUM, "target is not RENDERBUFFER");
		return;
	}
	texel = renderbuffer_texel_bytes(context, internal_format);
	if (texel == 0U) {
		webgl_error(context, "renderbufferStorage", GL_INVALID_ENUM, "internalformat is not a format of a renderbuffer");
		return;
	}
	if (width < 0 ||
	    height < 0 ||
	    width > context->limits.renderbuffer_size ||
	    height > context->limits.renderbuffer_size) {
		webgl_error(context, "renderbufferStorage", GL_INVALID_VALUE, "the size is negative or past the largest");
		return;
	}

	/* The renderbuffer that is bound. */
	renderbuffer = renderbuffer_bound(context, target, "renderbufferStorage");
	if (renderbuffer == NULL)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The new storage, counted while the old one still holds its picture. */
	wanted = (uint64_t)width * (uint64_t)height * texel;
	wanted = webgl_memory_image(wanted);
	grown = 0U;
	if (wanted > renderbuffer->taken)
		grown = wanted - renderbuffer->taken;
	error = webgl_memory_take(context, grown);
	if (error != 0) {
		webgl_memory_refused(context, "renderbufferStorage", "no memory for the renderbuffer");
		return;
	}
	renderbuffer->taken += grown;

	/* OpenGL ES's storage, of its sized name for DEPTH_STENCIL, cleared before the page can see it. */
	kept = internal_format;
	if (internal_format == GL_DEPTH_STENCIL)
		kept = GL_DEPTH24_STENCIL8;
	webgl_state_layer_begin(context);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer->object.name);
	glRenderbufferStorage(GL_RENDERBUFFER, kept, width, height);
	failed = webgl_gl_failed();
	if (!failed && width > 0 && height > 0)
		failed = renderbuffer_clear(renderbuffer->object.name, internal_format);
	webgl_state_layer_end(context);

	/* What OpenGL ES has now is not known, so the renderbuffer has no storage. */
	if (failed) {
		renderbuffer->format = 0U;
		renderbuffer->width = 0;
		renderbuffer->height = 0;
		renderbuffer->bytes = 0U;
		webgl_memory_give(context, renderbuffer->taken);
		renderbuffer->taken = 0U;
		webgl_error(context, "renderbufferStorage", GL_OUT_OF_MEMORY, "no memory for the renderbuffer");
		return;
	}

	/* What a smaller storage does not use is given back. */
	webgl_memory_give(context, renderbuffer->taken - wanted);
	renderbuffer->taken = wanted;

	/* The layer's record of it, and what the clear and the old storage leave in the recording. */
	renderbuffer->format = internal_format;
	renderbuffer->width = width;
	renderbuffer->height = height;
	renderbuffer->bytes = wanted;
	webgl_context_spend(context, renderbuffer->bytes, 0U);
}

/*
 * Answers getRenderbufferParameter for the bound renderbuffer.  A refused
 * question gives nothing.
 */
void
webgl_get_renderbuffer_parameter(
	struct webgl_context *context,
	GLenum target,
	GLenum parameter,
	struct webgl_value *value)
{
	const struct webgl_renderbuffer *renderbuffer;
	GLint bits[WEBGL_BITS];
	int lost;

	/* A refused question gives nothing. */
	memset(value, 0, sizeof(*value));

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the renderbuffer bound to it. */
	if (target != GL_RENDERBUFFER) {
		webgl_error(context, "getRenderbufferParameter", GL_INVALID_ENUM, "target is not RENDERBUFFER");
		return;
	}
	renderbuffer = renderbuffer_bound(context, target, "getRenderbufferParameter");
	if (renderbuffer == NULL)
		return;

	/* A renderbuffer without storage has no bits and says RGBA4. */
	webgl_format_bits(renderbuffer->format, 0U, bits);
	value->kind = WEBGL_VALUE_INT;
	value->count = 1U;
	switch (parameter) {
	case GL_RENDERBUFFER_WIDTH:
		value->as.integers[0] = renderbuffer->width;
		break;
	case GL_RENDERBUFFER_HEIGHT:
		value->as.integers[0] = renderbuffer->height;
		break;
	case GL_RENDERBUFFER_INTERNAL_FORMAT:
		value->kind = WEBGL_VALUE_UINT;
		value->as.unsigneds[0] = GL_RGBA4;
		if (renderbuffer->format != 0U)
			value->as.unsigneds[0] = renderbuffer->format;
		break;
	case GL_RENDERBUFFER_RED_SIZE:
	case GL_RENDERBUFFER_GREEN_SIZE:
	case GL_RENDERBUFFER_BLUE_SIZE:
	case GL_RENDERBUFFER_ALPHA_SIZE:
	case GL_RENDERBUFFER_DEPTH_SIZE:
	case GL_RENDERBUFFER_STENCIL_SIZE:
		value->as.integers[0] = bits[parameter - GL_RENDERBUFFER_RED_SIZE];
		break;
	default:
		memset(value, 0, sizeof(*value));
		webgl_error(context, "getRenderbufferParameter", GL_INVALID_ENUM, "pname is not a parameter of a renderbuffer");
		break;
	}
}

/*
 * Gives the bits of red, green, blue, alpha, depth and stencil of a format of
 * a renderbuffer (type 0) or of a texture's format and type; 0 for a part the
 * format has not.
 */
void
webgl_format_bits(
	GLenum format,
	GLenum type,
	GLint *bits)
{
	GLint size;

	memset(bits, 0, WEBGL_BITS * sizeof(*bits));

	/* A texture of floats or half floats has as many bits in each colour it has. */
	if (type == GL_FLOAT || type == GL_HALF_FLOAT_OES) {
		size = 32;
		if (type == GL_HALF_FLOAT_OES)
			size = 16;
		if (format == GL_RGB || format == GL_RGBA) {
			bits[0] = size;
			bits[1] = size;
			bits[2] = size;
		}
		if (format == GL_RGBA)
			bits[3] = size;
		return;
	}

	/* A depth texture of shorts keeps 16 bits, one of integers at least 24. */
	if (format == GL_DEPTH_COMPONENT) {
		bits[4] = 24;
		if (type == GL_UNSIGNED_SHORT)
			bits[4] = 16;
		return;
	}

	/* A texture's colour is as its type packs it. */
	if (type == GL_UNSIGNED_BYTE && (format == GL_RGB || format == GL_RGBA)) {
		bits[0] = 8;
		bits[1] = 8;
		bits[2] = 8;
		if (format == GL_RGBA)
			bits[3] = 8;
		return;
	}
	if (type == GL_UNSIGNED_SHORT_5_6_5)
		format = GL_RGB565;
	if (type == GL_UNSIGNED_SHORT_4_4_4_4)
		format = GL_RGBA4;
	if (type == GL_UNSIGNED_SHORT_5_5_5_1)
		format = GL_RGB5_A1;

	/* The formats of renderbuffers. */
	switch (format) {
	case GL_RGBA4:
		bits[0] = 4;
		bits[1] = 4;
		bits[2] = 4;
		bits[3] = 4;
		break;
	case GL_RGB565:
		bits[0] = 5;
		bits[1] = 6;
		bits[2] = 5;
		break;
	case GL_RGB5_A1:
		bits[0] = 5;
		bits[1] = 5;
		bits[2] = 5;
		bits[3] = 1;
		break;
	case GL_DEPTH_COMPONENT16:
		bits[4] = 16;
		break;
	case GL_STENCIL_INDEX8:
		bits[5] = 8;
		break;
	case GL_DEPTH_STENCIL:
		bits[4] = 24;
		bits[5] = 8;
		break;
	case GL_RGBA16F:
		bits[0] = 16;
		bits[1] = 16;
		bits[2] = 16;
		bits[3] = 16;
		break;
	case GL_RGBA32F:
		bits[0] = 32;
		bits[1] = 32;
		bits[2] = 32;
		bits[3] = 32;
		break;
	default:
		break;
	}
}

/* The renderbuffer bound, for a call; reports when there is none. */
static struct webgl_renderbuffer *
renderbuffer_bound(
	struct webgl_context *context,
	GLenum target,
	const char *function)
{
	/* The one binding. */
	(void)target;
	if (context->bindings.renderbuffer == NULL) {
		webgl_error(context, function, GL_INVALID_OPERATION, "no renderbuffer is bound");
		return NULL;
	}

	/* Succeeded: the renderbuffer. */
	return (struct webgl_renderbuffer *)context->bindings.renderbuffer;
}

/*
 * About how many bytes OpenGL ES keeps of a pixel of a format of a
 * renderbuffer the page may ask for, or 0 for another: WebGL 1's, and those
 * of floats and half floats once their extension is on.  A stencil may be kept
 * beside a depth of 32 bits, which takes two words.
 */
static uint64_t
renderbuffer_texel_bytes(
	const struct webgl_context *context,
	GLenum format)
{
	/* The six formats of WebGL 1 and the two of the extensions. */
	switch (format) {
	case GL_RGBA4:
	case GL_RGB565:
	case GL_RGB5_A1:
		return 4U;
	case GL_DEPTH_COMPONENT16:
		return 2U;
	case GL_DEPTH_STENCIL:
	case GL_STENCIL_INDEX8:
		return 8U;
	case GL_RGBA16F:
		if (context->color_half_float)
			return 8U;
		break;
	case GL_RGBA32F:
		if (context->color_float)
			return 16U;
		break;
	default:
		break;
	}

	/* Not one of them. */
	return 0U;
}

/* Clears a new storage through a framebuffer of the layer's own; tells whether that failed. */
static int
renderbuffer_clear(
	GLuint name,
	GLenum format)
{
	GLuint framebuffer;
	GLenum point;
	GLbitfield mask;
	GLenum status;
	int failed;

	/* The point of the format and what a clear of it writes. */
	point = GL_COLOR_ATTACHMENT0;
	mask = GL_COLOR_BUFFER_BIT;
	if (format == GL_DEPTH_COMPONENT16) {
		point = GL_DEPTH_ATTACHMENT;
		mask = GL_DEPTH_BUFFER_BIT;
	} else if (format == GL_STENCIL_INDEX8) {
		point = GL_STENCIL_ATTACHMENT;
		mask = GL_STENCIL_BUFFER_BIT;
	} else if (format == GL_DEPTH_STENCIL) {
		point = GL_DEPTH_STENCIL_ATTACHMENT;
		mask = GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
	}

	/* The storage alone in a framebuffer. */
	framebuffer = 0U;
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, point, GL_RENDERBUFFER, name);
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

	/* Every pixel, whatever the page set. */
	if (status == GL_FRAMEBUFFER_COMPLETE) {
		glDisable(GL_SCISSOR_TEST);
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		glDepthMask(GL_TRUE);
		glStencilMask(~0U);
		glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
		glClearDepthf(1.0f);
		glClearStencil(0);
		glClear(mask);
	}
	glDeleteFramebuffers(1, &framebuffer);
	failed = webgl_gl_failed();

	/* A framebuffer that could not be drawn to cleared nothing. */
	if (status != GL_FRAMEBUFFER_COMPLETE)
		return 1;

	/* Succeeded: whether OpenGL ES recorded an error. */
	return failed;
}
