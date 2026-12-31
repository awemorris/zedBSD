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

/* A clear's work is this part of drawing every pixel once. */
#define STATE_CLEAR_PART	8U

static void state_capability(GLenum capability, int on);
static int state_effective_depth_test(const struct webgl_context *context);
static GLboolean state_effective_alpha_mask(const struct webgl_context *context);
static GLfloat state_effective_clear_alpha(const struct webgl_context *context);
static int state_ready(struct webgl_context *context);
static int state_clear_writes_alpha(const struct webgl_context *context, GLbitfield mask);
static void state_set_capability(struct webgl_context *context, GLenum capability, int on, const char *function);
static void state_blend_equations(struct webgl_context *context, GLenum rgb, GLenum alpha, const char *function);
static void state_blend_functions(struct webgl_context *context, GLenum source_rgb, GLenum destination_rgb, GLenum source_alpha, GLenum destination_alpha, const char *function);
static void state_stencil_functions(struct webgl_context *context, GLenum face, GLenum function, GLint reference, GLuint mask, const char *name);
static void state_stencil_masks(struct webgl_context *context, GLenum face, GLuint mask, const char *name);
static void state_stencil_operations(struct webgl_context *context, GLenum face, GLenum fail, GLenum depth_fail, GLenum pass, const char *name);
static unsigned state_faces(GLenum face);
static int state_comparison(GLenum function);
static int state_stencil_operation(GLenum operation);
static int state_blend_mode(const struct webgl_context *context, GLenum mode);
static int state_blend_factor(const struct webgl_context *context, GLenum factor, int destination);
static unsigned state_blend_constant(GLenum factor);
static GLfloat state_clamp(GLfloat value);
static GLboolean state_boolean(GLboolean value);
static int state_nonzero(GLint value);
static void state_restore_bindings(struct webgl_context *context);
static void state_back_give(const struct webgl_context *context, GLenum buffer);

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
	stencil_test = webgl_state_stencil_tested(context);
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
	 * The clear values.  Without alpha a clear writes 1: a clear of every
	 * colour opens the alpha channel too (webgl_clear), and the clear value
	 * then keeps it reading 1.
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

	/* The layer draws into the drawing buffer whatever the page's draw buffer of it is. */
	if (!context->back_drawn)
		state_back_give(context, GL_COLOR_ATTACHMENT0);
}

/*
 * Ends the layer's own calls: the page's state comes back and the errors of
 * those calls are read away, so that they are not taken for the page's.
 */
void
webgl_state_layer_end(
	struct webgl_context *context)
{
	/* The page's draw buffer of the drawing buffer, which a new one does not have yet. */
	if (!context->back_drawn)
		state_back_give(context, GL_NONE);
	webgl_state_restore(context);
	(void)webgl_gl_failed();
}

/*
 * Gives OpenGL ES the four values that differ between the drawing buffer and
 * a framebuffer of the page's, after the binding changed.  The context is
 * current.
 */
void
webgl_state_target_changed(
	struct webgl_context *context)
{
	const struct webgl_state *state;
	GLboolean alpha;
	GLfloat clear_alpha;
	int depth_test;
	int stencil_test;

	/* The tests of a buffer the drawing buffer may not have. */
	depth_test = state_effective_depth_test(context);
	stencil_test = webgl_state_stencil_tested(context);
	state_capability(GL_DEPTH_TEST, depth_test);
	state_capability(GL_STENCIL_TEST, stencil_test);

