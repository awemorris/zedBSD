/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The draws of a page.  A page is not to be trusted and a GPU may read past a
 * buffer into another program's memory, so the layer checks every vertex and
 * index a draw would read against the buffers it keeps before OpenGL ES sees
 * the call.  A draw that would read outside them is refused with
 * INVALID_OPERATION and draws nothing.
 */

#include "webgl/internal.h"

#include <stdint.h>
#include <string.h>

/* The most vertices, or instances, of one draw, and the most of their product. */
#define DRAW_MOST_COUNT		(1 << 24)
#define DRAW_MOST_VERTICES	(UINT64_C(1) << 30)

/* About what one draw leaves in the recording: a part of its own, a list index a vertex and an element spread into the stream. */
#define DRAW_COST		4096U
#define DRAW_INDEX_COST		12U
#define DRAW_SPREAD_COST	16U

/* The most bytes one draw may have OpenGL ES spread the attributes' arrays into, at DRAW_SPREAD_COST an element. */
#define DRAW_MOST_SPREAD	(UINT64_C(256) << 20)

/* About how many pixels of work a vertex of an instance is. */
#define DRAW_VERTEX_WORK	16U

/*
 * One draw call of the page: the name for its reports and what it asked.  A
 * draw of arrays has an offset of 0, a draw of elements a first of 0, and a
 * draw that is not instanced has one instance.
 */
struct draw_call {
	const char *function;
	GLenum mode;
	GLint first;
	GLsizei count;
	GLenum type;
	int64_t offset;
	GLsizei instances;
	int indexed;
	int instanced;
};

static void draw_submit(struct webgl_context *context, const struct draw_call *call);
static int draw_check_blend(struct webgl_context *context, const struct draw_call *call);
static int draw_check_outputs(struct webgl_context *context, const struct draw_call *call);
static int draw_check_call(struct webgl_context *context, const struct draw_call *call);
static int draw_check_indices(struct webgl_context *context, const struct draw_call *call);
static int draw_check_arrays(struct webgl_context *context, const struct draw_call *call);
static int draw_check_stencil(struct webgl_context *context, const struct draw_call *call);
static int draw_check_inputs(struct webgl_context *context, const struct draw_call *call, const struct webgl_inputs *inputs);
static int draw_check_extent(struct webgl_context *context, const struct draw_call *call);
static int draw_largest_index(struct webgl_context *context, const struct draw_call *call, uint32_t *largest);
static const struct webgl_range *draw_index_range(struct webgl_buffer *elements, const struct draw_call *call, int restarts);
static void draw_scan_indices(const unsigned char *bytes, uint32_t count, uint32_t width, int restarts, uint32_t restart, int *counted, uint32_t *largest);
static int draw_check_ranges(struct webgl_context *context, const struct draw_call *call, const struct webgl_inputs *inputs, uint32_t largest);
static void draw_issue(const struct draw_call *call);
static uint64_t draw_spread_bytes(const struct webgl_context *context, const struct draw_call *call, const struct webgl_inputs *inputs, uint32_t largest);
static int draw_spreads(const struct webgl_vertex_attribute *attribute);
static uint64_t draw_work(const struct webgl_context *context, const struct draw_call *call);
static void draw_clip(const GLint box[4], int64_t *left, int64_t *bottom, int64_t *right, int64_t *top);
static uint32_t draw_index_width(GLenum type);
static uint32_t draw_reference(GLint reference);

/*
 * Draws count vertices from first of the arrays.
 */
void
webgl_draw_arrays(
	struct webgl_context *context,
	GLenum mode,
	GLint first,
	GLsizei count)
{
	struct draw_call call;

	/* A plain draw of arrays. */
	memset(&call, 0, sizeof(call));
	call.function = "drawArrays";
	call.mode = mode;
	call.first = first;
	call.count = count;
	call.instances = 1;
	draw_submit(context, &call);
}

/*
 * Draws count vertices named by the indices of the element buffer, from an
 * offset in bytes.
 */
