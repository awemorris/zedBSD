/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state the page sets: its first values (the state tables of OpenGL ES
 * 2.0.25, section 6.2) and the writing of it all back after the layer drew
 * with OpenGL ES itself.  The layer never asks OpenGL ES what the page set.
 */

#include "webgl/internal.h"

#include <string.h>

static void state_capability(GLenum capability, int on);
static int state_effective_depth_test(const struct webgl_context *context);
static int state_effective_stencil_test(const struct webgl_context *context);
static GLboolean state_effective_alpha_mask(const struct webgl_context *context);
static GLfloat state_effective_clear_alpha(const struct webgl_context *context);
static void state_restore_bindings(struct webgl_context *context);

/*
 * Gives a context's state the values a new OpenGL ES context has; the
 * viewport and the scissor are the drawing buffer's size.
 */
void
webgl_state_init(
	struct webgl_context *context)
{
	struct webgl_state *state;
	unsigned side;
	unsigned channel;

	/* Zero is most of it: no capability, no offset, black, no reference. */
	state = &context->state;
	memset(state, 0, sizeof(*state));

	/* The one capability that starts on. */
	state->dither = 1;

	/* The whole drawing buffer. */
	state->viewport[2] = (GLint)context->drawbuffer.width;
	state->viewport[3] = (GLint)context->drawbuffer.height;
	state->scissor[2] = (GLint)context->drawbuffer.width;
	state->scissor[3] = (GLint)context->drawbuffer.height;

	/* A clear writes depth 1. */
	state->clear_depth = 1.0f;

	/* Everything may be written. */
	for (channel = 0U; channel < 4U; channel++)
		state->color_mask[channel] = GL_TRUE;
	state->depth_mask = GL_TRUE;

	/* Blending copies the source. */
	for (side = 0U; side < 2U; side++) {
		state->blend_source[side] = GL_ONE;
		state->blend_destination[side] = GL_ZERO;
		state->blend_equation[side] = GL_FUNC_ADD;
	}

	/* The depth test lets what is nearer pass, over the whole range. */
	state->depth_function = GL_LESS;
	state->depth_far = 1.0f;

	/* The stencil test passes and keeps, comparing and writing every bit. */
	for (side = 0U; side < 2U; side++) {
		state->stencil_mask[side] = ~0U;
		state->stencil_function[side] = GL_ALWAYS;
		state->stencil_value_mask[side] = ~0U;
		state->stencil_fail[side] = GL_KEEP;
		state->stencil_depth_fail[side] = GL_KEEP;
		state->stencil_pass[side] = GL_KEEP;
	}

	/* The rasterizer. */
	state->cull_mode = GL_BACK;
	state->front_face = GL_CCW;
	state->line_width = 1.0f;
	state->sample_coverage_value = 1.0f;

	/* The first unit is active. */
	state->active_texture = GL_TEXTURE0;

	/* The hints leave the choice to the implementation. */
	state->generate_mipmap_hint = GL_DONT_CARE;
	state->fragment_derivative_hint = GL_DONT_CARE;

	/* Rows of pixels are aligned to four bytes, and images are converted as the browser does. */
	state->pack_alignment = 4;
	state->unpack_alignment = 4;
	state->unpack_colorspace_conversion = WEBGL_BROWSER_DEFAULT;
}

/*
 * Puts every state that the layer's own drawing, clearing and resolving
 * change back to what the page set.  Without a depth or a stencil buffer
 * asked for, that test stays off; without alpha, a draw never writes alpha
 * and a clear writes 1, so that it always reads 1.
 */
void
webgl_state_restore(
	struct webgl_context *context)
{
	const struct webgl_state *state;
	GLboolean alpha;
	GLfloat clear_alpha;
	int depth_test;
	int stencil_test;

	state = &context->state;

	/* The capabilities, with the tests of a buffer the page did not ask for off. */
	depth_test = state_effective_depth_test(context);
	stencil_test = state_effective_stencil_test(context);
	state_capability(GL_BLEND, state->blend);
	state_capability(GL_CULL_FACE, state->cull_face);
	state_capability(GL_DEPTH_TEST, depth_test);
	state_capability(GL_DITHER, state->dither);
	state_capability(GL_POLYGON_OFFSET_FILL, state->polygon_offset_fill);
	state_capability(GL_SAMPLE_ALPHA_TO_COVERAGE, state->sample_alpha_to_coverage);
	state_capability(GL_SAMPLE_COVERAGE, state->sample_coverage);
	state_capability(GL_SCISSOR_TEST, state->scissor_test);
	state_capability(GL_STENCIL_TEST, stencil_test);
	if (context->three)
		state_capability(GL_RASTERIZER_DISCARD, state->rasterizer_discard);

	/* The rectangles. */
	glViewport(state->viewport[0], state->viewport[1], state->viewport[2], state->viewport[3]);
	glScissor(state->scissor[0], state->scissor[1], state->scissor[2], state->scissor[3]);

	/*
	 * The clear values.  Without alpha a clear writes 1: this OpenGL ES
	 * clears every channel of an attachment whose colour mask writes any of
	 * them, so the mask alone would not keep the 1.
	 */
	clear_alpha = state_effective_clear_alpha(context);
	glClearColor(state->clear_color[0], state->clear_color[1], state->clear_color[2], clear_alpha);
	glClearDepthf(state->clear_depth);
	glClearStencil(state->clear_stencil);

	/* The write masks; the drawing buffer without alpha keeps its 1. */
	alpha = state_effective_alpha_mask(context);
	glColorMask(state->color_mask[0], state->color_mask[1], state->color_mask[2], alpha);
	glDepthMask(state->depth_mask);
	glStencilMaskSeparate(GL_FRONT, state->stencil_mask[0]);
	glStencilMaskSeparate(GL_BACK, state->stencil_mask[1]);