	/* The alpha a draw and a clear write. */
	state = &context->state;
	alpha = state_effective_alpha_mask(context);
	glColorMask(state->color_mask[0], state->color_mask[1], state->color_mask[2], alpha);
	clear_alpha = state_effective_clear_alpha(context);
	glClearColor(state->clear_color[0], state->clear_color[1], state->clear_color[2], clear_alpha);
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

/*
 * Tells whether the stencil test really runs: off without a stencil buffer,
 * unless the page's own framebuffer is bound.
 */
int
webgl_state_stencil_tested(
	const struct webgl_context *context)
{
	/* The drawing buffer without stencil never tests. */
	if (context->bindings.framebuffer == NULL && !context->attributes.stencil)
		return 0;

	/* Succeeded: the page's. */
	return context->state.stencil_test;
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

/*
 * Turns a capability on.
 */
void
webgl_enable(
	struct webgl_context *context,
	GLenum capability)
{
	state_set_capability(context, capability, 1, "enable");
}

/*
 * Turns a capability off.
 */
void
webgl_disable(
	struct webgl_context *context,
	GLenum capability)
{
	state_set_capability(context, capability, 0, "disable");
}

/*
 * Sets the colour the constant blend factors use.
 */
void
webgl_blend_color(
	struct webgl_context *context,
	GLfloat red,
	GLfloat green,
	GLfloat blue,
	GLfloat alpha)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/*
	 * Each part is held to 0..1 and kept that way, as getParameter gives it back; with an extension of drawing into
	 * floats it is kept as given, and OpenGL ES holds it for a target that is not of floats.
	 */
	if (!context->color_float && !context->color_half_float) {
		red = state_clamp(red);
		green = state_clamp(green);
		blue = state_clamp(blue);
		alpha = state_clamp(alpha);
	}
	context->state.blend_color[0] = red;
	context->state.blend_color[1] = green;
	context->state.blend_color[2] = blue;
	context->state.blend_color[3] = alpha;

	/* OpenGL ES gets the same colour. */
	ready = state_ready(context);
	if (ready) {
		glBlendColor(context->state.blend_color[0],
			     context->state.blend_color[1],
			     context->state.blend_color[2],
			     context->state.blend_color[3]);
	}
}

/*
 * Sets one blend equation for colour and alpha.
 */
void
webgl_blend_equation(
	struct webgl_context *context,
	GLenum mode)
{
	state_blend_equations(context, mode, mode, "blendEquation");
}

/*
 * Sets the blend equations of colour and alpha.
 */
void
webgl_blend_equation_separate(
	struct webgl_context *context,
	GLenum rgb,
	GLenum alpha)
{
	state_blend_equations(context, rgb, alpha, "blendEquationSeparate");
}

/*
 * Sets the blend factors of colour and alpha together.
 */
void
webgl_blend_func(
	struct webgl_context *context,
	GLenum source,
	GLenum destination)
{
	state_blend_functions(context, source, destination, source, destination, "blendFunc");
}

/*
 * Sets the blend factors of colour and alpha.
 */
void
webgl_blend_func_separate(
	struct webgl_context *context,
	GLenum source_rgb,
	GLenum destination_rgb,
	GLenum source_alpha,
	GLenum destination_alpha)
{
	state_blend_functions(context, source_rgb, destination_rgb, source_alpha, destination_alpha, "blendFuncSeparate");
}

/*
 * Sets the colour a clear writes, which is not held to 0..1.
 */
void
webgl_clear_color(
	struct webgl_context *context,
	GLfloat red,
	GLfloat green,
	GLfloat blue,
	GLfloat alpha)
{
	GLfloat written;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	context->state.clear_color[0] = red;
	context->state.clear_color[1] = green;
	context->state.clear_color[2] = blue;
	context->state.clear_color[3] = alpha;
	ready = state_ready(context);
	if (!ready)
		return;
	written = state_effective_clear_alpha(context);
	glClearColor(red, green, blue, written);
}

/*
 * Sets the depth a clear writes, held to 0..1.
 */
void
webgl_clear_depth(
	struct webgl_context *context,
	GLfloat depth)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	depth = state_clamp(depth);
	context->state.clear_depth = depth;
	ready = state_ready(context);
	if (ready)
		glClearDepthf(depth);
}

/*
 * Sets the stencil value a clear writes.
 */
void
webgl_clear_stencil(
	struct webgl_context *context,
	GLint stencil)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	context->state.clear_stencil = stencil;
	ready = state_ready(context);
	if (ready)
		glClearStencil(stencil);
}

/*
 * Sets which colour channels are written.
 */