void
webgl_draw_elements(
	struct webgl_context *context,
	GLenum mode,
	GLsizei count,
	GLenum type,
	int64_t offset)
{
	struct draw_call call;

	/* A plain draw of elements. */
	memset(&call, 0, sizeof(call));
	call.function = "drawElements";
	call.mode = mode;
	call.count = count;
	call.type = type;
	call.offset = offset;
	call.instances = 1;
	call.indexed = 1;
	draw_submit(context, &call);
}

/*
 * Draws instances of count vertices from first of the arrays.
 */
void
webgl_draw_arrays_instanced(
	struct webgl_context *context,
	GLenum mode,
	GLint first,
	GLsizei count,
	GLsizei instances)
{
	struct draw_call call;

	/* An instanced draw of arrays. */
	memset(&call, 0, sizeof(call));
	call.function = "drawArraysInstanced";
	call.mode = mode;
	call.first = first;
	call.count = count;
	call.instances = instances;
	call.instanced = 1;
	draw_submit(context, &call);
}

/*
 * Draws instances of count vertices named by indices, from an offset in
 * bytes.
 */
void
webgl_draw_elements_instanced(
	struct webgl_context *context,
	GLenum mode,
	GLsizei count,
	GLenum type,
	int64_t offset,
	GLsizei instances)
{
	struct draw_call call;

	/* An instanced draw of elements. */
	memset(&call, 0, sizeof(call));
	call.function = "drawElementsInstanced";
	call.mode = mode;
	call.count = count;
	call.type = type;
	call.offset = offset;
	call.instances = instances;
	call.indexed = 1;
	call.instanced = 1;
	draw_submit(context, &call);
}

/* Checks a draw in the order that decides which error it records, and gives OpenGL ES one that passed. */
static void
draw_submit(
	struct webgl_context *context,
	const struct draw_call *call)
{
	const struct webgl_inputs *inputs;
	uint32_t largest;
	uint64_t spread;
	uint64_t cost;
	uint64_t work;
	int passed;
	int lost;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The mode, the numbers and, of elements, the type, the offset and the buffer. */
	passed = draw_check_call(context, call);
	if (!passed)
		return;

	/* The state the checks below read is OpenGL ES's after the begin. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A framebuffer of the page's that is complete. */
	passed = webgl_framebuffer_usable(context, call->function);
	if (!passed)
		return;

	/* Blending only into what it may blend into. */
	passed = draw_check_blend(context, call);
	if (!passed)
		return;

	/* A program that can draw. */
	inputs = webgl_program_inputs(context);
	if (inputs == NULL) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "no program that can draw is in use");
		return;
	}

	/* The arrays that are on, the stencil and the kinds of the attributes. */
	passed = draw_check_arrays(context, call);
	if (!passed)
		return;
	passed = draw_check_stencil(context, call);
	if (!passed)
		return;
	passed = draw_check_inputs(context, call, inputs);
	if (!passed)
		return;
	passed = draw_check_outputs(context, call);
	if (!passed)
		return;

	/* Nothing to draw. */
	if (call->count == 0 || call->instances == 0)
		return;

	/* The size of the draw, and the vertices it reaches. */
	passed = draw_check_extent(context, call);
	if (!passed)
		return;
	passed = draw_largest_index(context, call, &largest);
	if (!passed)
		return;

	/* The arrays the program reads hold every one of those vertices and instances. */
	passed = draw_check_ranges(context, call, inputs, largest);
	if (!passed)
		return;

	/* What OpenGL ES would copy of those arrays is bounded before it is given any of the draw. */
	spread = draw_spread_bytes(context, call, inputs, largest);
	if (spread > DRAW_MOST_SPREAD) {
		webgl_error(context, call->function, GL_OUT_OF_MEMORY, "the draw needs too much memory for its attributes");
		return;
	}

	/* The textures the program samples, as WebGL lets a draw read them. */
	passed = webgl_samplers_begin(context, call->function);
	if (!passed)
		return;

	/* The draw. */
	draw_issue(call);
	webgl_samplers_end(context);

	/* The drawing buffer was written, unless the page's own framebuffer was or nothing is rasterized. */
	if (context->bindings.framebuffer == NULL && !context->state.rasterizer_discard)
		webgl_context_drawn(context);

	/* What the draw leaves in the recording and gives the device to do, which may submit it. */
	cost = DRAW_COST + (uint64_t)call->count * DRAW_INDEX_COST + spread;
	work = draw_work(context, call);
	webgl_context_spend(context, cost, work);
}

