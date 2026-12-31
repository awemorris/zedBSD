/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * getParameter and isEnabled for WebGL 1.  Everything is answered from what
 * the context keeps: the page's own values (not those OpenGL ES was given),
 * the bindings, the drawing buffer's attributes and the limits asked for when
 * the context was made.  OpenGL ES is not asked.
 */

#include "webgl/internal.h"

#include <string.h>

/* The names the strings are, the same as the widely used browsers give. */
#define QUERY_VENDOR			"WebKit"
#define QUERY_RENDERER			"WebKit WebGL"
#define QUERY_VERSION_1			"WebGL 1.0"
#define QUERY_VERSION_2			"WebGL 2.0"
#define QUERY_LANGUAGE_1		"WebGL GLSL ES 1.0"
#define QUERY_LANGUAGE_2		"WebGL GLSL ES 3.00"

static int query_capability(struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_values(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_blend(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_depth_stencil(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_stencil_back(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_raster(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_pixels(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_binding(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_bits(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_framebuffer_bits(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_read_pair(struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_limit(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_string(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static int query_draw_buffers(const struct webgl_context *context, GLenum name, struct webgl_value *value);
static void answer_bool(struct webgl_value *value, int on);
static void answer_int(struct webgl_value *value, GLint number);
static void answer_uint(struct webgl_value *value, GLuint number);
static void answer_float(struct webgl_value *value, GLfloat number);
static void answer_ints(struct webgl_value *value, const GLint *numbers, unsigned count);
static void answer_floats(struct webgl_value *value, const GLfloat *numbers, unsigned count);
static void answer_object(struct webgl_value *value, struct webgl_object *object);

/*
 * Answers getParameter.  A name that is not there records INVALID_ENUM and
 * gives nothing, as a lost context does without an error.
 */
void
webgl_get_parameter(
	struct webgl_context *context,
	GLenum parameter,
	struct webgl_value *value)
{
	int lost;
	int answered;

	memset(value, 0, sizeof(*value));

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* Each group of names in turn, until one takes it. */
	answered = query_capability(context, parameter, value);
	if (!answered)
		answered = query_values(context, parameter, value);
	if (!answered)
		answered = query_blend(context, parameter, value);
	if (!answered)
		answered = query_depth_stencil(context, parameter, value);
	if (!answered)
		answered = query_stencil_back(context, parameter, value);
	if (!answered)
		answered = query_raster(context, parameter, value);
	if (!answered)
		answered = query_pixels(context, parameter, value);
	if (!answered)
		answered = query_binding(context, parameter, value);
	if (!answered)
		answered = query_bits(context, parameter, value);
	if (!answered)
		answered = query_read_pair(context, parameter, value);
	if (!answered)
		answered = query_limit(context, parameter, value);
	if (!answered)
		answered = query_string(context, parameter, value);
	if (!answered)
		answered = query_draw_buffers(context, parameter, value);

	if (!answered)
		webgl_error(context, "getParameter", GL_INVALID_ENUM, "pname is not a parameter");
}

/*
 * Answers isEnabled: whether the page turned a capability on.
 */
int
webgl_is_enabled(
	struct webgl_context *context,
	GLenum capability)
{
	const int *kept;
	int lost;

	/* A lost context has nothing on. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* One of WebGL's capabilities. */
	kept = webgl_state_capability(context, capability);
	if (kept == NULL) {
		webgl_error(context, "isEnabled", GL_INVALID_ENUM, "cap is not a capability");
		return 0;
	}

	/* Succeeded: what the page set. */
	return *kept;
}

/* The capabilities, which are booleans. */
static int
query_capability(
	struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const int *kept;

	kept = webgl_state_capability(context, name);
	if (kept == NULL)
		return 0;
	answer_bool(value, *kept);

	/* Succeeded: answered. */
	return 1;
}

/* The rectangles, the clear values and the write masks. */
static int
query_values(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_state *state;
	unsigned channel;

	/* The values a clear writes and what may be written. */
	state = &context->state;
	switch (name) {
	case GL_VIEWPORT:
		answer_ints(value, state->viewport, 4U);
		return 1;
	case GL_SCISSOR_BOX:
		answer_ints(value, state->scissor, 4U);
		return 1;
	case GL_COLOR_CLEAR_VALUE:
		answer_floats(value, state->clear_color, 4U);
		return 1;
	case GL_DEPTH_CLEAR_VALUE:
		answer_float(value, state->clear_depth);
		return 1;
	case GL_STENCIL_CLEAR_VALUE:
		answer_int(value, state->clear_stencil);
		return 1;
	case GL_DEPTH_WRITEMASK:
		answer_bool(value, state->depth_mask);
		return 1;
	case GL_COLOR_WRITEMASK:
		value->kind = WEBGL_VALUE_BOOLS;
		value->count = 4U;
		for (channel = 0U; channel < 4U; channel++)
			value->as.integers[channel] = state->color_mask[channel];
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The blend state. */
static int
query_blend(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_state *state;

	/* The factors, the equations and the constant colour. */
	state = &context->state;
	switch (name) {
	case GL_BLEND_SRC_RGB:
		answer_uint(value, state->blend_source[0]);
		return 1;
	case GL_BLEND_SRC_ALPHA:
		answer_uint(value, state->blend_source[1]);
		return 1;
	case GL_BLEND_DST_RGB:
		answer_uint(value, state->blend_destination[0]);
		return 1;
	case GL_BLEND_DST_ALPHA:
		answer_uint(value, state->blend_destination[1]);
		return 1;
	case GL_BLEND_EQUATION_RGB:
		answer_uint(value, state->blend_equation[0]);
		return 1;
	case GL_BLEND_EQUATION_ALPHA:
		answer_uint(value, state->blend_equation[1]);
		return 1;
	case GL_BLEND_COLOR:
		answer_floats(value, state->blend_color, 4U);
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The depth test and the front stencil test. */
static int
query_depth_stencil(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_state *state;
	GLfloat range[2];

	/* The depth comparison and range, and the stencil test of the front face. */
	state = &context->state;
	switch (name) {
	case GL_DEPTH_FUNC:
		answer_uint(value, state->depth_function);
		return 1;
	case GL_DEPTH_RANGE:
		range[0] = state->depth_near;
		range[1] = state->depth_far;
		answer_floats(value, range, 2U);
		return 1;
	case GL_STENCIL_FUNC:
		answer_uint(value, state->stencil_function[0]);
		return 1;
	case GL_STENCIL_REF:
		answer_int(value, state->stencil_reference[0]);
		return 1;
	case GL_STENCIL_VALUE_MASK:
		answer_uint(value, state->stencil_value_mask[0]);
		return 1;
	case GL_STENCIL_WRITEMASK:
		answer_uint(value, state->stencil_mask[0]);
		return 1;
	case GL_STENCIL_FAIL:
		answer_uint(value, state->stencil_fail[0]);
		return 1;
	case GL_STENCIL_PASS_DEPTH_FAIL:
		answer_uint(value, state->stencil_depth_fail[0]);
		return 1;
	case GL_STENCIL_PASS_DEPTH_PASS:
		answer_uint(value, state->stencil_pass[0]);
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The back stencil test. */
static int
query_stencil_back(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_state *state;

	/* The same seven of the back face. */
	state = &context->state;
	switch (name) {
	case GL_STENCIL_BACK_FUNC:
		answer_uint(value, state->stencil_function[1]);
		return 1;
	case GL_STENCIL_BACK_REF:
		answer_int(value, state->stencil_reference[1]);
		return 1;
	case GL_STENCIL_BACK_VALUE_MASK:
		answer_uint(value, state->stencil_value_mask[1]);
		return 1;
	case GL_STENCIL_BACK_WRITEMASK:
		answer_uint(value, state->stencil_mask[1]);
		return 1;
	case GL_STENCIL_BACK_FAIL:
		answer_uint(value, state->stencil_fail[1]);
		return 1;
	case GL_STENCIL_BACK_PASS_DEPTH_FAIL:
		answer_uint(value, state->stencil_depth_fail[1]);
		return 1;
	case GL_STENCIL_BACK_PASS_DEPTH_PASS:
		answer_uint(value, state->stencil_pass[1]);
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The rasterizer. */
static int
query_raster(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_state *state;

	/* Culling, lines, offsets and coverage. */
	state = &context->state;
	switch (name) {
	case GL_CULL_FACE_MODE:
		answer_uint(value, state->cull_mode);
		return 1;
	case GL_FRONT_FACE:
		answer_uint(value, state->front_face);
		return 1;
	case GL_LINE_WIDTH:
		answer_float(value, state->line_width);
		return 1;
	case GL_POLYGON_OFFSET_FACTOR:
		answer_float(value, state->polygon_offset_factor);
		return 1;
	case GL_POLYGON_OFFSET_UNITS:
		answer_float(value, state->polygon_offset_units);
		return 1;
	case GL_SAMPLE_COVERAGE_VALUE:
		answer_float(value, state->sample_coverage_value);
		return 1;
	case GL_SAMPLE_COVERAGE_INVERT:
		answer_bool(value, state->sample_coverage_invert);
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The hints and the pixel storage. */
static int
query_pixels(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_state *state;
	int derivatives;

	/* The hints, the alignments and the layer's own pixel parameters. */
	state = &context->state;
	switch (name) {
	case GL_GENERATE_MIPMAP_HINT:
		answer_uint(value, state->generate_mipmap_hint);
		return 1;
	case GL_FRAGMENT_SHADER_DERIVATIVE_HINT:
		derivatives = webgl_derivative_hint_exists(context);
		if (!derivatives)
			return 0;
		answer_uint(value, state->fragment_derivative_hint);
		return 1;
	case GL_PACK_ALIGNMENT:
		answer_int(value, state->pack_alignment);
		return 1;
	case GL_UNPACK_ALIGNMENT:
		answer_int(value, state->unpack_alignment);
		return 1;
	case WEBGL_UNPACK_FLIP_Y:
		answer_bool(value, state->unpack_flip_y);
		return 1;
	case WEBGL_UNPACK_PREMULTIPLY_ALPHA:
		answer_bool(value, state->unpack_premultiply_alpha);
		return 1;
	case WEBGL_UNPACK_COLORSPACE_CONVERSION:
		answer_uint(value, state->unpack_colorspace_conversion);
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* What is bound and the active unit. */
static int
query_binding(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_bindings *bindings;
	unsigned unit;

	/* The objects the page bound, the textures those of the active unit. */
	bindings = &context->bindings;
	unit = context->state.active_texture - GL_TEXTURE0;
	switch (name) {
	case GL_ARRAY_BUFFER_BINDING:
		answer_object(value, bindings->array_buffer);
		return 1;
	case GL_ELEMENT_ARRAY_BUFFER_BINDING:
		answer_object(value, context->arrays->element_buffer);
		return 1;
	case GL_VERTEX_ARRAY_BINDING:
		if (context->version != 2U && !context->vertex_arrays)
			return 0;
		answer_object(value, bindings->vertex_array);
		return 1;
	case GL_CURRENT_PROGRAM:
		answer_object(value, bindings->program);
		return 1;
	case GL_FRAMEBUFFER_BINDING:
		answer_object(value, bindings->framebuffer);
		return 1;
	case GL_RENDERBUFFER_BINDING:
		answer_object(value, bindings->renderbuffer);
		return 1;
	case GL_TEXTURE_BINDING_2D:
		answer_object(value, bindings->texture_2d[unit]);
		return 1;
	case GL_TEXTURE_BINDING_CUBE_MAP:
		answer_object(value, bindings->texture_cube[unit]);
		return 1;
	case GL_ACTIVE_TEXTURE:
		answer_uint(value, context->state.active_texture);
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The names of WEBGL_draw_buffers, once it is on. */
static int
query_draw_buffers(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_framebuffer *framebuffer;
	unsigned index;

	/* Without the extension there are no such names. */
	if (context->colours == 1U)
		return 0;

	/* The counts. */
	if (name == GL_MAX_COLOR_ATTACHMENTS || name == GL_MAX_DRAW_BUFFERS) {
		answer_int(value, (GLint)context->colours);
		return 1;
	}
	if (name < GL_DRAW_BUFFER0 || name >= GL_DRAW_BUFFER0 + context->colours)
		return 0;
	index = name - GL_DRAW_BUFFER0;

	/* The drawing buffer's one. */
	if (context->bindings.framebuffer == NULL) {
		answer_uint(value, GL_NONE);
		if (index == 0U && context->back_drawn)
			answer_uint(value, GL_BACK);
		return 1;
	}

	/* The page's own framebuffer's. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	answer_uint(value, GL_NONE);
	if ((framebuffer->drawn & (1U << index)) != 0U)
		answer_uint(value, GL_COLOR_ATTACHMENT0 + index);

	/* Succeeded: answered. */
	return 1;
}

/* The bits and samples of what is drawn to: the drawing buffer's from its attributes, else the framebuffer's. */
static int
query_bits(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_attributes *attributes;
	GLint bits;
	int answered;

	/* The page's own framebuffer has the bits of what is in it. */
	if (context->bindings.framebuffer != NULL) {
		answered = query_framebuffer_bits(context, name, value);
		return answered;
	}

	attributes = &context->attributes;
	bits = 0;
	switch (name) {
	case GL_RED_BITS:
	case GL_GREEN_BITS:
	case GL_BLUE_BITS:
		bits = 8;
		break;
	case GL_ALPHA_BITS:
		if (attributes->alpha)
			bits = 8;
		break;
	case GL_DEPTH_BITS:
		if (attributes->depth)
			bits = 24;
		break;
	case GL_STENCIL_BITS:
		if (attributes->stencil)
			bits = 8;
		break;
	case GL_SAMPLES:
		if (attributes->antialias)
			bits = 4;
		break;
	case GL_SAMPLE_BUFFERS:
		if (attributes->antialias)
			bits = 1;
		break;
	default:
		return 0;
	}

	answer_int(value, bits);

	/* Succeeded: answered. */
	return 1;
}

/* The bits of each part of what is attached to the framebuffer in use, 0 for a place with nothing; it has no samples. */
static int
query_framebuffer_bits(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_framebuffer *framebuffer;
	const struct webgl_attachment *attachment;
	const struct webgl_texture_level *level;
	const struct webgl_renderbuffer *renderbuffer;
	GLint bits[WEBGL_BITS];
	unsigned part;

	/* The sizes of the parts are numbered one after another; a framebuffer has no samples. */
	if (name == GL_SAMPLES || name == GL_SAMPLE_BUFFERS) {
		answer_int(value, 0);
		return 1;
	}
	if (name < GL_RED_BITS || name > GL_STENCIL_BITS)
		return 0;
	part = name - GL_RED_BITS;

	/* The place that holds the part: DEPTH_STENCIL's when depth or stencil has nothing of its own. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	attachment = &framebuffer->places[WEBGL_PLACE_COLOR];
	if (name == GL_DEPTH_BITS)
		attachment = &framebuffer->places[WEBGL_PLACE_DEPTH];
	if (name == GL_STENCIL_BITS)
		attachment = &framebuffer->places[WEBGL_PLACE_STENCIL];
	if ((name == GL_DEPTH_BITS || name == GL_STENCIL_BITS) && attachment->object == NULL)
		attachment = &framebuffer->places[WEBGL_PLACE_DEPTH_STENCIL];

	/* The format of what is there. */
	memset(bits, 0, sizeof(bits));
	if (attachment->object != NULL && attachment->object->kind == WEBGL_TEXTURE) {
		level = webgl_texture_level_find((const struct webgl_texture *)attachment->object, attachment->face, attachment->level);
		if (level != NULL)
			webgl_format_bits(level->format, level->type, bits);
	} else if (attachment->object != NULL) {
		renderbuffer = (const struct webgl_renderbuffer *)attachment->object;
		webgl_format_bits(renderbuffer->format, 0U, bits);
	}
	answer_int(value, bits[part]);

	/* Succeeded: answered. */
	return 1;
}

/*
 * The format and type readPixels takes of what is read: RGBA of floats from a
 * framebuffer of floats or half floats, else of unsigned bytes.  Only a
 * complete framebuffer has them.
 */
static int
query_read_pair(
	struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	GLenum type;
	GLenum status;

	/* The two names alone. */
	if (name != GL_IMPLEMENTATION_COLOR_READ_FORMAT && name != GL_IMPLEMENTATION_COLOR_READ_TYPE)
		return 0;

	/* An incomplete framebuffer has nothing to read: the answer stays null. */
	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE) {
		webgl_error(context, "getParameter", GL_INVALID_OPERATION, "the framebuffer is incomplete");
		return 1;
	}

	/* The format is RGBA of everything read. */
	if (name == GL_IMPLEMENTATION_COLOR_READ_FORMAT) {
		answer_uint(value, GL_RGBA);
		return 1;
	}

	/* Floats of a float target, else bytes. */
	type = webgl_framebuffer_colour_type(context);
	if (type != GL_UNSIGNED_BYTE)
		type = GL_FLOAT;
	answer_uint(value, type);

	/* Succeeded: answered. */
	return 1;
}

/* The limits asked for when the context was made. */
static int
query_limit(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const struct webgl_limits *limits;

	/* The device's sizes and counts. */
	limits = &context->limits;
	switch (name) {
	case GL_MAX_TEXTURE_SIZE:
		answer_int(value, limits->texture_size);
		return 1;
	case GL_MAX_CUBE_MAP_TEXTURE_SIZE:
		answer_int(value, limits->cube_map_size);
		return 1;
	case GL_MAX_RENDERBUFFER_SIZE:
		answer_int(value, limits->renderbuffer_size);
		return 1;
	case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT:
		/* EXT_texture_filter_anisotropic's, once the page asked for it. */
		if (!context->anisotropic)
			return 0;
		answer_float(value, limits->anisotropy);
		return 1;
	case GL_MAX_VIEWPORT_DIMS:
		answer_ints(value, limits->viewport, 2U);
		return 1;
	case GL_MAX_VERTEX_ATTRIBS:
		answer_int(value, limits->vertex_attributes);
		return 1;
	case GL_MAX_VERTEX_UNIFORM_VECTORS:
		answer_int(value, limits->vertex_uniform_vectors);
		return 1;
	case GL_MAX_FRAGMENT_UNIFORM_VECTORS:
		answer_int(value, limits->fragment_uniform_vectors);
		return 1;
	case GL_MAX_VARYING_VECTORS:
		answer_int(value, limits->varying_vectors);
		return 1;
	case GL_MAX_TEXTURE_IMAGE_UNITS:
		answer_int(value, limits->texture_units);
		return 1;
	case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
		answer_int(value, limits->combined_units);
		return 1;
	case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS:
		answer_int(value, limits->vertex_units);
		return 1;
	case GL_SUBPIXEL_BITS:
		answer_int(value, limits->subpixel_bits);
		return 1;
	case GL_ALIASED_LINE_WIDTH_RANGE:
		answer_floats(value, limits->line_width_range, 2U);
		return 1;
	case GL_ALIASED_POINT_SIZE_RANGE:
		answer_floats(value, limits->point_size_range, 2U);
		return 1;
	case GL_COMPRESSED_TEXTURE_FORMATS:
		value->kind = WEBGL_VALUE_UINTS;
		value->count = 0U;
		return 1;
	default:
		break;
	}

	/* Not one of these. */
	return 0;
}

/* The strings, which name no machine. */
static int
query_string(
	const struct webgl_context *context,
	GLenum name,
	struct webgl_value *value)
{
	const char *string;

	/* The string of the name. */
	switch (name) {
	case GL_VENDOR:
		string = QUERY_VENDOR;
		break;
	case GL_RENDERER:
		string = QUERY_RENDERER;
		break;
	case WEBGL_UNMASKED_VENDOR:
		/* WEBGL_debug_renderer_info's two: what every page is told, which names no machine. */
		if (!context->renderer_info)
			return 0;
		string = QUERY_VENDOR;
		break;
	case WEBGL_UNMASKED_RENDERER:
		if (!context->renderer_info)
			return 0;
		string = QUERY_RENDERER;
		break;
	case GL_VERSION:
		string = QUERY_VERSION_1;
		if (context->version == 2U)
			string = QUERY_VERSION_2;
		break;
	case GL_SHADING_LANGUAGE_VERSION:
		string = QUERY_LANGUAGE_1;
		if (context->version == 2U)
			string = QUERY_LANGUAGE_2;
		break;
	default:
		return 0;
	}

	value->kind = WEBGL_VALUE_STRING;
	value->count = 1U;
	value->as.string = string;

	/* Succeeded: answered. */
	return 1;
}

/* A single boolean. */
static void
answer_bool(
	struct webgl_value *value,
	int on)
{
	value->kind = WEBGL_VALUE_BOOL;
	value->count = 1U;
	value->as.integers[0] = 0;
	if (on)
		value->as.integers[0] = 1;
}

/* A single integer. */
static void
answer_int(
	struct webgl_value *value,
	GLint number)
{
	value->kind = WEBGL_VALUE_INT;
	value->count = 1U;
	value->as.integers[0] = number;
}

/* A single unsigned integer: an enum or a mask. */
static void
answer_uint(
	struct webgl_value *value,
	GLuint number)
{
	value->kind = WEBGL_VALUE_UINT;
	value->count = 1U;
	value->as.unsigneds[0] = number;
}

/* A single float. */
static void
answer_float(
	struct webgl_value *value,
	GLfloat number)
{
	value->kind = WEBGL_VALUE_FLOAT;
	value->count = 1U;
	value->as.floats[0] = number;
}

/* An array of integers. */
static void
answer_ints(
	struct webgl_value *value,
	const GLint *numbers,
	unsigned count)
{
	unsigned index;

	value->kind = WEBGL_VALUE_INTS;
	value->count = count;
	for (index = 0U; index < count; index++)
		value->as.integers[index] = numbers[index];
}

/* An array of floats. */
static void
answer_floats(
	struct webgl_value *value,
	const GLfloat *numbers,
	unsigned count)
{
	unsigned index;

	value->kind = WEBGL_VALUE_FLOATS;
	value->count = count;
	for (index = 0U; index < count; index++)
		value->as.floats[index] = numbers[index];
}

/* An object, or nothing when none is bound. */
static void
answer_object(
	struct webgl_value *value,
	struct webgl_object *object)
{
	if (object == NULL)
		return;
	value->kind = WEBGL_VALUE_OBJECT;
	value->count = 1U;
	value->as.object = object;
}
