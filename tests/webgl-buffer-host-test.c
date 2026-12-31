/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the buffers and the vertex attributes of WebGL's layer
 * (userland/desktop/libbrowser/webgl/), with zedBSD's EGL and OpenGL ES over
 * the host's Vulkan (lavapipe).  What the layer keeps is read through its
 * calls, and what OpenGL ES was given through OpenGL ES's own queries.  A
 * Vulkan instance of its own stands for the page's renderer, to make the
 * maker of shared images.  Built and run by webgl-buffer-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One more byte than the largest buffer there can be. */
#define TOO_LARGE		(((uint64_t)1U << 30) + 1U)

/* A size past the threshold where OpenGL ES writes a buffer's bytes into the device directly. */
#define LARGE_BYTES		(1U << 20)

/* Every answer a page can ask of one attribute. */
struct attribute_state {
	struct webgl_object *buffer;
	int enabled;
	int normalized;
	int size;
	int stride;
	unsigned type;
	float current[4];
	int64_t offset;
};

/* One type of vertex data: since which version, and the bytes of one number (of the element for a packed one). */
struct type_case {
	GLenum type;
	unsigned version;
	unsigned bytes;
	int packed;
	const char *name;
};

/* The types WebGL has, and FIXED which it has not. */
static const struct type_case type_cases[] = {
	{ GL_BYTE, 1U, 1U, 0, "BYTE" },
	{ GL_UNSIGNED_BYTE, 1U, 1U, 0, "UNSIGNED_BYTE" },
	{ GL_SHORT, 1U, 2U, 0, "SHORT" },
	{ GL_UNSIGNED_SHORT, 1U, 2U, 0, "UNSIGNED_SHORT" },
	{ GL_FLOAT, 1U, 4U, 0, "FLOAT" },
	{ GL_HALF_FLOAT, 2U, 2U, 0, "HALF_FLOAT" },
	{ GL_INT, 2U, 4U, 0, "INT" },
	{ GL_UNSIGNED_INT, 2U, 4U, 0, "UNSIGNED_INT" },
	{ GL_INT_2_10_10_10_REV, 2U, 4U, 1, "INT_2_10_10_10_REV" },
	{ GL_UNSIGNED_INT_2_10_10_10_REV, 2U, 4U, 1, "UNSIGNED_INT_2_10_10_10_REV" },
	{ GL_FIXED, 3U, 4U, 0, "FIXED" }
};

#define TYPE_CASES		(sizeof(type_cases) / sizeof(type_cases[0]))

/* The checks that failed. */
static unsigned failures;

static void check(int passed, const char *name);
static int context_new(struct gpu_share *share, unsigned version, struct webgl_session **session, struct webgl_context **context);
static int context_make(struct webgl_session *session, unsigned version, struct webgl_context **context);
static void context_end(struct webgl_session *session, struct webgl_context *context);
static int error_is(struct webgl_context *context, GLenum wanted);
static struct webgl_buffer *buffer_of(struct webgl_object *object);
static struct webgl_object *bound_buffer(struct webgl_context *context, GLenum name);
static int buffer_is(struct webgl_context *context, GLenum target, uint64_t size, GLenum usage);
static int contents_are(GLenum target, const void *wanted, size_t bytes);
static int copy_is(const struct webgl_object *object, const void *wanted, size_t bytes);
static GLint gl_integer(GLenum name);
static GLint gl_attribute(GLuint index, GLenum name);
static uintptr_t gl_pointer(GLuint index);
static void attribute_read(struct webgl_context *context, GLuint index, struct attribute_state *state);
static int attribute_same(struct webgl_context *context, GLuint index, const struct attribute_state *before);
static void test_bind(struct gpu_share *share);
static void test_data_checks(struct gpu_share *share, unsigned version);
static void test_ranges(struct gpu_share *share, GLenum target);
static void test_contents(struct gpu_share *share);
static void test_is_buffer(struct gpu_share *share);
static void test_pointer(struct gpu_share *share, unsigned version);
static void test_initial(struct gpu_share *share, unsigned version);
static void test_values(struct gpu_share *share);
static void test_delete(struct gpu_share *share);
static void test_present(struct gpu_share *share);
static void test_holds(struct gpu_share *share);
static void test_restart(struct gpu_share *share);
static void test_lost(struct gpu_share *share);
static void test_vertex_arrays(struct gpu_share *share);
static struct webgl_object *bound_attribute(struct webgl_context *context, GLuint index);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	VkInstance instance;
	VkPhysicalDevice physical;
	struct gpu_share *share;
	uint32_t count;
	VkResult result;
	int error;

	/* The program's threads, with which the process's table of GPU sessions is locked. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("browser_threads_set: %s\n", strerror(error));
		return 1;
	}

	/* The page's instance and the maker on its first device. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&create, NULL, &instance);
	if (result != VK_SUCCESS) {
		printf("no usable Vulkan instance\n");
		return 1;
	}
	count = 1U;
	result = vkEnumeratePhysicalDevices(instance, &count, &physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U) {
		printf("no usable Vulkan device\n");
		return 1;
	}
	error = gpu_share_open(instance, physical, &share);
	if (error != 0) {
		printf("gpu_share_open: %s\n", strerror(error));
		return 1;
	}

	/* The cases. */
	test_bind(share);
	test_data_checks(share, 1U);
	test_data_checks(share, 2U);
	test_ranges(share, GL_ARRAY_BUFFER);
	test_ranges(share, GL_ELEMENT_ARRAY_BUFFER);
	test_contents(share);
	test_is_buffer(share);
	test_pointer(share, 1U);
	test_pointer(share, 2U);
	test_initial(share, 1U);
	test_initial(share, 2U);
	test_values(share);
	test_delete(share);
	test_present(share);
	test_holds(share);
	test_restart(share);
	test_lost(share);
	test_vertex_arrays(share);

	/* The end. */
	gpu_share_close(share);
	vkDestroyInstance(instance, NULL);
	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all held. */
	return 0;
}

/* Counts a check that failed and names it. */
static void
check(
	int passed,
	const char *name)
{
	/* One line a check. */
	if (passed) {
		printf("ok: %s\n", name);
		return;
	}
	failures++;
	printf("FAIL: %s\n", name);
}

/* A session and a context of the version, begun.  0 or an errno value. */
static int
context_new(
	struct gpu_share *share,
	unsigned version,
	struct webgl_session **session,
	struct webgl_context **context)
{
	int error;

	error = webgl_session_open(share, share, "https://a.example", session);
	if (error != 0)
		return error;
	error = context_make(*session, version, context);
	if (error != 0) {
		webgl_session_close(*session);
		return error;
	}

	/* Succeeded: it is current. */
	return 0;
}

/* A context of the version in a session, begun.  0 or an errno value. */
static int
context_make(
	struct webgl_session *session,
	unsigned version,
	struct webgl_context **context)
{
	struct webgl_attributes wanted;
	int error;

	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = 1;
	wanted.depth = 1;
	error = webgl_context_create(session, version, &wanted, 16U, 16U, context);
	if (error != 0)
		return error;
	error = webgl_context_begin(*context);
	if (error != 0)
		webgl_context_destroy(*context);

	/* Succeeded or not: what beginning said. */
	return error;
}

/* Ends a context and its session. */
static void
context_end(
	struct webgl_session *session,
	struct webgl_context *context)
{
	webgl_context_destroy(context);
	webgl_session_close(session);
}

