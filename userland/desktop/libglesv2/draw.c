/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing in zedBSD's OpenGL ES (WS068 p008, p024): vertex arrays,
 * pipelines, glDrawArrays and glDrawElements and their instanced forms,
 * glClear and glReadPixels, recorded into the draw surface's frame
 * (libEGL, vulkan.c).
 *
 * A draw reads its indices on the CPU (buffer objects keep their bytes
 * there): triangle strips and fans, line strips and loops become lists,
 * byte indices become 32-bit ones, the fixed restart index splits them
 * when GL_PRIMITIVE_RESTART_FIXED_INDEX is on, and the largest index
 * bounds the client arrays copied into the stream.  An attribute whose
 * format the device cannot fetch is converted to floats (or to 32-bit
 * integers for glVertexAttribIPointer's arrays).  An array with a divisor
 * is read per instance: divisor 1 is Vulkan's instance rate as it is, a
 * larger divisor is spread into the stream so that each instance has its
 * element.  Each draw gets a descriptor set with a copy of the default
 * uniform block, the samplers, and the ranges of the buffers bound to
 * the named uniform blocks' binding points.
 */

#include "gles.h"
#include "glsl/glsl.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The descriptor sets and descriptors of one pool. */
#define DRAW_POOL_SETS		256U

/* The words of a DrawArraysIndirectCommand and of a DrawElementsIndirectCommand. */
#define DRAW_ARRAYS_WORDS	4U
#define DRAW_ELEMENTS_WORDS	5U

/* The dynamic states of a pipeline that rasterizes nothing: those before the fragments, which come first in the list. */
#define DRAW_STATES_BEFORE_FRAGMENTS	4U

/*
 * The largest stride of a vertex buffer binding point and the largest
 * offset of an attribute in its elements (GL_MAX_VERTEX_ATTRIB_STRIDE and
 * GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET: OpenGL ES 3.1's minimums; a
 * stride past the device's maxVertexInputBindingStride is spread into
 * the stream).
 */
#define DRAW_STRIDE_MAX			2048
#define DRAW_RELATIVE_OFFSET_MAX	2047U

/*
 * The GLSL of a clear drawn because a mask keeps something: one triangle
 * that covers the target, from no vertex data.  Constant, shared by every
 * context.
 */
static const char draw_clear_vertex_source[] =
	"#version 300 es\n"
	"void main()\n"
	"{\n"
	"	gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);\n"
	"}\n";

/*
 * The fragment shader of a masked colour clear, a printf format: the
 * type of the value, the colour attachment's location, the type again.
 * The other attachments are not written (their write mask is 0).
 */
static const char draw_clear_color_format[] =
	"#version 300 es\n"
	"uniform highp %s clear_value;\n"
	"layout(location = %u) out highp %s cleared;\n"
	"void main() { cleared = clear_value; }\n";

/* The fragment shader of a masked stencil clear: it writes no colour, the stencil reference is the value. */
static const char draw_clear_stencil_source[] =
	"#version 300 es\n"
	"void main() { }\n";

static void draw_primitives(GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances);
static int draw_indices(struct zegl_context *context, GLsizei count, GLenum type, const void *indices, uint32_t **out, uint32_t *largest, int *restarted);
static int draw_indices_direct(struct gles_state *state, GLsizei count, GLenum type, const void *indices, uint32_t *largest);
static void draw_index_scan(const unsigned char *bytes, struct gles_index_range *range);
static uint32_t *draw_restart(GLenum mode, const uint32_t *indices, GLsizei count, uint32_t restart, int rotate, uint32_t *expanded);
static uint32_t draw_restart_index(const struct gles_state *state, GLenum type);
static int draw_geometry_mode(const struct gles_program *program, GLenum mode);
static int draw_patch_mode(const struct gles_program *program, GLenum mode);
static void draw_base_vertex(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instances, GLint basevertex);
static void draw_program(GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances, int flat);
static int draw_reads_client_memory(const struct gles_state *state, GLenum type);
static int draw_topology(GLenum mode, uint32_t *topology, int *strip);
static GLenum draw_vertices(struct gles_state *state, uint32_t vertices, uint32_t instances, struct gles_vertex_layout *layout, VkBuffer *buffers, VkDeviceSize *offsets);
static int draw_current(struct gles_state *state, const struct gles_attrib *attrib, GLenum attribute_type, VkBuffer *buffer, VkDeviceSize *offset, uint32_t *format);
static int draw_spread(struct gles_state *state, const struct gles_attrib *attrib, unsigned base, const unsigned char *source, size_t stride, uint32_t elements, uint32_t repeat, int fetchable, VkBuffer *buffer, VkDeviceSize *offset, uint32_t *format, uint32_t *element_size);
static int draw_signed(GLenum type);
static VkFormat draw_format(GLint size, GLenum type, GLboolean normalized, int integer, size_t *bytes);
static int draw_format_ok(struct gles_state *state, VkFormat format);
static unsigned draw_attribute_base(GLenum type);
static uint32_t draw_attribute_columns(GLenum type);
static float draw_component(const unsigned char *element, GLenum type, GLboolean normalized, GLint component);
static uint32_t draw_integer(const unsigned char *element, GLenum type, GLint component);
static unsigned draw_sampler_shape(GLenum type);
static unsigned draw_sampler_kind(GLenum type);
static void draw_builtin_uniforms(struct gles_state *state, struct gles_program *program, const struct gles_target *target);
static int draw_texture_matches(const struct gles_texture *texture, unsigned kind);
static int draw_acquire_textures(struct zegl_context *context, struct gles_state *state);
static int draw_indirect_command(struct zegl_context *context, const void *indirect, unsigned words, GLuint *command);
static int draw_attrib_format(struct zegl_context *context, GLint size, GLenum type, int integer);
static void draw_raster(struct gles_state *state, const struct gles_target *target, uint32_t topology, struct gles_raster *raster);
static uint32_t draw_channels(const struct gles_state *state, unsigned index);
static VkPipeline draw_pipeline(struct gles_state *state, const struct gles_target *target, const struct gles_raster *raster, const struct gles_vertex_layout *layout);
static void draw_vertex_attrib_integer(GLuint index, GLenum type, const uint32_t *values);
static void draw_dynamic(struct gles_state *state, struct zegl_context *context, const struct gles_target *target);
static VkRect2D draw_scissor_rect(struct gles_state *state, const struct gles_target *target);
static void draw_clear_buffer(GLenum buffer, GLint drawbuffer, const VkClearValue *value, VkImageAspectFlags aspects);
static uint32_t draw_channels_kept(const struct gles_target *target, unsigned index);
static int draw_clear_whole(const struct gles_state *state, const struct zegl_surface *surface, GLbitfield mask);
static struct gles_program *draw_clear_program(struct gles_state *state, unsigned kind, unsigned index);
static int draw_clear_masked(struct zegl_context *context, struct gles_state *state, const struct gles_target *target, unsigned kind, unsigned index, uint32_t channels, const VkClearValue *value);
static void draw_clear_clamp(VkClearValue *value);
static void draw_clear_attachment(struct gles_state *state, const struct gles_target *target, const VkClearAttachment *attachment);
static void draw_clear_color(struct zegl_context *context, struct gles_state *state, const struct gles_target *target, unsigned index, const VkClearValue *value);
static void draw_clear_depth(struct zegl_context *context, struct gles_state *state, const struct gles_target *target, VkImageAspectFlags aspects, const VkClearValue *value);
static uint32_t draw_blend_opaque(uint32_t factor);
static VkBlendFactor draw_blend_factor(GLenum factor);
static int draw_dual_source(const struct gles_raster *raster);
static int draw_blend_alike(const struct gles_state *state, const struct gles_raster *raster);
static VkBlendOp draw_blend_op(GLenum equation);
static VkStencilOp draw_stencil_op(GLenum op);

/* The context whose draws recorded the dynamic state last (NULL: none, or it was disturbed since). */
static _Atomic(const struct gles_state *) draw_dynamic_owner;

/* The two faces, in the order the stencil state keeps them. */
static const VkStencilFaceFlags draw_stencil_faces[2] = { VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_FACE_BACK_BIT };

/*
 * Forgets the pipelines made for a program's link (they wait for the
 * frame).
 */
void
gles_pipelines_forget(
	struct gles_state *state,
	uint64_t program)
{
	struct gles_pipeline **link;
	struct gles_pipeline *pipeline;
	struct gles_garbage objects;

	/* Each pipeline of the program leaves the list. */
	link = &state->pipelines;
	while (*link != NULL) {
		pipeline = *link;
		if (pipeline->key.program != program) {
			link = &pipeline->next;
			continue;
		}

		/* It waits for the frame. */
		*link = pipeline->next;
		memset(&objects, 0, sizeof(objects));
		objects.pipeline = pipeline->pipeline;
		gles_garbage_keep(state, &objects);
		free(pipeline);
	}
}

/*
 * Gives each attribute that reads a binding point the binding point's
 * array: its buffer, the binding point's offset with the attribute's,
 * its stride (exactly 0 when glBindVertexBuffer gave 0; 0 from
 * glVertexAttribPointer is tightly packed) and its divisor.
 */
void
gles_vertex_binding_apply(
	struct gles_state *state,
	GLuint binding)
{
	const struct gles_attrib *point;
	struct gles_attrib *attrib;
	unsigned index;

	/* Each attribute reading the binding point. */
	point = &state->attribs[binding];
	for (index = 0U; index < GLES_ATTRIBS; index++) {
		attrib = &state->attribs[index];
		if (attrib->binding != binding)
			continue;

		/* The binding point's array, at the attribute's offset in its elements. */
		attrib->buffer = point->binding_buffer;
		attrib->pointer = (const void *)(uintptr_t)(point->binding_offset + (GLintptr)attrib->relative_offset);
		attrib->stride = point->binding_stride;
		attrib->divisor = point->binding_divisor;
		attrib->zero_stride = 0;
		if (point->binding_exact && point->binding_stride == 0)
			attrib->zero_stride = 1;
	}
}

/*
 * Reads a rectangle of the read framebuffer's read buffer (the read
 * surface's image, or a framebuffer object's colour attachment) as RGBA8
 * rows from the bottom up, waiting for what the frame drew.  Pixels
 * outside it are black.  Returns 0, or -1 with the error recorded (an
 * integer attachment cannot be read so).
 */
int
gles_read_rgba(
	struct zegl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	unsigned char *rows)
{
	int status;

	/* The rows as RGBA unsigned bytes (a float buffer's clamped). */
	status = gles_read_pixels(context, x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, 1, rows);
	if (status != 0)
		return -1;

	/* Succeeded: the rows. */
	return 0;
}

/*
 * Reads a rectangle of the read framebuffer's read buffer as tight rows
 * of the application's pixels of a format and type (which the read
 * buffer's format must allow, gles_read_format_ok, unless clamped is
 * nonzero and they are RGBA bytes of a normalized or float buffer: a
 * copy into a texture's) from the bottom up, waiting for what the frame
 * drew.  Pixels outside it are zeros.  Returns 0, or -1 with the error
 * recorded.
 */
int
gles_read_pixels(
	struct zegl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type,
	int clamped,
	unsigned char *rows)
{
	struct gles_state *state;
	struct gles_read read;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy copy;
	VkBuffer buffer;
	VkDeviceSize offset;
	unsigned char *mapped;
	unsigned char *swapped;
	unsigned char red;
	const unsigned char *source;
	size_t texel;
	size_t pixel;
	size_t span;
	GLint left;
	GLint bottom;
	GLint right;
	GLint top;
	GLint row;
	GLint column;
	int allowed;
	int status;
	EGLint error;

	/* A context with its state. */
	state = gles_state(context);
	if (state == NULL)
		return -1;

	/* What the read buffer is, in a frame with no pass open. */
	status = gles_read_source(context, state, &read);
	if (status != 0)
		return -1;

	/* A format and type its texels can be read as (a copy reads any colour that is not integers as bytes). */
	allowed = gles_read_format_ok(read.format, format, type);
	if (clamped && read.format->kind == GLES_TEXEL_FLOAT)
		allowed = 1;
	if (!allowed) {
		gles_error(context, GL_INVALID_OPERATION);
		return -1;
	}

	/* Everything starts as zeros; only the part inside the image is copied. */
	texel = read.format->bytes;
	pixel = gles_pixel_size(format, type);
	memset(rows, 0, (size_t)width * (size_t)height * pixel);
	left = x;
	if (left < 0)
		left = 0;
	bottom = y;
	if (bottom < 0)
		bottom = 0;
	right = (GLint)read.extent.width;
	if ((int64_t)x + width < right)
		right = x + width;
	top = (GLint)read.extent.height;
	if ((int64_t)y + height < top)
		top = y + height;
	if (left >= right || bottom >= top)
		return 0;

	/* Room in the stream the CPU reads back for the copy. */
	span = (size_t)(right - left);
	mapped = gles_stream_read(state, span * (size_t)(top - bottom) * texel, 16U, &buffer, &offset);
	if (mapped == NULL) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return -1;
	}

	/* A memory object's image is taken before it is read. */
	if (read.texture != NULL) {
		status = gles_memory_acquire(context, read.texture);
		if (status != 0)
			return -1;
	}

	/* The image copied out between two layout changes. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = read.layout;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = read.image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.baseMipLevel = read.level;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.baseArrayLayer = read.layer;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(read.surface->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The rectangle (a window's rows go down from its top, a framebuffer object's are GL's). */
	memset(&copy, 0, sizeof(copy));
	copy.bufferOffset = offset;
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.mipLevel = read.level;
	copy.imageSubresource.baseArrayLayer = read.layer;
	copy.imageSubresource.layerCount = 1U;
	copy.imageOffset.x = left;
	copy.imageOffset.y = bottom;
	copy.imageOffset.z = (int32_t)read.slice;
	if (read.flip)
		copy.imageOffset.y = (int32_t)read.extent.height - top;
	copy.imageExtent.width = (uint32_t)(right - left);
	copy.imageExtent.height = (uint32_t)(top - bottom);
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(read.surface->command, read.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1U, &copy);

	/* Back to where the image rests. */
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.newLayout = read.layout;
	vkCmdPipelineBarrier(read.surface->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			     0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	read.surface->recorded = 1;

	/* The memory objects' images the draw surface's recording took go back outside with it. */
	if (read.surface == context->draw)
		gles_memory_release(state);

	/* Done before the bytes are read. */
	error = zegl_frame_flush(read.surface);
	if (error != EGL_SUCCESS) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return -1;
	}

	/* A window's BGRA bytes become RGBA, in place. */
	if (read.swizzle) {
		for (swapped = mapped; swapped < mapped + span * (size_t)(top - bottom) * texel; swapped += 4) {
			red = swapped[2];
			swapped[2] = swapped[0];
			swapped[0] = red;
		}
	}

	/* Each row into GL's order (bottom up), its texels in the application's form. */
	for (row = bottom; row < top; row++) {
		source = mapped + (size_t)(row - bottom) * span * texel;
		if (read.flip)
			source = mapped + (size_t)(top - 1 - row) * span * texel;
		column = left;
		gles_texels_read(read.format,
				 source,
				 span,
				 format,
				 type,
				 rows + ((size_t)(row - y) * (size_t)width + (size_t)(column - x)) * pixel);
	}

	/*
	 * Everything recorded before is done: the frame's resources are free
	 * again.  A read surface of its own leaves what the draw surface
	 * recorded unsubmitted, whose resources then stay.
	 */
	if (read.surface == context->draw || !context->draw->recorded)
		gles_frame_finished(state, 1);

	/* Succeeded: the rows. */
	return 0;
}
/*
 * Draws primitives from the enabled arrays, vertices first to first +
 * count - 1.
 */
GL_APICALL void GL_APIENTRY
glDrawArrays(
	GLenum mode,
	GLint first,
	GLsizei count)
{
	/* No indices, one instance. */
	draw_primitives(mode, first, count, GL_NONE, NULL, 1);
}

/*
 * Draws primitives from the enabled arrays with count indices.
 */
GL_APICALL void GL_APIENTRY
glDrawElements(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices)
{
	/* The indices of the type, one instance. */
	if (type == GL_NONE)
		type = GL_INVALID_ENUM;
	draw_primitives(mode, 0, count, type, indices, 1);
}

/*
 * Draws primitives from the enabled arrays with count indices that lie
 * between start and end (the range is only a hint).
 */