/*
 * Whether a draw that blends may, which into 32-bit floats needs
 * EXT_float_blend (half floats take it always); else records the error.
 */
static int
draw_check_blend(
	struct webgl_context *context,
	const struct draw_call *call)
{
	int floats;

	/* A draw without blending, or with the extension, may. */
	if (!context->state.blend || context->float_blend)
		return 1;

	/* What is drawn into decides. */
	floats = webgl_framebuffer_floats_drawn(context);
	if (floats) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "blending into floats needs EXT_float_blend");
		return 0;
	}

	/* Succeeded: it may. */
	return 1;
}

/*
 * Whether the program writes every colour a draw writes into, which
 * WEBGL_draw_buffers asks unless every channel is masked off; else records
 * the error.
 */
static int
draw_check_outputs(
	struct webgl_context *context,
	const struct draw_call *call)
{
	const struct webgl_link *link;
	const GLboolean *mask;
	unsigned targets;

	/* Without the extension draw buffer 0 is alone, and a shader that writes nothing leaves it undefined. */
	if (context->colours == 1U)
		return 1;

	/* With every channel off nothing is written. */
	mask = context->state.color_mask;
	if (!mask[0] &&
	    !mask[1] &&
	    !mask[2] &&
	    !mask[3])
		return 1;

	/* What is drawn into against what the fragment shader writes. */
	link = webgl_program_current_link(context);
	targets = webgl_framebuffer_targets(context);
	if ((targets & ~link->outputs) != 0U) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "a draw buffer has no output of the fragment shader");
		return 0;
	}

	/* Succeeded: each is written. */
	return 1;
}

/* Whether the mode, the numbers and the indices of a call are ones there are; else records the error. */
static int
draw_check_call(
	struct webgl_context *context,
	const struct draw_call *call)
{
	int passed;

	/* The seven modes of WebGL. */
	switch (call->mode) {
	case GL_POINTS:
	case GL_LINES:
	case GL_LINE_LOOP:
	case GL_LINE_STRIP:
	case GL_TRIANGLES:
	case GL_TRIANGLE_STRIP:
	case GL_TRIANGLE_FAN:
		break;
	default:
		webgl_error(context, call->function, GL_INVALID_ENUM, "mode is not a primitive");
		return 0;
	}

	/* Nothing is negative. */
	if (call->first < 0 || call->count < 0 || call->instances < 0 || call->offset < 0) {
		webgl_error(context, call->function, GL_INVALID_VALUE, "a number is negative");
		return 0;
	}

	/* A draw of arrays has no indices to check. */
	if (!call->indexed)
		return 1;
	passed = draw_check_indices(context, call);

	/* Succeeded: whether they passed. */
	return passed;
}

/* Whether the type, the offset and the buffer of a call's indices can be drawn from; else records the error. */
static int
draw_check_indices(
	struct webgl_context *context,
	const struct draw_call *call)
{
	uint32_t width;

	/* Bytes and shorts always; 32-bit ones with WebGL 2 or the extension. */
	width = draw_index_width(call->type);
	if (width == 4U && context->version != 2U && !context->element_index_uint)
		width = 0U;
	if (width == 0U) {
		webgl_error(context, call->function, GL_INVALID_ENUM, "type is not a type of indices");
		return 0;
	}

	/* The offset lies on an index. */
	if ((uint64_t)call->offset % width != 0U) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "the offset is not a multiple of the index size");
		return 0;
	}

	/* The indices come from a buffer. */
	if (context->arrays->element_buffer == NULL) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "no element array buffer is bound");
		return 0;
	}

	/* Succeeded: the indices can be read. */
	return 1;
}