void
webgl_color_mask(
	struct webgl_context *context,
	GLboolean red,
	GLboolean green,
	GLboolean blue,
	GLboolean alpha)
{
	GLboolean *mask;
	GLboolean written;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* Each channel as a truth value. */
	mask = context->state.color_mask;
	mask[0] = state_boolean(red);
	mask[1] = state_boolean(green);
	mask[2] = state_boolean(blue);
	mask[3] = state_boolean(alpha);
	ready = state_ready(context);
	if (!ready)
		return;
	written = state_effective_alpha_mask(context);
	glColorMask(mask[0], mask[1], mask[2], written);
}

/*
 * Sets whether depth is written.
 */
void
webgl_depth_mask(
	struct webgl_context *context,
	GLboolean flag)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	context->state.depth_mask = state_boolean(flag);
	ready = state_ready(context);
	if (ready)
		glDepthMask(context->state.depth_mask);
}

/*
 * Sets which faces culling removes.
 */
void
webgl_cull_face(
	struct webgl_context *context,
	GLenum mode)
{
	unsigned faces;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* Front, back or both. */
	faces = state_faces(mode);
	if (faces == 0U) {
		webgl_error(context, "cullFace", GL_INVALID_ENUM, "mode is not a face");
		return;
	}

	context->state.cull_mode = mode;
	ready = state_ready(context);
	if (ready)
		glCullFace(mode);
}

/*
 * Sets which winding is a front face.
 */
void
webgl_front_face(
	struct webgl_context *context,
	GLenum mode)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* Clockwise or counter-clockwise. */
	if (mode != GL_CW && mode != GL_CCW) {
		webgl_error(context, "frontFace", GL_INVALID_ENUM, "mode is not a winding");
		return;
	}

	context->state.front_face = mode;
	ready = state_ready(context);
	if (ready)
		glFrontFace(mode);
}

/*
 * Sets the depth comparison.
 */
void
webgl_depth_func(
	struct webgl_context *context,
	GLenum function)
{
	int comparison;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* One of the eight comparisons. */
	comparison = state_comparison(function);
	if (!comparison) {
		webgl_error(context, "depthFunc", GL_INVALID_ENUM, "func is not a comparison");
		return;
	}

	context->state.depth_function = function;
	ready = state_ready(context);
	if (ready)
		glDepthFunc(function);
}

/*
 * Sets the depth range, held to 0..1.
 */
void
webgl_depth_range(
	struct webgl_context *context,
	GLfloat near_value,
	GLfloat far_value)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* WebGL refuses a range that runs backwards, which OpenGL ES takes. */
	if (near_value > far_value) {
		webgl_error(context, "depthRange", GL_INVALID_OPERATION, "zNear is greater than zFar");
		return;
	}

	near_value = state_clamp(near_value);
	far_value = state_clamp(far_value);
	context->state.depth_near = near_value;
	context->state.depth_far = far_value;
	ready = state_ready(context);
	if (ready)
		glDepthRangef(near_value, far_value);
}

/*
 * Sets a hint.
 */
void
webgl_hint(
	struct webgl_context *context,
	GLenum target,
	GLenum mode)
{
	GLenum *kept;
	int derivatives;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The mipmap hint, and in WebGL 2 or with the extension the derivative hint. */
	derivatives = webgl_derivative_hint_exists(context);
	kept = NULL;
	if (target == GL_GENERATE_MIPMAP_HINT)
		kept = &context->state.generate_mipmap_hint;
	else if (target == GL_FRAGMENT_SHADER_DERIVATIVE_HINT && derivatives)
		kept = &context->state.fragment_derivative_hint;
	if (kept == NULL) {
		webgl_error(context, "hint", GL_INVALID_ENUM, "target is not a hint");
		return;
	}

	/* One of the three modes. */
	if (mode != GL_FASTEST &&
	    mode != GL_NICEST &&
	    mode != GL_DONT_CARE) {
		webgl_error(context, "hint", GL_INVALID_ENUM, "mode is not a hint mode");
		return;
	}

	/* OpenGL ES here takes the mipmap hint alone; the other is kept only. */
	*kept = mode;
	ready = state_ready(context);
	if (ready && target == GL_GENERATE_MIPMAP_HINT)
		glHint(target, mode);
}

/*
 * Sets the width of lines.
 */