/* Whether the next error is the one, and there is no other after it. */
static int
error_is(
	struct webgl_context *context,
	GLenum wanted)
{
	GLenum first;
	GLenum second;

	first = webgl_get_error(context);
	second = webgl_get_error(context);
	if (first != wanted || second != GL_NO_ERROR) {
		printf("error 0x%x then 0x%x, wanted 0x%x\n", first, second, wanted);
		return 0;
	}

	/* Succeeded. */
	return 1;
}

/* The buffer of an object. */
static struct webgl_buffer *
buffer_of(
	struct webgl_object *object)
{
	return (struct webgl_buffer *)object;
}

/* The object getParameter gives for a binding, or NULL. */
static struct webgl_object *
bound_buffer(
	struct webgl_context *context,
	GLenum name)
{
	struct webgl_value value;

	webgl_get_parameter(context, name, &value);
	if (value.kind != WEBGL_VALUE_OBJECT)
		return NULL;

	/* Succeeded: the object. */
	return value.as.object;
}

/* Whether the bound buffer of a target has the size and the usage, as the layer and as OpenGL ES tell. */
static int
buffer_is(
	struct webgl_context *context,
	GLenum target,
	uint64_t size,
	GLenum usage)
{
	struct webgl_value size_value;
	struct webgl_value usage_value;
	GLint gl_size;
	GLint gl_usage;

	webgl_get_buffer_parameter(context, target, GL_BUFFER_SIZE, &size_value);
	webgl_get_buffer_parameter(context, target, GL_BUFFER_USAGE, &usage_value);
	if (size_value.kind != WEBGL_VALUE_INT || (uint64_t)size_value.as.integers[0] != size)
		return 0;
	if (usage_value.kind != WEBGL_VALUE_UINT || usage_value.as.unsigneds[0] != usage)
		return 0;
	gl_size = -1;
	gl_usage = -1;
	glGetBufferParameteriv(target, GL_BUFFER_SIZE, &gl_size);
	glGetBufferParameteriv(target, GL_BUFFER_USAGE, &gl_usage);
	if ((uint64_t)gl_size != size || (GLenum)gl_usage != usage)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Whether OpenGL ES's buffer of a target holds those bytes. */
static int
contents_are(
	GLenum target,
	const void *wanted,
	size_t bytes)
{
	const void *mapped;
	int same;

	mapped = glMapBufferRange(target, 0, (GLsizeiptr)bytes, GL_MAP_READ_BIT);
	if (mapped == NULL)
		return 0;
	same = 0;
	if (memcmp(mapped, wanted, bytes) == 0)
		same = 1;
	(void)glUnmapBuffer(target);
	return same;
}

/* Whether the layer's copy of a buffer of indices holds those bytes. */
static int
copy_is(
	const struct webgl_object *object,
	const void *wanted,
	size_t bytes)
{
	const struct webgl_buffer *buffer;

	buffer = (const struct webgl_buffer *)object;
	if (buffer->size != bytes || buffer->copy == NULL)
		return 0;
	if (memcmp(buffer->copy, wanted, bytes) != 0)
		return 0;

	/* Succeeded. */
	return 1;
}

/* One integer of OpenGL ES's state. */
static GLint
gl_integer(
	GLenum name)
{
	GLint number;

	number = -1;
	glGetIntegerv(name, &number);
	return number;
}

/* One integer of an attribute of OpenGL ES. */
static GLint
gl_attribute(
	GLuint index,
	GLenum name)
{
	GLint number;

	number = -1;
	glGetVertexAttribiv(index, name, &number);
	return number;
}

/* The pointer (the offset in a buffer) of an attribute of OpenGL ES. */
static uintptr_t
gl_pointer(
	GLuint index)
{
	void *pointer;

	pointer = (void *)(uintptr_t)1U;
	glGetVertexAttribPointerv(index, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
	return (uintptr_t)pointer;
}

/* Every answer of an attribute. */
static void
attribute_read(
	struct webgl_context *context,
	GLuint index,
	struct attribute_state *state)
{
	struct webgl_value value;

	memset(state, 0, sizeof(*state));
	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &value);
	if (value.kind == WEBGL_VALUE_OBJECT)
		state->buffer = value.as.object;
	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &value);
	state->enabled = value.as.integers[0];
	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &value);
	state->normalized = value.as.integers[0];
	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_SIZE, &value);
	state->size = value.as.integers[0];
	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &value);
	state->stride = value.as.integers[0];
	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_TYPE, &value);
	state->type = value.as.unsigneds[0];
	webgl_get_vertex_attrib(context, index, GL_CURRENT_VERTEX_ATTRIB, &value);
	memcpy(state->current, value.as.floats, sizeof(state->current));
	state->offset = webgl_get_vertex_attrib_offset(context, index, GL_VERTEX_ATTRIB_ARRAY_POINTER);
}

/* Whether an attribute answers as it did. */
static int
attribute_same(
	struct webgl_context *context,
	GLuint index,
	const struct attribute_state *before)
{
	struct attribute_state now;

	attribute_read(context, index, &now);
	if (memcmp(&now, before, sizeof(now)) != 0)
		return 0;

	/* Succeeded. */
	return 1;
}

/* bindBuffer, the sorts of buffer and deleteBuffer's refusals. */
static void
test_bind(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *other;
	struct webgl_object *vertices;
	struct webgl_object *indices;
	struct webgl_object *filled;
	struct webgl_object *foreign;
	struct webgl_object *undecided;
	const unsigned char bytes[4] = { 1U, 2U, 3U, 4U };
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for the binds");
		return;
	}
	error = context_make(session, 1U, &other);
	if (error != 0) {
		check(0, "a second context");
		context_end(session, context);
		return;
	}
	(void)webgl_context_begin(context);
	vertices = webgl_create_buffer(context);
	indices = webgl_create_buffer(context);
	filled = webgl_create_buffer(context);
	undecided = webgl_create_buffer(context);
	foreign = webgl_create_buffer(other);
	check(vertices != NULL && indices != NULL && filled != NULL && undecided != NULL && foreign != NULL, "buffers are made");
	check(error_is(context, GL_NO_ERROR), "and no error");

	/* The right calls. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, vertices);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, indices);
	check(error_is(context, GL_NO_ERROR), "bindBuffer of both targets");
	check(bound_buffer(context, GL_ARRAY_BUFFER_BINDING) == vertices, "ARRAY_BUFFER_BINDING");
	check(bound_buffer(context, GL_ELEMENT_ARRAY_BUFFER_BINDING) == indices, "ELEMENT_ARRAY_BUFFER_BINDING");
	check((GLuint)gl_integer(GL_ARRAY_BUFFER_BINDING) == vertices->name && (GLuint)gl_integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == indices->name, "OpenGL ES's bindings");

	/* A target there is not, another context's object and no object. */
	webgl_bind_buffer(context, GL_TEXTURE_2D, vertices);
	check(error_is(context, GL_INVALID_ENUM), "bindBuffer of a bad target");
	webgl_bind_buffer(context, 0x8f36U, vertices);
	check(error_is(context, GL_INVALID_ENUM), "COPY_READ_BUFFER is not a target yet");
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, foreign);
	check(error_is(context, GL_INVALID_OPERATION), "another context's buffer");
	check(bound_buffer(context, GL_ARRAY_BUFFER_BINDING) == vertices, "the binding stays");

	/* The first binding settles the sort, before and after there are contents. */
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, vertices);
	check(error_is(context, GL_INVALID_OPERATION), "a buffer of vertices is not one of indices");
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, indices);
	check(error_is(context, GL_INVALID_OPERATION), "a buffer of indices is not one of vertices");
	check(bound_buffer(context, GL_ARRAY_BUFFER_BINDING) == vertices && bound_buffer(context, GL_ELEMENT_ARRAY_BUFFER_BINDING) == indices, "neither binding changed");
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, filled);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, sizeof(bytes), GL_STATIC_DRAW);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, filled);
	check(error_is(context, GL_INVALID_OPERATION), "after data, too");
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, NULL);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, sizeof(bytes), GL_STATIC_DRAW);
	check(error_is(context, GL_NO_ERROR), "the vertex buffer still takes data");

	/* NULL unbinds and settles nothing. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, NULL);
	check(bound_buffer(context, GL_ARRAY_BUFFER_BINDING) == NULL && gl_integer(GL_ARRAY_BUFFER_BINDING) == 0, "NULL unbinds");
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, undecided);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, NULL);
	check(error_is(context, GL_NO_ERROR) && buffer_of(undecided)->type == WEBGL_BUFFER_INDICES, "a buffer first bound as indices");

	/* Binding the same buffer again keeps it and its hold count. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, vertices);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, vertices);
	check(vertices->holds == 2U, "one hold for the page and one for the binding");

	/* deleteBuffer: nothing and again do nothing, another context's is refused. */
	webgl_delete_buffer(context, NULL);
	check(error_is(context, GL_NO_ERROR), "deleteBuffer(null)");
	webgl_delete_buffer(context, foreign);
	check(error_is(context, GL_INVALID_OPERATION) && !foreign->deleted, "deleteBuffer of another context's buffer");
	webgl_delete_buffer(context, filled);
	webgl_delete_buffer(context, filled);
	check(error_is(context, GL_NO_ERROR) && filled->deleted, "deleteBuffer twice");
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, filled);
	check(error_is(context, GL_INVALID_OPERATION), "a deleted buffer is not bound");

	webgl_object_drop(vertices);
	webgl_object_drop(indices);
	webgl_object_drop(filled);
	webgl_object_drop(undecided);
	webgl_object_drop(foreign);
	webgl_context_destroy(other);
	context_end(session, context);
}