/* Whether every attribute that is on has a buffer, used by the program or not; else records the error. */
static int
draw_check_arrays(
	struct webgl_context *context,
	const struct draw_call *call)
{
	const struct webgl_vertex_attribute *attribute;
	GLint index;

	/* Each attribute the page has. */
	for (index = 0; index < context->limits.vertex_attributes; index++) {
		attribute = &context->arrays->attributes[index];
		if (attribute->enabled && attribute->buffer == NULL) {
			webgl_error(context, call->function, GL_INVALID_OPERATION, "an enabled attribute has no buffer");
			return 0;
		}
	}

	/* Succeeded: they all have one. */
	return 1;
}

/* Whether a stencil test that runs treats the front and the back alike; else records the error. */
static int
draw_check_stencil(
	struct webgl_context *context,
	const struct draw_call *call)
{
	const struct webgl_state *state;
	uint32_t front;
	uint32_t back;
	int tested;
	int stencil;
	int alike;

	/* Without a stencil test nothing matters. */
	tested = webgl_state_stencil_tested(context);
	if (!tested)
		return 1;

	/* Nor without a stencil for the test to read. */
	stencil = webgl_framebuffer_has_stencil(context);
	if (!stencil)
		return 1;

	/* The write mask, the value mask and the reference of a face, in the bits the buffer has. */
	state = &context->state;
	alike = 1;
	if ((state->stencil_mask[0] & 0xffU) != (state->stencil_mask[1] & 0xffU))
		alike = 0;
	if ((state->stencil_value_mask[0] & 0xffU) != (state->stencil_value_mask[1] & 0xffU))
		alike = 0;
	front = draw_reference(state->stencil_reference[0]);
	back = draw_reference(state->stencil_reference[1]);
	if (front != back)
		alike = 0;
	if (!alike) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "the stencil test differs between the front and the back");
		return 0;
	}

	/* Succeeded: both faces are alike. */
	return 1;
}

/*
 * Whether the values the program reads are of the kinds it declares (WebGL 2),
 * and whether an instanced draw of WebGL 1 reads something per vertex; else
 * records the error.
 */
static int
draw_check_inputs(
	struct webgl_context *context,
	const struct draw_call *call,
	const struct webgl_inputs *inputs)
{
	const struct webgl_vertex_attribute *attribute;
	GLenum given;
	unsigned enabled;
	unsigned per_vertex;
	unsigned index;

	/* Each attribute the program reads. */
	enabled = 0U;
	per_vertex = 0U;
	for (index = 0U; index < WEBGL_UNITS; index++) {
		if (!inputs->used[index])
			continue;
		attribute = &context->arrays->attributes[index];
		given = context->current_base[index];
		if (attribute->enabled) {
			given = attribute->base;
			enabled++;
			if (attribute->divisor == 0U)
				per_vertex++;
		}

		/* WebGL 2 has integer attributes, which take integers alone. */
		if (context->version == 2U && inputs->base[index] != given) {
			webgl_error(context, call->function, GL_INVALID_OPERATION, "an attribute's values are not of the program's kind");
			return 0;
		}
	}

	/* WebGL 1's extension needs one array that advances a vertex, when the program reads arrays at all. */
	if (context->version != 2U && call->instanced && enabled != 0U && per_vertex == 0U) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "no attribute advances a vertex");
		return 0;
	}

	/* Succeeded: the values fit the program. */
	return 1;
}