void
webgl_line_width(
	struct webgl_context *context,
	GLfloat width)
{
	int positive;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* More than nothing, and a number. */
	positive = 0;
	if (width > 0.0f)
		positive = 1;
	if (!positive) {
		webgl_error(context, "lineWidth", GL_INVALID_VALUE, "width is not positive");
		return;
	}

	context->state.line_width = width;
	ready = state_ready(context);
	if (ready)
		glLineWidth(width);
}

/*
 * Sets how pixels are read and written.
 */
void
webgl_pixel_storei(
	struct webgl_context *context,
	GLenum parameter,
	GLint value)
{
	GLint *kept;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The parameters of WebGL 1. */
	switch (parameter) {
	case GL_PACK_ALIGNMENT:
	case GL_UNPACK_ALIGNMENT:
		if (value != 1 &&
		    value != 2 &&
		    value != 4 &&
		    value != 8) {
			webgl_error(context, "pixelStorei", GL_INVALID_VALUE, "the alignment is not 1, 2, 4 or 8");
			return;
		}

		/* OpenGL ES reads and writes with it too. */
		kept = &context->state.unpack_alignment;
		if (parameter == GL_PACK_ALIGNMENT)
			kept = &context->state.pack_alignment;
		*kept = value;
		ready = state_ready(context);
		if (ready)
			glPixelStorei(parameter, value);
		return;
	case WEBGL_UNPACK_FLIP_Y:
		context->state.unpack_flip_y = state_nonzero(value);
		return;
	case WEBGL_UNPACK_PREMULTIPLY_ALPHA:
		context->state.unpack_premultiply_alpha = state_nonzero(value);
		return;
	case WEBGL_UNPACK_COLORSPACE_CONVERSION:
		if (value != (GLint)WEBGL_BROWSER_DEFAULT && value != GL_NONE) {
			webgl_error(context, "pixelStorei", GL_INVALID_VALUE, "the conversion is not the browser's default or none");
			return;
		}

		/* The layer converts. */
		context->state.unpack_colorspace_conversion = (GLenum)value;
		return;
	default:
		break;
	}

	webgl_error(context, "pixelStorei", GL_INVALID_ENUM, "pname is not a pixel store parameter");
}

/*
 * Sets the polygon offset.
 */
void
webgl_polygon_offset(
	struct webgl_context *context,
	GLfloat factor,
	GLfloat units)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	context->state.polygon_offset_factor = factor;
	context->state.polygon_offset_units = units;
	ready = state_ready(context);
	if (ready)
		glPolygonOffset(factor, units);
}

/*
 * Sets the sample coverage, its value held to 0..1.
 */
void
webgl_sample_coverage(
	struct webgl_context *context,
	GLfloat value,
	GLboolean invert)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	value = state_clamp(value);
	context->state.sample_coverage_value = value;
	context->state.sample_coverage_invert = state_boolean(invert);
	ready = state_ready(context);
	if (ready)
		glSampleCoverage(value, context->state.sample_coverage_invert);
}

/*
 * Sets the scissor box.
 */
void
webgl_scissor(
	struct webgl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A size that is not negative. */
	if (width < 0 || height < 0) {
		webgl_error(context, "scissor", GL_INVALID_VALUE, "a size is negative");
		return;
	}

	context->state.scissor[0] = x;
	context->state.scissor[1] = y;
	context->state.scissor[2] = width;
	context->state.scissor[3] = height;
	ready = state_ready(context);
	if (ready)
		glScissor(x, y, width, height);
}

/*
 * Sets the viewport, its size held to the largest there is.
 */
void
webgl_viewport(
	struct webgl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height)
{
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A size that is not negative. */
	if (width < 0 || height < 0) {
		webgl_error(context, "viewport", GL_INVALID_VALUE, "a size is negative");
		return;
	}

	/* Held to the largest viewport. */
	if (width > context->limits.viewport[0])
		width = context->limits.viewport[0];
	if (height > context->limits.viewport[1])
		height = context->limits.viewport[1];

	context->state.viewport[0] = x;
	context->state.viewport[1] = y;
	context->state.viewport[2] = width;
	context->state.viewport[3] = height;
	ready = state_ready(context);
	if (ready)
		glViewport(x, y, width, height);
}

/*
 * Sets the stencil test of both faces.
 */