/* bufferData, bufferSubData and getBufferParameter: each refusal leaves the buffer as it was. */
static void
test_data_checks(
	struct gpu_share *share,
	unsigned version)
{
	static const GLenum reading[] = { GL_STREAM_READ, GL_STREAM_COPY, GL_STATIC_READ, GL_STATIC_COPY, GL_DYNAMIC_READ, GL_DYNAMIC_COPY };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *buffer;
	struct webgl_value value;
	const unsigned char bytes[8] = { 10U, 11U, 12U, 13U, 14U, 15U, 16U, 17U };
	GLenum wanted;
	unsigned index;
	int refused;
	int error;

	printf("-- data checks of version %u\n", version);
	error = context_new(share, version, &session, &context);
	if (error != 0) {
		check(0, "a context for the data");
		return;
	}
	buffer = webgl_create_buffer(context);

	/* Without a bound buffer. */
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, 8U, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_OPERATION), "bufferData with nothing bound");
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 8, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_OPERATION), "bufferData of a size with nothing bound");
	webgl_buffer_sub_data(context, GL_ARRAY_BUFFER, 0, bytes, 8U);
	check(error_is(context, GL_INVALID_OPERATION), "bufferSubData with nothing bound");
	webgl_get_buffer_parameter(context, GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_OPERATION), "getBufferParameter with nothing bound");

	/* A buffer with contents, against which every refusal is checked. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	check(buffer_is(context, GL_ARRAY_BUFFER, 0U, GL_STATIC_DRAW), "a new buffer is empty and STATIC_DRAW");
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, 8U, GL_DYNAMIC_DRAW);
	check(error_is(context, GL_NO_ERROR) && buffer_is(context, GL_ARRAY_BUFFER, 8U, GL_DYNAMIC_DRAW), "bufferData of bytes");
	check(contents_are(GL_ARRAY_BUFFER, bytes, 8U), "OpenGL ES has the bytes");
	webgl_buffer_sub_data(context, GL_ARRAY_BUFFER, 2, bytes, 2U);
	check(error_is(context, GL_NO_ERROR), "bufferSubData of bytes");

	/* Targets, usages and sizes that are refused. */
	webgl_buffer_data(context, GL_TEXTURE_2D, bytes, 8U, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_ENUM), "bufferData of a bad target");
	webgl_buffer_data_size(context, GL_TEXTURE_2D, 8, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_ENUM), "bufferData of a size of a bad target");
	webgl_buffer_sub_data(context, GL_TEXTURE_2D, 0, bytes, 8U);
	check(error_is(context, GL_INVALID_ENUM), "bufferSubData of a bad target");
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, 8U, GL_FLOAT);
	check(error_is(context, GL_INVALID_ENUM), "bufferData of a bad usage");
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 4, GL_FLOAT);
	check(error_is(context, GL_INVALID_ENUM), "bufferData of a size with a bad usage");
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, -1, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_VALUE), "a negative size");
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)TOO_LARGE, GL_STATIC_DRAW);
	check(error_is(context, GL_OUT_OF_MEMORY), "a size over 1 GiB");
	webgl_buffer_data(context, GL_ARRAY_BUFFER, NULL, 4U, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_VALUE), "bufferData of null");
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, (size_t)TOO_LARGE, GL_STATIC_DRAW);
	check(error_is(context, GL_OUT_OF_MEMORY), "bytes over 1 GiB");
	webgl_buffer_sub_data(context, GL_ARRAY_BUFFER, 0, NULL, 4U);
	check(error_is(context, GL_INVALID_VALUE), "bufferSubData of null");
	check(buffer_is(context, GL_ARRAY_BUFFER, 8U, GL_DYNAMIC_DRAW), "no refusal changed size or usage");

	/* The reading and copying usages are WebGL 2's. */
	wanted = GL_INVALID_ENUM;
	if (version == 2U)
		wanted = GL_NO_ERROR;
	refused = 0;
	for (index = 0U; index < sizeof(reading) / sizeof(reading[0]); index++) {
		webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 8, reading[index]);
		if (!error_is(context, wanted))
			refused++;
	}
	check(refused == 0, "the READ and COPY usages by version");
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 8, GL_STREAM_DRAW);
	check(error_is(context, GL_NO_ERROR) && buffer_is(context, GL_ARRAY_BUFFER, 8U, GL_STREAM_DRAW), "STREAM_DRAW");

	/* The questions. */
	webgl_get_buffer_parameter(context, GL_TEXTURE_2D, GL_BUFFER_SIZE, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_ENUM), "getBufferParameter of a bad target");
	webgl_get_buffer_parameter(context, GL_ARRAY_BUFFER, GL_BUFFER_MAPPED, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_ENUM), "getBufferParameter of a bad name");

	webgl_object_drop(buffer);
	context_end(session, context);
}

