/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The extensions of a context: which of them it has, and what turning one on
 * changes.  What an extension adds is refused until the page asks for the
 * extension with getExtension, as if the context did not have it.  A context
 * made anew after a loss has every extension off.
 */

#include "webgl/internal.h"

/* The fewest colours WEBGL_draw_buffers is offered with: libraries take them as given. */
#define EXTENSION_LEAST_COLOURS	4

static void extension_imply(struct webgl_context *context, enum webgl_extension extension);
static int extension_listed(const struct webgl_context *context, unsigned bit);

/*
 * Whether a context has an extension.  WEBGL_lose_context is every context's;
 * the others are offered to WebGL 1 alone (most of them are part of WebGL 2's
 * own interface).  Some need OpenGL ES 3 underneath, or an ability of the
 * device.
 */
int
webgl_extension_offered(
	const struct webgl_context *context,
	enum webgl_extension extension)
{
	int listed;

	/* Every context can be lost by the page. */
	if (extension == WEBGL_EXT_LOSE)
		return 1;

	/* The others are WebGL 1's. */
	if (context->version != 1U)
		return 0;

	/* What each needs of OpenGL ES. */
	switch (extension) {
	case WEBGL_EXT_INDEX_UINT:
	case WEBGL_EXT_DERIVATIVES:
	case WEBGL_EXT_RENDERER_INFO:
		return 1;
	case WEBGL_EXT_ANISOTROPIC:
		listed = extension_listed(context, WEBGL_DEVICE_ANISOTROPY);
		return listed;
	case WEBGL_EXT_FLOAT:
		listed = extension_listed(context, WEBGL_DEVICE_FLOAT);
		return listed;
	case WEBGL_EXT_FLOAT_LINEAR:
		listed = extension_listed(context, WEBGL_DEVICE_FLOAT_LINEAR);
		return listed;
	case WEBGL_EXT_HALF_FLOAT:
		listed = extension_listed(context, WEBGL_DEVICE_HALF);
		return listed;
	case WEBGL_EXT_HALF_FLOAT_LINEAR:
		listed = extension_listed(context, WEBGL_DEVICE_HALF_LINEAR);
		return listed;
	case WEBGL_EXT_COLOR_FLOAT:
		listed = extension_listed(context, WEBGL_DEVICE_COLOR_FLOAT);
		return listed;
	case WEBGL_EXT_COLOR_HALF_FLOAT:
		listed = extension_listed(context, WEBGL_DEVICE_COLOR_HALF);
		return listed;
	case WEBGL_EXT_FLOAT_BLEND:
		/* Blending into floats is of use only where floats are drawn into. */
		listed = extension_listed(context, WEBGL_DEVICE_COLOR_FLOAT);
		if (!listed)
			return 0;
		listed = extension_listed(context, WEBGL_DEVICE_FLOAT_BLEND);
		return listed;
	case WEBGL_EXT_DRAW_BUFFERS:
		/* Enough colours (none without OpenGL ES 3), and attachments that blend and mask each alone, for NONE among them. */
		if (context->limits.draw_buffers < EXTENSION_LEAST_COLOURS)
			return 0;
		listed = extension_listed(context, WEBGL_DEVICE_INDEPENDENT_BLEND);
		return listed;
	case WEBGL_EXT_VERTEX_ARRAY:
	case WEBGL_EXT_INSTANCED:
	case WEBGL_EXT_MINMAX:
	case WEBGL_EXT_TEXTURE_LOD:
	case WEBGL_EXT_FRAG_DEPTH:
	case WEBGL_EXT_DEPTH_TEXTURE:
		return context->three;
	default:
		break;
	}

	/* Succeeded: the context does not have the others. */
	return 0;
}

/*
 * Turns on an extension the context has; asked again, it stays on.  Asking
 * for float or half float textures turns on drawing into them too, and
 * drawing into floats turns on blending into them, where the context has
 * those.
 */