void
webgl_stencil_func(
	struct webgl_context *context,
	GLenum function,
	GLint reference,
	GLuint mask)
{
	state_stencil_functions(context, GL_FRONT_AND_BACK, function, reference, mask, "stencilFunc");
}

/*
 * Sets the stencil test of one face or both.
 */
void
webgl_stencil_func_separate(
	struct webgl_context *context,
	GLenum face,
	GLenum function,
	GLint reference,
	GLuint mask)
{
	state_stencil_functions(context, face, function, reference, mask, "stencilFuncSeparate");
}

/*
 * Sets the stencil bits written, both faces.
 */
void
webgl_stencil_mask(
	struct webgl_context *context,
	GLuint mask)
{
	state_stencil_masks(context, GL_FRONT_AND_BACK, mask, "stencilMask");
}

/*
 * Sets the stencil bits written, one face or both.
 */
void
webgl_stencil_mask_separate(
	struct webgl_context *context,
	GLenum face,
	GLuint mask)
{
	state_stencil_masks(context, face, mask, "stencilMaskSeparate");
}

/*
 * Sets the stencil operations of both faces.
 */
void
webgl_stencil_op(
	struct webgl_context *context,
	GLenum fail,
	GLenum depth_fail,
	GLenum pass)
{
	state_stencil_operations(context, GL_FRONT_AND_BACK, fail, depth_fail, pass, "stencilOp");
}

/*
 * Sets the stencil operations of one face or both.
 */
void
webgl_stencil_op_separate(
	struct webgl_context *context,
	GLenum face,
	GLenum fail,
	GLenum depth_fail,
	GLenum pass)
{
	state_stencil_operations(context, face, fail, depth_fail, pass, "stencilOpSeparate");
}

/*
 * Clears the buffers in the mask, as the scissor test and the write masks say.
 */
void
webgl_clear(
	struct webgl_context *context,
	GLbitfield mask)
{
	int ready;
	int lost;
	int whole;
	GLsizei width;
	GLsizei height;
	uint64_t pixels;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The three buffers alone. */
	if ((mask & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) != 0U) {
		webgl_error(context, "clear", GL_INVALID_VALUE, "the mask has a bit that names no buffer");
		return;
	}

	ready = state_ready(context);
	if (!ready)
		return;

	/* A framebuffer of the page's that is not complete takes no clear. */
	ready = webgl_framebuffer_usable(context, "clear");
	if (!ready)
		return;

	/*
	 * A colour mask that keeps some channels off makes a clear cost a draw.
	 * The clear value of alpha is already 1 where there is no alpha, so the
	 * mask is opened for the clear and put back.
	 */
	whole = state_clear_writes_alpha(context, mask);
	if (whole)
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glClear(mask);
	if (whole)
		glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);

	/* The drawing buffer was written, unless the page's own framebuffer was. */
	if (mask != 0U && context->bindings.framebuffer == NULL)
		webgl_context_drawn(context);

	/* A clear gives the device a part of the work of drawing every pixel. */
	if (mask != 0U) {
		webgl_framebuffer_extent(context, &width, &height);
		pixels = (uint64_t)width * (uint64_t)height;
		webgl_context_spend(context, 0U, pixels / STATE_CLEAR_PART);
	}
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

/* Gives the drawing buffer's framebuffer object its draw buffer, COLOR_ATTACHMENT0 or NONE, and leaves it bound. */
static void
state_back_give(
	const struct webgl_context *context,
	GLenum buffer)
{
	glBindFramebuffer(GL_FRAMEBUFFER, context->drawbuffer.framebuffer);
	glDrawBuffers(1, &buffer);
}

/* Binds what the page has bound: its program, its array buffer, the first unit's 2D texture, its renderbuffer and its framebuffer or the drawing buffer. */
static void
state_restore_bindings(
	struct webgl_context *context)
{
	GLuint vertices;
	GLuint array;
	GLuint program;
	GLuint texture;
	GLuint renderbuffer;
	GLuint framebuffer;

	/* The page's vertex array, which the layer's copy uses its own of. */
	vertices = webgl_vertex_array_name(context);
	glBindVertexArray(vertices);