/* The ranges of bufferSubData. */
static void
test_ranges(
	struct gpu_share *share,
	GLenum target)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *buffer;
	const unsigned char bytes[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
	const unsigned char zeros[8] = { 0U };
	int error;

	printf("-- ranges of target 0x%x\n", target);
	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for the ranges");
		return;
	}
	buffer = webgl_create_buffer(context);
	webgl_bind_buffer(context, target, buffer);

	/* A buffer of no bytes takes no bytes. */
	webgl_buffer_sub_data(context, target, 0, bytes, 0U);
	check(error_is(context, GL_NO_ERROR), "0 bytes into a buffer of 0");
	webgl_buffer_sub_data(context, target, 0, bytes, 1U);
	check(error_is(context, GL_INVALID_VALUE), "1 byte into a buffer of 0");
	webgl_buffer_data(context, target, bytes, 0U, GL_STATIC_DRAW);
	check(error_is(context, GL_NO_ERROR) && buffer_is(context, target, 0U, GL_STATIC_DRAW), "bufferData of empty bytes");

	webgl_buffer_data_size(context, target, 8, GL_STATIC_DRAW);
	webgl_buffer_sub_data(context, target, 8, bytes, 0U);
	check(error_is(context, GL_NO_ERROR), "nothing at the end");
	webgl_buffer_sub_data(context, target, 9, bytes, 0U);
	check(error_is(context, GL_INVALID_VALUE), "nothing past the end");
	webgl_buffer_sub_data(context, target, 1, bytes, 8U);
	check(error_is(context, GL_INVALID_VALUE), "a range that ends past the end");
	webgl_buffer_sub_data(context, target, INT64_MAX, bytes, 1U);
	check(error_is(context, GL_INVALID_VALUE), "an offset of 2^63 - 1");
	webgl_buffer_sub_data(context, target, -1, bytes, 0U);
	check(error_is(context, GL_INVALID_VALUE), "a negative offset");
	check(contents_are(target, zeros, 8U), "no refused write changed the bytes");
	webgl_buffer_sub_data(context, target, 0, bytes, 8U);
	check(error_is(context, GL_NO_ERROR) && contents_are(target, bytes, 8U), "the whole buffer");

	webgl_object_drop(buffer);
	context_end(session, context);
}

/* The bytes of a new size, the copy of the indices and what a failed request leaves. */
static void
test_contents(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *indices;
	struct webgl_object *vertices;
	unsigned char page[16];
	unsigned char wanted[16];
	unsigned char *zeros;
	unsigned index;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for the contents");
		return;
	}
	indices = webgl_create_buffer(context);
	vertices = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, indices);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, vertices);

	/* The indices' copy is what OpenGL ES has, whatever the page writes into its bytes later. */
	for (index = 0U; index < sizeof(page); index++)
		page[index] = (unsigned char)(index + 1U);
	memcpy(wanted, page, sizeof(page));
	webgl_buffer_data(context, GL_ELEMENT_ARRAY_BUFFER, page, sizeof(page), GL_STATIC_DRAW);
	memset(page, 0xee, sizeof(page));
	check(copy_is(indices, wanted, 16U) && contents_are(GL_ELEMENT_ARRAY_BUFFER, wanted, 16U), "bufferData of indices");
	webgl_buffer_sub_data(context, GL_ELEMENT_ARRAY_BUFFER, 2, page, 3U);
	wanted[2] = 0xeeU;
	wanted[3] = 0xeeU;
	wanted[4] = 0xeeU;
	memset(page, 0x55, sizeof(page));
	webgl_buffer_sub_data(context, GL_ELEMENT_ARRAY_BUFFER, 14, page, 2U);
	wanted[14] = 0x55U;
	wanted[15] = 0x55U;
	check(error_is(context, GL_NO_ERROR) && copy_is(indices, wanted, 16U) && contents_are(GL_ELEMENT_ARRAY_BUFFER, wanted, 16U), "bufferSubData twice");

	/* A request too large leaves the contents and the copy. */
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, (int64_t)TOO_LARGE, GL_STREAM_DRAW);
	check(error_is(context, GL_OUT_OF_MEMORY) && buffer_is(context, GL_ELEMENT_ARRAY_BUFFER, 16U, GL_STATIC_DRAW), "1 GiB and a byte of indices");
	check(copy_is(indices, wanted, 16U) && contents_are(GL_ELEMENT_ARRAY_BUFFER, wanted, 16U), "the old indices stay");

	/* A size alone is zeros, small and large, in both. */
	memset(wanted, 0, sizeof(wanted));
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, 16, GL_STATIC_DRAW);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 16, GL_STATIC_DRAW);
	check(copy_is(indices, wanted, 16U) && contents_are(GL_ELEMENT_ARRAY_BUFFER, wanted, 16U), "indices of a size alone are 0");
	check(contents_are(GL_ARRAY_BUFFER, wanted, 16U), "vertices of a size alone are 0");
	check(buffer_of(vertices)->copy == NULL, "vertices have no copy");
	zeros = calloc(LARGE_BYTES, 1U);
	if (zeros != NULL) {
		webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, LARGE_BYTES, GL_STATIC_DRAW);
		webgl_buffer_data_size(context, GL_ARRAY_BUFFER, LARGE_BYTES, GL_STATIC_DRAW);
		check(error_is(context, GL_NO_ERROR) && contents_are(GL_ELEMENT_ARRAY_BUFFER, zeros, LARGE_BYTES), "a large size of indices is 0");
		check(contents_are(GL_ARRAY_BUFFER, zeros, LARGE_BYTES) && copy_is(indices, zeros, LARGE_BYTES), "a large size of vertices is 0");
		free(zeros);
	}

	/* No bytes leave no copy. */
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, 0, GL_STATIC_DRAW);
	check(error_is(context, GL_NO_ERROR) && buffer_of(indices)->copy == NULL && buffer_of(indices)->size == 0U, "no bytes, no copy");

	webgl_object_drop(indices);
	webgl_object_drop(vertices);
	context_end(session, context);
}

/* isBuffer. */
static void
test_is_buffer(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *other;
	struct webgl_object *buffer;
	struct webgl_object *foreign;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for isBuffer");
		return;
	}
	error = context_make(session, 1U, &other);
	if (error != 0) {
		check(0, "a second context");
		context_end(session, context);
		return;
	}
	foreign = webgl_create_buffer(other);
	webgl_bind_buffer(other, GL_ARRAY_BUFFER, foreign);
	(void)webgl_context_begin(context);
	buffer = webgl_create_buffer(context);
	check(webgl_is_buffer(context, buffer) == 0, "not a buffer before it is bound");
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, NULL);
	check(webgl_is_buffer(context, buffer) == 1, "a buffer once bound");
	check(webgl_is_buffer(context, foreign) == 0, "another context's buffer is none");
	check(webgl_is_buffer(context, NULL) == 0, "null is none");
	webgl_delete_buffer(context, buffer);
	check(webgl_is_buffer(context, buffer) == 0, "a deleted buffer is none");
	check(error_is(context, GL_NO_ERROR), "isBuffer records nothing");

	webgl_object_drop(buffer);
	webgl_object_drop(foreign);
	webgl_context_destroy(other);
	context_end(session, context);
}