/* Whether the vertices and instances of a draw can be numbered and are not too many; else records the error. */
static int
draw_check_extent(
	struct webgl_context *context,
	const struct draw_call *call)
{
	const struct webgl_buffer *elements;
	uint64_t offset;
	uint64_t bytes;
	uint64_t vertices;
	int64_t last;

	/* The last vertex of a draw of arrays is a number of GLint. */
	if (!call->indexed) {
		last = (int64_t)call->first + (int64_t)call->count - 1;
		if (last > (int64_t)INT32_MAX) {
			webgl_error(context, call->function, GL_INVALID_OPERATION, "the vertices are past what a draw can number");
			return 0;
		}
	}

	/* The indices of a draw of elements lie inside their buffer; the room left is taken away, so that no sum can wrap. */
	if (call->indexed) {
		elements = (const struct webgl_buffer *)context->arrays->element_buffer;
		offset = (uint64_t)call->offset;
		bytes = (uint64_t)call->count * draw_index_width(call->type);
		if (offset > elements->size || bytes > elements->size - offset) {
			webgl_error(context, call->function, GL_INVALID_OPERATION, "the indices are past the end of their buffer");
			return 0;
		}
	}

	/* One draw is bounded, whatever the arrays hold. */
	vertices = (uint64_t)call->count * (uint64_t)call->instances;
	if (call->count > DRAW_MOST_COUNT || call->instances > DRAW_MOST_COUNT || vertices > DRAW_MOST_VERTICES) {
		webgl_error(context, call->function, GL_OUT_OF_MEMORY, "the draw is too large");
		return 0;
	}

	/* Succeeded: the draw is of a size there is. */
	return 1;
}

/*
 * Gives the largest vertex a draw reaches.  0 when there is none (every index
 * restarts the primitive) or when it is past the largest index of the device,
 * which records the error.
 */
static int
draw_largest_index(
	struct webgl_context *context,
	const struct draw_call *call,
	uint32_t *largest)
{
	struct webgl_buffer *elements;
	const struct webgl_range *range;
	int restarts;
	int counted;

	/* A draw of arrays reaches from its first vertex on. */
	*largest = 0U;
	if (!call->indexed) {
		*largest = (uint32_t)call->first + (uint32_t)call->count - 1U;
		counted = 1;
	} else {
		/* The restart index of WebGL 2, always on, is the largest of the type and names no vertex. */
		elements = (struct webgl_buffer *)context->arrays->element_buffer;
		restarts = 0;
		if (context->version == 2U)
			restarts = 1;
		range = draw_index_range(elements, call, restarts);
		*largest = range->largest;
		counted = 1;
		if (range->none)
			counted = 0;
	}

	/* Nothing but restarts draws nothing. */
	if (!counted)
		return 0;

	/* The device takes indices up to its largest. */
	if (*largest > context->limits.largest_index) {
		webgl_error(context, call->function, GL_INVALID_OPERATION, "an index is past the largest the device takes");
		return 0;
	}

	/* Succeeded: the largest vertex. */
	return 1;
}

/*
 * Gives the largest index of a draw of elements' range: kept from a draw
 * before, or read from the copy now and kept in place of the oldest range.
 */
static const struct webgl_range *
draw_index_range(
	struct webgl_buffer *elements,
	const struct draw_call *call,
	int restarts)
{
	struct webgl_range *range;
	uint32_t width;
	uint32_t restart;
	uint32_t count;
	uint64_t offset;
	unsigned index;
	int counted;

	/* One drawn before, unchanged since. */
	offset = (uint64_t)call->offset;
	count = (uint32_t)call->count;
	for (index = 0U; index < elements->range_count; index++) {
		range = &elements->ranges[index];
		if (range->type == call->type &&
		    range->restarts == restarts &&
		    range->offset == offset &&
		    range->count == count)
			return range;
	}

	/* The place of the oldest, or a free one. */
	range = &elements->ranges[elements->range_next];
	elements->range_next = (elements->range_next + 1U) % WEBGL_RANGES;
	if (elements->range_count < WEBGL_RANGES)
		elements->range_count++;
	range->type = call->type;
	range->restarts = restarts;
	range->offset = offset;
	range->count = count;
	range->largest = 0U;

	/* Read from the copy. */
	width = draw_index_width(call->type);
	restart = UINT32_MAX;
	if (width < 4U)
		restart = (1U << (width * 8U)) - 1U;
	counted = 0;
	draw_scan_indices(elements->copy + offset, count, width, restarts, restart, &counted, &range->largest);
	range->none = 0;
	if (!counted)
		range->none = 1;

	/* Succeeded: the range. */
	return range;
}