	/* The page's program, or none when it has none that can draw. */
	program = webgl_program_name_in_use(context);
	glUseProgram(program);

	/* The page's 2D texture of the first unit, the only one the layer's own drawing binds, then the page's active unit. */
	texture = 0U;
	if (context->bindings.texture_2d[0] != NULL)
		texture = context->bindings.texture_2d[0]->name;
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glActiveTexture(context->state.active_texture);

	/* The page's array buffer (its vertex array keeps the rest of its arrays), or none. */
	array = 0U;
	if (context->bindings.array_buffer != NULL)
		array = context->bindings.array_buffer->name;
	glBindBuffer(GL_ARRAY_BUFFER, array);

	/* The page's renderbuffer, or none. */
	renderbuffer = 0U;
	if (context->bindings.renderbuffer != NULL)
		renderbuffer = context->bindings.renderbuffer->name;
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);

	/* The page's framebuffer, or the drawing buffer. */
	framebuffer = context->drawbuffer.framebuffer;
	if (context->bindings.framebuffer != NULL)
		framebuffer = context->bindings.framebuffer->name;
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
}


/* Readies the context for a call's OpenGL ES; 0 when it has been lost. */
static int
state_ready(
	struct webgl_context *context)
{
	int error;

	error = webgl_context_begin(context);
	if (error != 0)
		return 0;

	/* Succeeded: current. */
	return 1;
}

/* Whether a colour clear of a buffer without alpha may write every channel: the page masks none of its colours. */
static int
state_clear_writes_alpha(
	const struct webgl_context *context,
	GLbitfield mask)
{
	const GLboolean *colours;

	/* Only a colour clear of the drawing buffer that has no alpha. */
	if ((mask & GL_COLOR_BUFFER_BIT) == 0U)
		return 0;
	if (context->bindings.framebuffer != NULL || context->attributes.alpha)
		return 0;

	/* The page's own three colours, each written. */
	colours = context->state.color_mask;
	if (!colours[0] ||
	    !colours[1] ||
	    !colours[2])
		return 0;

	/* Succeeded: the mask may be opened. */
	return 1;
}

/* Turns one of the page's capabilities on or off. */
static void
state_set_capability(
	struct webgl_context *context,
	GLenum capability,
	int on,
	const char *function)
{
	int *kept;
	int written;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* One of WebGL's capabilities. */
	kept = webgl_state_capability(context, capability);
	if (kept == NULL) {
		webgl_error(context, function, GL_INVALID_ENUM, "cap is not a capability");
		return;
	}
	*kept = on;
	ready = state_ready(context);
	if (!ready)
		return;

	/* The tests of a buffer the page did not ask for stay off. */
	written = on;
	if (capability == GL_DEPTH_TEST)
		written = state_effective_depth_test(context);
	if (capability == GL_STENCIL_TEST)
		written = webgl_state_stencil_tested(context);
	state_capability(capability, written);
}

/* Sets the two blend equations. */
static void
state_blend_equations(
	struct webgl_context *context,
	GLenum rgb,
	GLenum alpha,
	const char *function)
{
	int colour_mode;
	int alpha_mode;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* Both modes before either is kept. */
	colour_mode = state_blend_mode(context, rgb);
	alpha_mode = state_blend_mode(context, alpha);
	if (!colour_mode || !alpha_mode) {
		webgl_error(context, function, GL_INVALID_ENUM, "mode is not a blend equation");
		return;
	}

	context->state.blend_equation[0] = rgb;
	context->state.blend_equation[1] = alpha;
	ready = state_ready(context);
	if (ready)
		glBlendEquationSeparate(rgb, alpha);
}