/* vertexAttribPointer's refusals and what it keeps. */
static void
test_pointer(
	struct gpu_share *share,
	unsigned version)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *buffer;
	struct webgl_vertex_attribute *attribute;
	struct attribute_state before;
	const struct type_case *entry;
	unsigned index;
	unsigned size;
	unsigned stride;
	int accepted;
	int wrong;
	int error;
	char name[96];

	printf("-- attribute checks of version %u\n", version);
	error = context_new(share, version, &session, &context);
	if (error != 0) {
		check(0, "a context for the pointers");
		return;
	}
	buffer = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 1024, GL_STATIC_DRAW);

	/* Every type, at every size, with a stride of 0 and of four numbers. */
	for (index = 0U; index < TYPE_CASES; index++) {
		entry = &type_cases[index];
		wrong = 0;
		for (size = 1U; size <= 4U; size++) {
			accepted = 0;
			if (entry->version <= version && (!entry->packed || size == 4U))
				accepted = 1;
			stride = entry->bytes * 4U;
			webgl_vertex_attrib_pointer(context, 0U, (GLint)size, entry->type, GL_FALSE, (GLsizei)stride, entry->bytes);
			if (accepted) {
				attribute = &context->arrays->attributes[0];
				if (!error_is(context, GL_NO_ERROR))
					wrong++;
				if (gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_TYPE) != (GLint)entry->type)
					wrong++;
				if (gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_SIZE) != (GLint)size)
					wrong++;
				if (gl_pointer(0U) != entry->bytes)
					wrong++;
				if (attribute->step != stride)
					wrong++;
				if (entry->packed && attribute->bytes != 4U)
					wrong++;
				if (!entry->packed && attribute->bytes != size * entry->bytes)
					wrong++;
				webgl_vertex_attrib_pointer(context, 0U, (GLint)size, entry->type, GL_TRUE, 0, 0);
				if (!error_is(context, GL_NO_ERROR) || attribute->step != attribute->bytes || attribute->normalized != GL_TRUE)
					wrong++;
			} else if (entry->version > version) {
				if (!error_is(context, GL_INVALID_ENUM))
					wrong++;
			} else {
				if (!error_is(context, GL_INVALID_OPERATION))
					wrong++;
			}
		}
		snprintf(name, sizeof(name), "vertexAttribPointer of %s", entry->name);
		check(wrong == 0, name);
	}

	/* A known state, which every refusal below leaves as it is. */
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_SHORT, GL_TRUE, 10, 4);
	webgl_enable_vertex_attrib_array(context, 0U);
	attribute_read(context, 0U, &before);
	check(error_is(context, GL_NO_ERROR) && before.size == 3 && before.stride == 10 && before.offset == 4 && before.enabled == 1 && before.normalized == 1, "the answers of an array");

	webgl_vertex_attrib_pointer(context, 16U, 3, GL_SHORT, GL_FALSE, 0, 0);
	check(error_is(context, GL_INVALID_VALUE), "index 16");
	webgl_vertex_attrib_pointer(context, 0U, 0, GL_SHORT, GL_FALSE, 0, 0);
	check(error_is(context, GL_INVALID_VALUE), "size 0");
	webgl_vertex_attrib_pointer(context, 0U, 5, GL_SHORT, GL_FALSE, 0, 0);
	check(error_is(context, GL_INVALID_VALUE), "size 5");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_TEXTURE_2D, GL_FALSE, 0, 0);
	check(error_is(context, GL_INVALID_ENUM), "a type there is not");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_FIXED, GL_FALSE, 0, 0);
	check(error_is(context, GL_INVALID_ENUM), "FIXED");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_BYTE, GL_FALSE, -1, 0);
	check(error_is(context, GL_INVALID_VALUE), "a negative stride");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_BYTE, GL_FALSE, 256, 0);
	check(error_is(context, GL_INVALID_VALUE), "a stride of 256");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_BYTE, GL_FALSE, 0, -1);
	check(error_is(context, GL_INVALID_VALUE), "a negative offset");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_SHORT, GL_FALSE, 0, 1);
	check(error_is(context, GL_INVALID_OPERATION), "an offset of 1 of SHORT");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_SHORT, GL_FALSE, 1, 0);
	check(error_is(context, GL_INVALID_OPERATION), "a stride of 1 of SHORT");
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_FLOAT, GL_FALSE, 0, 2);
	check(error_is(context, GL_INVALID_OPERATION), "an offset of 2 of FLOAT");
	check(attribute_same(context, 0U, &before), "no refusal changed the attribute");

	/* The longest stride. */
	webgl_vertex_attrib_pointer(context, 1U, 1, GL_BYTE, GL_FALSE, 255, 0);
	check(error_is(context, GL_NO_ERROR) && gl_attribute(1U, GL_VERTEX_ATTRIB_ARRAY_STRIDE) == 255, "a stride of 255");

	/* The attribute keeps its buffer while the array target changes. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, NULL);
	attribute_read(context, 0U, &before);
	check(before.buffer == buffer && (GLuint)gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) == buffer->name, "unbinding leaves the attribute's buffer");

	/* Without an array buffer only an offset of 0, which takes the buffer away. */
	webgl_vertex_attrib_pointer(context, 0U, 3, GL_SHORT, GL_FALSE, 0, 4);
	check(error_is(context, GL_INVALID_OPERATION) && attribute_same(context, 0U, &before), "an offset without a buffer");
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	attribute_read(context, 0U, &before);
	check(error_is(context, GL_NO_ERROR) && before.buffer == NULL && before.size == 2 && gl_pointer(0U) == 0U && gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) == 0, "offset 0 without a buffer");

	webgl_object_drop(buffer);
	context_end(session, context);
}

/* The first values of every attribute, and the divisor's question by version. */
static void
test_initial(
	struct gpu_share *share,
	unsigned version)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_value value;
	struct attribute_state state;
	GLint most;
	GLint index;
	int wrong;
	int error;

	printf("-- first values of version %u\n", version);
	error = context_new(share, version, &session, &context);
	if (error != 0) {
		check(0, "a context for the first values");
		return;
	}
	webgl_get_parameter(context, GL_MAX_VERTEX_ATTRIBS, &value);
	most = value.as.integers[0];
	wrong = 0;
	for (index = 0; index < most; index++) {
		attribute_read(context, (GLuint)index, &state);
		if (state.buffer != NULL || state.enabled != 0 || state.normalized != 0)
			wrong++;
		if (state.size != 4 || state.stride != 0 || state.type != GL_FLOAT || state.offset != 0)
			wrong++;
		if (state.current[0] != 0.0f || state.current[1] != 0.0f || state.current[2] != 0.0f || state.current[3] != 1.0f)
			wrong++;
	}
	check(wrong == 0 && error_is(context, GL_NO_ERROR), "every attribute's first values");

	/* The kinds of the answers. */
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &value);
	check(value.kind == WEBGL_VALUE_NULL, "no buffer is null");
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &value);
	check(value.kind == WEBGL_VALUE_BOOL && value.count == 1U, "ENABLED is a boolean");
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &value);
	check(value.kind == WEBGL_VALUE_BOOL, "NORMALIZED is a boolean");
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_SIZE, &value);
	check(value.kind == WEBGL_VALUE_INT, "SIZE is an integer");
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &value);
	check(value.kind == WEBGL_VALUE_INT, "STRIDE is an integer");
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_TYPE, &value);
	check(value.kind == WEBGL_VALUE_UINT, "TYPE is unsigned");
	webgl_get_vertex_attrib(context, 0U, GL_CURRENT_VERTEX_ATTRIB, &value);
	check(value.kind == WEBGL_VALUE_FLOATS && value.count == 4U, "CURRENT_VERTEX_ATTRIB is four floats");
	check(context->current_base[0] == GL_FLOAT, "the current value is of floats");

	/* The divisor is WebGL 2's and the extension's. */
	webgl_get_vertex_attrib(context, 0U, WEBGL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
	if (version == 2U) {
		check(value.kind == WEBGL_VALUE_INT && value.as.integers[0] == 0 && error_is(context, GL_NO_ERROR), "the divisor of WebGL 2");
	} else {
		check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_ENUM), "no divisor without the extension");
		context->instanced_arrays = 1;
		webgl_get_vertex_attrib(context, 0U, WEBGL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
		check(value.kind == WEBGL_VALUE_INT && value.as.integers[0] == 0 && error_is(context, GL_NO_ERROR), "the divisor with the extension");
	}
	webgl_vertex_attrib_divisor(context, 3U, 7U);
	webgl_get_vertex_attrib(context, 3U, WEBGL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
	check(value.as.integers[0] == 7 && gl_attribute(3U, GL_VERTEX_ATTRIB_ARRAY_DIVISOR) == 7, "vertexAttribDivisor");

	/* Names and numbers there are not. */
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_POINTER, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_ENUM), "getVertexAttrib of a bad name");
	webgl_get_vertex_attrib(context, 16U, GL_VERTEX_ATTRIB_ARRAY_SIZE, &value);
	check(value.kind == WEBGL_VALUE_NULL && error_is(context, GL_INVALID_VALUE), "getVertexAttrib of attribute 16");
	check(webgl_get_vertex_attrib_offset(context, 0U, GL_VERTEX_ATTRIB_ARRAY_SIZE) == 0 && error_is(context, GL_INVALID_ENUM), "getVertexAttribOffset of a bad name");
	check(webgl_get_vertex_attrib_offset(context, 16U, GL_VERTEX_ATTRIB_ARRAY_POINTER) == 0 && error_is(context, GL_INVALID_VALUE), "getVertexAttribOffset of attribute 16");
	webgl_vertex_attrib_divisor(context, 16U, 1U);
	check(error_is(context, GL_INVALID_VALUE), "vertexAttribDivisor of attribute 16");
	webgl_enable_vertex_attrib_array(context, 16U);
	check(error_is(context, GL_INVALID_VALUE), "enableVertexAttribArray of attribute 16");
	webgl_disable_vertex_attrib_array(context, 16U);
	check(error_is(context, GL_INVALID_VALUE), "disableVertexAttribArray of attribute 16");

	context_end(session, context);
}