/* Reads count indices of a width and keeps the largest of those that are not the restart index. */
static void
draw_scan_indices(
	const unsigned char *bytes,
	uint32_t count,
	uint32_t width,
	int restarts,
	uint32_t restart,
	int *counted,
	uint32_t *largest)
{
	uint32_t index;
	uint32_t value;
	uint16_t half;

	/* One loop for each width, so that each reads its own. */
	if (width == 1U) {
		for (index = 0U; index < count; index++) {
			value = bytes[index];
			if (restarts && value == restart)
				continue;
			*counted = 1;
			if (value > *largest)
				*largest = value;
		}
	} else if (width == 2U) {
		for (index = 0U; index < count; index++) {
			memcpy(&half, bytes + (size_t)index * 2U, sizeof(half));
			value = half;
			if (restarts && value == restart)
				continue;
			*counted = 1;
			if (value > *largest)
				*largest = value;
		}
	} else {
		for (index = 0U; index < count; index++) {
			memcpy(&value, bytes + (size_t)index * 4U, sizeof(value));
			if (restarts && value == restart)
				continue;
			*counted = 1;
			if (value > *largest)
				*largest = value;
		}
	}
}

/*
 * Whether every array the program reads holds all the elements the draw
 * reaches: up to the largest vertex, or with a divisor one element for every
 * divisor instances.  Else records the error.
 */
static int
draw_check_ranges(
	struct webgl_context *context,
	const struct draw_call *call,
	const struct webgl_inputs *inputs,
	uint32_t largest)
{
	const struct webgl_vertex_attribute *attribute;
	const struct webgl_buffer *buffer;
	uint64_t elements;
	uint64_t span;
	unsigned index;
	int inside;

	/* Each attribute the program reads from an array (draw_check_arrays saw that it has a buffer). */
	for (index = 0U; index < WEBGL_UNITS; index++) {
		attribute = &context->arrays->attributes[index];
		if (!inputs->used[index] || !attribute->enabled)
			continue;
		buffer = (const struct webgl_buffer *)attribute->buffer;
		elements = (uint64_t)largest + 1U;
		if (attribute->divisor != 0U)
			elements = (uint64_t)(call->instances - 1) / attribute->divisor + 1U;

		/* The room left is taken away a part at a time; elements is at most 2^32 and step 255, so their product cannot wrap. */
		inside = 1;
		if (attribute->offset > buffer->size) {
			inside = 0;
		} else if (attribute->bytes > buffer->size - attribute->offset) {
			inside = 0;
		} else {
			span = (elements - 1U) * attribute->step;
			if (span > buffer->size - attribute->offset - attribute->bytes)
				inside = 0;
		}

		/* An array too short for the draw. */
		if (!inside) {
			webgl_error(context, call->function, GL_INVALID_OPERATION, "a vertex attribute's buffer is too short for the draw");
			return 0;
		}
	}

	/* Succeeded: every array is long enough. */
	return 1;
}

/* Gives OpenGL ES the draw, its errors left for getError to pick up. */
static void
draw_issue(
	const struct draw_call *call)
{
	const void *indices;

	/* The offset of the indices goes as a pointer; the checks bounded it by the buffer's size. */
	indices = (const void *)(uintptr_t)call->offset;

	/* The one of the four calls. */
	if (call->indexed && call->instanced) {
		glDrawElementsInstanced(call->mode, call->count, call->type, indices, call->instances);
	} else if (call->indexed) {
		glDrawElements(call->mode, call->count, call->type, indices);
	} else if (call->instanced) {
		glDrawArraysInstanced(call->mode, call->first, call->count, call->instances);
	} else {
		glDrawArrays(call->mode, call->first, call->count);
	}
}

/*
 * The most bytes OpenGL ES spreads a draw's arrays into the stream, largest
 * being the largest vertex the draw reaches.  Whether a device fetches a
 * format is not asked, so an array that may be spread is counted as spread,
 * each element at the size of the largest.
 */