GL_APICALL void GL_APIENTRY
glDrawRangeElements(
	GLenum mode,
	GLuint start,
	GLuint end,
	GLsizei count,
	GLenum type,
	const void *indices)
{
	struct zegl_context *context;

	/* A range that does not end before it starts. */
	if (end < start) {
		context = gles_context();
		if (context != NULL)
			gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The indices of the type, one instance. */
	if (type == GL_NONE)
		type = GL_INVALID_ENUM;
	draw_primitives(mode, 0, count, type, indices, 1);
}

/*
 * Draws instances of primitives from the enabled arrays, vertices first
 * to first + count - 1.
 */
GL_APICALL void GL_APIENTRY
glDrawArraysInstanced(
	GLenum mode,
	GLint first,
	GLsizei count,
	GLsizei instancecount)
{
	/* No indices. */
	draw_primitives(mode, first, count, GL_NONE, NULL, instancecount);
}

/*
 * Draws instances of primitives from the enabled arrays with count
 * indices.
 */
GL_APICALL void GL_APIENTRY
glDrawElementsInstanced(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLsizei instancecount)
{
	/* The indices of the type. */
	if (type == GL_NONE)
		type = GL_INVALID_ENUM;
	draw_primitives(mode, 0, count, type, indices, instancecount);
}

/*
 * Draws primitives from the enabled arrays with count indices, each
 * added to a base vertex (desktop GL 3.2, libGL).
 */
GL_APICALL void GL_APIENTRY
glDrawElementsBaseVertex(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLint basevertex)
{
	/* One instance. */
	draw_base_vertex(mode, count, type, indices, 1, basevertex);
}

/*
 * Draws primitives from the enabled arrays with count indices that lie
 * between start and end (a hint), each added to a base vertex.
 */
GL_APICALL void GL_APIENTRY
glDrawRangeElementsBaseVertex(
	GLenum mode,
	GLuint start,
	GLuint end,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLint basevertex)
{
	struct zegl_context *context;

	/* A range that does not end before it starts. */
	if (end < start) {
		context = gles_context();
		if (context != NULL)
			gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* One instance. */
	draw_base_vertex(mode, count, type, indices, 1, basevertex);
}

/*
 * Draws instances of primitives from the enabled arrays with count
 * indices, each added to a base vertex.
 */
GL_APICALL void GL_APIENTRY
glDrawElementsInstancedBaseVertex(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLsizei instancecount,
	GLint basevertex)
{
	/* The instances. */
	draw_base_vertex(mode, count, type, indices, instancecount, basevertex);
}

/*
 * Draws arrays with the counts of a command in the buffer bound to
 * GL_DRAW_INDIRECT_BUFFER (OpenGL ES 3.1, desktop GL 4.0): its count,
 * instances and first vertex.  The command's last word (OpenGL ES's
 * reservedMustBeZero, desktop GL 4.0's base instance, which that version
 * keeps 0) is not read.
 */
GL_APICALL void GL_APIENTRY
glDrawArraysIndirect(
	GLenum mode,
	const void *indirect)
{
	struct zegl_context *context;
	GLuint command[DRAW_ARRAYS_WORDS];
	int status;

	/* The command. */
	context = gles_context();
	status = draw_indirect_command(context, indirect, DRAW_ARRAYS_WORDS, command);
	if (status != 0)
		return;

	/* Counts past GL's signed ones would read past every buffer: nothing is drawn. */
	if (command[0] > (GLuint)INT32_MAX ||
	    command[1] > (GLuint)INT32_MAX ||
	    command[2] > (GLuint)INT32_MAX)
		return;

	/* The draw it describes. */
	glDrawArraysInstanced(mode, (GLint)command[2], (GLsizei)command[0], (GLsizei)command[1]);
}

/*
 * Draws elements of the element buffer with the counts of a command in
 * the buffer bound to GL_DRAW_INDIRECT_BUFFER (OpenGL ES 3.1, desktop GL
 * 4.0): its count, instances, first index and base vertex.  The last word
 * is not read, as for glDrawArraysIndirect.
 */
GL_APICALL void GL_APIENTRY
glDrawElementsIndirect(
	GLenum mode,
	GLenum type,
	const void *indirect)
{
	struct zegl_context *context;
	struct gles_state *state;
	GLuint command[DRAW_ELEMENTS_WORDS];
	uintptr_t offset;
	int status;

	/* The command, and an element buffer (the indices are its). */
	context = gles_context();
	status = draw_indirect_command(context, indirect, DRAW_ELEMENTS_WORDS, command);
	if (status != 0)
		return;
	state = gles_state(context);
	if (state->element_buffer == NULL) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* Counts past GL's signed ones would read past every buffer: nothing is drawn. */
	if (command[0] > (GLuint)INT32_MAX || command[1] > (GLuint)INT32_MAX)
		return;

	/* The first index's offset in the element buffer, by the index type. */
	offset = (uintptr_t)command[2];
	if (type == GL_UNSIGNED_SHORT)
		offset *= 2U;
	if (type == GL_UNSIGNED_INT)
		offset *= 4U;

	/* The draw it describes (draw_base_vertex checks the type). */
	draw_base_vertex(mode, (GLsizei)command[0], type, (const void *)offset, (GLsizei)command[1], (GLint)command[3]);
}

/*
 * Binds a buffer object's elements, from an offset and a stride apart, to
 * a vertex buffer binding point (buffer 0: none) of the bound vertex
 * array, for glBindVertexBuffer (OpenGL ES 3.1, desktop GL 4.3).  The
 * caller has checked the binding point and the vertex array.  OpenGL ES
 * takes only a name glGenBuffers made; desktop GL makes the object of a
 * new name, as glBindBuffer does.
 */
void
gles_bind_vertex_buffer(
	struct zegl_context *context,
	struct gles_state *state,
	GLuint bindingindex,
	GLuint buffer,
	GLintptr offset,
	GLsizei stride)
{
	struct gles_attrib *binding;
	struct gles_buffer *object;

	/* An offset and a stride in range. */
	if (offset < 0 || stride < 0 || stride > DRAW_STRIDE_MAX) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The buffer object of the name (OpenGL ES: one the application made). */
	object = NULL;
	if (buffer != 0U && gles_fixed == NULL) {
		object = gles_names_get(&state->buffers, buffer);
		if (object == NULL) {
			gles_error(context, GL_INVALID_OPERATION);
			return;
		}
	} else if (buffer != 0U) {
		object = gles_buffer_named(context, state, buffer);
		if (object == NULL)
			return;
	}

	/* The binding point's arrays, the stride as it is (0: every element the same). */
	binding = &state->attribs[bindingindex];
	binding->binding_buffer = object;
	binding->binding_offset = offset;
	binding->binding_stride = stride;
	binding->binding_exact = 1;

	/* Succeeded: the attributes reading it take its arrays. */
	gles_vertex_binding_apply(state, bindingindex);
}

/*
 * Sets the format of an attribute's elements (read as floats, or as
 * integers the shader reads as they are) and their offset in its binding
 * point's elements, for glVertexAttribFormat and glVertexAttribIFormat
 * (OpenGL ES 3.1, desktop GL 4.3).  The caller has checked the attribute
 * and the vertex array.
 */
void
gles_vertex_attrib_format(
	struct zegl_context *context,
	struct gles_state *state,
	GLuint attribindex,
	GLint size,
	GLenum type,
	GLboolean normalized,
	int integer,
	GLuint relativeoffset)
{
	struct gles_attrib *attrib;
	int status;

	/* A format and an offset. */
	status = draw_attrib_format(context, size, type, integer);
	if (status != 0)
		return;
	if (relativeoffset > DRAW_RELATIVE_OFFSET_MAX) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The format (integers are never normalized). */
	attrib = &state->attribs[attribindex];
	attrib->size = size;
	attrib->type = type;
	attrib->normalized = normalized;
	attrib->integer = integer;
	if (integer)
		attrib->normalized = GL_FALSE;
	attrib->relative_offset = relativeoffset;

	/* Succeeded: its arrays at the new offset. */
	gles_vertex_binding_apply(state, attrib->binding);
}

/*
 * Writes an alpha of 1 in a box (GL's: x, y, width and height) of every
 * colour buffer drawn into that has alpha, whatever the scissor box and
 * the colour mask, for a blit out of a buffer that has none.
 */
void
gles_draw_opaque(
	struct zegl_context *context,
	struct gles_state *state,
	const GLint *box)
{
	struct gles_target target;
	VkClearValue value;
	GLint kept[4];
	uint32_t channels;
	unsigned index;
	int scissor_test;
	int status;

	/* The target's pass. */
	status = gles_target_open(context, state, NULL, &target);
	if (status != 0)
		return;

	/* The box in the scissor box's place, only meanwhile. */
	scissor_test = state->scissor_test;
	memcpy(kept, state->scissor, sizeof(kept));
	state->scissor_test = 1;
	memcpy(state->scissor, box, sizeof(kept));

	/* The alpha alone of each buffer that has one (a target it cannot be drawn into keeps what the blit left). */
	memset(&value, 0, sizeof(value));
	value.color.float32[3] = 1.0f;
	for (index = 0U; index < target.color_count; index++) {
		channels = draw_channels_kept(&target, index);
		if ((target.draw_mask & (1U << index)) != 0U && (channels & 8U) != 0U)
			(void)draw_clear_masked(context, state, &target, GLES_CLEAR_FLOAT, index, 8U, &value);
	}

	/* The application's scissor box again. */
	state->scissor_test = scissor_test;
	memcpy(state->scissor, kept, sizeof(kept));
}

/*
 * Makes an attribute read the elements of a binding point, for
 * glVertexAttribBinding (OpenGL ES 3.1, desktop GL 4.3).  The caller has
 * checked the attribute and the vertex array.
 */
void
gles_vertex_attrib_binding(
	struct zegl_context *context,
	struct gles_state *state,
	GLuint attribindex,
	GLuint bindingindex)
{
	/* A binding point there is. */
	if (bindingindex >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Succeeded: the attribute takes the binding point's arrays. */
	state->attribs[attribindex].binding = bindingindex;
	gles_vertex_binding_apply(state, bindingindex);
}

/*
 * Makes a binding point's elements advance once every divisor instances
 * (0: once per vertex), for glVertexBindingDivisor (OpenGL ES 3.1,
 * desktop GL 4.3).  The caller has checked the binding point and the
 * vertex array.
 */
void
gles_vertex_binding_divisor(
	struct gles_state *state,
	GLuint bindingindex,
	GLuint divisor)
{
	/* Succeeded: the attributes reading it take the divisor. */
	state->attribs[bindingindex].binding_divisor = divisor;
	gles_vertex_binding_apply(state, bindingindex);
}

/*
 * Returns the stride between the elements of a binding point's array
 * (GL_VERTEX_BINDING_STRIDE): the one given, or for a stride of 0 from
 * glVertexAttribPointer the bytes of its attribute's packed elements.
 */
GLsizei
gles_vertex_binding_stride(
	const struct gles_state *state,
	GLuint bindingindex)
{
	const struct gles_attrib *point;
	VkFormat format;
	size_t bytes;

	/* A stride given as it is. */
	point = &state->attribs[bindingindex];
	if (point->binding_exact || point->binding_stride != 0)
		return point->binding_stride;

	/* Packed: the bytes of an element of the attribute of the same index (the format is not needed). */
	bytes = 0U;
	format = draw_format(point->size, point->type, point->normalized, point->integer, &bytes);
	if (format == VK_FORMAT_UNDEFINED)
		return 0;

	/* Succeeded: the packed stride. */
	return (GLsizei)bytes;
}

/*
 * Clears the buffers of the frame in the mask (inside the scissor box
 * when the scissor test is on): every colour attachment a draw buffer
 * writes, and the depth and stencil buffer, each through its write mask.
 */
GL_APICALL void GL_APIENTRY
glClear(
	GLbitfield mask)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct zegl_surface *surface;
	struct gles_target target;
	VkClearValue values[2];
	VkClearValue given;
	VkClearValue color;
	const VkClearValue *clear;
	VkImageAspectFlags aspects;
	unsigned index;
	unsigned channel;
	EGLint error;
	int whole;
	int status;

	/* A context with its state, and a mask of the three buffers. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if ((mask & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) != 0U) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Discarded rasterization clears nothing, nor does a conditional rendering whose query saw nothing. */
	if (state->rasterizer_discard || state->conditional_skip)
		return;

	/* A draw surface, whose frame records the clear. */
	surface = context->draw;
	if (surface == NULL) {
		gles_error(context, GL_INVALID_FRAMEBUFFER_OPERATION);
		return;
	}

	/* The frame, opened when this is its first command. */
	error = zegl_frame_begin(surface);
	if (error != EGL_SUCCESS) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return;
	}

	/* The values: the colour as it was given, and clamped to [0, 1] for the surface's own image and for integers. */
	memset(&given, 0, sizeof(given));
	memcpy(given.color.float32, context->gles.clear_color, 4U * sizeof(float));
	memset(values, 0, sizeof(values));
	values[0] = given;
	draw_clear_clamp(&values[0]);
	values[1].depthStencil.depth = state->clear_depth;
	values[1].depthStencil.stencil = (uint32_t)state->clear_stencil & 0xffU;

	/* A clear of everything the surface keeps at the frame's start is the first pass's own. */
	clear = NULL;
	whole = draw_clear_whole(state, surface, mask);
	if (whole)
		clear = values;

	/* The target's pass, which a whole clear has just cleared. */
	status = gles_target_open(context, state, clear, &target);
	if (status != 0)
		return;
	if (clear != NULL)
		return;

	/* Each colour attachment in the mask (integers get the colour's values as integers). */
	for (index = 0U; (mask & GL_COLOR_BUFFER_BIT) != 0U && index < target.color_count; index++) {
		color = given;
		if ((target.integer_mask & (1U << index)) != 0U) {
			for (channel = 0U; channel < 4U; channel++)
				color.color.int32[channel] = (int32_t)values[0].color.float32[channel];
		}

		/* Cleared through its draw buffer's colour mask. */
		draw_clear_color(context, state, &target, index, &color);
	}

	/* The depth and stencil aspects in the mask, through the depth and stencil masks. */
	aspects = 0U;
	if ((mask & GL_DEPTH_BUFFER_BIT) != 0U)
		aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;

	/* The stencil's beside it. */
	if ((mask & GL_STENCIL_BUFFER_BIT) != 0U)
		aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;

	/* Cleared through the masks. */
	draw_clear_depth(context, state, &target, aspects, &values[1]);
}

/*
 * Clears the colour attachment a draw buffer writes to float values, or
 * (GL_DEPTH) the depth buffer.
 */
GL_APICALL void GL_APIENTRY
glClearBufferfv(
	GLenum buffer,
	GLint drawbuffer,
	const GLfloat *value)
{
	VkClearValue clear;

	/* A colour's four floats, or the depth. */
	memset(&clear, 0, sizeof(clear));
	if (buffer == GL_COLOR) {
		memcpy(clear.color.float32, value, 4U * sizeof(float));
		draw_clear_buffer(buffer, drawbuffer, &clear, VK_IMAGE_ASPECT_COLOR_BIT);
		return;
	}

	/* The depth (GL_STENCIL and the others are not float buffers). */
	clear.depthStencil.depth = value[0];
	if (buffer != GL_DEPTH)
		buffer = GL_INVALID_ENUM;
	draw_clear_buffer(buffer, drawbuffer, &clear, VK_IMAGE_ASPECT_DEPTH_BIT);
}

/*
 * Clears the colour attachment a draw buffer writes to signed integers,
 * or (GL_STENCIL) the stencil buffer.
 */
GL_APICALL void GL_APIENTRY
glClearBufferiv(
	GLenum buffer,
	GLint drawbuffer,
	const GLint *value)
{
	VkClearValue clear;

	/* A colour's four integers, or the stencil. */
	memset(&clear, 0, sizeof(clear));
	if (buffer == GL_COLOR) {
		memcpy(clear.color.int32, value, 4U * sizeof(int32_t));
		draw_clear_buffer(buffer, drawbuffer, &clear, VK_IMAGE_ASPECT_COLOR_BIT);
		return;
	}

	/* The stencil (GL_DEPTH and the others are not integer buffers). */
	clear.depthStencil.stencil = (uint32_t)value[0] & 0xffU;
	if (buffer != GL_STENCIL)
		buffer = GL_INVALID_ENUM;
	draw_clear_buffer(buffer, drawbuffer, &clear, VK_IMAGE_ASPECT_STENCIL_BIT);
}

/*
 * Clears the colour attachment a draw buffer writes to unsigned integers.
 */
GL_APICALL void GL_APIENTRY
glClearBufferuiv(
	GLenum buffer,
	GLint drawbuffer,
	const GLuint *value)
{
	VkClearValue clear;

	/* A colour's four unsigned integers (the others are not unsigned buffers). */
	memset(&clear, 0, sizeof(clear));
	memcpy(clear.color.uint32, value, 4U * sizeof(uint32_t));
	if (buffer != GL_COLOR)
		buffer = GL_INVALID_ENUM;
	draw_clear_buffer(buffer, drawbuffer, &clear, VK_IMAGE_ASPECT_COLOR_BIT);
}

/*
 * Clears the depth and the stencil buffer together (GL_DEPTH_STENCIL).
 */
GL_APICALL void GL_APIENTRY
glClearBufferfi(
	GLenum buffer,
	GLint drawbuffer,
	GLfloat depth,
	GLint stencil)
{
	VkClearValue clear;

	/* The depth and the stencil. */
	memset(&clear, 0, sizeof(clear));
	clear.depthStencil.depth = depth;
	clear.depthStencil.stencil = (uint32_t)stencil & 0xffU;
	if (buffer != GL_DEPTH_STENCIL)
		buffer = GL_INVALID_ENUM;
	draw_clear_buffer(buffer, drawbuffer, &clear, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
}

/*
 * Reads a rectangle of the read framebuffer's read buffer as pixels of a
 * format and type: RGBA unsigned bytes from a normalized buffer, or the
 * buffer format's own pair (GL_IMPLEMENTATION_COLOR_READ_FORMAT, _TYPE).
 */
GL_APICALL void GL_APIENTRY
glReadPixels(
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type,
	void *pixels)
{
	struct zegl_context *context;
	struct gles_state *state;
	unsigned char *rows;
	unsigned char *base;
	size_t stride;
	size_t pixel;
	GLsizei row;
	GLenum error;
	int status;

	/* A context with its state, and a format and type there are. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	pixel = gles_pixel_size(format, type);
	if (pixel == 0U) {
		gles_error(context, GL_INVALID_ENUM);
		return;
	}

	/* A size that is not negative. */
	if (width < 0 || height < 0) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Nothing to read. */
	if (width == 0 || height == 0)
		return;

	/* The pixels, tightly packed, when a size_t holds their bytes. */
	rows = NULL;
	if ((size_t)width <= SIZE_MAX / pixel / (size_t)height)
		rows = malloc((size_t)width * (size_t)height * pixel);
	if (rows == NULL) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return;
	}

	/* The rectangle, in the format and type the read buffer allows. */
	status = gles_read_pixels(context, x, y, width, height, format, type, 0, rows);
	if (status != 0) {
		free(rows);
		return;
	}

	/* Where the rows go: the application's memory or the pack buffer, by the pack alignment and the pixel store. */
	error = gles_pack_target(state, format, type, width, height, pixels, &base, &stride);
	if (error != GL_NO_ERROR) {
		free(rows);
		gles_error(context, error);
		return;
	}

	/* Each row into place. */
	for (row = 0; row < height; row++)
		memcpy(base + (size_t)row * stride, rows + (size_t)row * (size_t)width * pixel, (size_t)width * pixel);
	free(rows);
}
/*
 * Describes a vertex attribute's array.
 */
GL_APICALL void GL_APIENTRY
glVertexAttribPointer(
	GLuint index,
	GLint size,
	GLenum type,
	GLboolean normalized,
	GLsizei stride,
	const void *pointer)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_attrib *attrib;

	/* A context with its state, an attribute, a size and a stride. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS ||
	    size < 1 ||
	    size > 4 ||
	    stride < 0) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* OpenGL ES 3.1 has a largest stride (GL_MAX_VERTEX_ATTRIB_STRIDE). */
	if (gles_fixed == NULL && state->compute && stride > DRAW_STRIDE_MAX) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* A type OpenGL ES 3 has (the packed ones hold four components). */
	switch (type) {
	case GL_BYTE:
	case GL_UNSIGNED_BYTE:
	case GL_SHORT:
	case GL_UNSIGNED_SHORT:
	case GL_INT:
	case GL_UNSIGNED_INT:
	case GL_FIXED:
	case GL_FLOAT:
	case GL_HALF_FLOAT:
		break;
	case GL_INT_2_10_10_10_REV:
	case GL_UNSIGNED_INT_2_10_10_10_REV:
		if (size != 4) {
			gles_error(context, GL_INVALID_OPERATION);
			return;
		}

		/* Four packed components. */
		break;
	default:
		gles_error(context, GL_INVALID_ENUM);
		return;
	}

	/* OpenGL ES 3 has a vertex array object other than the default one read buffer objects only. */
	if (gles_fixed == NULL &&
	    state->vertex_array != 0U &&
	    state->array_buffer == NULL &&
	    pointer != NULL) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* The format, read as floats, at the start of the attribute's own binding point's elements. */
	attrib = &state->attribs[index];
	attrib->size = size;
	attrib->type = type;
	attrib->normalized = normalized;
	attrib->integer = 0;
	attrib->binding = index;
	attrib->relative_offset = 0U;

	/* The binding point's array, in the bound array buffer or the application's memory (a stride of 0: packed). */
	attrib->binding_buffer = state->array_buffer;
	attrib->binding_offset = (GLintptr)(uintptr_t)pointer;
	attrib->binding_stride = stride;
	attrib->binding_exact = 0;

	/* Succeeded: the attributes reading the binding point take the array. */
	gles_vertex_binding_apply(state, index);
}

/*
 * Describes a vertex attribute's array of integers, which the shader
 * reads as they are (an int or uint input).
 */
GL_APICALL void GL_APIENTRY
glVertexAttribIPointer(
	GLuint index,
	GLint size,
	GLenum type,
	GLsizei stride,
	const void *pointer)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_attrib *attrib;

	/* A context with its state, an attribute, a size and a stride. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS ||
	    size < 1 ||
	    size > 4 ||
	    stride < 0) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* OpenGL ES 3.1 has a largest stride (GL_MAX_VERTEX_ATTRIB_STRIDE). */
	if (gles_fixed == NULL && state->compute && stride > DRAW_STRIDE_MAX) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* An integer type. */
	switch (type) {
	case GL_BYTE:
	case GL_UNSIGNED_BYTE:
	case GL_SHORT:
	case GL_UNSIGNED_SHORT:
	case GL_INT:
	case GL_UNSIGNED_INT:
		break;
	default:
		gles_error(context, GL_INVALID_ENUM);
		return;
	}

	/* A vertex array object other than the default one reads buffer objects only. */
	if (gles_fixed == NULL &&
	    state->vertex_array != 0U &&
	    state->array_buffer == NULL &&
	    pointer != NULL) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* The format, read as integers, at the start of the attribute's own binding point's elements. */
	attrib = &state->attribs[index];
	attrib->size = size;
	attrib->type = type;
	attrib->normalized = GL_FALSE;
	attrib->integer = 1;
	attrib->binding = index;
	attrib->relative_offset = 0U;

	/* The binding point's array, in the bound array buffer or the application's memory (a stride of 0: packed). */
	attrib->binding_buffer = state->array_buffer;
	attrib->binding_offset = (GLintptr)(uintptr_t)pointer;
	attrib->binding_stride = stride;
	attrib->binding_exact = 0;

	/* Succeeded: the attributes reading the binding point take the array. */
	gles_vertex_binding_apply(state, index);
}

/*
 * Makes an attribute's array advance once every divisor instances
 * instead of once per vertex (0: per vertex again).
 */
GL_APICALL void GL_APIENTRY
glVertexAttribDivisor(
	GLuint index,
	GLuint divisor)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The divisor, of the attribute's own binding point, which it reads again. */
	state->attribs[index].binding = index;
	state->attribs[index].binding_divisor = divisor;
	gles_vertex_binding_apply(state, index);
}

/*
 * Makes an attribute read its array.
 */
GL_APICALL void GL_APIENTRY
glEnableVertexAttribArray(
	GLuint index)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Enabled. */
	state->attribs[index].enabled = 1;
}

/*
 * Makes an attribute take its current value instead of its array.
 */
GL_APICALL void GL_APIENTRY
glDisableVertexAttribArray(
	GLuint index)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Disabled. */
	state->attribs[index].enabled = 0;
}

/*
 * Sets an attribute's current value from four floats (the rest of the
 * glVertexAttrib calls come here).
 */
GL_APICALL void GL_APIENTRY
glVertexAttrib4f(
	GLuint index,
	GLfloat x,
	GLfloat y,
	GLfloat z,
	GLfloat w)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The value, floats. */
	state->attribs[index].value[0] = x;
	state->attribs[index].value[1] = y;
	state->attribs[index].value[2] = z;
	state->attribs[index].value[3] = w;
	state->attribs[index].value_type = GL_FLOAT;
}

/*
 * Sets an attribute's current value from four ints.
 */
GL_APICALL void GL_APIENTRY
glVertexAttribI4i(
	GLuint index,
	GLint x,
	GLint y,
	GLint z,
	GLint w)
{
	uint32_t values[4];

	/* The ints' bits. */
	values[0] = (uint32_t)x;
	values[1] = (uint32_t)y;
	values[2] = (uint32_t)z;
	values[3] = (uint32_t)w;
	draw_vertex_attrib_integer(index, GL_INT, values);
}

/*
 * Sets an attribute's current value from four unsigned ints.
 */
GL_APICALL void GL_APIENTRY
glVertexAttribI4ui(
	GLuint index,
	GLuint x,
	GLuint y,
	GLuint z,
	GLuint w)
{
	uint32_t values[4];

	/* The unsigned ints. */
	values[0] = x;
	values[1] = y;
	values[2] = z;
	values[3] = w;
	draw_vertex_attrib_integer(index, GL_UNSIGNED_INT, values);
}

GL_APICALL void GL_APIENTRY
glVertexAttribI4iv(
	GLuint index,
	const GLint *v)
{
	/* Four ints. */
	glVertexAttribI4i(index, v[0], v[1], v[2], v[3]);
}

GL_APICALL void GL_APIENTRY
glVertexAttribI4uiv(
	GLuint index,
	const GLuint *v)
{
	/* Four unsigned ints. */
	glVertexAttribI4ui(index, v[0], v[1], v[2], v[3]);
}

/*
 * Reports an attribute's array state, or its current value as ints.
 */
GL_APICALL void GL_APIENTRY
glGetVertexAttribIiv(
	GLuint index,
	GLenum pname,
	GLint *params)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_attrib *attrib;
	float value;
	int32_t integer;
	unsigned component;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Anything but the current value is the array's state. */
	if (pname != GL_CURRENT_VERTEX_ATTRIB) {
		glGetVertexAttribiv(index, pname, params);
		return;
	}

	/* The current value: integers' bits as they are, floats converted. */
	attrib = &state->attribs[index];
	for (component = 0U; component < 4U; component++) {
		value = attrib->value[component];
		memcpy(&integer, &attrib->value[component], 4U);
		if (attrib->value_type != GL_INT && attrib->value_type != GL_UNSIGNED_INT)
			integer = (int32_t)value;
		params[component] = integer;
	}
}

/*
 * Reports an attribute's array state, or its current value as unsigned
 * ints.
 */
GL_APICALL void GL_APIENTRY
glGetVertexAttribIuiv(
	GLuint index,
	GLenum pname,
	GLuint *params)
{
	GLint values[4];
	unsigned component;

	/* The ints' bits, as unsigned. */
	memset(values, 0, sizeof(values));
	glGetVertexAttribIiv(index, pname, values);
	for (component = 0U; component < 4U; component++)
		params[component] = (GLuint)values[component];
}

GL_APICALL void GL_APIENTRY
glVertexAttrib1f(
	GLuint index,
	GLfloat x)
{
	/* y, z and w are 0, 0 and 1. */
	glVertexAttrib4f(index, x, 0.0f, 0.0f, 1.0f);
}

GL_APICALL void GL_APIENTRY
glVertexAttrib2f(
	GLuint index,
	GLfloat x,
	GLfloat y)
{
	/* z and w are 0 and 1. */
	glVertexAttrib4f(index, x, y, 0.0f, 1.0f);
}