/* The current values of vertexAttrib1f to 4fv, and enable and disable. */
static void
test_values(
	struct gpu_share *share)
{
	static const GLfloat given[5] = { 2.0f, 3.0f, 4.0f, 5.0f, 6.0f };
	static const float wanted[4][4] = {
		{ 2.0f, 0.0f, 0.0f, 1.0f },
		{ 2.0f, 3.0f, 0.0f, 1.0f },
		{ 2.0f, 3.0f, 4.0f, 1.0f },
		{ 2.0f, 3.0f, 4.0f, 5.0f }
	};
	struct webgl_session *session;
	struct webgl_context *context;
	struct attribute_state state;
	struct attribute_state before;
	GLfloat floats[4];
	unsigned components;
	int wrong;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for the current values");
		return;
	}
	wrong = 0;
	for (components = 1U; components <= 4U; components++) {
		webgl_vertex_attrib_floats(context, "vertexAttrib4fv", components, components, given, components);
		attribute_read(context, components, &state);
		if (memcmp(state.current, wanted[components - 1U], sizeof(state.current)) != 0)
			wrong++;
		glGetVertexAttribfv(components, GL_CURRENT_VERTEX_ATTRIB, floats);
		if (memcmp(floats, wanted[components - 1U], sizeof(floats)) != 0)
			wrong++;
	}
	check(wrong == 0 && error_is(context, GL_NO_ERROR), "vertexAttrib1f to 4f fill the rest");
	webgl_vertex_attrib_floats(context, "vertexAttrib2fv", 5U, 2U, given, 5U);
	attribute_read(context, 5U, &state);
	check(state.current[1] == 3.0f && state.current[2] == 0.0f && error_is(context, GL_NO_ERROR), "a longer array is taken");

	attribute_read(context, 1U, &before);
	webgl_vertex_attrib_floats(context, "vertexAttrib3fv", 1U, 3U, given, 2U);
	check(error_is(context, GL_INVALID_VALUE) && attribute_same(context, 1U, &before), "a short array");
	webgl_vertex_attrib_floats(context, "vertexAttrib1fv", 1U, 1U, NULL, 0U);
	check(error_is(context, GL_INVALID_VALUE) && attribute_same(context, 1U, &before), "no array");
	webgl_vertex_attrib_floats(context, "vertexAttrib1f", 16U, 1U, given, 1U);
	check(error_is(context, GL_INVALID_VALUE), "attribute 16");

	/* Attribute 0 is as the others. */
	webgl_vertex_attrib_floats(context, "vertexAttrib4f", 0U, 4U, given, 4U);
	attribute_read(context, 0U, &state);
	check(state.current[0] == 2.0f && state.current[3] == 5.0f, "attribute 0 keeps a value");

	/* Enable and disable. */
	webgl_enable_vertex_attrib_array(context, 2U);
	attribute_read(context, 2U, &state);
	check(state.enabled == 1 && gl_attribute(2U, GL_VERTEX_ATTRIB_ARRAY_ENABLED) == 1, "enableVertexAttribArray");
	webgl_disable_vertex_attrib_array(context, 2U);
	attribute_read(context, 2U, &state);
	check(state.enabled == 0 && gl_attribute(2U, GL_VERTEX_ATTRIB_ARRAY_ENABLED) == 0 && error_is(context, GL_NO_ERROR), "disableVertexAttribArray");

	context_end(session, context);
}