void
webgl_extension_enable(
	struct webgl_context *context,
	enum webgl_extension extension)
{
	/* What the page may do from now on. */
	switch (extension) {
	case WEBGL_EXT_VERTEX_ARRAY:
		context->vertex_arrays = 1;
		break;
	case WEBGL_EXT_INDEX_UINT:
		context->element_index_uint = 1;
		break;
	case WEBGL_EXT_INSTANCED:
		context->instanced_arrays = 1;
		break;
	case WEBGL_EXT_DERIVATIVES:
		context->shader_extensions |= GL_WEB_SHADER_STANDARD_DERIVATIVES_BIT_ZEDBSD;
		break;
	case WEBGL_EXT_MINMAX:
		context->blend_minmax = 1;
		break;
	case WEBGL_EXT_ANISOTROPIC:
		context->anisotropic = 1;
		break;
	case WEBGL_EXT_RENDERER_INFO:
		context->renderer_info = 1;
		break;
	case WEBGL_EXT_FLOAT:
		context->float_textures = 1;
		extension_imply(context, WEBGL_EXT_COLOR_FLOAT);
		break;
	case WEBGL_EXT_FLOAT_LINEAR:
		context->float_linear = 1;
		break;
	case WEBGL_EXT_HALF_FLOAT:
		context->half_textures = 1;
		extension_imply(context, WEBGL_EXT_COLOR_HALF_FLOAT);
		break;
	case WEBGL_EXT_HALF_FLOAT_LINEAR:
		context->half_linear = 1;
		break;
	case WEBGL_EXT_TEXTURE_LOD:
		context->shader_extensions |= GL_WEB_SHADER_TEXTURE_LOD_BIT_ZEDBSD;
		break;
	case WEBGL_EXT_FRAG_DEPTH:
		context->shader_extensions |= GL_WEB_SHADER_FRAG_DEPTH_BIT_ZEDBSD;
		break;
	case WEBGL_EXT_COLOR_FLOAT:
		context->color_float = 1;
		extension_imply(context, WEBGL_EXT_FLOAT_BLEND);
		break;
	case WEBGL_EXT_COLOR_HALF_FLOAT:
		context->color_half_float = 1;
		break;
	case WEBGL_EXT_FLOAT_BLEND:
		context->float_blend = 1;
		break;
	case WEBGL_EXT_DEPTH_TEXTURE:
		context->depth_textures = 1;
		break;
	case WEBGL_EXT_DRAW_BUFFERS:
		context->colours = (unsigned)context->limits.draw_buffers;
		context->shader_extensions |= GL_WEB_SHADER_DRAW_BUFFERS_BIT_ZEDBSD;
		break;
	default:
		break;
	}
}

/*
 * Refuses a call of an extension's object that a restore left behind: the
 * context made anew has the extension off until it is asked for again.
 */
void
webgl_extension_expired(
	struct webgl_context *context,
	const char *function)
{
	/* A lost context records nothing but its loss. */
	webgl_error(context, function, GL_INVALID_OPERATION, "the extension was lost with the context");
}

/*
 * Whether hint and getParameter take the derivative hint: WebGL 2's own, or
 * OES_standard_derivatives turned on.
 */
int
webgl_derivative_hint_exists(
	const struct webgl_context *context)
{
	/* WebGL 2 has it without asking. */
	if (context->version == 2U)
		return 1;

	/* WebGL 1 after the extension. */
	if ((context->shader_extensions & GL_WEB_SHADER_STANDARD_DERIVATIVES_BIT_ZEDBSD) != 0U)
		return 1;

	/* Succeeded: no such hint. */
	return 0;
}

/* Turns on an extension that another one brings with it, when the context has it. */
static void
extension_imply(
	struct webgl_context *context,
	enum webgl_extension extension)
{
	int offered;

	/* One the context does not have stays off. */
	offered = webgl_extension_offered(context, extension);
	if (!offered)
		return;
	webgl_extension_enable(context, extension);
}

/* Whether the device's OpenGL ES lists what an extension needs. */
static int
extension_listed(
	const struct webgl_context *context,
	unsigned bit)
{
	/* The bit read when the context was made. */
	if ((context->device_extensions & bit) == 0U)
		return 0;

	/* Succeeded: it does. */
	return 1;
}