GL_APICALL void GL_APIENTRY
glVertexAttrib3f(
	GLuint index,
	GLfloat x,
	GLfloat y,
	GLfloat z)
{
	/* w is 1. */
	glVertexAttrib4f(index, x, y, z, 1.0f);
}

GL_APICALL void GL_APIENTRY
glVertexAttrib1fv(
	GLuint index,
	const GLfloat *v)
{
	/* One value. */
	glVertexAttrib4f(index, v[0], 0.0f, 0.0f, 1.0f);
}

GL_APICALL void GL_APIENTRY
glVertexAttrib2fv(
	GLuint index,
	const GLfloat *v)
{
	/* Two values. */
	glVertexAttrib4f(index, v[0], v[1], 0.0f, 1.0f);
}

GL_APICALL void GL_APIENTRY
glVertexAttrib3fv(
	GLuint index,
	const GLfloat *v)
{
	/* Three values. */
	glVertexAttrib4f(index, v[0], v[1], v[2], 1.0f);
}

GL_APICALL void GL_APIENTRY
glVertexAttrib4fv(
	GLuint index,
	const GLfloat *v)
{
	/* Four values. */
	glVertexAttrib4f(index, v[0], v[1], v[2], v[3]);
}

/*
 * Reports an attribute's array state or current value as floats.
 */
GL_APICALL void GL_APIENTRY
glGetVertexAttribfv(
	GLuint index,
	GLenum pname,
	GLfloat *params)
{
	GLint value;
	struct zegl_context *context;
	struct gles_state *state;

	/* The current value is floats already. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The rest as an integer. */
	if (pname == GL_CURRENT_VERTEX_ATTRIB) {
		memcpy(params, state->attribs[index].value, 4U * sizeof(float));
		return;
	}

	/* The rest as an integer. */
	value = 0;
	glGetVertexAttribiv(index, pname, &value);
	params[0] = (GLfloat)value;
}

/*
 * Reports an attribute's array state or current value as integers.
 */
GL_APICALL void GL_APIENTRY
glGetVertexAttribiv(
	GLuint index,
	GLenum pname,
	GLint *params)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_attrib *attrib;
	unsigned component;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The attribute. */
	attrib = &state->attribs[index];

	/* The state asked for. */
	switch (pname) {
	case GL_VERTEX_ATTRIB_ARRAY_ENABLED:
		*params = attrib->enabled;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_SIZE:
		*params = attrib->size;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_STRIDE:
		*params = attrib->stride;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_TYPE:
		*params = (GLint)attrib->type;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED:
		*params = attrib->normalized;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING:
		*params = 0;
		if (attrib->buffer != NULL)
			*params = (GLint)attrib->buffer->name;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_INTEGER:
		*params = attrib->integer;
		return;
	case GL_VERTEX_ATTRIB_ARRAY_DIVISOR:
		*params = (GLint)attrib->divisor;
		return;
	case GL_VERTEX_ATTRIB_BINDING:
		/* The binding point it reads (desktop GL 4.3, OpenGL ES 3.1). */
		if (gles_fixed == NULL && !state->compute)
			break;
		*params = (GLint)attrib->binding;
		return;
	case GL_VERTEX_ATTRIB_RELATIVE_OFFSET:
		/* The offset in the binding point's elements (desktop GL 4.3, OpenGL ES 3.1). */
		if (gles_fixed == NULL && !state->compute)
			break;
		*params = (GLint)attrib->relative_offset;
		return;
	case GL_CURRENT_VERTEX_ATTRIB:
		for (component = 0U; component < 4U; component++)
			params[component] = (GLint)attrib->value[component];
		return;
	default:
		break;
	}

	/* Any other is an error. */
	gles_error(context, GL_INVALID_ENUM);
}

/*
 * Reports an attribute's array pointer.
 */
GL_APICALL void GL_APIENTRY
glGetVertexAttribPointerv(
	GLuint index,
	GLenum pname,
	void **pointer)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state, an attribute and the one name. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Only the pointer. */
	if (pname != GL_VERTEX_ATTRIB_ARRAY_POINTER) {
		gles_error(context, GL_INVALID_ENUM);
		return;
	}

	/* The pointer (an offset for a buffer object). */
	*pointer = (void *)state->attribs[index].pointer;
}

/*
 * Draws with the current program, or, without one, with the
 * fixed-function layer's program for this draw (libGL).
 */
static void
draw_primitives(
	GLenum mode,
	GLint first,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLsizei instances)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_program *program;
	struct gles_program *pipeline_program;
	int flat;
	int core;

	/* A context with its state, not in a conditional rendering whose query saw nothing. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL || state->conditional_skip)
		return;

	/* Without a current program, the bound program pipeline object's (OpenGL ES 3.1), current for this draw only. */
	pipeline_program = NULL;
	if (state->program == NULL && state->pipeline != NULL) {
		pipeline_program = gles_pipeline_program(context, state, state->pipeline);
		if (pipeline_program == NULL)
			return;
		state->program = pipeline_program;
	}

	/*
	 * A program the application made draws as it is (OpenGL ES has
	 * nothing else); its flat inputs take GL's provoking vertex, the last
	 * of each primitive unless desktop GL's glProvokingVertex chose the
	 * first (Vulkan's).  A program that captures outputs keeps GL's order
	 * of the vertices instead (transform feedback records them so).
	 */
	if (state->program != NULL || gles_fixed == NULL) {
		flat = 0;
		if (state->program != NULL &&
		    state->program->flat_inputs &&
		    state->program->capture_count == 0U &&
		    state->program->geometry_module == VK_NULL_HANDLE &&
		    state->program->tess_control_module == VK_NULL_HANDLE &&
		    state->provoking_vertex != GL_FIRST_VERTEX_CONVENTION)
			flat = 1;
		draw_program(mode, first, count, type, indices, instances, flat);
		if (pipeline_program != NULL)
			state->program = NULL;
		return;
	}

	/* A core profile has no fixed function (desktop GL 3.2). */
	core = gles_fixed->core_profile();
	if (core) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* Without one, the fixed-function layer's, current for this draw only. */
	flat = 0;
	program = gles_fixed->program(context, &flat);
	if (program == NULL) {
		state->program = NULL;
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* Current for this draw only. */
	state->program = program;
	draw_program(mode, first, count, type, indices, instances, flat);
	state->program = NULL;
}

/*
 * Draws with the current program: the indices read and turned into a
 * list when needed (always, and each primitive turned to start at GL's
 * provoking vertex, when the shading is flat), the vertices and uniforms
 * put where the GPU reads them, the pipeline and descriptors bound, and
 * the draw recorded into the frame.
 */