/* Deleting a buffer that the targets and attributes use. */
static void
test_delete(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *doomed;
	struct webgl_object *kept;
	struct webgl_object *indices;
	struct attribute_state state;
	struct attribute_state other;
	GLuint name;
	unsigned index;
	int wrong;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for the deletions");
		return;
	}
	doomed = webgl_create_buffer(context);
	kept = webgl_create_buffer(context);
	indices = webgl_create_buffer(context);

	/* Three attributes of the one, one of another, and the one on the array target. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, kept);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 64, GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 3U, 2, GL_FLOAT, GL_FALSE, 16, 8);
	webgl_enable_vertex_attrib_array(context, 3U);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, doomed);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 64, GL_STATIC_DRAW);
	for (index = 0U; index < 3U; index++) {
		webgl_vertex_attrib_pointer(context, index, 2, GL_SHORT, GL_TRUE, 8, 4);
		webgl_enable_vertex_attrib_array(context, index);
	}
	webgl_vertex_attrib_divisor(context, 1U, 2U);
	attribute_read(context, 3U, &other);
	name = doomed->name;
	check(doomed->holds == 5U, "the page, the target and three attributes hold it");

	webgl_delete_buffer(context, doomed);
	check(error_is(context, GL_NO_ERROR), "deleteBuffer of a used buffer");
	check(bound_buffer(context, GL_ARRAY_BUFFER_BINDING) == NULL && gl_integer(GL_ARRAY_BUFFER_BINDING) == 0, "the array target lets it go");
	wrong = 0;
	for (index = 0U; index < 3U; index++) {
		attribute_read(context, index, &state);
		if (state.buffer != NULL || state.offset != 0 || state.enabled != 1)
			wrong++;
		if (state.size != 2 || state.type != GL_SHORT || state.stride != 8 || state.normalized != 1)
			wrong++;
		if (gl_attribute(index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) != 0 || gl_pointer(index) != 0U)
			wrong++;
		if (gl_attribute(index, GL_VERTEX_ATTRIB_ARRAY_ENABLED) != 1)
			wrong++;
	}
	check(wrong == 0, "its attributes let it go in the layer and in OpenGL ES");
	check(gl_attribute(1U, GL_VERTEX_ATTRIB_ARRAY_DIVISOR) == 2, "the divisor stays");
	check(attribute_same(context, 3U, &other) && (GLuint)gl_attribute(3U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) == kept->name && gl_pointer(3U) == 8U, "another buffer's attribute stays");
	check(glIsBuffer(name) == GL_FALSE && doomed->name == 0U && doomed->holds == 1U, "OpenGL ES's buffer went at once");

	/* The indices of the arrays in use. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, kept);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, indices);
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, 8, GL_STATIC_DRAW);
	webgl_delete_buffer(context, indices);
	check(bound_buffer(context, GL_ELEMENT_ARRAY_BUFFER_BINDING) == NULL && gl_integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == 0, "the indices let it go");
	check(bound_buffer(context, GL_ARRAY_BUFFER_BINDING) == kept && (GLuint)gl_integer(GL_ARRAY_BUFFER_BINDING) == kept->name, "the array target keeps the other");
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, 8, GL_STATIC_DRAW);
	check(error_is(context, GL_INVALID_OPERATION), "no indices are bound after");

	webgl_object_drop(doomed);
	webgl_object_drop(kept);
	webgl_object_drop(indices);
	context_end(session, context);
}

/* The bindings and the attributes stay across a present, a clear and a new size. */
static void
test_present(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertices;
	struct webgl_object *indices;
	struct paint_shared_image *image;
	struct attribute_state before;
	unsigned round;
	int error;

	error = context_new(share, 2U, &session, &context);
	if (error != 0) {
		check(0, "a context for the present");
		return;
	}
	vertices = webgl_create_buffer(context);
	indices = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, vertices);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 64, GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 8, 16);
	webgl_enable_vertex_attrib_array(context, 0U);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, indices);
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, 8, GL_STATIC_DRAW);
	attribute_read(context, 0U, &before);

	/* A picture (the copy's objects are made and drawn with), then a new size. */
	for (round = 0U; round < 2U; round++) {
		webgl_clear(context, GL_COLOR_BUFFER_BIT);
		error = webgl_context_present(context, &image);
		check(error == 0, "a picture");
		if (error == 0)
			paint_shared_image_drop(image);
		if (round == 1U) {
			error = webgl_context_resize(context, 24U, 24U);
			check(error == 0, "a new size");
		}
		(void)webgl_context_begin(context);
		check((GLuint)gl_integer(GL_ARRAY_BUFFER_BINDING) == vertices->name, "ARRAY_BUFFER stays in OpenGL ES");
		check((GLuint)gl_integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == indices->name, "the indices stay in OpenGL ES");
		check(attribute_same(context, 0U, &before), "the attribute's answers stay");
		check((GLuint)gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) == vertices->name && gl_pointer(0U) == 16U && gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_ENABLED) == 1 && gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_STRIDE) == 8, "OpenGL ES's attribute stays");
	}
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 32, GL_STATIC_DRAW);
	check(error_is(context, GL_NO_ERROR) && buffer_is(context, GL_ARRAY_BUFFER, 32U, GL_STATIC_DRAW), "a buffer takes data after");

	webgl_object_drop(vertices);
	webgl_object_drop(indices);
	context_end(session, context);
}

/* A buffer that only an attribute holds, and contexts that end before and after their buffers. */
static void
test_holds(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *other;
	struct webgl_object *buffer;
	struct webgl_object *second;
	struct webgl_object *early;
	struct webgl_object *late;
	GLuint name;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for the holds");
		return;
	}
	buffer = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, NULL);
	name = buffer->name;
	webgl_object_drop(buffer);
	(void)webgl_context_begin(context);
	check(glIsBuffer(name) == GL_TRUE, "an attribute keeps a buffer the page dropped");

	/* Another buffer takes the attribute; the first goes at the next use. */
	second = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, second);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	(void)webgl_context_begin(context);
	check(glIsBuffer(name) == GL_FALSE, "it goes when the attribute lets it go");

	/* The same of the indices. */
	buffer = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, buffer);
	name = buffer->name;
	webgl_object_drop(buffer);
	(void)webgl_context_begin(context);
	check(glIsBuffer(name) == GL_TRUE, "the indices keep a buffer the page dropped");
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, NULL);
	(void)webgl_context_begin(context);
	check(glIsBuffer(name) == GL_FALSE, "it goes when the indices let it go");

	/* A context that ends before the page drops its buffers, and one that ends after. */
	error = context_make(session, 1U, &other);
	if (error == 0) {
		early = webgl_create_buffer(other);
		late = webgl_create_buffer(other);
		webgl_bind_buffer(other, GL_ARRAY_BUFFER, early);
		webgl_vertex_attrib_pointer(other, 1U, 2, GL_FLOAT, GL_FALSE, 0, 0);
		webgl_bind_buffer(other, GL_ELEMENT_ARRAY_BUFFER, late);
		webgl_buffer_data_size(other, GL_ELEMENT_ARRAY_BUFFER, 4, GL_STATIC_DRAW);
		webgl_object_drop(early);
		webgl_context_destroy(other);
		check(late->context == NULL && late->holds == 1U, "a buffer outlives its context");
		check(webgl_is_buffer(context, late) == 0, "and is none of another context");
		webgl_object_drop(late);
	} else {
		check(0, "a second context");
	}

	webgl_object_drop(second);
	context_end(session, context);
}

/* Primitive restart is on in WebGL 2 alone. */
static void
test_restart(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	unsigned version;
	GLboolean on;
	int error;

	for (version = 1U; version <= 2U; version++) {
		error = context_new(share, version, &session, &context);
		if (error != 0) {
			check(0, "a context for the restart");
			return;
		}
		on = glIsEnabled(GL_PRIMITIVE_RESTART_FIXED_INDEX);
		if (version == 2U) {
			check(on == GL_TRUE, "primitive restart is on in WebGL 2");
		} else {
			check(on == GL_FALSE, "primitive restart is off in WebGL 1");
		}
		check(context->limits.largest_index >= 0x00ffffffU, "the largest index is at least 2^24 - 1");
		check(error_is(context, GL_NO_ERROR), "no error from making the context");
		context_end(session, context);
	}
}

/* A lost context does nothing for any call and records nothing. */
static void
test_lost(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *buffer;
	struct webgl_object *made;
	struct webgl_value value;
	const unsigned char bytes[4] = { 1U, 2U, 3U, 4U };
	const GLfloat floats[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	GLenum first;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context to lose");
		return;
	}
	buffer = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_session_lose(context->session);
	first = webgl_get_error(context);
	check(first == WEBGL_CONTEXT_LOST_WEBGL, "the loss is told");

	made = webgl_create_buffer(context);
	check(made != NULL && made->name == 0U, "createBuffer gives an object of no GL name");
	check(made != NULL && webgl_is_buffer(context, made) == 0, "which is no buffer");
	webgl_object_drop(made);
	webgl_delete_buffer(context, buffer);
	check(!buffer->deleted, "deleteBuffer does nothing");
	check(webgl_is_buffer(context, buffer) == 0, "isBuffer is false");
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, NULL);
	webgl_bind_buffer(context, GL_TEXTURE_2D, buffer);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, -1, GL_STATIC_DRAW);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, bytes, 4U, GL_STATIC_DRAW);
	webgl_buffer_sub_data(context, GL_ARRAY_BUFFER, -1, bytes, 4U);
	webgl_get_buffer_parameter(context, GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &value);
	check(value.kind == WEBGL_VALUE_NULL, "getBufferParameter gives nothing");
	webgl_enable_vertex_attrib_array(context, 0U);
	webgl_disable_vertex_attrib_array(context, 99U);
	webgl_vertex_attrib_pointer(context, 99U, 9, GL_FIXED, GL_FALSE, -1, -1);
	webgl_vertex_attrib_divisor(context, 0U, 1U);
	webgl_vertex_attrib_floats(context, "vertexAttrib4f", 0U, 4U, floats, 4U);
	webgl_get_vertex_attrib(context, 0U, GL_VERTEX_ATTRIB_ARRAY_SIZE, &value);
	check(value.kind == WEBGL_VALUE_NULL, "getVertexAttrib gives nothing");
	check(webgl_get_vertex_attrib_offset(context, 0U, GL_VERTEX_ATTRIB_ARRAY_POINTER) == 0, "getVertexAttribOffset gives 0");
	first = webgl_get_error(context);
	check(first == GL_NO_ERROR, "no call records anything");
	check(context->bindings.array_buffer == buffer && context->arrays->attributes[0].enabled == 0 && context->arrays->attributes[0].divisor == 0U, "nothing changed");

	webgl_object_drop(buffer);
	context_end(session, context);
}