static uint64_t
draw_spread_bytes(
	const struct webgl_context *context,
	const struct draw_call *call,
	const struct webgl_inputs *inputs,
	uint32_t largest)
{
	const struct webgl_vertex_attribute *attribute;
	uint64_t bytes;
	uint64_t elements;
	unsigned index;
	int spreads;

	/*
	 * A spread array has an element in the stream for every vertex up to the
	 * largest, or for every instance.  There are WEBGL_UNITS attributes of
	 * 2^32 elements each at most, so the sum cannot wrap.
	 */
	bytes = 0U;
	for (index = 0U; index < WEBGL_UNITS; index++) {
		attribute = &context->arrays->attributes[index];
		if (!inputs->used[index] || !attribute->enabled)
			continue;
		spreads = draw_spreads(attribute);
		if (!spreads)
			continue;
		elements = (uint64_t)largest + 1U;
		if (attribute->divisor != 0U)
			elements = (uint64_t)call->instances;
		bytes += elements * DRAW_SPREAD_COST;
	}

	/* Succeeded: the bytes. */
	return bytes;
}

/*
 * Whether OpenGL ES may spread an attribute's array into the stream: with a
 * divisor above 1, or of a type that may be converted.  Every device fetches
 * floats as they are.
 */
static int
draw_spreads(
	const struct webgl_vertex_attribute *attribute)
{
	/* One element for several instances. */
	if (attribute->divisor > 1U)
		return 1;

	/* The type every device fetches. */
	if (attribute->type == GL_FLOAT)
		return 0;

	/* Succeeded: one that may be spread. */
	return 1;
}

/*
 * About how much work a draw gives the device, in pixels: the pixels it may
 * write, counted once whatever its triangles, and its vertices.
 */
static uint64_t
draw_work(
	const struct webgl_context *context,
	const struct draw_call *call)
{
	const struct webgl_state *state;
	int64_t left;
	int64_t bottom;
	int64_t right;
	int64_t top;
	GLsizei width;
	GLsizei height;
	uint64_t pixels;
	uint64_t vertices;

	/* The whole of what is drawn to, narrowed by the viewport and by the scissor box when it is on. */
	webgl_framebuffer_extent(context, &width, &height);
	state = &context->state;
	left = 0;
	bottom = 0;
	right = width;
	top = height;
	draw_clip(state->viewport, &left, &bottom, &right, &top);
	if (state->scissor_test)
		draw_clip(state->scissor, &left, &bottom, &right, &top);

	/* Nothing is written outside the rectangle left. */
	pixels = 0U;
	if (right > left && top > bottom)
		pixels = (uint64_t)(right - left) * (uint64_t)(top - bottom);

	/* The checks of the draw keep the vertices of all instances within DRAW_MOST_VERTICES. */
	vertices = (uint64_t)call->count * (uint64_t)call->instances;

	/* Succeeded: the estimate. */
	return pixels + vertices * DRAW_VERTEX_WORK;
}

/* Narrows a rectangle to a box of x, y, width and height, as the viewport and the scissor box are kept. */
static void
draw_clip(
	const GLint box[4],
	int64_t *left,
	int64_t *bottom,
	int64_t *right,
	int64_t *top)
{
	int64_t edge;

	/* Each side moves inwards only. */
	if (box[0] > *left)
		*left = box[0];
	if (box[1] > *bottom)
		*bottom = box[1];
	edge = (int64_t)box[0] + box[2];
	if (edge < *right)
		*right = edge;
	edge = (int64_t)box[1] + box[3];
	if (edge < *top)
		*top = edge;
}

/* The bytes of an index of a type, or 0 for a type that is not one. */
static uint32_t
draw_index_width(
	GLenum type)
{
	/* The three types. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
		return 1U;
	case GL_UNSIGNED_SHORT:
		return 2U;
	case GL_UNSIGNED_INT:
		return 4U;
	default:
		break;
	}

	/* Not one. */
	return 0U;
}

/* A stencil reference as the 8 bits of a buffer compare it. */
static uint32_t
draw_reference(
	GLint reference)
{
	/* Held to 0 to 255, as OpenGL ES holds it. */
	if (reference < 0)
		return 0U;
	if (reference > 255)
		return 255U;

	/* Succeeded: it is within. */
	return (uint32_t)reference;
}