	/* Blending. */
	glBlendFuncSeparate(state->blend_source[0], state->blend_destination[0], state->blend_source[1], state->blend_destination[1]);
	glBlendEquationSeparate(state->blend_equation[0], state->blend_equation[1]);
	glBlendColor(state->blend_color[0], state->blend_color[1], state->blend_color[2], state->blend_color[3]);

	/* The depth and stencil tests. */
	glDepthFunc(state->depth_function);
	glDepthRangef(state->depth_near, state->depth_far);
	glStencilFuncSeparate(GL_FRONT, state->stencil_function[0], state->stencil_reference[0], state->stencil_value_mask[0]);
	glStencilFuncSeparate(GL_BACK, state->stencil_function[1], state->stencil_reference[1], state->stencil_value_mask[1]);
	glStencilOpSeparate(GL_FRONT, state->stencil_fail[0], state->stencil_depth_fail[0], state->stencil_pass[0]);
	glStencilOpSeparate(GL_BACK, state->stencil_fail[1], state->stencil_depth_fail[1], state->stencil_pass[1]);

	/* The rasterizer. */
	glCullFace(state->cull_mode);
	glFrontFace(state->front_face);
	glLineWidth(state->line_width);
	glPolygonOffset(state->polygon_offset_factor, state->polygon_offset_units);
	glSampleCoverage(state->sample_coverage_value, state->sample_coverage_invert);

	/* What is bound. */
	state_restore_bindings(context);
}

/*
 * Readies the layer's own calls of OpenGL ES: the page's errors are kept
 * first, and a rasterization the page discards is turned on, or the layer's
 * clears and copy would draw nothing.
 */
void
webgl_state_layer_begin(
	struct webgl_context *context)
{
	webgl_error_gather(context);
	if (context->three)
		glDisable(GL_RASTERIZER_DISCARD);
}

/*
 * Ends the layer's own calls: the page's state comes back and the errors of
 * those calls are read away, so that they are not taken for the page's.
 */
void
webgl_state_layer_end(
	struct webgl_context *context)
{
	webgl_state_restore(context);
	(void)webgl_gl_failed();
}

/*
 * Gives the place that says whether one of the page's capabilities is on.
 */
int *
webgl_state_capability(
	struct webgl_context *context,
	GLenum capability)
{
	struct webgl_state *state;

	/* The capabilities of WebGL, the last one of WebGL 2 alone. */
	state = &context->state;
	switch (capability) {
	case GL_BLEND:
		return &state->blend;
	case GL_CULL_FACE:
		return &state->cull_face;
	case GL_DEPTH_TEST:
		return &state->depth_test;
	case GL_DITHER:
		return &state->dither;
	case GL_POLYGON_OFFSET_FILL:
		return &state->polygon_offset_fill;
	case GL_SAMPLE_ALPHA_TO_COVERAGE:
		return &state->sample_alpha_to_coverage;
	case GL_SAMPLE_COVERAGE:
		return &state->sample_coverage;
	case GL_SCISSOR_TEST:
		return &state->scissor_test;
	case GL_STENCIL_TEST:
		return &state->stencil_test;
	case GL_RASTERIZER_DISCARD:
		if (context->version == 2U)
			return &state->rasterizer_discard;
		return NULL;
	default:
		break;
	}

	/* No capability of that name. */
	return NULL;
}

/* Whether the depth test is really on: off without a depth buffer, unless the page's own framebuffer is bound. */
static int
state_effective_depth_test(
	const struct webgl_context *context)
{
	if (context->bindings.framebuffer == NULL && !context->attributes.depth)
		return 0;

	/* Succeeded: the page's. */
	return context->state.depth_test;
}

/* Whether the stencil test is really on, likewise. */
static int
state_effective_stencil_test(
	const struct webgl_context *context)
{
	if (context->bindings.framebuffer == NULL && !context->attributes.stencil)
		return 0;

	/* Succeeded: the page's. */
	return context->state.stencil_test;
}

/* Whether alpha is really written: never into a drawing buffer without it. */
static GLboolean
state_effective_alpha_mask(
	const struct webgl_context *context)
{
	if (context->bindings.framebuffer == NULL && !context->attributes.alpha)
		return GL_FALSE;

	/* Succeeded: the page's. */
	return context->state.color_mask[3];
}

/* The alpha a clear really writes: 1 into a drawing buffer without alpha. */
static GLfloat
state_effective_clear_alpha(
	const struct webgl_context *context)
{
	if (context->bindings.framebuffer == NULL && !context->attributes.alpha)
		return 1.0f;

	/* Succeeded: the page's. */
	return context->state.clear_color[3];
}

/* Turns a capability on or off. */
static void
state_capability(
	GLenum capability,
	int on)
{
	/* The one of the two calls. */
	if (on)
		glEnable(capability);
	else
		glDisable(capability);
}

/* Binds what the page has bound: nothing yet of its own, and the drawing buffer as the framebuffer. */
static void
state_restore_bindings(
	struct webgl_context *context)
{
	/* The program and the vertex array, which the layer's copy uses its own of. */
	glUseProgram(0U);
	glBindVertexArray(0U);

	/* The first unit's texture, then the page's active unit. */
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, 0U);
	glActiveTexture(context->state.active_texture);

	/* The buffer, the renderbuffer and the framebuffer. */
	glBindBuffer(GL_ARRAY_BUFFER, 0U);
	glBindRenderbuffer(GL_RENDERBUFFER, 0U);
	glBindFramebuffer(GL_FRAMEBUFFER, context->drawbuffer.framebuffer);
}