/* Sets the four blend factors. */
static void
state_blend_functions(
	struct webgl_context *context,
	GLenum source_rgb,
	GLenum destination_rgb,
	GLenum source_alpha,
	GLenum destination_alpha,
	const char *function)
{
	unsigned source_constant;
	unsigned destination_constant;
	int source_known;
	int destination_known;
	int source_alpha_known;
	int destination_alpha_known;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* All four before any is kept. */
	source_known = state_blend_factor(context, source_rgb, 0);
	destination_known = state_blend_factor(context, destination_rgb, 1);
	source_alpha_known = state_blend_factor(context, source_alpha, 0);
	destination_alpha_known = state_blend_factor(context, destination_alpha, 1);
	if (!source_known ||
	    !destination_known ||
	    !source_alpha_known ||
	    !destination_alpha_known) {
		webgl_error(context, function, GL_INVALID_ENUM, "a factor is not a blend factor");
		return;
	}

	/* WebGL refuses a constant colour together with a constant alpha in the colour pair. */
	source_constant = state_blend_constant(source_rgb);
	destination_constant = state_blend_constant(destination_rgb);
	if (source_constant != 0U &&
	    destination_constant != 0U &&
	    source_constant != destination_constant) {
		webgl_error(context, function, GL_INVALID_OPERATION, "constant colour and constant alpha cannot be used together");
		return;
	}

	context->state.blend_source[0] = source_rgb;
	context->state.blend_destination[0] = destination_rgb;
	context->state.blend_source[1] = source_alpha;
	context->state.blend_destination[1] = destination_alpha;
	ready = state_ready(context);
	if (ready)
		glBlendFuncSeparate(source_rgb, destination_rgb, source_alpha, destination_alpha);
}

/* Sets the stencil test of the faces named. */
static void
state_stencil_functions(
	struct webgl_context *context,
	GLenum face,
	GLenum function,
	GLint reference,
	GLuint mask,
	const char *name)
{
	unsigned faces;
	unsigned side;
	int comparison;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A face, and one of the eight comparisons. */
	faces = state_faces(face);
	comparison = state_comparison(function);
	if (faces == 0U || !comparison) {
		webgl_error(context, name, GL_INVALID_ENUM, "face or func is not one there is");
		return;
	}

	/* Each face named: 0 front, 1 back. */
	for (side = 0U; side < 2U; side++) {
		if ((faces & (1U << side)) == 0U)
			continue;
		context->state.stencil_function[side] = function;
		context->state.stencil_reference[side] = reference;
		context->state.stencil_value_mask[side] = mask;
	}

	ready = state_ready(context);
	if (ready)
		glStencilFuncSeparate(face, function, reference, mask);
}

/* Sets the stencil bits written by the faces named. */
static void
state_stencil_masks(
	struct webgl_context *context,
	GLenum face,
	GLuint mask,
	const char *name)
{
	unsigned faces;
	unsigned side;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A face. */
	faces = state_faces(face);
	if (faces == 0U) {
		webgl_error(context, name, GL_INVALID_ENUM, "face is not a face");
		return;
	}

	/* Each face named: 0 front, 1 back. */
	for (side = 0U; side < 2U; side++) {
		if ((faces & (1U << side)) != 0U)
			context->state.stencil_mask[side] = mask;
	}

	ready = state_ready(context);
	if (ready)
		glStencilMaskSeparate(face, mask);
}

/* Sets the stencil operations of the faces named. */
static void
state_stencil_operations(
	struct webgl_context *context,
	GLenum face,
	GLenum fail,
	GLenum depth_fail,
	GLenum pass,
	const char *name)
{
	unsigned faces;
	unsigned side;
	int fail_known;
	int depth_fail_known;
	int pass_known;
	int ready;
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* A face, and three operations. */
	faces = state_faces(face);
	fail_known = state_stencil_operation(fail);
	depth_fail_known = state_stencil_operation(depth_fail);
	pass_known = state_stencil_operation(pass);
	if (faces == 0U ||
	    !fail_known ||
	    !depth_fail_known ||
	    !pass_known) {
		webgl_error(context, name, GL_INVALID_ENUM, "face or an operation is not one there is");
		return;
	}

	/* Each face named: 0 front, 1 back. */
	for (side = 0U; side < 2U; side++) {
		if ((faces & (1U << side)) == 0U)
			continue;
		context->state.stencil_fail[side] = fail;
		context->state.stencil_depth_fail[side] = depth_fail;
		context->state.stencil_pass[side] = pass;
	}

	ready = state_ready(context);
	if (ready)
		glStencilOpSeparate(face, fail, depth_fail, pass);
}