/*
 * The vertex array objects of OES_vertex_array_object: each keeps its own
 * arrays and indices, and a buffer deleted stays with the arrays that are not
 * in use.
 */
static void
test_vertex_arrays(
	struct gpu_share *share)
{
	static const float first[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	static const float second[6] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
	static const uint16_t indices[3] = { 0U, 1U, 2U };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *other;
	struct webgl_object *plain;
	struct webgl_object *held;
	struct webgl_object *elements;
	struct webgl_object *array;
	struct webgl_object *foreign;
	struct webgl_value value;
	GLuint held_name;
	GLuint elements_name;
	int matched;
	int error;

	error = context_new(share, 1U, &session, &context);
	if (error != 0) {
		check(0, "a context for vertex arrays");
		return;
	}
	error = context_make(session, 1U, &other);
	if (error != 0) {
		check(0, "a second context");
		context_end(session, context);
		return;
	}
	(void)webgl_context_begin(context);

	/* The binding's name is unknown before the extension is on. */
	webgl_get_parameter(context, GL_VERTEX_ARRAY_BINDING, &value);
	check(error_is(context, GL_INVALID_ENUM), "VERTEX_ARRAY_BINDING before the extension");
	check(webgl_extension_offered(context, WEBGL_EXT_VERTEX_ARRAY), "vertex arrays are offered");
	webgl_extension_enable(context, WEBGL_EXT_VERTEX_ARRAY);

	/* One is a vertex array once bound. */
	array = webgl_create_vertex_array(context);
	check(array != NULL && !webgl_is_vertex_array(context, array), "not a vertex array before the first bind");
	webgl_bind_vertex_array(context, array);
	check(webgl_is_vertex_array(context, array), "a vertex array once bound");
	webgl_get_parameter(context, GL_VERTEX_ARRAY_BINDING, &value);
	check(value.kind == WEBGL_VALUE_OBJECT && value.as.object == array, "VERTEX_ARRAY_BINDING");
	webgl_bind_vertex_array(context, NULL);
	webgl_get_parameter(context, GL_VERTEX_ARRAY_BINDING, &value);
	check(value.kind == WEBGL_VALUE_NULL || value.as.object == NULL, "VERTEX_ARRAY_BINDING of the default arrays");

	/* The default arrays read one buffer, the vertex array another with indices. */
	plain = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, plain);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, first, sizeof(first), GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(context, 0U);
	webgl_bind_vertex_array(context, array);
	check(bound_attribute(context, 0U) == NULL && gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_ENABLED) == GL_FALSE, "a new vertex array's arrays are off");
	held = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, held);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, second, sizeof(second), GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(context, 0U);
	elements = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, elements);
	webgl_buffer_data(context, GL_ELEMENT_ARRAY_BUFFER, indices, sizeof(indices), GL_STATIC_DRAW);
	held_name = held->name;
	elements_name = elements->name;
	webgl_bind_vertex_array(context, NULL);
	check(bound_attribute(context, 0U) == plain && bound_buffer(context, GL_ELEMENT_ARRAY_BUFFER_BINDING) == NULL, "the default arrays are as they were");
	check((GLuint)gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) == plain->name && gl_integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == 0, "OpenGL ES's default arrays");

	/* Deleted while another vertex array holds them, the buffers stay with it. */
	webgl_delete_buffer(context, held);
	webgl_delete_buffer(context, elements);
	check(error_is(context, GL_NO_ERROR) && !webgl_is_buffer(context, held), "buffers deleted while a vertex array holds them");
	webgl_bind_vertex_array(context, array);
	check(bound_attribute(context, 0U) == held && bound_buffer(context, GL_ELEMENT_ARRAY_BUFFER_BINDING) == elements, "the vertex array keeps deleted buffers");
	check((GLuint)gl_attribute(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) == held_name && (GLuint)gl_integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == elements_name, "OpenGL ES keeps them too");
	matched = contents_are(GL_ELEMENT_ARRAY_BUFFER, indices, sizeof(indices));
	check(matched && copy_is(elements, indices, sizeof(indices)), "the kept indices' bytes");

	/* A buffer deleted while its vertex array is bound leaves it. */
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, plain);
	webgl_vertex_attrib_pointer(context, 1U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_delete_buffer(context, plain);
	check(bound_attribute(context, 1U) == NULL && bound_attribute(context, 0U) == held, "a buffer deleted while its vertex array is bound leaves it");
	webgl_bind_vertex_array(context, NULL);
	check(bound_attribute(context, 0U) == plain, "the default arrays keep a buffer deleted while another is bound");

	/* Another context's vertex array is refused, and a deleted one. */
	(void)webgl_context_begin(other);
	webgl_extension_enable(other, WEBGL_EXT_VERTEX_ARRAY);
	foreign = webgl_create_vertex_array(other);
	(void)webgl_context_begin(context);
	webgl_bind_vertex_array(context, foreign);
	check(error_is(context, GL_INVALID_OPERATION), "another context's vertex array is not bound");
	(void)webgl_context_begin(other);
	webgl_delete_vertex_array(other, foreign);
	(void)webgl_context_begin(context);
	webgl_delete_vertex_array(context, foreign);
	check(error_is(context, GL_INVALID_OPERATION), "another context's deleted vertex array is still refused");
	webgl_bind_vertex_array(context, array);
	webgl_delete_vertex_array(context, array);
	webgl_get_parameter(context, GL_VERTEX_ARRAY_BINDING, &value);
	check(array->deleted && (value.kind == WEBGL_VALUE_NULL || value.as.object == NULL), "deleting the bound vertex array binds the default arrays");
	check(bound_attribute(context, 0U) == plain && !webgl_is_vertex_array(context, array), "the default arrays after it");
	webgl_bind_vertex_array(context, array);
	check(error_is(context, GL_INVALID_OPERATION), "a deleted vertex array is not bound");

	/* With its last hold gone, the buffer's OpenGL ES buffer goes at the next call. */
	webgl_object_drop(held);
	webgl_object_drop(elements);
	(void)webgl_context_begin(context);
	check(!glIsBuffer(held_name) && !glIsBuffer(elements_name), "the deleted buffers are gone");
	check(error_is(context, GL_NO_ERROR), "no error is left");

	webgl_object_drop(plain);
	webgl_object_drop(array);
	webgl_object_drop(foreign);
	webgl_context_destroy(other);
	context_end(session, context);
}

/* The buffer object an attribute of the arrays in use reads, or NULL. */
static struct webgl_object *
bound_attribute(
	struct webgl_context *context,
	GLuint index)
{
	struct webgl_value value;

	webgl_get_vertex_attrib(context, index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &value);
	if (value.kind != WEBGL_VALUE_OBJECT)
		return NULL;

	/* Succeeded: the buffer. */
	return value.as.object;
}