static void
draw_program(
	GLenum mode,
	GLint first,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLsizei instances,
	int flat)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_target target;
	struct gles_raster raster;
	struct gles_vertex_layout layout;
	VkBuffer buffers[GLES_ATTRIBS];
	VkDeviceSize offsets[GLES_ATTRIBS];
	VkDescriptorBufferInfo blocks[GLES_NAMED_BLOCKS];
	VkBuffer index_buffer;
	VkDeviceSize index_offset;
	VkIndexType index_type;
	struct gles_buffer *elements;
	VkPipeline pipeline;
	VkDescriptorSet set;
	uint32_t dynamic_offset;
	uint32_t dynamic_count;
	uint32_t *read;
	uint32_t *list;
	uint32_t *stream;
	uint32_t largest;
	uint32_t expanded;
	uint32_t topology;
	uint32_t restart;
	struct gles_capture_target capture;
	const VkDescriptorBufferInfo *capture_buffer;
	VkDescriptorBufferInfo area;
	GLsizei instance;
	int restarted;
	int capturing;
	int geometry;
	int dual;
	int alike;
	int strip;
	int shaded;
	int counted;
	int direct;
	int status;
	GLenum refusal;

	/* A context with its state, a linked program and a window surface. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (first < 0 ||
	    count < 0 ||
	    instances < 0) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* A mode. */
	status = draw_topology(mode, &topology, &strip);
	if (status != 0) {
		gles_error(context, GL_INVALID_ENUM);
		return;
	}

	/* A linked program of the draw's stages (a compute program only dispatches, ws101-p009). */
	if (state->program == NULL || !state->program->linked || state->program->compute_pipeline != VK_NULL_HANDLE) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* A core profile draws from a vertex array object of the application's (desktop GL 3.2). */
	if (gles_fixed != NULL && state->vertex_array == 0U) {
		status = gles_fixed->core_profile();
		if (status) {
			gles_error(context, GL_INVALID_OPERATION);
			return;
		}
	}

	/* Patches for tessellation shaders, else a mode the geometry shader takes as its input primitive. */
	status = draw_patch_mode(state->program, mode);
	if (status != 0) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}
	if (state->program->tess_control_module == VK_NULL_HANDLE) {
		status = draw_geometry_mode(state->program, mode);
		if (status != 0) {
			gles_error(context, GL_INVALID_OPERATION);
			return;
		}
	}

	/* A draw transform feedback allows while it is active (glDrawArrays of its kind), and whether it captures. */
	status = gles_feedback_check(context, state, mode, type, &capturing);
	if (status != 0)
		return;

	/* A draw surface. */
	if (context->draw == NULL) {
		gles_error(context, GL_INVALID_FRAMEBUFFER_OPERATION);
		return;
	}

	/* A context made without client arrays reads buffer objects alone, so nothing below reads the application's memory. */
	status = draw_reads_client_memory(state, type);
	if (status) {
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* Nothing to draw. */
	if (count == 0 || instances == 0)
		return;

	/* Room in the sampler cache, made while nothing of the draw is recorded yet. */
	status = gles_samplers_room(context, state);
	if (status != 0)
		return;

	/* Indices of a form Vulkan draws as they stand come from the element buffer's device copy, without being read again. */
	direct = 0;
	largest = (uint32_t)first + (uint32_t)count - 1U;
	if (type != GL_NONE && !strip && !flat && !capturing)
		direct = draw_indices_direct(state, count, type, indices, &largest);

	/* The other indices: read for glDrawElements (whether the restart index splits them), the range for glDrawArrays. */
	read = NULL;
	restarted = 0;
	if (type != GL_NONE && !direct) {
		status = draw_indices(context, count, type, indices, &read, &largest, &restarted);
		if (status != 0)
			return;
	}

	/* The restart index (the largest of the type, or desktop GL's own). */
	restart = draw_restart_index(state, type);

	/*
	 * Indices the restart index splits become a list of the pieces; a
	 * strip, loop or fan (or any mode, shaded flat) becomes a list;
	 * indices that were read become 32-bit ones.
	 */
	list = read;
	expanded = (uint32_t)count;
	if (restarted) {
		list = draw_restart(mode, read, count, restart, flat, &expanded);
		free(read);
		read = NULL;
		if (list == NULL) {
			gles_error(context, GL_OUT_OF_MEMORY);
			return;
		}
	} else if (strip || flat) {
		list = gles_expand(mode, read, (uint32_t)first, count, flat, &expanded);
		free(read);
		read = NULL;
		if (list == NULL) {
			gles_error(context, GL_OUT_OF_MEMORY);
			return;
		}
	}

	/* A list too short for one primitive draws nothing. */
	if (expanded == 0U) {
		free(list);
		return;
	}

	/* The indices in the stream. */
	index_buffer = VK_NULL_HANDLE;
	index_offset = 0U;
	if (list != NULL) {
		stream = gles_stream(state, expanded * sizeof(uint32_t), 4U, &index_buffer, &index_offset);
		if (stream == NULL) {
			free(list);
			gles_error(context, GL_OUT_OF_MEMORY);
			return;
		}

		/* Copied (a capturing draw keeps the list: it is the order vertices are written in). */
		memcpy(stream, list, expanded * sizeof(uint32_t));
		if (!capturing) {
			free(list);
			list = NULL;
		}
	}

	/* The vertices (and instances) each attribute reads. */
	refusal = draw_vertices(state, largest + 1U, (uint32_t)instances, &layout, buffers, offsets);
	if (refusal != GL_NO_ERROR) {
		/* Only a lack of memory is reported: a draw out of range is the application's, and would fill the log. */
		if (refusal == GL_OUT_OF_MEMORY)
			gles_report("the vertices", (int)refusal);
		free(list);
		gles_error(context, refusal);
		return;
	}

	/* Indices drawn as they stand: the element buffer's device copy, up to date and kept for the frame. */
	index_type = VK_INDEX_TYPE_UINT32;
	if (direct) {
		elements = state->element_buffer;
		status = gles_buffer_sync(state, elements);
		if (status != 0) {
			gles_error(context, GL_OUT_OF_MEMORY);
			return;
		}

		/* The draw of this frame reads it at the application's offset. */
		elements->used = state->frame;
		index_buffer = elements->buffer;
		index_offset = (VkDeviceSize)(uintptr_t)indices;
		if (type == GL_UNSIGNED_SHORT)
			index_type = VK_INDEX_TYPE_UINT16;
	}

	/* The buffer ranges the named uniform blocks read. */
	status = gles_draw_blocks(context, state, blocks);
	if (status != 0) {
		free(list);
		return;
	}

	/* The memory objects' images the program samples, taken before the pass. */
	status = draw_acquire_textures(context, state);
	if (status != 0) {
		free(list);
		return;
	}

	/* Textures changed since their images were written, copied before the pass is entered. */
	if (state->updated != NULL)
		gles_textures_update(state);

	/* The frame, open and in the target's pass (the surface's or the framebuffer object's). */
	status = gles_target_open(context, state, NULL, &target);
	if (status != 0) {
		free(list);
		return;
	}

	/* The pipeline's state: a dual-source blend (desktop GL 3.3) writes one draw buffer at most. */
	draw_raster(state, &target, topology, &raster);
	dual = draw_dual_source(&raster);
	if (dual && (target.draw_mask & ~1U) != 0U) {
		free(list);
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* A device that blends and masks every colour attachment alike draws only when they are alike. */
	alike = draw_blend_alike(state, &raster);
	if (!alike) {
		free(list);
		gles_report("a draw whose colour attachments blend or mask differently on a device without independentBlend", -1);
		gles_error(context, GL_INVALID_OPERATION);
		return;
	}

	/* The pipeline for the state, and the descriptors. */
	pipeline = draw_pipeline(state, &target, &raster, &layout);
	if (pipeline == VK_NULL_HANDLE) {
		free(list);
		gles_error(context, GL_OUT_OF_MEMORY);
		return;
	}

	/*
	 * A program that captures outputs writes them into a capture buffer
	 * of the draw's (copied on only while capturing); a geometry shader
	 * (also one that only counts what it emits on its streams) into an
	 * area of it for each instance, drawn one at a time.
	 */
	capture_buffer = NULL;
	geometry = 0;
	if (state->program->capture_stage == GLSL_STAGE_GEOMETRY) {
		status = gles_feedback_geometry_prepare(context, state, capturing, expanded, instances, &capture);
		if (status != 0) {
			free(list);
			return;
		}

		/* The first instance's area is described with the draw's descriptors. */
		geometry = 1;
		capture_buffer = &capture.buffer;
	} else if (state->program->capture_count != 0U) {
		status = gles_feedback_prepare(context, state, capturing, largest + 1U, instances, expanded, &capture);
		if (status != 0) {
			free(list);
			return;
		}

		/* The capture buffer is described with the draw's descriptors. */
		capture_buffer = &capture.buffer;
	}

	/* The descriptors. */
	set = gles_draw_descriptors(state, &target, blocks, capture_buffer, NULL, NULL, &dynamic_offset);
	if (set == VK_NULL_HANDLE) {
		free(list);
		gles_report("the descriptors", -1);
		gles_error(context, GL_OUT_OF_MEMORY);
		return;
	}

	/* The recording: pipeline, dynamic state, descriptors, vertices, indices, the draw. */
	vkCmdBindPipeline(target.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	draw_dynamic(state, context, &target);
	dynamic_count = 0U;
	if (state->program->uniform_data != NULL)
		dynamic_count = 1U;
	vkCmdBindDescriptorSets(target.command, VK_PIPELINE_BIND_POINT_GRAPHICS, state->program->layout, 0U, 1U, &set,
				dynamic_count, &dynamic_offset);
	if (layout.count != 0U)
		vkCmdBindVertexBuffers(target.command, 0U, layout.count, buffers, offsets);

	/* An active occlusion query counts the draw (a segment of it open in the pass). */
	gles_queries_draw(state, &target);

	/*
	 * An active query of the primitives generated counts them (desktop GL;
	 * with a statistics query around the draw after the vertex shader's
	 * stages, unless a capturing geometry shader counts them itself).
	 */
	shaded = 0;
	if (state->program->geometry_module != VK_NULL_HANDLE || state->program->tess_control_module != VK_NULL_HANDLE)
		shaded = 1;
	counted = 0;
	if (!geometry)
		counted = gles_queries_generated(state, &target, shaded, topology, expanded, (uint32_t)instances, (uint32_t)state->patch_vertices);

	/* Indexed, or not. */
	if (index_buffer != VK_NULL_HANDLE)
		vkCmdBindIndexBuffer(target.command, index_buffer, index_offset, index_type);
	if (geometry) {
		/* A capturing geometry shader's instances one at a time, each with its own area. */
		for (instance = 0; instance < instances; instance++) {
			if (instance != 0) {
				gles_feedback_geometry_area(&capture, instance, &area);
				set = gles_draw_descriptors(state, &target, blocks, &area, NULL, NULL, &dynamic_offset);
				if (set == VK_NULL_HANDLE) {
					gles_report("the descriptors", -1);
					gles_error(context, GL_OUT_OF_MEMORY);
					break;
				}
				vkCmdBindDescriptorSets(target.command, VK_PIPELINE_BIND_POINT_GRAPHICS, state->program->layout, 0U, 1U, &set,
							dynamic_count, &dynamic_offset);
			}
			if (index_buffer != VK_NULL_HANDLE) {
				vkCmdDrawIndexed(target.command, expanded, 1U, 0U, 0, (uint32_t)instance);
			} else {
				vkCmdDraw(target.command, (uint32_t)count, 1U, (uint32_t)first, (uint32_t)instance);
			}
		}
	} else if (index_buffer != VK_NULL_HANDLE) {
		vkCmdDrawIndexed(target.command, expanded, (uint32_t)instances, 0U, 0, 0U);
	} else {
		vkCmdDraw(target.command, (uint32_t)count, (uint32_t)instances, (uint32_t)first, 0U);
	}

	/* The statistics query around the draw ends. */
	if (counted)
		gles_queries_generated_end(state, &target);

	/* What a capturing draw wrote goes into the transform feedback buffers (a geometry shader's read back, also for the queries). */
	if (geometry) {
		gles_feedback_geometry_record(context, state, &capture, capturing, instances);
	} else if (capturing) {
		gles_feedback_record(context, state, &capture, first, instances, list, expanded);
	}
	free(list);
}

/*
 * Returns whether a draw of a context made without client arrays
 * (EGL_ANGLE_create_context_client_arrays) would read the application's
 * memory: indices of a type without an element buffer, or an enabled array
 * without a buffer object.
 */
static int
draw_reads_client_memory(
	const struct gles_state *state,
	GLenum type)
{
	unsigned index;

	/* A context with client arrays reads them. */
	if (!state->context->no_client_arrays)
		return 0;

	/* Indices without an element buffer are a pointer of the application's. */
	if (type != GL_NONE && state->element_buffer == NULL)
		return 1;

	/* So is the array of an attribute that is on without a buffer. */
	for (index = 0U; index < GLES_ATTRIBS; index++) {
		if (state->attribs[index].enabled && state->attribs[index].buffer == NULL)
			return 1;
	}

	/* Succeeded: it reads buffer objects alone. */
	return 0;
}

/*
 * Returns whether glDrawElements' indices can be drawn from the element
 * buffer's device copy as they stand, giving their largest: 16-bit or
 * 32-bit indices at an offset that is a multiple of their size, inside a
 * buffer no mapping or device write holds, with no restart index among
 * them and no base vertex to add.  The largest is read once and kept with
 * the buffer until its bytes change.  Every other draw, and every error, is
 * left to draw_indices.
 */
static int
draw_indices_direct(
	struct gles_state *state,
	GLsizei count,
	GLenum type,
	const void *indices,
	uint32_t *largest)
{
	struct gles_buffer *buffer;
	struct gles_index_range *range;
	struct gles_index_range *found;
	size_t size;
	size_t offset;
	uint32_t restart;
	unsigned index;
	int restarts;

	/* Indices Vulkan takes as they are (bytes become 32-bit ones). */
	size = 0U;
	if (type == GL_UNSIGNED_SHORT)
		size = 2U;
	if (type == GL_UNSIGNED_INT)
		size = 4U;
	buffer = state->element_buffer;
	if (size == 0U || buffer == NULL || state->base_vertex != 0)
		return 0;

	/* A buffer the application has mapped is not drawn from, and one the device wrote differs from the CPU's bytes. */
	if (buffer->map_active || buffer->gpu_written)
		return 0;

	/* The indices lie inside the buffer at a multiple of their size. */
	offset = (size_t)(uintptr_t)indices;
	if (offset % size != 0U || offset > buffer->size || (uint64_t)count * size > (uint64_t)(buffer->size - offset))
		return 0;

	/* The restart index, when restarts are on. */
	restarts = 0;
	if (state->primitive_restart || state->primitive_restart_any)
		restarts = 1;
	restart = draw_restart_index(state, type);

	/* A range read before, unchanged since. */
	found = NULL;
	for (index = 0U; index < buffer->range_count; index++) {
		range = &buffer->ranges[index];
		if (range->type == type &&
		    range->restarts == restarts &&
		    range->restart == restart &&
		    range->count == count &&
		    range->offset == offset) {
			found = range;
			break;
		}
	}

	/* One not read: read now, in place of the oldest kept. */
	if (found == NULL) {
		found = &buffer->ranges[buffer->range_next];
		buffer->range_next = (buffer->range_next + 1U) % GLES_INDEX_RANGES;
		if (buffer->range_count < GLES_INDEX_RANGES)
			buffer->range_count++;
		found->type = type;
		found->restarts = restarts;
		found->restart = restart;
		found->count = count;
		found->offset = offset;
		draw_index_scan(buffer->data + offset, found);
	}

	/* Restarts are made into a list, and a largest the device cannot index is left to the list too. */
	if (found->restarted || found->largest == UINT32_MAX || found->largest > state->limits.maxDrawIndexedIndexValue)
		return 0;

	/* Succeeded: drawn as they stand, up to the largest vertex. */
	*largest = found->largest;
	return 1;
}

/* Reads a range's indices for the largest of them and whether the restart index is among them. */
static void
draw_index_scan(
	const unsigned char *bytes,
	struct gles_index_range *range)
{
	uint32_t value;
	uint16_t half;
	GLsizei index;

	/* Each one, as 32 bits. */
	range->largest = 0U;
	range->restarted = 0;
	for (index = 0; index < range->count; index++) {
		if (range->type == GL_UNSIGNED_SHORT) {
			memcpy(&half, bytes + (size_t)index * 2U, 2U);
			value = half;
		} else {
			memcpy(&value, bytes + (size_t)index * 4U, 4U);
		}

		/* The restart index names no vertex. */
		if (range->restarts && value == range->restart) {
			range->restarted = 1;
			continue;
		}

		/* The largest so far. */
		if (value > range->largest)
			range->largest = value;
	}
}

/*
 * Reads glDrawElements' indices (from the element buffer, or the
 * application's memory) as 32-bit ones, and the largest; with
 * GL_PRIMITIVE_RESTART_FIXED_INDEX on, the largest index of the type is
 * the restart index, left out of the largest and reported in *restarted
 * when there is one.  Returns 0, or -1 with the error recorded.
 */
static int
draw_indices(
	struct zegl_context *context,
	GLsizei count,
	GLenum type,
	const void *indices,
	uint32_t **out,
	uint32_t *largest,
	int *restarted)
{
	struct gles_state *state;
	const unsigned char *bytes;
	uint32_t *read;
	uint32_t restart;
	uint16_t half;
	size_t size;
	size_t offset;
	GLsizei index;
	int restarts;

	/* The index size. */
	state = gles_state(context);
	size = 0U;
	if (type == GL_UNSIGNED_BYTE)
		size = 1U;
	if (type == GL_UNSIGNED_SHORT)
		size = 2U;
	if (type == GL_UNSIGNED_INT)
		size = 4U;
	if (size == 0U) {
		gles_error(context, GL_INVALID_ENUM);
		return -1;
	}

	/* The restart index: the largest of the type, or desktop GL's own, when restarts are on. */
	restart = draw_restart_index(state, type);
	restarts = 0;
	if (state->primitive_restart || state->primitive_restart_any)
		restarts = 1;
	*restarted = 0;

	/* Where they are: an offset into the element buffer, or a pointer. */
	bytes = indices;
	if (state->element_buffer != NULL) {
		/* One the application has mapped is not drawn from. */
		if (state->element_buffer->map_active) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* The indices lie inside the buffer; the room left is taken away, so that no sum can wrap. */
		offset = (size_t)(uintptr_t)indices;
		if (offset > state->element_buffer->size ||
		    (uint64_t)count * size > (uint64_t)(state->element_buffer->size - offset)) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* The bytes at the offset. */
		bytes = state->element_buffer->data + offset;
	}

	/* Somewhere to read them from. */
	if (bytes == NULL) {
		gles_error(context, GL_INVALID_OPERATION);
		return -1;
	}

	/* Each one, as 32 bits. */
	read = malloc((size_t)count * sizeof(uint32_t));
	if (read == NULL) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return -1;
	}

	/* The largest seen so far. */
	*largest = 0U;
	for (index = 0; index < count; index++) {
		if (size == 1U) {
			read[index] = bytes[index];
		} else if (size == 2U) {
			memcpy(&half, bytes + (size_t)index * 2U, 2U);
			read[index] = half;
		} else {
			memcpy(&read[index], bytes + (size_t)index * 4U, 4U);
		}

		/* A restart index splits the primitives and names no vertex. */
		if (restarts && read[index] == restart) {
			*restarted = 1;
			continue;
		}

		/* The base vertex of glDrawElementsBaseVertex added. */
		read[index] += (uint32_t)state->base_vertex;

		/* The largest. */
		if (read[index] > *largest)
			*largest = read[index];
	}

	/* An index of every bit names a vertex past what 32 bits count (restarts, left out above, name none). */
	if (*largest == UINT32_MAX) {
		free(read);
		gles_error(context, GL_INVALID_OPERATION);
		return -1;
	}

	/* Succeeded: the indices. */
	*out = read;
	return 0;
}

/*
 * Turns count vertices of a mode (indices, or first up when there are
 * none) into a list of triangles, lines or points.  With rotate, each
 * primitive starts with GL's provoking vertex (the last of a primitive,
 * the first of a polygon), which Vulkan's flat shading takes from the
 * first; the winding is kept.  Returns the list and its length, or NULL
 * when there is no memory.
 */
uint32_t *
gles_expand(
	GLenum mode,
	const uint32_t *indices,
	uint32_t first,
	GLsizei count,
	int rotate,
	uint32_t *expanded)
{
	uint32_t *list;
	uint32_t n;
	uint32_t total;
	uint32_t index;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;

	/* At most six indices per vertex (quads). */
	n = (uint32_t)count;
	list = malloc(((size_t)n * 6U + 6U) * sizeof(uint32_t));
	if (list == NULL)
		return NULL;

	/* Each primitive of the mode, as vertex numbers from 0. */
	total = 0U;
	for (index = 0U; index < n; index++) {
		switch (mode) {
		case GL_POINTS:
			list[total++] = index;
			break;
		case GL_LINES:
		case GL_LINE_STRIP:
		case GL_LINE_LOOP:
			/* A segment: every pair of a list, every vertex and the next of a strip, and a loop's closing one. */
			a = index;
			b = index + 1U;
			if (mode == GL_LINES && (index & 1U) != 0U)
				break;
			if (b == n && mode == GL_LINE_LOOP && n > 1U)
				b = 0U;
			if (b >= n || (b == 0U && mode != GL_LINE_LOOP))
				break;
			list[total++] = a;
			list[total++] = b;
			if (rotate) {
				list[total - 2U] = b;
				list[total - 1U] = a;
			}

			/* The segment is in. */
			break;
		case GL_TRIANGLES:
		case GL_TRIANGLE_STRIP:
		case GL_TRIANGLE_FAN:
		case GL_POLYGON:
			/* A triangle: every three of a list, each vertex of a strip (every other one turned round), a fan's or polygon's. */
			if (index + 2U >= n || (mode == GL_TRIANGLES && index % 3U != 0U))
				break;
			a = index;
			b = index + 1U;
			c = index + 2U;
			if (mode == GL_TRIANGLE_STRIP && (index & 1U) != 0U) {
				a = index + 1U;
				b = index;
			}

			/* A fan or polygon turns about the first vertex. */
			if (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON)
				a = 0U;

			/* GL's provoking vertex is the third of a triangle (the first of a polygon's): it goes first, cyclically. */
			if (rotate && mode != GL_POLYGON) {
				d = c;
				c = b;
				b = a;
				a = d;
			}

			/* The triangle. */
			list[total++] = a;
			list[total++] = b;
			list[total++] = c;
			break;
		default:
			/* Quads and quad strips: two triangles each, both starting at the provoking (last) vertex. */
			if (mode == GL_QUADS && (index % 4U != 0U || index + 3U >= n))
				break;
			if (mode == GL_QUAD_STRIP && ((index & 1U) != 0U || index + 3U >= n))
				break;
			a = index;
			b = index + 1U;
			c = index + 2U;
			d = index + 3U;
			if (mode == GL_QUAD_STRIP) {
				c = index + 3U;
				d = index + 2U;
			}

			/* The quad a b c d, from its provoking vertex: d a b and d b c (a quad strip's provoking vertex is c). */
			if (mode == GL_QUAD_STRIP) {
				list[total++] = c;
				list[total++] = d;
				list[total++] = a;
				list[total++] = c;
				list[total++] = a;
				list[total++] = b;
				break;
			}

			/* The quad from its provoking vertex. */
			list[total++] = d;
			list[total++] = a;
			list[total++] = b;
			list[total++] = d;
			list[total++] = b;
			list[total++] = c;
			break;
		}
	}

	/* The vertex numbers become vertices: the indices given, or first up. */
	for (index = 0U; index < total; index++) {
		if (indices != NULL)
			list[index] = indices[list[index]];
		else
			list[index] += first;
	}

	/* Succeeded: the list. */
	*expanded = total;
	return list;
}

/*
 * Turns indices that the restart index splits into one list: each piece
 * between two restarts is expanded as a draw of its own (gles_expand,
 * rotated for flat shading when rotate is set) and the lists are joined.
 * Returns the list and its length, or NULL when there is no memory.
 */
static uint32_t *
draw_restart(
	GLenum mode,
	const uint32_t *indices,
	GLsizei count,
	uint32_t restart,
	int rotate,
	uint32_t *expanded)
{
	uint32_t *list;
	uint32_t *piece;
	uint32_t total;
	uint32_t length;
	GLsizei start;
	GLsizei index;

	/* At most six indices per index, as gles_expand makes. */
	list = malloc(((size_t)count * 6U + 6U) * sizeof(uint32_t));
	if (list == NULL)
		return NULL;

	/* Each piece: the indices up to the next restart (or the end). */
	total = 0U;
	start = 0;
	for (index = 0; index <= count; index++) {
		if (index < count && indices[index] != restart)
			continue;

		/* An empty piece (two restarts in a row) adds nothing. */
		if (index == start) {
			start = index + 1;
			continue;
		}

		/* The piece as a list of its own. */
		piece = gles_expand(mode, indices + start, 0U, index - start, rotate, &length);
		if (piece == NULL) {
			free(list);
			return NULL;
		}

		/* Joined to the others. */
		memcpy(list + total, piece, (size_t)length * sizeof(uint32_t));
		total += length;
		free(piece);
		start = index + 1;
	}

	/* Succeeded: the joined list. */
	*expanded = total;
	return list;
}

/* Returns Vulkan's topology for a GL mode, and whether the mode must become a list first; nonzero for a mode that is not one. */
static int
draw_topology(
	GLenum mode,
	uint32_t *topology,
	int *strip)
{
	/* Lists are drawn as they are; strips, loops and fans are turned into lists. */
	*strip = 0;
	switch (mode) {
	case GL_POINTS:
		*topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
		return 0;
	case GL_LINES:
		*topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
		return 0;
	case GL_LINE_STRIP:
	case GL_LINE_LOOP:
		*topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
		*strip = 1;
		return 0;
	case GL_TRIANGLES:
		*topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		return 0;
	case GL_TRIANGLE_STRIP:
	case GL_TRIANGLE_FAN:
		*topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		*strip = 1;
		return 0;
	default:
		break;
	}

	/* Desktop GL's quads, quad strips and polygons, with the fixed-function layer. */
	if (gles_fixed != NULL && (mode == GL_QUADS || mode == GL_QUAD_STRIP || mode == GL_POLYGON)) {
		*topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		*strip = 1;
		return 0;
	}

	/* Desktop GL 4.0's patches (for tessellation shaders), drawn as they are. */
	if (gles_fixed != NULL && mode == GL_PATCHES) {
		*topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
		return 0;
	}

	/* Desktop GL's primitives with adjacency (for geometry shaders), drawn as they are. */
	if (gles_fixed != NULL) {
		switch (mode) {
		case GL_LINES_ADJACENCY:
			*topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
			return 0;
		case GL_LINE_STRIP_ADJACENCY:
			*topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
			return 0;
		case GL_TRIANGLES_ADJACENCY:
			*topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
			return 0;
		case GL_TRIANGLE_STRIP_ADJACENCY:
			*topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
			return 0;
		default:
			break;
		}
	}

	/* Not a mode. */
	return -1;
}

/*
 * Puts each active attribute's vertices (0 to vertices - 1, or for an
 * array with a divisor the elements its instances read) where the GPU
 * reads them, and describes the layout: a buffer object's device copy as
 * it is, client arrays copied into the stream, unfetchable formats and
 * divisors above 1 spread into the stream element by element, and a
 * disabled array's current value as one vertex with stride 0.  Returns
 * GL_NO_ERROR, or the error the draw records: GL_INVALID_OPERATION for a
 * buffer that is mapped or too short and for an array with no source,
 * GL_OUT_OF_MEMORY.
 */
static GLenum
draw_vertices(
	struct gles_state *state,
	uint32_t vertices,
	uint32_t instances,
	struct gles_vertex_layout *layout,
	VkBuffer *buffers,
	VkDeviceSize *offsets)
{
	struct gles_program *program;
	struct gles_attrib *attrib;
	const unsigned char *source;
	unsigned char *target;
	VkFormat format;
	size_t bytes;
	size_t stride;
	size_t start;
	uint64_t needed;
	uint32_t elements;
	uint32_t spread;
	uint32_t repeat;
	uint32_t element_size;
	uint32_t index;
	uint32_t count;
	uint32_t location;
	uint32_t slot;
	uint32_t slots;
	GLenum types[GLES_ATTRIBS];
	unsigned base;
	int fetchable;
	int is_signed;
	int status;

	/*
	 * The locations the active attributes take: one for a scalar or a
	 * vector, one per column of a matrix and per element of an array
	 * (each read from the generic attribute of its own location), every
	 * one a binding of its own.
	 */
	program = state->program;
	memset(layout, 0, sizeof(*layout));
	count = 0U;
	for (index = 0U; index < program->attribute_count; index++) {
		slots = draw_attribute_columns(program->attributes[index].type) * (uint32_t)program->attributes[index].size;
		for (slot = 0U; slot < slots; slot++) {
			location = program->attributes[index].location + slot;

			/* The link keeps every location inside the generic attributes; anything else is not drawn. */
			if (location >= GLES_ATTRIBS || count >= GLES_ATTRIBS)
				return GL_INVALID_OPERATION;

			/* The location, and the attribute's type (a matrix's column reads floats, as the matrix does). */
			layout->locations[count] = location;
			types[count] = program->attributes[index].type;
			count++;
		}
	}

	/* One binding per location. */
	for (index = 0U; index < count; index++) {
		attrib = &state->attribs[layout->locations[index]];
		layout->rates[index] = VK_VERTEX_INPUT_RATE_VERTEX;

		/* A disabled array: the current value, the same for every vertex. */
		if (!attrib->enabled) {
			status = draw_current(state, attrib, types[index], &buffers[index], &offsets[index], &layout->formats[index]);
			if (status != 0)
				return GL_OUT_OF_MEMORY;
			layout->strides[index] = 0U;
			continue;
		}

		/* The array's format and stride (one past the device's binding stride is spread into the stream). */
		format = draw_format(attrib->size, attrib->type, attrib->normalized, attrib->integer, &bytes);
		fetchable = draw_format_ok(state, format);
		stride = (size_t)attrib->stride;
		if (stride == 0U && !attrib->zero_stride)
			stride = bytes;
		if (stride > state->limits.maxVertexInputBindingStride)
			fetchable = 0;

		/*
		 * Integers of the other signedness than the shader's input are
		 * converted to the input's kind (Vulkan fetches a format only
		 * into an input of its own kind).
		 */
		base = draw_attribute_base(types[index]);
		is_signed = draw_signed(attrib->type);
		if (attrib->integer &&
		    base == 1U &&
		    !is_signed)
			fetchable = 0;
		if (attrib->integer &&
		    base == 2U &&
		    is_signed)
			fetchable = 0;

		/*
		 * The elements it has to supply: one per vertex, or with a
		 * divisor one per divisor instances (repeat: how many instances
		 * of the stream read each one when it is spread).
		 */
		elements = vertices;
		repeat = 1U;
		if (attrib->divisor != 0U) {
			layout->rates[index] = VK_VERTEX_INPUT_RATE_INSTANCE;
			elements = (instances - 1U) / attrib->divisor + 1U;
			if (attrib->divisor > 1U)
				repeat = attrib->divisor;
		}

		/* The bytes those elements span, in 64 bits so that no product wraps. */
		needed = (uint64_t)(elements - 1U) * (uint64_t)stride + (uint64_t)bytes;

		/* A buffer object the device can fetch from as it is. */
		if (attrib->buffer != NULL) {
			/* One the application has mapped is not drawn from. */
			if (attrib->buffer->map_active)
				return GL_INVALID_OPERATION;

			/* The elements lie inside the buffer; the room left is taken away, so that no sum can wrap. */
			start = (size_t)(uintptr_t)attrib->pointer;
			if (start > attrib->buffer->size || needed > (uint64_t)(attrib->buffer->size - start))
				return GL_INVALID_OPERATION;
			if (fetchable && repeat == 1U) {
				status = gles_buffer_sync(state, attrib->buffer);
				if (status != 0)
					return GL_OUT_OF_MEMORY;
				attrib->buffer->used = state->frame;
				buffers[index] = attrib->buffer->buffer;
				offsets[index] = (VkDeviceSize)(uintptr_t)attrib->pointer;
				layout->formats[index] = (uint32_t)format;
				layout->strides[index] = (uint32_t)stride;
				continue;
			}
		}

		/* The application's memory holds no more than a size_t counts. */
		if (needed > (uint64_t)SIZE_MAX)
			return GL_OUT_OF_MEMORY;

		/* The bytes: in the buffer object, or the application's memory. */
		source = attrib->pointer;
		if (attrib->buffer != NULL)
			source = attrib->buffer->data + (size_t)(uintptr_t)attrib->pointer;
		if (source == NULL)
			return GL_INVALID_OPERATION;

		/* Fetchable and one element per vertex or instance: copied as they are. */
		if (fetchable && repeat == 1U) {
			target = gles_stream(state, (size_t)needed, 16U, &buffers[index], &offsets[index]);
			if (target == NULL)
				return GL_OUT_OF_MEMORY;
			memcpy(target, source, (size_t)needed);
			layout->formats[index] = (uint32_t)format;
			layout->strides[index] = (uint32_t)stride;
			continue;
		}

		/* With a divisor one element an instance is spread, whatever the divisor; a size_t holds their bytes. */
		spread = elements;
		if (attrib->divisor != 0U)
			spread = instances;
		if ((uint64_t)spread * 16U > (uint64_t)SIZE_MAX)
			return GL_OUT_OF_MEMORY;

		/* Otherwise spread into the stream element by element (converted when the device cannot fetch them). */
		status = draw_spread(state, attrib, base, source, stride, spread, repeat, fetchable, &buffers[index],
				     &offsets[index], &layout->formats[index], &element_size);
		if (status != 0)
			return GL_OUT_OF_MEMORY;
		layout->strides[index] = element_size;
	}

	/* Succeeded: every attribute has its vertices. */
	layout->count = count;
	return GL_NO_ERROR;
}

/*
 * Puts a disabled array's current value into the stream, in the format
 * the shader's input reads (floats, or ints or unsigned ints for an
 * integer input).  Returns 0, or -1 when there is no memory.
 */
static int
draw_current(
	struct gles_state *state,
	const struct gles_attrib *attrib,
	GLenum attribute_type,
	VkBuffer *buffer,
	VkDeviceSize *offset,
	uint32_t *format)
{
	unsigned char *target;
	unsigned base;

	/* Four words for the value. */
	target = gles_stream(state, 4U * sizeof(float), 16U, buffer, offset);
	if (target == NULL)
		return -1;

	/* The value's bits (an integer value keeps its integers there). */
	memcpy(target, attrib->value, 4U * sizeof(float));

	/* The format of the shader's input. */
	base = draw_attribute_base(attribute_type);
	*format = VK_FORMAT_R32G32B32A32_SFLOAT;
	if (base == 1U)
		*format = VK_FORMAT_R32G32B32A32_SINT;
	if (base == 2U)
		*format = VK_FORMAT_R32G32B32A32_UINT;

	/* Succeeded: the value is in the stream. */
	return 0;
}

/*
 * Spreads count elements of an array into the stream, element k taken
 * from the array's element k / repeat: as they are when the device can
 * fetch them, else each component converted (to a float, or for an
 * integer array to a 32-bit integer of the kind the shader's input reads,
 * base: 1 ints, 2 unsigned ints).  Returns 0 with the stream place, the
 * format and the size of one element, or -1 when there is no memory.
 */
static int
draw_spread(
	struct gles_state *state,
	const struct gles_attrib *attrib,
	unsigned base,
	const unsigned char *source,
	size_t stride,
	uint32_t count,
	uint32_t repeat,
	int fetchable,
	VkBuffer *buffer,
	VkDeviceSize *offset,
	uint32_t *format,
	uint32_t *element_size)
{
	const unsigned char *element;
	unsigned char *target;
	float number;
	uint32_t integer;
	size_t bytes;
	size_t size;
	uint32_t index;
	GLint component;
	GLenum converted;

	/* The size of one element in the stream: as it is, or four bytes a component. */
	*format = (uint32_t)draw_format(attrib->size, attrib->type, attrib->normalized, attrib->integer, &bytes);
	size = bytes;
	if (!fetchable) {
		size = (size_t)attrib->size * 4U;
		converted = GL_FLOAT;
		if (attrib->integer && base == 2U) {
			converted = GL_UNSIGNED_INT;
		} else if (attrib->integer) {
			converted = GL_INT;
		}

		/* The format of the converted components. */
		*format = (uint32_t)draw_format(attrib->size, converted, GL_FALSE, attrib->integer, &bytes);
	}

	/* The room. */
	target = gles_stream(state, (size_t)count * size, 16U, buffer, offset);
	if (target == NULL)
		return -1;

	/* Each element, from the one of the array it repeats. */
	for (index = 0U; index < count; index++) {
		element = source + (size_t)(index / repeat) * stride;

		/* As it is, when the device fetches it. */
		if (fetchable) {
			memcpy(target + (size_t)index * size, element, size);
			continue;
		}

		/* Each component converted: an integer array's to 32-bit integers, any other's to floats. */
		for (component = 0; component < attrib->size; component++) {
			if (attrib->integer) {
				integer = draw_integer(element, attrib->type, component);
				memcpy(target + (size_t)index * size + (size_t)component * 4U, &integer, 4U);
			} else {
				number = draw_component(element, attrib->type, attrib->normalized, component);
				memcpy(target + (size_t)index * size + (size_t)component * 4U, &number, 4U);
			}
		}
	}

	/* Succeeded: the elements are in the stream. */
	*element_size = (uint32_t)size;
	return 0;
}

/*
 * Returns the Vulkan format of an array's components (integers read as
 * they are for an integer array) and the bytes of one vertex's;
 * VK_FORMAT_UNDEFINED for arrays Vulkan has no format for (fixed point,
 * 32-bit integers read as floats), which are converted.
 */
static VkFormat
draw_format(
	GLint size,
	GLenum type,
	GLboolean normalized,
	int integer,
	size_t *bytes)
{
	static const VkFormat floats[4] = { VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT };
	static const VkFormat halves[4] = { VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT };
	static const VkFormat ubyte_norm[4] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
	static const VkFormat ubyte[4] = { VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED };
	static const VkFormat byte_norm[4] = { VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM };
	static const VkFormat byte[4] = { VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED };
	static const VkFormat ushort_norm[4] = { VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM };
	static const VkFormat ushort[4] = { VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED };
	static const VkFormat short_norm[4] = { VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM };
	static const VkFormat shorts[4] = { VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED };
	static const VkFormat byte_int[4] = { VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT };
	static const VkFormat ubyte_int[4] = { VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT };
	static const VkFormat short_int[4] = { VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT };
	static const VkFormat ushort_int[4] = { VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT };
	static const VkFormat int_int[4] = { VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT };
	static const VkFormat uint_int[4] = { VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT };

	/* An integer array: the integer formats, read as they are. */
	if (integer) {
		switch (type) {
		case GL_BYTE:
			*bytes = (size_t)size;
			return byte_int[size - 1];
		case GL_UNSIGNED_BYTE:
			*bytes = (size_t)size;
			return ubyte_int[size - 1];
		case GL_SHORT:
			*bytes = (size_t)size * 2U;
			return short_int[size - 1];
		case GL_UNSIGNED_SHORT:
			*bytes = (size_t)size * 2U;
			return ushort_int[size - 1];
		case GL_INT:
			*bytes = (size_t)size * 4U;
			return int_int[size - 1];
		default:
			break;
		}

		/* GL_UNSIGNED_INT. */
		*bytes = (size_t)size * 4U;
		return uint_int[size - 1];
	}

	/* The type's table. */
	switch (type) {
	case GL_FLOAT:
		*bytes = (size_t)size * 4U;
		return floats[size - 1];
	case GL_HALF_FLOAT:
		*bytes = (size_t)size * 2U;
		return halves[size - 1];
	case GL_UNSIGNED_BYTE:
		*bytes = (size_t)size;
		if (normalized)
			return ubyte_norm[size - 1];
		return ubyte[size - 1];
	case GL_BYTE:
		*bytes = (size_t)size;
		if (normalized)
			return byte_norm[size - 1];
		return byte[size - 1];
	case GL_UNSIGNED_SHORT:
		*bytes = (size_t)size * 2U;
		if (normalized)
			return ushort_norm[size - 1];
		return ushort[size - 1];
	case GL_SHORT:
		*bytes = (size_t)size * 2U;
		if (normalized)
			return short_norm[size - 1];
		return shorts[size - 1];
	case GL_INT_2_10_10_10_REV:
		*bytes = 4U;
		if (normalized)
			return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
		return VK_FORMAT_A2B10G10R10_SSCALED_PACK32;
	case GL_UNSIGNED_INT_2_10_10_10_REV:
		*bytes = 4U;
		if (normalized)
			return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
		return VK_FORMAT_A2B10G10R10_USCALED_PACK32;
	default:
		break;
	}

	/* GL_FIXED, GL_INT and GL_UNSIGNED_INT: four bytes a component, converted. */
	*bytes = (size_t)size * 4U;
	return VK_FORMAT_UNDEFINED;
}

/* Reports whether the device fetches vertices of a format, asking the device once per format. */
static int
draw_format_ok(
	struct gles_state *state,
	VkFormat format)
{
	VkFormatProperties properties;
	unsigned char answer;

	/* Fixed point has no format. */
	if (format == VK_FORMAT_UNDEFINED || (unsigned)format >= GLES_FORMATS)
		return 0;

	/* The device's buffer features for it, the first time. */
	answer = state->vertex_formats[format];
	if (answer == 0U) {
		vkGetPhysicalDeviceFormatProperties(state->display->physical, format, &properties);
		answer = 2U;
		if ((properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0U)
			answer = 1U;
		state->vertex_formats[format] = answer;
	}

	/* The answer. */
	if (answer != 1U)
		return 0;
	return 1;
}

/* Reports whether an array type's integers are signed. */
static int
draw_signed(
	GLenum type)
{
	/* The signed integer types. */
	if (type == GL_BYTE ||
	    type == GL_SHORT ||
	    type == GL_INT)
		return 1;

	/* The others. */
	return 0;
}

/* Returns the scalar kind a shader input of a GL type reads: 0 floats, 1 ints, 2 unsigned ints. */
static unsigned
draw_attribute_base(
	GLenum type)
{
	/* The integer types. */
	switch (type) {
	case GL_INT:
	case GL_INT_VEC2:
	case GL_INT_VEC3:
	case GL_INT_VEC4:
		return 1U;
	case GL_UNSIGNED_INT:
	case GL_UNSIGNED_INT_VEC2:
	case GL_UNSIGNED_INT_VEC3:
	case GL_UNSIGNED_INT_VEC4:
		return 2U;
	default:
		break;
	}

	/* Anything else reads floats. */
	return 0U;
}

/*
 * Returns how many locations one element of an attribute of a type takes:
 * a matrix one per column, a scalar or a vector one.
 */
static uint32_t
draw_attribute_columns(
	GLenum type)
{
	/* The matrices, by their columns. */
	switch (type) {
	case GL_FLOAT_MAT2:
	case GL_FLOAT_MAT2x3:
	case GL_FLOAT_MAT2x4:
		return 2U;
	case GL_FLOAT_MAT3:
	case GL_FLOAT_MAT3x2:
	case GL_FLOAT_MAT3x4:
		return 3U;
	case GL_FLOAT_MAT4:
	case GL_FLOAT_MAT4x2:
	case GL_FLOAT_MAT4x3:
		return 4U;
	default:
		break;
	}

	/* Anything else takes one. */
	return 1U;
}

/* Converts one component of an array's element to a float, as GL reads it. */
static float
draw_component(
	const unsigned char *element,
	GLenum type,
	GLboolean normalized,
	GLint component)
{
	int8_t signed_byte;
	uint16_t unsigned_short;
	int16_t signed_short;
	int32_t signed_int;
	uint32_t unsigned_int;
	int32_t fixed;
	uint32_t packed;
	int32_t field;
	float value;

	/* The component's type. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
		value = (float)element[component];
		if (normalized)
			value /= 255.0f;
		return value;
	case GL_BYTE:
		memcpy(&signed_byte, element + component, 1U);
		value = (float)signed_byte;
		if (normalized)
			value = (value * 2.0f + 1.0f) / 255.0f;
		return value;
	case GL_UNSIGNED_SHORT:
		memcpy(&unsigned_short, element + component * 2, 2U);
		value = (float)unsigned_short;
		if (normalized)
			value /= 65535.0f;
		return value;
	case GL_SHORT:
		memcpy(&signed_short, element + component * 2, 2U);
		value = (float)signed_short;
		if (normalized)
			value = (value * 2.0f + 1.0f) / 65535.0f;
		return value;
	case GL_HALF_FLOAT:
		memcpy(&unsigned_short, element + component * 2, 2U);
		value = gles_half_float(unsigned_short);
		return value;
	case GL_INT:
		memcpy(&signed_int, element + component * 4, 4U);
		value = (float)signed_int;
		if (normalized)
			value = (float)((double)signed_int / 2147483647.0);
		if (normalized && value < -1.0f)
			value = -1.0f;
		return value;
	case GL_UNSIGNED_INT:
		memcpy(&unsigned_int, element + component * 4, 4U);
		value = (float)unsigned_int;
		if (normalized)
			value = (float)((double)unsigned_int / 4294967295.0);
		return value;
	case GL_FIXED:
		memcpy(&fixed, element + component * 4, 4U);
		return (float)fixed / 65536.0f;
	default:
		break;
	}

	/* A packed type: x, y and z are 10 bits from bit 0, 10 and 20, w is 2 bits from bit 30. */
	if (type == GL_INT_2_10_10_10_REV || type == GL_UNSIGNED_INT_2_10_10_10_REV) {
		memcpy(&packed, element, 4U);
		field = (int32_t)((packed >> (10 * component)) & 0x3ffU);
		if (component == 3)
			field = (int32_t)(packed >> 30);

		/* The unsigned kind: as it is, or over the field's largest. */
		if (type == GL_UNSIGNED_INT_2_10_10_10_REV) {
			value = (float)field;
			if (normalized && component == 3)
				value /= 3.0f;
			else if (normalized)
				value /= 1023.0f;
			return value;
		}

		/* The signed kind: the field's top bit is its sign. */
		if (component < 3 && field >= 512)
			field -= 1024;
		if (component == 3 && field >= 2)
			field -= 4;
		value = (float)field;
		if (normalized && component < 3)
			value /= 511.0f;
		if (normalized && value < -1.0f)
			value = -1.0f;
		return value;
	}

	/* A float. */
	memcpy(&value, element + component * 4, 4U);
	return value;
}

/* Reads one component of an integer array's element as a 32-bit integer (sign-extended for the signed types). */
static uint32_t
draw_integer(
	const unsigned char *element,
	GLenum type,
	GLint component)
{
	int8_t signed_byte;
	uint16_t unsigned_short;
	int16_t signed_short;
	uint32_t word;

	/* The component's type. */
	switch (type) {
	case GL_UNSIGNED_BYTE:
		return element[component];
	case GL_BYTE:
		memcpy(&signed_byte, element + component, 1U);
		return (uint32_t)(int32_t)signed_byte;
	case GL_UNSIGNED_SHORT:
		memcpy(&unsigned_short, element + component * 2, 2U);
		return unsigned_short;
	case GL_SHORT:
		memcpy(&signed_short, element + component * 2, 2U);
		return (uint32_t)(int32_t)signed_short;
	default:
		break;
	}

	/* GL_INT and GL_UNSIGNED_INT: the word as it is. */
	memcpy(&word, element + component * 4, 4U);
	return word;
}

/* Returns the shape of texture a sampler type reads (GLES_SHAPE_*). */
static unsigned
draw_sampler_shape(
	GLenum type)
{
	/* The cube map, 3D and 2D array samplers of every kind. */
	switch (type) {
	case GL_SAMPLER_CUBE:
	case GL_SAMPLER_CUBE_SHADOW:
	case GL_INT_SAMPLER_CUBE:
	case GL_UNSIGNED_INT_SAMPLER_CUBE:
		return GLES_SHAPE_CUBE;
	case GL_SAMPLER_3D:
	case GL_INT_SAMPLER_3D:
	case GL_UNSIGNED_INT_SAMPLER_3D:
		return GLES_SHAPE_3D;
	case GL_SAMPLER_2D_ARRAY:
	case GL_SAMPLER_2D_ARRAY_SHADOW:
	case GL_INT_SAMPLER_2D_ARRAY:
	case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
		return GLES_SHAPE_ARRAY;
	case GL_SAMPLER_2D_RECT:
	case GL_SAMPLER_2D_RECT_SHADOW:
	case GL_INT_SAMPLER_2D_RECT:
	case GL_UNSIGNED_INT_SAMPLER_2D_RECT:
		return GLES_SHAPE_RECT;
	case GL_SAMPLER_BUFFER:
	case GL_INT_SAMPLER_BUFFER:
	case GL_UNSIGNED_INT_SAMPLER_BUFFER:
		return GLES_SHAPE_BUFFER;
	case GL_SAMPLER_2D_MULTISAMPLE:
	case GL_INT_SAMPLER_2D_MULTISAMPLE:
	case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE:
		return GLES_SHAPE_MS;
	case GL_SAMPLER_CUBE_MAP_ARRAY:
	case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
	case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
	case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:
		return GLES_SHAPE_CUBE_ARRAY;
	default:
		break;
	}

	/* A 2D texture's. */
	return GLES_SHAPE_2D;
}

/* Returns the kind of texels a sampler type reads: 0 floats, 1 ints, 2 unsigned ints, 3 depth compared (a shadow sampler). */
static unsigned
draw_sampler_kind(
	GLenum type)
{
	/* The kinds other than floats. */
	switch (type) {
	case GL_INT_SAMPLER_2D:
	case GL_INT_SAMPLER_CUBE:
	case GL_INT_SAMPLER_3D:
	case GL_INT_SAMPLER_2D_ARRAY:
	case GL_INT_SAMPLER_2D_RECT:
	case GL_INT_SAMPLER_BUFFER:
	case GL_INT_SAMPLER_2D_MULTISAMPLE:
	case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
		return 1U;
	case GL_UNSIGNED_INT_SAMPLER_2D:
	case GL_UNSIGNED_INT_SAMPLER_CUBE:
	case GL_UNSIGNED_INT_SAMPLER_3D:
	case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
	case GL_UNSIGNED_INT_SAMPLER_2D_RECT:
	case GL_UNSIGNED_INT_SAMPLER_BUFFER:
	case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE:
	case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:
		return 2U;
	case GL_SAMPLER_2D_SHADOW:
	case GL_SAMPLER_CUBE_SHADOW:
	case GL_SAMPLER_2D_ARRAY_SHADOW:
	case GL_SAMPLER_2D_RECT_SHADOW:
	case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
		return 3U;
	default:
		break;
	}

	/* Floats. */
	return 0U;
}

/*
 * Reports whether a texture holds texels a sampler of a kind reads: ints
 * and unsigned ints their own formats, a shadow sampler a depth format,
 * a float sampler any other (a depth texture reads its depth).
 */
static int
draw_texture_matches(
	const struct gles_texture *texture,
	unsigned kind)
{
	unsigned texel;
	unsigned wanted;

	/* The kind of the base level's format (a depth and stencil format read as its stencil index: unsigned integers). */
	texel = texture->levels[texture->base_level].format->kind;
	if (texture->levels[texture->base_level].format->stencil && texture->stencil_mode == GL_STENCIL_INDEX)
		texel = GLES_TEXEL_UINT;

	/* A float sampler reads anything but integers. */
	if (kind == 0U) {
		if (texel == GLES_TEXEL_INT || texel == GLES_TEXEL_UINT)
			return 0;
		return 1;
	}

	/* The others read one kind: signed or unsigned integers, or depth for a shadow sampler. */
	wanted = GLES_TEXEL_DEPTH;
	if (kind == 1U)
		wanted = GLES_TEXEL_INT;
	if (kind == 2U)
		wanted = GLES_TEXEL_UINT;
	if (texel != wanted)
		return 0;

	/* The texture's texels are the sampler's kind. */
	return 1;
}

/*
 * Takes the memory objects' images the current program samples (2D
 * textures, the only kind they have), before the draw's pass is entered;
 * one that reads as black is not sampled, and is left.  Returns 0, or -1
 * with the error recorded.
 */
static int
draw_acquire_textures(
	struct zegl_context *context,
	struct gles_state *state)
{
	const struct gles_program *program;
	const struct gles_uniform *uniform;
	const struct gles_sampling *sampling;
	struct gles_texture *texture;
	unsigned index;
	unsigned shape;
	unsigned kind;
	uint32_t element;
	int unit;
	int sampled;
	int status;

	/* Each sampler of 2D textures, and each element of an array of them. */
	program = state->program;
	for (index = 0U; index < program->uniform_count; index++) {
		uniform = &program->uniforms[index];
		if (!uniform->sampler)
			continue;
		shape = draw_sampler_shape(uniform->type);
		if (shape != GLES_SHAPE_2D)
			continue;
		kind = draw_sampler_kind(uniform->type);
		for (element = 0U; element < (uint32_t)uniform->size && element < GLES_UNITS; element++) {
			unit = uniform->units[element];
			if (unit < 0 || (unsigned)unit >= GLES_UNITS)
				continue;

			/* A memory object's texture on its unit. */
			texture = state->units[unit];
			if (texture == NULL || texture->imported == NULL)
				continue;
			sampling = NULL;
			if (state->unit_samplers[unit] != NULL)
				sampling = &state->unit_samplers[unit]->sampling;

			/* One the draw samples (not one it reads as black). */
			sampled = gles_texture_complete(texture, sampling);
			if (sampled)
				sampled = draw_texture_matches(texture, kind);
			if (!sampled)
				continue;

			/* Taken. */
			status = gles_memory_acquire(context, texture);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: the pass can sample them. */
	return 0;
}

/* Fills the fixed-function part of a pipeline's key from the state. */
static void
draw_raster(
	struct gles_state *state,
	const struct gles_target *target,
	uint32_t topology,
	struct gles_raster *raster)
{
	struct gles_blend_function function;
	unsigned face;
	unsigned index;
	uint32_t channels;
	uint32_t buffers;
	uint32_t covered;
	uint32_t coverage;
	int apart;

	/* Everything not set is 0, so equal states compare equal. */
	memset(raster, 0, sizeof(*raster));
	raster->topology = topology;

	/* A patch list's vertices a patch (desktop GL 4.0's glPatchParameteri). */
	if (topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST)
		raster->patch_vertices = (uint32_t)state->patch_vertices;

	/* Blending, on each attachment whose draw buffer blends (not integers, not formats the device does not blend). */
	raster->color_count = target->color_count;
	buffers = 0U;
	if (state->blend)
		buffers = (1U << GLES_DRAW_BUFFERS) - 1U;
	if (state->blend_indexed)
		buffers = state->blend_buffers;
	if (buffers != 0U)
		raster->blend = buffers & ((1U << target->color_count) - 1U) & ~(target->integer_mask | target->opaque_mask);

	/* Whether the attachments' factors may differ from each other (draw_blend_alike). */
	apart = 0;
	if (target->color_count == 1U || state->display->features.independentBlend)
		apart = 1;

	/* Each blending attachment's factors and equations: its draw buffer's (desktop GL 4.0's glBlendFunci), or the shared ones. */
	for (index = 0U; index < target->color_count; index++) {
		if ((raster->blend & (1U << index)) == 0U)
			continue;
		gles_blend_function_of(state, index, &function);
		raster->blend_src_rgb[index] = function.src_rgb;
		raster->blend_dst_rgb[index] = function.dst_rgb;
		raster->blend_src_alpha[index] = function.src_alpha;
		raster->blend_dst_alpha[index] = function.dst_alpha;
		raster->blend_equation_rgb[index] = function.equation_rgb;
		raster->blend_equation_alpha[index] = function.equation_alpha;

		/*
		 * An attachment without alpha has a destination alpha of 1,
		 * whatever draws and uploads left in the fourth channel of the
		 * image that keeps it.
		 */
		channels = draw_channels_kept(target, index);
		if ((channels & 8U) == 0U && apart) {
			raster->blend_src_rgb[index] = draw_blend_opaque(function.src_rgb);
			raster->blend_dst_rgb[index] = draw_blend_opaque(function.dst_rgb);
		}
	}

	/* The colour mask as four bits on each attachment a draw buffer writes (its own mask once one was set). */
	for (index = 0U; index < target->color_count; index++) {
		if ((target->draw_mask & (1U << index)) == 0U)
			continue;
		channels = draw_channels(state, index);
		raster->color_mask |= channels << (index * 4U);
	}

	/* Depth. */
	raster->depth_test = (uint32_t)state->depth_test;
	if (state->depth_test) {
		raster->depth_func = state->depth_func;
		raster->depth_write = state->depth_mask;
	}

	/* Stencil, both faces. */
	raster->stencil_test = (uint32_t)state->stencil_test;
	for (face = 0U; state->stencil_test && face < 2U; face++) {
		raster->stencil_func[face] = state->stencil_func[face];
		raster->stencil_fail[face] = state->stencil_fail[face];
		raster->stencil_zfail[face] = state->stencil_zfail[face];
		raster->stencil_zpass[face] = state->stencil_zpass[face];
	}

	/*
	 * Culling (triangles, and patches: the tessellator's triangles are
	 * culled, its lines and points are not, as Vulkan does).
	 */
	raster->front_face = state->front_face;
	if (state->cull &&
	    (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST)) {
		raster->cull = 1U;
		raster->cull_mode = state->cull_mode;
	}

	/* Polygon offset, and whether rasterization is discarded. */
	raster->polygon_offset = (uint32_t)state->polygon_offset;
	raster->discard = (uint32_t)state->rasterizer_discard;

	/* Depth clamping, when the device has it. */
	if (state->depth_clamp && state->display->features.depthClamp)
		raster->depth_clamp = 1U;

	/* Whether the fragment's alpha thins its samples, of a multisampled target's alone. */
	if (target->samples > 1U)
		raster->alpha_to_coverage = (uint32_t)state->sample_alpha_to_coverage;

	/* Every sample, or of a multisampled target's those the sample mask keeps. */
	raster->sample_mask = 0xffffffffU;
	if (state->sample_mask && target->samples > 1U)
		raster->sample_mask = (uint32_t)state->sample_mask_value;

	/* Of a multisampled target's (at most 8), the share the sample coverage keeps: the first ones, or inverted the others. */
	if (state->sample_coverage && target->samples > 1U) {
		covered = (uint32_t)(state->sample_coverage_value * (float)target->samples + 0.5f);
		coverage = (1U << covered) - 1U;
		if (state->sample_coverage_invert)
			coverage = ~coverage;
		raster->sample_mask &= coverage;
	}

	/* Per-sample shading, of a multisample target (a fraction of 0 shades as without it). */
	if (state->sample_shading && target->samples > 1U && state->min_sample_shading > 0.0f)
		memcpy(&raster->min_sample_shading, &state->min_sample_shading, sizeof(raster->min_sample_shading));

	/* Desktop GL's clip control. */
	if (state->clip_origin == GL_UPPER_LEFT)
		raster->clip_control |= GLES_CLIP_UPPER_LEFT;
	if (state->clip_depth == GL_ZERO_TO_ONE)
		raster->clip_control |= GLES_CLIP_ZERO_TO_ONE;
}

/* Returns the channels draws write into the attachment of a draw buffer, as four bits (red first): its own mask (glColorMaski) or the shared one. */
static uint32_t
draw_channels(
	const struct gles_state *state,
	unsigned index)
{
	const GLboolean *mask;
	uint32_t channels;
	unsigned channel;

	/* The buffer's own mask once one was set. */
	mask = state->color_mask;
	if (state->indexed_masked && index < GLES_DRAW_BUFFERS)
		mask = state->indexed_masks[index];

	/* Its channels as bits. */
	channels = 0U;
	for (channel = 0U; channel < 4U; channel++) {
		if (mask[channel])
			channels |= 1U << channel;
	}

	/* Succeeded: the four bits. */
	return channels;
}

/* Returns the pipeline for the program, the target's pass, the state and the vertex layout, making it the first time. */
static VkPipeline
draw_pipeline(
	struct gles_state *state,
	const struct gles_target *target,
	const struct gles_raster *raster,
	const struct gles_vertex_layout *layout)
{
	static const VkDynamicState dynamic_states[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR,
		VK_DYNAMIC_STATE_LINE_WIDTH,
		VK_DYNAMIC_STATE_DEPTH_BIAS,
		VK_DYNAMIC_STATE_BLEND_CONSTANTS,
		VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
		VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
		VK_DYNAMIC_STATE_STENCIL_REFERENCE
	};
	struct gles_pipeline_key key;
	struct gles_pipeline *entry;
	VkPipelineShaderStageCreateInfo stages[5];
	uint32_t stage_count;
	uint32_t last_stage;
	VkShaderModule zero_module;
	int flip;
	VkPipelineTessellationStateCreateInfo tessellation;
	VkVertexInputBindingDescription bindings[GLES_ATTRIBS];
	VkVertexInputAttributeDescription attributes[GLES_ATTRIBS];
	VkPipelineVertexInputStateCreateInfo vertex;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo rasterization;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineDepthStencilStateCreateInfo depth;
	VkStencilOpState *faces[2];
	VkPipelineColorBlendAttachmentState blend_attachments[GLES_COLOR_ATTACHMENTS];
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkGraphicsPipelineCreateInfo create;
	unsigned index;
	unsigned face;
	int clockwise;
	int differs;
	VkResult result;

	/* The key. */
	memset(&key, 0, sizeof(key));
	key.program = state->program->serial;
	key.pass = target->pass;
	key.raster = *raster;
	key.vertex = *layout;

	/* One made before for the same key. */
	for (entry = state->pipelines; entry != NULL; entry = entry->next) {
		differs = memcmp(&entry->key, &key, sizeof(key));
		if (differs == 0)
			return entry->pipeline;
	}

	/*
	 * Whether the last stage turns y over: for a window (whose rows go
	 * down), unless desktop GL's clip control puts the clip space's
	 * y = 1 at the bottom (GL_UPPER_LEFT), which a framebuffer object
	 * turns over instead.
	 */
	flip = target->flip;
	if ((raster->clip_control & GLES_CLIP_UPPER_LEFT) != 0U)
		flip = !flip;

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = state->program->vertex_module;
	if (!flip)
		stages[0].module = state->program->vertex_module_fbo;
	stages[0].pName = "main";
	stages[1] = stages[0];
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = state->program->fragment_module;
	stage_count = 2U;

	/* A geometry stage (desktop GL), which writes the gl_Position the rasterizer takes. */
	if (state->program->geometry_module != VK_NULL_HANDLE) {
		stages[2] = stages[0];
		stages[2].stage = VK_SHADER_STAGE_GEOMETRY_BIT;
		stages[2].module = state->program->geometry_module;
		if (!flip)
			stages[2].module = state->program->geometry_module_fbo;
		stage_count = 3U;
	}

	/* The tessellation stages (desktop GL 4.0), the evaluation one writing the gl_Position the rasterizer takes without a geometry stage. */
	if (state->program->tess_control_module != VK_NULL_HANDLE) {
		stages[stage_count] = stages[0];
		stages[stage_count].stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
		stages[stage_count].module = state->program->tess_control_module;
		stage_count++;
		stages[stage_count] = stages[0];
		stages[stage_count].stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
		stages[stage_count].module = state->program->tess_evaluation_module;
		if (!flip)
			stages[stage_count].module = state->program->tess_evaluation_module_fbo;
		stage_count++;
	}

	/* The last stage before the rasterizer: the geometry stage, else the tessellation evaluation stage, else the vertex stage. */
	last_stage = 0U;
	if (state->program->geometry_module != VK_NULL_HANDLE)
		last_stage = 2U;
	else if (state->program->tess_control_module != VK_NULL_HANDLE)
		last_stage = stage_count - 1U;

	/* Desktop GL's clip control with the depth range from 0: the last stage keeps gl_Position's z. */
	if ((raster->clip_control & GLES_CLIP_ZERO_TO_ONE) != 0U) {
		zero_module = gles_program_zero_module(state, state->program, flip);
		if (zero_module == VK_NULL_HANDLE)
			return VK_NULL_HANDLE;
		stages[last_stage].module = zero_module;
	}

	/* Nothing rasterized runs no fragment shader (Vulkan takes none in such a pipeline). */
	if (raster->discard) {
		stage_count--;
		for (index = 1U; index < stage_count; index++)
			stages[index] = stages[index + 1U];
	}

	/* One binding per attribute at its rate (per vertex or per instance), the attribute at offset 0 of it. */
	memset(bindings, 0, sizeof(bindings));
	memset(attributes, 0, sizeof(attributes));
	for (index = 0U; index < layout->count; index++) {
		bindings[index].binding = index;
		bindings[index].stride = layout->strides[index];
		bindings[index].inputRate = (VkVertexInputRate)layout->rates[index];
		attributes[index].location = layout->locations[index];
		attributes[index].binding = index;
		attributes[index].format = (VkFormat)layout->formats[index];
	}

	/* The vertex input. */
	memset(&vertex, 0, sizeof(vertex));
	vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertex.vertexBindingDescriptionCount = layout->count;
	vertex.pVertexBindingDescriptions = bindings;
	vertex.vertexAttributeDescriptionCount = layout->count;
	vertex.pVertexAttributeDescriptions = attributes;

	/* The topology, and one dynamic viewport and scissor. */
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = (VkPrimitiveTopology)raster->topology;
	memset(&tessellation, 0, sizeof(tessellation));
	tessellation.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
	tessellation.patchControlPoints = raster->patch_vertices;
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1U;
	viewport.scissorCount = 1U;

	/* Rasterization: culling and the front face (the rewritten gl_Position keeps GL's winding), polygon offset. */
	memset(&rasterization, 0, sizeof(rasterization));
	rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rasterization.polygonMode = VK_POLYGON_MODE_FILL;
	rasterization.cullMode = VK_CULL_MODE_NONE;
	if (raster->cull) {
		rasterization.cullMode = VK_CULL_MODE_BACK_BIT;
		if (raster->cull_mode == GL_FRONT)
			rasterization.cullMode = VK_CULL_MODE_FRONT_BIT;
		if (raster->cull_mode == GL_FRONT_AND_BACK)
			rasterization.cullMode = VK_CULL_MODE_FRONT_AND_BACK;
	}

	/*
	 * The front face: GL's winding, turned over when the last stage does
	 * not turn y over (a framebuffer object, or a window under
	 * GL_UPPER_LEFT, whose front faces GL keeps those of the clip space).
	 */
	clockwise = 0;
	if (raster->front_face == GL_CW)
		clockwise = 1;
	if (!flip)
		clockwise = !clockwise;
	rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	if (clockwise)
		rasterization.frontFace = VK_FRONT_FACE_CLOCKWISE;
	rasterization.depthBiasEnable = raster->polygon_offset;
	rasterization.rasterizerDiscardEnable = raster->discard;
	rasterization.depthClampEnable = raster->depth_clamp;
	rasterization.lineWidth = 1.0f;

	/* One sample, alpha to coverage as GL has it. */
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	if (target->samples > 1U)
		multisample.rasterizationSamples = (VkSampleCountFlagBits)target->samples;
	multisample.alphaToCoverageEnable = (VkBool32)raster->alpha_to_coverage;
	multisample.pSampleMask = &raster->sample_mask;
	if (raster->min_sample_shading != 0U) {
		multisample.sampleShadingEnable = VK_TRUE;
		memcpy(&multisample.minSampleShading, &raster->min_sample_shading, sizeof(multisample.minSampleShading));
	}

	/* Depth and stencil (GL's compare functions are Vulkan's in the same order). */
	memset(&depth, 0, sizeof(depth));
	depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depth.depthTestEnable = raster->depth_test;
	depth.depthWriteEnable = raster->depth_write;
	depth.depthCompareOp = VK_COMPARE_OP_ALWAYS;
	if (raster->depth_test)
		depth.depthCompareOp = (VkCompareOp)(raster->depth_func - GL_NEVER);
	depth.stencilTestEnable = raster->stencil_test;
	faces[0] = &depth.front;
	faces[1] = &depth.back;
	for (face = 0U; raster->stencil_test && face < 2U; face++) {
		faces[face]->failOp = draw_stencil_op(raster->stencil_fail[face]);
		faces[face]->passOp = draw_stencil_op(raster->stencil_zpass[face]);
		faces[face]->depthFailOp = draw_stencil_op(raster->stencil_zfail[face]);
		faces[face]->compareOp = (VkCompareOp)(raster->stencil_func[face] - GL_NEVER);
	}

	/* The depth bounds test is off. */
	depth.maxDepthBounds = 1.0f;

	/* Blending and the colour mask of each colour attachment. */
	memset(blend_attachments, 0, sizeof(blend_attachments));
	for (index = 0U; index < raster->color_count; index++) {
		blend_attachments[index].blendEnable = (raster->blend >> index) & 1U;
		blend_attachments[index].srcColorBlendFactor = draw_blend_factor(raster->blend_src_rgb[index]);
		blend_attachments[index].dstColorBlendFactor = draw_blend_factor(raster->blend_dst_rgb[index]);
		blend_attachments[index].colorBlendOp = draw_blend_op(raster->blend_equation_rgb[index]);
		blend_attachments[index].srcAlphaBlendFactor = draw_blend_factor(raster->blend_src_alpha[index]);
		blend_attachments[index].dstAlphaBlendFactor = draw_blend_factor(raster->blend_dst_alpha[index]);
		blend_attachments[index].alphaBlendOp = draw_blend_op(raster->blend_equation_alpha[index]);
		blend_attachments[index].colorWriteMask = (raster->color_mask >> (index * 4U)) & 15U;
	}

	/* The attachments' states. */
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = raster->color_count;
	blend.pAttachments = blend_attachments;

	/* The dynamic states. */
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = sizeof(dynamic_states) / sizeof(dynamic_states[0]);
	if (raster->discard)
		dynamic.dynamicStateCount = DRAW_STATES_BEFORE_FRAGMENTS;
	dynamic.pDynamicStates = dynamic_states;

	/* The pipeline. */
	entry = calloc(1U, sizeof(*entry));
	if (entry == NULL)
		return VK_NULL_HANDLE;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	create.stageCount = stage_count;
	create.pStages = stages;
	create.pVertexInputState = &vertex;
	create.pInputAssemblyState = &assembly;
	if (raster->topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST)
		create.pTessellationState = &tessellation;
	create.pViewportState = &viewport;
	create.pRasterizationState = &rasterization;
	create.pMultisampleState = &multisample;
	create.pDepthStencilState = &depth;
	create.pColorBlendState = &blend;
	create.pDynamicState = &dynamic;
	create.layout = state->program->layout;
	create.renderPass = target->pass;
	result = vkCreateGraphicsPipelines(state->device, VK_NULL_HANDLE, 1U, &create, NULL, &entry->pipeline);
	if (result != VK_SUCCESS) {
		gles_report("vkCreateGraphicsPipelines", (int)result);
		free(entry);
		return VK_NULL_HANDLE;
	}

	/* Succeeded: kept for the next draw with the same key. */
	entry->key = key;
	entry->next = state->pipelines;
	state->pipelines = entry;
	return entry->pipeline;
}

/*
 * Finds the buffer range each named uniform block of the current program
 * reads (the one bound to the block's binding point, or its whole buffer
 * from the offset), brings the buffer's device copy up to date, and
 * describes it.  Returns 0, or -1 with the error recorded when a block's
 * binding point has no buffer, or a range smaller than the block.
 */
int
gles_draw_blocks(
	struct zegl_context *context,
	struct gles_state *state,
	VkDescriptorBufferInfo *blocks)
{
	struct gles_program *program;
	struct gles_block *block;
	struct gles_buffer_range *range;
	struct gles_buffer *buffer;
	size_t available;
	size_t length;
	unsigned index;
	int status;

	/* Each block (a binding no stage reads has no descriptor). */
	program = state->program;
	memset(blocks, 0, GLES_NAMED_BLOCKS * sizeof(*blocks));
	for (index = 0U; index < program->block_count; index++) {
		block = &program->blocks[index];
		if (block->stages == 0U)
			continue;

		/* The buffer bound to its binding point. */
		range = &state->uniform_ranges[block->buffer_binding];
		buffer = range->buffer;
		if (buffer == NULL) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* One the application has mapped is not read. */
		if (buffer->map_active) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* The range: the bound size, or the rest of the buffer, within what the buffer has. */
		available = 0U;
		if (range->offset < buffer->size)
			available = buffer->size - range->offset;
		length = available;
		if (range->size != 0U && range->size < available)
			length = range->size;

		/* A range the block does not fit in is an error. */
		if (length == 0U || length < block->size) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* The device reads at most its largest uniform buffer range. */
		if (length > state->limits.maxUniformBufferRange)
			length = state->limits.maxUniformBufferRange;

		/*
		 * The buffer's device copy, up to date; the frame's use of it
		 * keeps a later change from writing it in place.
		 */
		status = gles_buffer_sync(state, buffer);
		if (status != 0) {
			gles_error(context, GL_OUT_OF_MEMORY);
			return -1;
		}

		/* This frame reads it. */
		buffer->used = state->frame;

		/* The descriptor's range. */
		blocks[index].buffer = buffer->buffer;
		blocks[index].offset = range->offset;
		blocks[index].range = length;
	}

	/* Succeeded: every block has its range. */
	return 0;
}

/*
 * Writes the built-in uniforms a program's stages read into its uniform
 * block (ws068-p004): gl_ZedFragment, which turns gl_FragCoord.y into
 * height - y on framebuffer 0 (drawn upside down, in Vulkan's rows) and
 * gl_PointCoord.t into 1 - t on a framebuffer object (drawn in GL's rows),
 * and gl_DepthRange from glDepthRangef.  A dispatch has no target.
 */
static void
draw_builtin_uniforms(
	struct gles_state *state,
	struct gles_program *program,
	const struct gles_target *target)
{
	float turn[4];
	float range[3];
	unsigned index;

	/* No block, nothing to write. */
	if (program->uniform_data == NULL)
		return;

	/* The directions: (a, b) for y, (c, d) for t. */
	if (program->zed_fragment >= 0 && target != NULL) {
		turn[0] = 0.0f;
		turn[1] = 1.0f;
		turn[2] = 1.0f;
		turn[3] = -1.0f;
		if (target->flip) {
			turn[0] = (float)target->extent.height;
			turn[1] = -1.0f;
			turn[2] = 0.0f;
			turn[3] = 1.0f;
		}

		/* Into the block. */
		memcpy(program->uniform_data + program->zed_fragment, turn, sizeof(turn));
	}

	/* The subroutine each subroutine uniform location selects (desktop GL 4.0). */
	gles_subroutines_write(state, program);

	/* The depth range's near, far and diff. */
	range[0] = state->depth_near;
	range[1] = state->depth_far;
	range[2] = state->depth_far - state->depth_near;
	for (index = 0U; index < 3U; index++) {
		if (program->depth_range[index] >= 0)
			memcpy(program->uniform_data + program->depth_range[index], &range[index], sizeof(range[index]));
	}
}

/*
 * Returns a descriptor set of a layout for the frame being recorded, from
 * the first pool with room that no frame in flight uses, else from a new
 * pool; VK_NULL_HANDLE when there is no memory.
 */
VkDescriptorSet
gles_descriptor_set(
	struct gles_state *state,
	VkDescriptorSetLayout layout)
{
	VkDescriptorPoolSize sizes[6];
	VkDescriptorPoolCreateInfo create;
	VkDescriptorSetAllocateInfo allocate;
	struct gles_pool *pool;
	VkDescriptorSet set;
	VkResult result;

	/* The first pool with room that no frame in flight uses (ws068-p009), else a new one. */
	set = VK_NULL_HANDLE;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorSetCount = 1U;
	allocate.pSetLayouts = &layout;
	result = VK_ERROR_OUT_OF_POOL_MEMORY;
	for (pool = state->pools; pool != NULL; pool = pool->next) {
		if (pool->frame != state->frame && pool->frame > state->done)
			continue;
		allocate.descriptorPool = pool->pool;
		result = vkAllocateDescriptorSets(state->device, &allocate, &set);
		if (result == VK_SUCCESS)
			break;
	}

	/* No room: a new pool at the front. */
	if (result != VK_SUCCESS) {
		pool = calloc(1U, sizeof(*pool));
		if (pool == NULL)
			return VK_NULL_HANDLE;
		sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		sizes[0].descriptorCount = DRAW_POOL_SETS;
		sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		sizes[1].descriptorCount = DRAW_POOL_SETS * GLES_UNITS;
		sizes[2].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		sizes[2].descriptorCount = DRAW_POOL_SETS * GLES_NAMED_BLOCKS;
		sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		sizes[3].descriptorCount = DRAW_POOL_SETS * (1U + GLES_STORAGE_BINDINGS);
		sizes[4].type = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
		sizes[4].descriptorCount = DRAW_POOL_SETS * GLES_UNITS;
		sizes[5].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		sizes[5].descriptorCount = DRAW_POOL_SETS * GLES_IMAGE_UNITS;
		memset(&create, 0, sizeof(create));
		create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
		create.maxSets = DRAW_POOL_SETS;
		create.poolSizeCount = 5U;
		if (state->image_units != 0U)
			create.poolSizeCount = 6U;
		create.pPoolSizes = sizes;
		result = vkCreateDescriptorPool(state->device, &create, NULL, &pool->pool);
		if (result != VK_SUCCESS) {
			free(pool);
			return VK_NULL_HANDLE;
		}

		/* The pool goes to the front of the list. */
		pool->next = state->pools;
		state->pools = pool;
		allocate.descriptorPool = pool->pool;
		result = vkAllocateDescriptorSets(state->device, &allocate, &set);
		if (result != VK_SUCCESS)
			return VK_NULL_HANDLE;
	}

	/* The pool serves the frame being recorded. */
	pool->frame = state->frame;

	/* Succeeded: the set. */
	return set;
}

/*
 * Returns a descriptor set for the current program: its uniform block
 * (dynamic: the offset of this draw's copy in the stream is returned in
 * *offset), each sampler's texture (black when the unit has none that
 * can be sampled), the named blocks' buffer ranges, a draw's capture
 * buffer (NULL: none), a dispatch's shader storage blocks' ranges (by
 * the program's blocks; NULL: none, ws101-p009) and its image uniforms'
 * storage image views (by the program's images; NULL: none).  A draw with the same
 * program, stream buffer, textures and ranges as the one before reuses
 * its set.  VK_NULL_HANDLE when there is no memory.
 */
VkDescriptorSet
gles_draw_descriptors(
	struct gles_state *state,
	const struct gles_target *target,
	const VkDescriptorBufferInfo *blocks,
	const VkDescriptorBufferInfo *capture,
	const VkDescriptorBufferInfo *storages,
	const VkDescriptorImageInfo *storage_images,
	uint32_t *offset)
{
	VkWriteDescriptorSet writes[GLES_UNITS + 2U + GLES_NAMED_BLOCKS + GLES_STORAGE_BINDINGS + GLES_IMAGE_UNITS];
	VkDescriptorBufferInfo block;
	VkDescriptorBufferInfo named[GLES_NAMED_BLOCKS];
	VkDescriptorImageInfo images[GLES_UNITS];
	VkBufferView texel_views[GLES_UNITS];
	uint32_t bindings[GLES_UNITS];
	uint32_t elements[GLES_UNITS];
	uint32_t element;
	uint32_t named_count;
	unsigned other;
	struct gles_set_cache *cache;
	struct gles_program *program;
	struct gles_texture *texture;
	const struct gles_sampling *sampling;
	VkDescriptorSet set;
	VkDeviceSize place;
	void *data;
	uint32_t count;
	uint32_t samplers;
	VkFormat unmade;
	unsigned index;
	int status;
	int unit;
	unsigned shape;
	unsigned kind;
	int same;
	int differs;
	VkImageView view;
	struct gles_sampling stencil_sampling;
	int reads_stencil;

	/* This draw's copy of the uniform block, with the built-in uniforms of its target and depth range (ws068-p004). */
	program = state->program;
	cache = &state->set_cache;
	*offset = 0U;
	memset(&block, 0, sizeof(block));
	draw_builtin_uniforms(state, program, target);
	if (program->uniform_data != NULL) {
		data = gles_stream(state, program->uniform_size, (size_t)state->limits.minUniformBufferOffsetAlignment,
				   &block.buffer, &place);
		if (data == NULL)
			return VK_NULL_HANDLE;
		memcpy(data, program->uniform_data, program->uniform_size);
		*offset = (uint32_t)place;
		block.range = program->uniform_size;
	}

	/* Each sampler's texture, up to date, with its sampler (a buffer texture's view of its texels). */
	samplers = 0U;
	memset(images, 0, sizeof(images));
	memset(texel_views, 0, sizeof(texel_views));
	for (index = 0U; index < program->uniform_count && samplers < GLES_UNITS; index++) {
		if (!program->uniforms[index].sampler)
			continue;
		kind = draw_sampler_kind(program->uniforms[index].type);

		/* Each element of an array of samplers on its own unit (ws068-p004). */
		for (element = 0U; element < (uint32_t)program->uniforms[index].size && samplers < GLES_UNITS; element++) {
			unit = program->uniforms[index].units[element];
			shape = draw_sampler_shape(program->uniforms[index].type);

			/* A buffer texture: the view of its buffer's texels (zeros without one). */
			if (shape == GLES_SHAPE_BUFFER) {
				texture = NULL;
				if (unit >= 0 && (unsigned)unit < GLES_UNITS)
					texture = state->buffer_units[unit];
				texel_views[samplers] = gles_texture_buffer_view(state, texture, kind);
				if (texel_views[samplers] == VK_NULL_HANDLE)
					return VK_NULL_HANDLE;
				bindings[samplers] = program->uniforms[index].binding;
				elements[samplers] = element;
				samplers++;
				continue;
			}

			/* The unit's texture of the sampler's target, and the unit's sampler object's sampling (NULL: the texture's own). */
			texture = NULL;
			sampling = NULL;
			if (unit >= 0 && (unsigned)unit < GLES_UNITS) {
				texture = state->units[unit];
				if (shape == GLES_SHAPE_CUBE)
					texture = state->cube_units[unit];
				if (shape == GLES_SHAPE_3D)
					texture = state->volume_units[unit];
				if (shape == GLES_SHAPE_ARRAY)
					texture = state->array_units[unit];
				if (shape == GLES_SHAPE_RECT)
					texture = state->rect_units[unit];
				if (shape == GLES_SHAPE_MS)
					texture = state->ms_units[unit];
				if (shape == GLES_SHAPE_CUBE_ARRAY)
					texture = state->cube_array_units[unit];
				if (state->unit_samplers[unit] != NULL)
					sampling = &state->unit_samplers[unit]->sampling;
			}

			/* One that cannot be sampled so, or holds texels of another kind than the sampler reads, reads as black (a rectangle's as a 2D texture's). */
			status = gles_texture_complete(texture, sampling);
			if (status)
				status = draw_texture_matches(texture, kind);
			if (!status && shape == GLES_SHAPE_RECT)
				shape = GLES_SHAPE_2D;
			if (!status && shape == GLES_SHAPE_MS) {
				texture = gles_texture_black_ms(state, kind);
				sampling = NULL;
			} else if (!status) {
				texture = gles_texture_black(state, shape, kind);
				sampling = NULL;
			}

			/* A multisample sampler reads a multisample texture only. */
			if (shape == GLES_SHAPE_MS && texture != NULL && texture->samples <= 1U)
				texture = gles_texture_black_ms(state, kind);

			/* The texture's image, up to date. */
			if (texture == NULL)
				return VK_NULL_HANDLE;
			status = gles_texture_sync(state, texture);

			/*
			 * One whose image the device does not make (or has no memory
			 * for) failed its specification with GL_OUT_OF_MEMORY and a
			 * report; the draw reads it as black, as an incomplete one,
			 * and fails with the same error.
			 */
			if (status != 0) {
				unmade = VK_FORMAT_UNDEFINED;
				if (texture->base_level >= 0 &&
				    texture->base_level < (GLint)GLES_LEVELS &&
				    texture->levels[texture->base_level].format != NULL)
					unmade = texture->levels[texture->base_level].format->vk;
				gles_image_unmade(unmade, "a sampled texture");
				gles_error(gles_context(), GL_OUT_OF_MEMORY);
				if (shape == GLES_SHAPE_MS)
					texture = gles_texture_black_ms(state, kind);
				else
					texture = gles_texture_black(state, shape, kind);
				sampling = NULL;
				if (texture == NULL)
					return VK_NULL_HANDLE;
				status = gles_texture_sync(state, texture);
			}
			if (status != 0)
				return VK_NULL_HANDLE;

			/* An image the device only stores (an image unit's format it does not sample) reads as black. */
			if (!texture->sampled) {
				texture = gles_texture_black(state, shape, kind);
				sampling = NULL;
				if (texture == NULL)
					return VK_NULL_HANDLE;
				status = gles_texture_sync(state, texture);
				if (status != 0)
					return VK_NULL_HANDLE;
			}
			gles_texture_used(state, texture);

			/* A memory object's image is taken before it is sampled (a draw took it before its pass). */
			status = gles_memory_acquire(state->context, texture);
			if (status != 0)
				return VK_NULL_HANDLE;

			/* A stencil index is read through the stencil aspect's view, never compared (OpenGL ES 3.1 section 8.19.1). */
			view = texture->view;
			reads_stencil = gles_texture_reads_stencil(texture);
			if (reads_stencil) {
				view = gles_texture_stencil_view(state, texture);
				stencil_sampling = texture->sampling;
				if (sampling != NULL)
					stencil_sampling = *sampling;
				stencil_sampling.compare_mode = GL_NONE;
				sampling = &stencil_sampling;
			}
			if (view == VK_NULL_HANDLE)
				return VK_NULL_HANDLE;

			/* The image and its sampler. */
			images[samplers].sampler = gles_sampler_get(state, texture, sampling);
			images[samplers].imageView = view;
			images[samplers].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			if (texture->general)
				images[samplers].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			bindings[samplers] = program->uniforms[index].binding;
			elements[samplers] = element;
			if (images[samplers].sampler == VK_NULL_HANDLE)
				return VK_NULL_HANDLE;
			samplers++;
		}
	}

	/* The set of the draw before, when it describes the same things. */
	same = 0;
	if (cache->set != VK_NULL_HANDLE && cache->program == program->serial && cache->block == block.buffer &&
	    cache->count == samplers)
		same = 1;
	differs = 0;
	if (same && samplers != 0U)
		differs = memcmp(cache->images, images, samplers * sizeof(images[0]));
	if (differs != 0)
		same = 0;

	/* And the same buffer textures' views. */
	differs = 0;
	if (same && samplers != 0U)
		differs = memcmp(cache->texel_views, texel_views, samplers * sizeof(texel_views[0]));
	if (differs != 0)
		same = 0;

	/* The same blocks' ranges too; a draw's capture buffer and a dispatch's storage buffers are their own. */
	differs = 0;
	if (same && program->block_count != 0U)
		differs = memcmp(cache->blocks, blocks, program->block_count * sizeof(blocks[0]));
	if (differs != 0 || capture != NULL || storages != NULL || storage_images != NULL)
		same = 0;
	if (same)
		return cache->set;

	/* A set of the program's layout from the frame's pools. */
	set = gles_descriptor_set(state, program->set_layout);
	if (set == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	/* The uniform block (its offset is the draw's dynamic offset). */
	count = 0U;
	memset(writes, 0, sizeof(writes));
	if (program->uniform_data != NULL) {
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = set;
		writes[count].dstBinding = program->uniform_binding;
		writes[count].descriptorCount = 1U;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		writes[count].pBufferInfo = &block;
		count++;
	}

	/* The samplers (a buffer texture's texels as a texel buffer). */
	for (index = 0U; index < samplers; index++) {
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = set;
		writes[count].dstBinding = bindings[index];
		writes[count].dstArrayElement = elements[index];
		writes[count].descriptorCount = 1U;
		if (texel_views[index] != VK_NULL_HANDLE) {
			writes[count].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
			writes[count].pTexelBufferView = &texel_views[index];
		} else {
			writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			writes[count].pImageInfo = &images[index];
		}

		/* Counted. */
		count++;
	}

	/* The capture buffer (transform feedback). */
	if (capture != NULL) {
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = set;
		writes[count].dstBinding = GLES_CAPTURE_BINDING;
		writes[count].descriptorCount = 1U;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = capture;
		count++;
	}

	/*
	 * The named blocks' ranges, a write a binding (the blocks are in order
	 * of binding and element): an array of blocks' every descriptor, an
	 * element the code does not read taking its first listed element's
	 * range (Vulkan wants every descriptor of the array valid).
	 */
	named_count = 0U;
	for (index = 0U; index < program->block_count; index++) {
		if (program->blocks[index].stages == 0U)
			continue;
		if (index > 0U && program->blocks[index - 1U].binding == program->blocks[index].binding)
			continue;
		if (named_count + program->blocks[index].count > GLES_NAMED_BLOCKS)
			return VK_NULL_HANDLE;

		/* Each element's range: its block's, else the first listed element's. */
		for (element = 0U; element < program->blocks[index].count; element++) {
			named[named_count + element] = blocks[index];
			for (other = index; other < program->block_count; other++) {
				if (program->blocks[other].binding != program->blocks[index].binding)
					break;
				if (program->blocks[other].element == element)
					named[named_count + element] = blocks[other];
			}
		}

		/* The binding's write. */
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = set;
		writes[count].dstBinding = program->blocks[index].binding;
		writes[count].descriptorCount = program->blocks[index].count;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		writes[count].pBufferInfo = &named[named_count];
		named_count += program->blocks[index].count;
		count++;
	}

	/* A dispatch's shader storage blocks' ranges (ws101-p009), by the program's blocks. */
	for (index = 0U; storages != NULL && index < program->storage_count; index++) {
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = set;
		writes[count].dstBinding = GLES_STORAGE_FIRST_BINDING + program->storages[index].binding;
		writes[count].descriptorCount = 1U;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[count].pBufferInfo = &storages[index];
		count++;
	}

	/* A dispatch's image uniforms' storage images, by the program's images (an array's at its element of its binding). */
	for (index = 0U; storage_images != NULL && index < program->image_count; index++) {
		writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[count].dstSet = set;
		writes[count].dstBinding = program->images[index].binding;
		writes[count].dstArrayElement = program->images[index].element;
		writes[count].descriptorCount = 1U;
		writes[count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[count].pImageInfo = &storage_images[index];
		count++;
	}

	/* Written. */
	if (count != 0U)
		vkUpdateDescriptorSets(state->device, count, writes, 0U, NULL);

	/* Succeeded: the set, kept for the next draw like this one. */
	cache->set = set;
	cache->program = program->serial;
	cache->block = block.buffer;
	cache->count = samplers;
	memcpy(cache->images, images, sizeof(images));
	memcpy(cache->texel_views, texel_views, sizeof(texel_views));
	cache->block_count = program->block_count;
	memcpy(cache->blocks, blocks, GLES_NAMED_BLOCKS * sizeof(blocks[0]));
	return set;
}

/* Sets an attribute's current value from four integers' bits of a type (GL_INT or GL_UNSIGNED_INT). */
static void
draw_vertex_attrib_integer(
	GLuint index,
	GLenum type,
	const uint32_t *values)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state and an attribute. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (index >= GLES_ATTRIBS) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* The integers' bits, kept where the floats would be, and their type. */
	memcpy(state->attribs[index].value, values, 4U * sizeof(uint32_t));
	state->attribs[index].value_type = type;
}

/*
 * Records the dynamic state: viewport (GL's, turned over), scissor, line
 * width, depth bias, blend colour, stencil values.  What the same context
 * recorded last into the same recording is not recorded again.
 */
static void
draw_dynamic(
	struct gles_state *state,
	struct zegl_context *context,
	const struct gles_target *target)
{
	struct gles_dynamic *kept;
	const struct gles_state *owner;
	VkViewport viewport;
	VkRect2D scissor;
	float width;
	float height;
	uint32_t compare;
	uint32_t write;
	uint32_t reference;
	unsigned face;
	int fresh;
	int differs;

	/* What is kept holds only when this context recorded last, into this recording. */
	kept = &state->dynamic;
	owner = atomic_load(&draw_dynamic_owner);
	fresh = 0;
	if (owner != state ||
	    kept->surface != target->surface ||
	    kept->command != target->command ||
	    kept->submits != target->surface->submits)
		fresh = 1;

	/* Otherwise everything is recorded, and this context's is what the recording holds from here. */
	if (fresh) {
		memset(kept, 0, sizeof(*kept));
		kept->surface = target->surface;
		kept->command = target->command;
		kept->submits = target->surface->submits;
		atomic_store(&draw_dynamic_owner, state);
	}

	/* The viewport, from the top of a window (a zero size is made one pixel so Vulkan takes it). */
	width = (float)context->gles.viewport[2];
	height = (float)context->gles.viewport[3];
	if (width < 1.0f)
		width = 1.0f;
	if (height < 1.0f)
		height = 1.0f;
	viewport.x = (float)context->gles.viewport[0];
	viewport.y = (float)context->gles.viewport[1];
	if (target->flip)
		viewport.y = (float)target->extent.height - (float)context->gles.viewport[1] - height;
	viewport.width = width;
	viewport.height = height;
	viewport.minDepth = state->depth_near;
	viewport.maxDepth = state->depth_far;
	differs = memcmp(&viewport, &kept->viewport, sizeof(viewport));
	if (fresh || differs) {
		vkCmdSetViewport(target->command, 0U, 1U, &viewport);
		kept->viewport = viewport;
	}

	/* The scissor box, or the whole surface. */
	scissor = draw_scissor_rect(state, target);
	differs = memcmp(&scissor, &kept->scissor, sizeof(scissor));
	if (fresh || differs) {
		vkCmdSetScissor(target->command, 0U, 1U, &scissor);
		kept->scissor = scissor;
	}

	/* Lines are one pixel wide (the device is made without wide lines), which never changes. */
	if (fresh)
		vkCmdSetLineWidth(target->command, 1.0f);

	/* The polygon offset. */
	if (fresh || state->polygon_units != kept->bias_units || state->polygon_factor != kept->bias_factor) {
		vkCmdSetDepthBias(target->command, state->polygon_units, 0.0f, state->polygon_factor);
		kept->bias_units = state->polygon_units;
		kept->bias_factor = state->polygon_factor;
	}

	/* A discarding pipeline has no fragment state, so none of it is set (the next draw that rasterizes sets it). */
	if (state->rasterizer_discard)
		return;

	/* The blend colour. */
	differs = memcmp(state->blend_color, kept->blend, sizeof(kept->blend));
	if (!kept->fragments || differs) {
		vkCmdSetBlendConstants(target->command, state->blend_color);
		memcpy(kept->blend, state->blend_color, sizeof(kept->blend));
	}

	/* The stencil values of both faces. */
	for (face = 0U; face < 2U; face++) {
		compare = state->stencil_value_mask[face];
		write = state->stencil_write_mask[face];
		reference = (uint32_t)state->stencil_ref[face];
		if (!kept->fragments || compare != kept->compare[face])
			vkCmdSetStencilCompareMask(target->command, draw_stencil_faces[face], compare);
		if (!kept->fragments || write != kept->write[face])
			vkCmdSetStencilWriteMask(target->command, draw_stencil_faces[face], write);
		if (!kept->fragments || (GLint)reference != kept->reference[face])
			vkCmdSetStencilReference(target->command, draw_stencil_faces[face], reference);
		kept->compare[face] = compare;
		kept->write[face] = write;
		kept->reference[face] = (GLint)reference;
	}
	kept->fragments = 1;
}

/*
 * Forgets what the draws recorded of the dynamic state: the next draw of any
 * context records all of it.  Called when another pass begins and after
 * commands other than a draw's set dynamic state.
 */
void
gles_dynamic_forget(void)
{
	/* No context recorded last. */
	atomic_store(&draw_dynamic_owner, NULL);
}

/*
 * Clears one buffer of the draw framebuffer to a value (glClearBuffer*):
 * the colour attachment draw buffer drawbuffer writes (GL_COLOR), or the
 * aspects of the depth and stencil buffer (drawbuffer 0), through its
 * write mask and inside the scissor box when the test is on; a buffer of
 * GL_INVALID_ENUM is an error of that name.
 */
static void
draw_clear_buffer(
	GLenum buffer,
	GLint drawbuffer,
	const VkClearValue *value,
	VkImageAspectFlags aspects)
{
	struct zegl_context *context;
	struct gles_state *state;
	struct gles_target target;
	int status;

	/* A context with its state, and a buffer of the call's kind. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;
	if (buffer == GL_INVALID_ENUM) {
		gles_error(context, GL_INVALID_ENUM);
		return;
	}

	/* A draw buffer there is (the depth and stencil buffer is draw buffer 0). */
	if (drawbuffer < 0 ||
	    (buffer == GL_COLOR && drawbuffer >= (GLint)state->color_attachments) ||
	    (buffer != GL_COLOR && drawbuffer != 0)) {
		gles_error(context, GL_INVALID_VALUE);
		return;
	}

	/* Discarded rasterization clears nothing, nor does a conditional rendering whose query saw nothing. */
	if (state->rasterizer_discard || state->conditional_skip)
		return;

	/* The target's pass. */
	status = gles_target_open(context, state, NULL, &target);
	if (status != 0)
		return;

	/* The colour attachment the draw buffer writes, or the depth and stencil aspects. */
	if (buffer == GL_COLOR) {
		draw_clear_color(context, state, &target, (unsigned)drawbuffer, value);
	} else {
		draw_clear_depth(context, state, &target, aspects, value);
	}
}

/* Returns the channels a colour attachment's format has, as four bits (red first); for the surface's own, those of its config. */
static uint32_t
draw_channels_kept(
	const struct gles_target *target,
	unsigned index)
{
	const struct gles_format *format;

	/* The surface's image, which keeps four channels for a config without alpha too. */
	if (target->fbo == NULL && target->surface->config->alpha == 0)
		return 7U;
	if (target->fbo == NULL)
		return 15U;

	/* An attachment the object does not have. */
	format = target->fbo->color_formats[index];
	if (format == NULL)
		return 15U;

	/* The base format names the channels; the others are only there in the image that keeps it. */
	switch (format->base) {
	case GL_RED:
	case GL_RED_INTEGER:
		return 1U;
	case GL_RG:
	case GL_RG_INTEGER:
		return 3U;
	case GL_RGB:
	case GL_RGB_INTEGER:
		return 7U;
	default:
		break;
	}

	/* RGBA and the others. */
	return 15U;
}

/*
 * Reports whether a glClear at a surface's frame start may be the first
 * pass's own load operation, which clears the whole colour, depth and
 * stencil images: nothing the surface keeps may be left alone by the
 * mask, the masks or the scissor box.
 */
static int
draw_clear_whole(
	const struct gles_state *state,
	const struct zegl_surface *surface,
	GLbitfield mask)
{
	uint32_t channels;

	/* A framebuffer object's pass has no clear of its own. */
	if (state->framebuffer != 0U)
		return 0;

	/* Nor is the colour cleared without a back buffer to draw into. */
	if (state->default_draw_buffer != GL_BACK)
		return 0;

	/* A frame that has had a pass keeps what it drew. */
	if (surface->passes != 0U)
		return 0;

	/* A scissor box keeps what is outside it. */
	if (state->scissor_test)
		return 0;

	/* A call without the colour keeps the colour. */
	if ((mask & GL_COLOR_BUFFER_BIT) == 0U)
		return 0;

	/* So does a colour mask with a channel off. */
	channels = draw_channels(state, 0U);
	if (channels != 15U)
		return 0;

	/* A window's depth and stencil are undefined at a frame's start; a pbuffer keeps them. */
	if (surface->kind != EGL_PBUFFER_BIT)
		return 1;

	/* A pbuffer without a depth buffer keeps only its colour. */
	if (surface->depth_format == VK_FORMAT_UNDEFINED)
		return 1;

	/* The pbuffer's depth must be in the call. */
	if ((mask & GL_DEPTH_BUFFER_BIT) == 0U)
		return 0;

	/* And written. */
	if (!state->depth_mask)
		return 0;

	/* A depth buffer without stencil has nothing more to keep. */
	if ((surface->depth_aspects & VK_IMAGE_ASPECT_STENCIL_BIT) == 0U)
		return 1;

	/* The stencil must be in the call. */
	if ((mask & GL_STENCIL_BUFFER_BIT) == 0U)
		return 0;

	/* And every bit of it written. */
	if ((state->stencil_write_mask[0] & 0xffU) != 0xffU)
		return 0;

	/* Succeeded: the load operation clears no more than the call does. */
	return 1;
}

/* Returns the program a masked clear of a kind (GLES_CLEAR_*) and colour attachment draws with, making it the first time; NULL when it cannot be made. */
static struct gles_program *
draw_clear_program(
	struct gles_state *state,
	unsigned kind,
	unsigned index)
{
	static const char *const types[] = { "vec4", "ivec4", "uvec4" };
	char source[192];
	const char *fragment_source;

	/* One made before. */
	if (state->clear_programs[kind][index] != NULL)
		return state->clear_programs[kind][index];

	/* The colour's fragment shader writes the value's type at the attachment's location; the stencil's writes nothing. */
	fragment_source = draw_clear_stencil_source;
	if (kind != GLES_CLEAR_STENCIL) {
		(void)snprintf(source, sizeof(source), draw_clear_color_format, types[kind], index, types[kind]);
		fragment_source = source;
	}

	/* Linked and kept until the context goes. */
	state->clear_programs[kind][index] = gles_program_internal(state, draw_clear_vertex_source, fragment_source);

	/* Succeeded: the program, or NULL. */
	return state->clear_programs[kind][index];
}

/*
 * Clears what a write mask lets through by drawing one triangle over the
 * target (inside the scissor box) with the library's own program: the
 * channels of colour attachment index, or with GLES_CLEAR_STENCIL the
 * front stencil mask's bits.  A clear is no draw: no test but the
 * scissor's touches it and no query counts it, and the draw after it has
 * the state it had.  Returns 0 when it is done (or an error recorded), or
 * -1 when the target cannot be drawn so and the caller clears it whole.
 */
static int
draw_clear_masked(
	struct zegl_context *context,
	struct gles_state *state,
	const struct gles_target *target,
	unsigned kind,
	unsigned index,
	uint32_t channels,
	const VkClearValue *value)
{
	struct gles_program *program;
	struct gles_program *kept;
	struct gles_raster raster;
	struct gles_vertex_layout layout;
	VkDescriptorBufferInfo blocks[GLES_NAMED_BLOCKS];
	VkPipeline pipeline;
	VkDescriptorSet set;
	VkViewport viewport;
	VkRect2D scissor;
	uint32_t dynamic_offset;
	uint32_t dynamic_count;
	unsigned face;

	/* One triangle reaches only a layered framebuffer object's first layer. */
	if (target->layers > 1U) {
		gles_report("a masked clear of a layered framebuffer (every channel and bit is cleared)", -1);
		return -1;
	}

	/* Without independentBlend every attachment has the same mask, so one cannot be written alone. */
	if (kind != GLES_CLEAR_STENCIL && target->color_count > 1U && !state->display->features.independentBlend) {
		gles_report("a masked clear of one of several colour attachments on a device without independentBlend (every channel is cleared)", -1);
		return -1;
	}

	/* Nothing inside the scissor box. */
	scissor = draw_scissor_rect(state, target);
	if (scissor.extent.width == 0U || scissor.extent.height == 0U)
		return 0;

	/* The program. */
	program = draw_clear_program(state, kind, index);
	if (program == NULL) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return 0;
	}

	/* A colour's value, its bits as they are (integers too), in the program's one uniform. */
	if (kind != GLES_CLEAR_STENCIL)
		memcpy(program->uniform_data + program->uniforms[0].offset, &value->color, 16U);

	/* The fixed-function state: only the write masks, none of the application's tests, culling or blending. */
	memset(&raster, 0, sizeof(raster));
	raster.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	raster.color_count = target->color_count;
	raster.color_mask = channels << (index * 4U);
	raster.front_face = GL_CCW;
	raster.sample_mask = 0xffffffffU;

	/* A stencil clear replaces what is there, on both faces, with the reference. */
	if (kind == GLES_CLEAR_STENCIL) {
		raster.stencil_test = 1U;
		for (face = 0U; face < 2U; face++) {
			raster.stencil_func[face] = GL_ALWAYS;
			raster.stencil_fail[face] = GL_REPLACE;
			raster.stencil_zfail[face] = GL_REPLACE;
			raster.stencil_zpass[face] = GL_REPLACE;
		}
	}

	/* No vertex data and no named block. */
	memset(&layout, 0, sizeof(layout));
	memset(blocks, 0, sizeof(blocks));

	/* The pipeline and the descriptors of the program, in its place only meanwhile. */
	kept = state->program;
	state->program = program;
	set = VK_NULL_HANDLE;
	pipeline = draw_pipeline(state, target, &raster, &layout);
	if (pipeline != VK_NULL_HANDLE)
		set = gles_draw_descriptors(state, target, blocks, NULL, NULL, NULL, &dynamic_offset);
	state->program = kept;
	if (set == VK_NULL_HANDLE) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return 0;
	}

	/* An occlusion query does not count a clear (the next draw opens its next segment). */
	gles_queries_suspend(state);

	/* The pipeline with the usual dynamic state, but the viewport over the whole target. */
	vkCmdBindPipeline(target->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	draw_dynamic(state, context, target);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)target->extent.width;
	viewport.height = (float)target->extent.height;
	viewport.maxDepth = 1.0f;
	vkCmdSetViewport(target->command, 0U, 1U, &viewport);

	/* The stencil value written through the front mask (the back one does not mask a clear). */
	if (kind == GLES_CLEAR_STENCIL) {
		vkCmdSetStencilCompareMask(target->command, VK_STENCIL_FACE_FRONT_AND_BACK, 0xffU);
		vkCmdSetStencilWriteMask(target->command, VK_STENCIL_FACE_FRONT_AND_BACK, state->stencil_write_mask[0] & 0xffU);
		vkCmdSetStencilReference(target->command, VK_STENCIL_FACE_FRONT_AND_BACK, value->depthStencil.stencil);
	}

	/* Those are not the application's state: the next draw records its own. */
	gles_dynamic_forget();

	/* The triangle. */
	dynamic_count = 0U;
	if (program->uniform_data != NULL)
		dynamic_count = 1U;
	vkCmdBindDescriptorSets(target->command, VK_PIPELINE_BIND_POINT_GRAPHICS, program->layout, 0U, 1U, &set, dynamic_count,
				&dynamic_offset);
	vkCmdDraw(target->command, 3U, 1U, 0U, 0U);

	/* Succeeded: what the mask lets through is cleared. */
	return 0;
}

/* Clamps each channel of a clear colour to [0, 1], as a normalized buffer takes it (0 for a channel that is not a number). */
static void
draw_clear_clamp(
	VkClearValue *value)
{
	float *channels;
	unsigned index;

	/* Each channel. */
	channels = value->color.float32;
	for (index = 0U; index < 4U; index++) {
		if (!(channels[index] > 0.0f))
			channels[index] = 0.0f;
		if (channels[index] > 1.0f)
			channels[index] = 1.0f;
	}
}

/* Clears an attachment over the scissor box or the whole target, every channel and bit of it. */
static void
draw_clear_attachment(
	struct gles_state *state,
	const struct gles_target *target,
	const VkClearAttachment *attachment)
{
	VkClearRect rect;

	/* The box. */
	memset(&rect, 0, sizeof(rect));
	rect.rect = draw_scissor_rect(state, target);
	rect.layerCount = target->layers;
	if (rect.rect.extent.width == 0U || rect.rect.extent.height == 0U)
		return;

	/* The command, which no write mask touches. */
	vkCmdClearAttachments(target->command, 1U, attachment, 1U, &rect);
}

/*
 * Clears colour attachment index to a value (of the attachment's type)
 * through its draw buffer's colour mask, when a draw buffer writes it.
 */
static void
draw_clear_color(
	struct zegl_context *context,
	struct gles_state *state,
	const struct gles_target *target,
	unsigned index,
	const VkClearValue *value)
{
	VkClearAttachment attachment;
	VkClearValue color;
	uint32_t channels;
	uint32_t kept;
	uint32_t written;
	unsigned kind;
	unsigned program_kind;
	int status;

	/* Not an attachment no draw buffer writes, or one whose colour mask writes none of its channels. */
	if ((target->draw_mask & (1U << index)) == 0U)
		return;
	kept = draw_channels_kept(target, index);
	channels = draw_channels(state, index);
	written = channels & kept;
	if (written == 0U)
		return;

	/* The value: a normalized format takes it clamped, a float or integer one as it is. */
	color = *value;
	kind = GLES_TEXEL_NORM;
	if (target->fbo != NULL)
		kind = target->fbo->color_formats[index]->kind;
	if (kind == GLES_TEXEL_NORM)
		draw_clear_clamp(&color);

	/* A format without alpha is kept with an alpha that stays 1. */
	if ((kept & 8U) == 0U) {
		if ((target->integer_mask & (1U << index)) != 0U) {
			color.color.int32[3] = 1;
		} else {
			color.color.float32[3] = 1.0f;
		}
	}

	/* The mask keeps a channel of the format: drawn, with a fragment shader of the attachment's type. */
	if (written != kept) {
		program_kind = GLES_CLEAR_FLOAT;
		if (kind == GLES_TEXEL_INT) {
			program_kind = GLES_CLEAR_INT;
		} else if (kind == GLES_TEXEL_UINT) {
			program_kind = GLES_CLEAR_UINT;
		}

		/* Done, unless the target cannot be drawn so. */
		status = draw_clear_masked(context, state, target, program_kind, index, channels, &color);
		if (status == 0)
			return;
	}

	/* Every channel the format has. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	attachment.colorAttachment = index;
	attachment.clearValue = color;
	draw_clear_attachment(state, target, &attachment);
}

/*
 * Clears the depth and stencil aspects asked for that the target has,
 * through the depth mask and the front stencil mask.
 */
static void
draw_clear_depth(
	struct zegl_context *context,
	struct gles_state *state,
	const struct gles_target *target,
	VkImageAspectFlags aspects,
	const VkClearValue *value)
{
	VkClearAttachment attachment;
	uint32_t bits;
	int status;

	/* The aspects the target has and the depth mask writes. */
	aspects &= target->depth_aspects;
	if (!state->depth_mask)
		aspects &= ~(VkImageAspectFlags)VK_IMAGE_ASPECT_DEPTH_BIT;

	/* A stencil mask that keeps every bit leaves the stencil alone; one that keeps some is drawn. */
	if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
		bits = state->stencil_write_mask[0] & 0xffU;
		if (bits == 0U) {
			aspects &= ~(VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT;
		} else if (bits != 0xffU) {
			status = draw_clear_masked(context, state, target, GLES_CLEAR_STENCIL, 0U, 0U, value);
			if (status == 0)
				aspects &= ~(VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT;
		}
	}

	/* Nothing left to clear whole. */
	if (aspects == 0U)
		return;

	/* The rest whole, the depth clamped to [0, 1], outside which Vulkan takes none (0 for one that is not a number). */
	memset(&attachment, 0, sizeof(attachment));
	attachment.aspectMask = aspects;
	attachment.clearValue = *value;
	if (!(value->depthStencil.depth > 0.0f))
		attachment.clearValue.depthStencil.depth = 0.0f;
	if (value->depthStencil.depth > 1.0f)
		attachment.clearValue.depthStencil.depth = 1.0f;
	draw_clear_attachment(state, target, &attachment);
}

/* Returns the scissor box in Vulkan's coordinates inside the target, or the whole target when the test is off. */
static VkRect2D
draw_scissor_rect(
	struct gles_state *state,
	const struct gles_target *target)
{
	VkRect2D rect;
	int64_t width;
	int64_t height;
	int64_t left;
	int64_t right;
	int64_t top;
	int64_t bottom;

	/* The whole target. */
	rect.offset.x = 0;
	rect.offset.y = 0;
	rect.extent = target->extent;
	if (!state->scissor_test)
		return rect;

	/*
	 * The box, from GL's bottom-left origin to a window's top-left one (a
	 * framebuffer object keeps GL's rows), in 64 bits: its far corner may
	 * be past the largest int.
	 */
	width = (int64_t)target->extent.width;
	height = (int64_t)target->extent.height;
	left = state->scissor[0];
	right = left + state->scissor[2];
	top = state->scissor[1];
	bottom = top + state->scissor[3];
	if (target->flip) {
		bottom = height - state->scissor[1];
		top = bottom - state->scissor[3];
	}

	/* Clipped to the target. */
	if (left < 0)
		left = 0;
	if (left > width)
		left = width;
	if (top < 0)
		top = 0;
	if (top > height)
		top = height;
	if (right > width)
		right = width;
	if (bottom > height)
		bottom = height;
	if (right < left)
		right = left;
	if (bottom < top)
		bottom = top;

	/* The clipped box. */
	rect.offset.x = (int32_t)left;
	rect.offset.y = (int32_t)top;
	rect.extent.width = (uint32_t)(right - left);
	rect.extent.height = (uint32_t)(bottom - top);
	return rect;
}

/* Returns the GL blend factor of the colours that is the same as a given one where the destination's alpha is 1. */
static uint32_t
draw_blend_opaque(
	uint32_t factor)
{
	/* The three factors that read the destination's alpha: itself, one less it, and the least of that and the source's. */
	switch (factor) {
	case GL_DST_ALPHA:
		return GL_ONE;
	case GL_ONE_MINUS_DST_ALPHA:
	case GL_SRC_ALPHA_SATURATE:
		return GL_ZERO;
	default:
		break;
	}

	/* The others do not read it. */
	return factor;
}

/* Returns Vulkan's blend factor for a GL one. */
static VkBlendFactor
draw_blend_factor(
	GLenum factor)
{
	/* The factors of OpenGL ES 2. */
	switch (factor) {
	case GL_ZERO:
		return VK_BLEND_FACTOR_ZERO;
	case GL_SRC_COLOR:
		return VK_BLEND_FACTOR_SRC_COLOR;
	case GL_ONE_MINUS_SRC_COLOR:
		return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case GL_DST_COLOR:
		return VK_BLEND_FACTOR_DST_COLOR;
	case GL_ONE_MINUS_DST_COLOR:
		return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
	case GL_SRC_ALPHA:
		return VK_BLEND_FACTOR_SRC_ALPHA;
	case GL_ONE_MINUS_SRC_ALPHA:
		return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	case GL_DST_ALPHA:
		return VK_BLEND_FACTOR_DST_ALPHA;
	case GL_ONE_MINUS_DST_ALPHA:
		return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
	case GL_CONSTANT_COLOR:
		return VK_BLEND_FACTOR_CONSTANT_COLOR;
	case GL_ONE_MINUS_CONSTANT_COLOR:
		return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
	case GL_CONSTANT_ALPHA:
		return VK_BLEND_FACTOR_CONSTANT_ALPHA;
	case GL_ONE_MINUS_CONSTANT_ALPHA:
		return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
	case GL_SRC_ALPHA_SATURATE:
		return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
	case GL_SRC1_COLOR:
		/* Desktop GL 3.3's second colour of the fragment shader (glBlendFunc* takes them only when the device blends so). */
		return VK_BLEND_FACTOR_SRC1_COLOR;
	case GL_ONE_MINUS_SRC1_COLOR:
		return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
	case GL_SRC1_ALPHA:
		return VK_BLEND_FACTOR_SRC1_ALPHA;
	case GL_ONE_MINUS_SRC1_ALPHA:
		return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
	default:
		break;
	}

	/* GL_ONE (and a pipeline without blending). */
	return VK_BLEND_FACTOR_ONE;
}

/*
 * Reports whether a pipeline's colour attachments may be drawn on the
 * device: on one without independentBlend, every attachment must blend
 * (or not) with the same factors and equations and write the same
 * channels as the first, as Vulkan asks; a device with it draws any.
 */
static int
draw_blend_alike(
	const struct gles_state *state,
	const struct gles_raster *raster)
{
	uint32_t first_mask;
	uint32_t mask;
	unsigned index;
	int blends;

	/* A device that blends each attachment on its own. */
	if (state->display->features.independentBlend)
		return 1;

	/* Each later attachment against the first. */
	first_mask = raster->color_mask & 15U;
	for (index = 1U; index < raster->color_count; index++) {
		/* The channels written. */
		mask = (raster->color_mask >> (index * 4U)) & 15U;
		if (mask != first_mask)
			return 0;

		/* Blending, on both or off on both. */
		blends = (int)((raster->blend >> index) & 1U);
		if ((uint32_t)blends != (raster->blend & 1U))
			return 0;
		if (!blends)
			continue;

		/* The same factors and equations. */
		if (raster->blend_src_rgb[index] != raster->blend_src_rgb[0] ||
		    raster->blend_dst_rgb[index] != raster->blend_dst_rgb[0] ||
		    raster->blend_src_alpha[index] != raster->blend_src_alpha[0] ||
		    raster->blend_dst_alpha[index] != raster->blend_dst_alpha[0] ||
		    raster->blend_equation_rgb[index] != raster->blend_equation_rgb[0] ||
		    raster->blend_equation_alpha[index] != raster->blend_equation_alpha[0])
			return 0;
	}

	/* Succeeded: every attachment is alike. */
	return 1;
}

/* Reports whether a pipeline's blending reads the fragment shader's second colour (a dual-source blend). */
static int
draw_dual_source(
	const struct gles_raster *raster)
{
	uint32_t factors[4];
	unsigned attachment;
	unsigned index;

	/* Any of the four factors of a blending attachment that is one of the second colour's. */
	for (attachment = 0U; attachment < raster->color_count; attachment++) {
		if ((raster->blend & (1U << attachment)) == 0U)
			continue;
		factors[0] = raster->blend_src_rgb[attachment];
		factors[1] = raster->blend_dst_rgb[attachment];
		factors[2] = raster->blend_src_alpha[attachment];
		factors[3] = raster->blend_dst_alpha[attachment];

		/* Each factor, by whether it reads the second colour. */
		for (index = 0U; index < 4U; index++) {
			switch (factors[index]) {
			case GL_SRC1_COLOR:
			case GL_ONE_MINUS_SRC1_COLOR:
			case GL_SRC1_ALPHA:
			case GL_ONE_MINUS_SRC1_ALPHA:
				return 1;
			default:
				break;
			}
		}
	}

	/* Every factor is one of the first colour's or a constant. */
	return 0;
}

/* Returns Vulkan's blend operation for a GL equation. */
static VkBlendOp
draw_blend_op(
	GLenum equation)
{
	/* The three equations of OpenGL ES 2, and the two of EXT_blend_minmax. */
	switch (equation) {
	case GL_FUNC_SUBTRACT:
		return VK_BLEND_OP_SUBTRACT;
	case GL_FUNC_REVERSE_SUBTRACT:
		return VK_BLEND_OP_REVERSE_SUBTRACT;
	case GL_MIN_EXT:
		return VK_BLEND_OP_MIN;
	case GL_MAX_EXT:
		return VK_BLEND_OP_MAX;
	default:
		break;
	}

	/* GL_FUNC_ADD. */
	return VK_BLEND_OP_ADD;
}

/* Returns Vulkan's stencil operation for a GL one. */
static VkStencilOp
draw_stencil_op(
	GLenum op)
{
	/* The operations of OpenGL ES 2. */
	switch (op) {
	case GL_ZERO:
		return VK_STENCIL_OP_ZERO;
	case GL_REPLACE:
		return VK_STENCIL_OP_REPLACE;
	case GL_INCR:
		return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
	case GL_DECR:
		return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
	case GL_INVERT:
		return VK_STENCIL_OP_INVERT;
	case GL_INCR_WRAP:
		return VK_STENCIL_OP_INCREMENT_AND_WRAP;
	case GL_DECR_WRAP:
		return VK_STENCIL_OP_DECREMENT_AND_WRAP;
	default:
		break;
	}

	/* GL_KEEP. */
	return VK_STENCIL_OP_KEEP;
}

/*
 * Returns the index that restarts primitives for indices of a type: the
 * largest of the type with GL_PRIMITIVE_RESTART_FIXED_INDEX on (which
 * takes precedence), else desktop GL's GL_PRIMITIVE_RESTART_INDEX.
 */
static uint32_t
draw_restart_index(
	const struct gles_state *state,
	GLenum type)
{
	/* Desktop GL's own index, when only its restarts are on. */
	if (!state->primitive_restart && state->primitive_restart_any)
		return state->restart_index;

	/* The largest of the type. */
	if (type == GL_UNSIGNED_BYTE)
		return 0xffU;
	if (type == GL_UNSIGNED_SHORT)
		return 0xffffU;

	/* Succeeded: the largest 32-bit index. */
	return 0xffffffffU;
}

/* Draws indexed primitives with a base vertex added to each index (restart indices left as they are). */
static void
draw_base_vertex(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLsizei instances,
	GLint basevertex)
{
	struct zegl_context *context;
	struct gles_state *state;

	/* A context with its state. */
	context = gles_context();
	state = gles_state(context);
	if (state == NULL)
		return;

	/* The draw, with the base vertex for its indices only. */
	if (type == GL_NONE)
		type = GL_INVALID_ENUM;
	state->base_vertex = basevertex;
	draw_primitives(mode, 0, count, type, indices, instances);
	state->base_vertex = 0;
}

/* Reports whether a draw's mode gives a program's geometry shader its input primitive: 0 when it does (or there is none), -1 when not. */
static int
draw_geometry_mode(
	const struct gles_program *program,
	GLenum mode)
{
	/* No geometry shader takes any mode. */
	if (program->geometry_module == VK_NULL_HANDLE)
		return 0;

	/* The modes of each input primitive. */
	switch (program->geometry_input) {
	case GL_POINTS:
		if (mode == GL_POINTS)
			return 0;
		break;
	case GL_LINES:
		if (mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP)
			return 0;
		break;
	case GL_LINES_ADJACENCY:
		if (mode == GL_LINES_ADJACENCY || mode == GL_LINE_STRIP_ADJACENCY)
			return 0;
		break;
	case GL_TRIANGLES:
		if (mode == GL_TRIANGLES || mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN)
			return 0;
		break;
	case GL_TRIANGLES_ADJACENCY:
		if (mode == GL_TRIANGLES_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY)
			return 0;
		break;
	default:
		break;
	}

	/* Another primitive than the shader takes. */
	return -1;
}

/*
 * Reports whether a draw's mode suits the program's tessellation: patches
 * with tessellation shaders (a geometry shader then reads what they
 * make), and anything else without them.  Returns 0, or -1 (GL's
 * GL_INVALID_OPERATION).
 */
static int
draw_patch_mode(
	const struct gles_program *program,
	GLenum mode)
{
	/* With tessellation shaders, patches only. */
	if (program->tess_control_module != VK_NULL_HANDLE) {
		if (mode == GL_PATCHES)
			return 0;
		return -1;
	}

	/* Without them, no patches. */
	if (mode == GL_PATCHES)
		return -1;

	/* Succeeded: the mode suits. */
	return 0;
}

/*
 * Reads an indirect draw's command of some words from the buffer bound
 * to GL_DRAW_INDIRECT_BUFFER at the offset indirect gives (read back first
 * when the device wrote the buffer: an indirect buffer is often a compute
 * shader's output).  OpenGL ES 3.1 draws so only in a context of 3.1, from
 * a vertex array object of the application's whose enabled arrays are
 * all in buffer objects, and not while transform feedback captures.
 * Returns 0, or -1 with the error recorded (any of those, no buffer bound,
 * a mapped one or a command outside it: GL_INVALID_OPERATION; a misaligned
 * offset: GL_INVALID_VALUE).
 */
static int
draw_indirect_command(
	struct zegl_context *context,
	const void *indirect,
	unsigned words,
	GLuint *command)
{
	struct gles_state *state;
	struct gles_buffer *buffer;
	uintptr_t offset;
	unsigned index;
	int status;

	/* A context with its state. */
	state = gles_state(context);
	if (state == NULL)
		return -1;

	/* OpenGL ES: a 3.1 context, a vertex array object of the application's. */
	if (gles_fixed == NULL) {
		if (!state->compute || state->vertex_array == 0U) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* Every enabled array in a buffer object. */
		for (index = 0U; index < GLES_ATTRIBS; index++) {
			if (state->attribs[index].enabled && state->attribs[index].buffer == NULL) {
				gles_error(context, GL_INVALID_OPERATION);
				return -1;
			}
		}

		/* No capture going on. */
		if (state->feedback->active && !state->feedback->paused) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}
	}

	/* A buffer bound, not mapped. */
	buffer = state->draw_indirect_buffer;
	if (buffer == NULL || buffer->map_active) {
		gles_error(context, GL_INVALID_OPERATION);
		return -1;
	}

	/* An aligned offset, with the command inside the buffer. */
	offset = (uintptr_t)indirect;
	if ((offset % 4U) != 0U) {
		gles_error(context, GL_INVALID_VALUE);
		return -1;
	}
	if (offset > buffer->size || (size_t)words * 4U > buffer->size - offset) {
		gles_error(context, GL_INVALID_OPERATION);
		return -1;
	}

	/* The bytes as the device left them. */
	status = gles_buffer_fetch(context, buffer);
	if (status != 0) {
		gles_error(context, GL_OUT_OF_MEMORY);
		return -1;
	}

	/* They may differ from what an indexed draw read before. */
	gles_buffer_ranges_forget(buffer);

	/* Succeeded: the command's words. */
	memcpy(command, buffer->data + offset, (size_t)words * 4U);
	return 0;
}

/*
 * Checks a format of an attribute's elements given to
 * glVertexAttribFormat or glVertexAttribIFormat: a size of 1 to 4 and a
 * type of its kind (floats: every type; integers: the integer types).
 * Returns 0, or -1 with the error recorded.
 */
static int
draw_attrib_format(
	struct zegl_context *context,
	GLint size,
	GLenum type,
	int integer)
{
	/* A size of 1 to 4. */
	if (size < 1 || size > 4) {
		gles_error(context, GL_INVALID_VALUE);
		return -1;
	}

	/* A type of the kind. */
	switch (type) {
	case GL_BYTE:
	case GL_UNSIGNED_BYTE:
	case GL_SHORT:
	case GL_UNSIGNED_SHORT:
	case GL_INT:
	case GL_UNSIGNED_INT:
		return 0;
	case GL_FIXED:
	case GL_FLOAT:
	case GL_HALF_FLOAT:
		if (integer) {
			gles_error(context, GL_INVALID_ENUM);
			return -1;
		}

		/* A type of floats. */
		return 0;
	case GL_INT_2_10_10_10_REV:
	case GL_UNSIGNED_INT_2_10_10_10_REV:
		if (integer) {
			gles_error(context, GL_INVALID_ENUM);
			return -1;
		}
		if (size != 4) {
			gles_error(context, GL_INVALID_OPERATION);
			return -1;
		}

		/* Four packed components. */
		return 0;
	default:
		break;
	}

	/* Any other type is an error. */
	gles_error(context, GL_INVALID_ENUM);
	return -1;
}