/* The faces a name stands for: bit 0 front, bit 1 back; 0 for no face. */
static unsigned
state_faces(
	GLenum face)
{
	/* Front, back or both. */
	switch (face) {
	case GL_FRONT:
		return 1U;
	case GL_BACK:
		return 2U;
	case GL_FRONT_AND_BACK:
		return 3U;
	default:
		break;
	}

	/* None of them. */
	return 0U;
}

/* Whether a name is one of the eight comparisons. */
static int
state_comparison(
	GLenum function)
{
	/* They are numbered one after another. */
	if (function < GL_NEVER || function > GL_ALWAYS)
		return 0;

	/* Succeeded: one of them. */
	return 1;
}

/* Whether a name is one of the eight stencil operations. */
static int
state_stencil_operation(
	GLenum operation)
{
	/* Each of them by name. */
	switch (operation) {
	case GL_KEEP:
	case GL_ZERO:
	case GL_REPLACE:
	case GL_INCR:
	case GL_INCR_WRAP:
	case GL_DECR:
	case GL_DECR_WRAP:
	case GL_INVERT:
		return 1;
	default:
		break;
	}

	/* None of them. */
	return 0;
}

/* Whether a name is a blend equation: the minimum and maximum are WebGL 2's and EXT_blend_minmax's. */
static int
state_blend_mode(
	const struct webgl_context *context,
	GLenum mode)
{
	/* The three of WebGL 1. */
	if (mode == GL_FUNC_ADD ||
	    mode == GL_FUNC_SUBTRACT ||
	    mode == GL_FUNC_REVERSE_SUBTRACT)
		return 1;

	/* The two WebGL 2 adds. */
	if ((context->version == 2U || context->blend_minmax) && (mode == GL_MIN || mode == GL_MAX))
		return 1;

	/* No equation. */
	return 0;
}

/* Whether a name is a blend factor; the saturated alpha is a source only before WebGL 2. */
static int
state_blend_factor(
	const struct webgl_context *context,
	GLenum factor,
	int destination)
{
	/* The factors of OpenGL ES 2. */
	switch (factor) {
	case GL_ZERO:
	case GL_ONE:
	case GL_SRC_COLOR:
	case GL_ONE_MINUS_SRC_COLOR:
	case GL_DST_COLOR:
	case GL_ONE_MINUS_DST_COLOR:
	case GL_SRC_ALPHA:
	case GL_ONE_MINUS_SRC_ALPHA:
	case GL_DST_ALPHA:
	case GL_ONE_MINUS_DST_ALPHA:
	case GL_CONSTANT_COLOR:
	case GL_ONE_MINUS_CONSTANT_COLOR:
	case GL_CONSTANT_ALPHA:
	case GL_ONE_MINUS_CONSTANT_ALPHA:
		return 1;
	case GL_SRC_ALPHA_SATURATE:
		if (destination && context->version != 2U)
			return 0;
		return 1;
	default:
		break;
	}

	/* No factor. */
	return 0;
}

/* Which constant a factor uses: 1 the colour, 2 the alpha, 0 none. */
static unsigned
state_blend_constant(
	GLenum factor)
{
	/* The four factors that use one. */
	switch (factor) {
	case GL_CONSTANT_COLOR:
	case GL_ONE_MINUS_CONSTANT_COLOR:
		return 1U;
	case GL_CONSTANT_ALPHA:
	case GL_ONE_MINUS_CONSTANT_ALPHA:
		return 2U;
	default:
		break;
	}

	/* No constant. */
	return 0U;
}

/* A value held to 0..1; what is no number is 0. */
static GLfloat
state_clamp(
	GLfloat value)
{
	/* Nothing and below, and what is not a number. */
	if (!(value > 0.0f))
		return 0.0f;
	if (value > 1.0f)
		return 1.0f;

	/* Succeeded: within. */
	return value;
}

/* A GL boolean of 0 or 1 from one of any value. */
static GLboolean
state_boolean(
	GLboolean value)
{
	if (value == GL_FALSE)
		return GL_FALSE;

	/* Succeeded: true. */
	return GL_TRUE;
}

/* Whether an integer is other than 0. */
static int
state_nonzero(
	GLint value)
{
	if (value == 0)
		return 0;

	/* Succeeded: it is. */
	return 1;
}
