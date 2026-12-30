/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of WebGL's layer (userland/desktop/libbrowser/webgl/), with
 * zedBSD's EGL and OpenGL ES over the host's Vulkan (lavapipe).  A second
 * Vulkan device stands for the page's renderer: it makes the maker of shared
 * images, and reads the images the layer presents.  Built and run by
 * webgl-core-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The device that stands for the page's renderer. */
struct reader {
	VkInstance instance;
	VkPhysicalDevice physical;
};

/* What a thread of the session cases finds: its own session, and the one it was told of. */
struct opened {
	struct gpu_share *share;
	const struct webgl_session *other;
	int differs;
};

/* The shaders of a triangle over the whole viewport in one colour. */
static const char *const fill_vertex =
	"attribute vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const fill_fragment =
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { gl_FragColor = colour; }\n";

/* The checks that failed. */
static unsigned failures;

static void check(int passed, const char *name);
static int reader_open(struct reader *reader);
static void reader_close(struct reader *reader);
static void attributes_all(struct webgl_attributes *attributes);
static void *session_on_thread(void *argument);
static void test_sessions(struct gpu_share *share);
static void test_attributes(struct gpu_share *share);
static void test_sizes(struct gpu_share *share);
static int context_new(struct gpu_share *share, const struct webgl_attributes *wanted, uint32_t width, uint32_t height, struct webgl_session **session, struct webgl_context **context);
static void context_end(struct webgl_session *session, struct webgl_context *context);
static GLuint fill_program(void);
static void fill_draw(GLuint program, float red, float green, float blue, float alpha);
static int pixel_read(GLint x, GLint y, unsigned char *pixel);
static int pixel_is(const unsigned char *pixel, int red, int green, int blue, int alpha);
static void test_first_contents(struct gpu_share *share);
static void test_missing_tests(struct gpu_share *share);
static void state_other(struct webgl_state *state);
static void state_check(const struct webgl_context *context);
static void floats_check(GLenum name, const GLfloat *wanted, unsigned count, const char *label);
static void integer_check(GLenum name, GLint wanted, const char *label);
static void test_state(struct gpu_share *share);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	struct reader reader;
	struct gpu_share *share;
	int error;

	/* The page's device and the maker on it. */
	error = reader_open(&reader);
	if (error != 0) {
		printf("no usable Vulkan device\n");
		return 1;
	}
	error = gpu_share_open(reader.instance, reader.physical, &share);
	if (error != 0) {
		printf("gpu_share_open: %s\n", strerror(error));
		return 1;
	}

	/* The cases. */
	test_sessions(share);
	test_attributes(share);
	test_sizes(share);
	test_first_contents(share);
	test_missing_tests(share);
	test_state(share);

	/* The end. */
	gpu_share_close(share);
	reader_close(&reader);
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

/* Makes the reader's instance, with the extensions of sharing, and takes its first physical device. */
static int
reader_open(
	struct reader *reader)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	uint32_t count;
	VkResult result;

	memset(reader, 0, sizeof(*reader));
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&create, NULL, &reader->instance);
	if (result != VK_SUCCESS)
		return EIO;
	count = 1U;
	result = vkEnumeratePhysicalDevices(reader->instance, &count, &reader->physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U)
		return ENODEV;

	/* Succeeded: the device is chosen. */
	return 0;
}

/* Ends the reader. */
static void
reader_close(
	struct reader *reader)
{
	vkDestroyInstance(reader->instance, NULL);
}

/* Attributes that ask for everything. */
static void
attributes_all(
	struct webgl_attributes *attributes)
{
	memset(attributes, 0, sizeof(*attributes));
	attributes->alpha = 1;
	attributes->depth = 1;
	attributes->stencil = 1;
	attributes->premultiplied_alpha = 1;
}

/* Another thread's session of the same origin is another one. */
static void *
session_on_thread(
	void *argument)
{
	struct opened *opened;
	struct webgl_session *session;
	int error;

	opened = argument;
	error = webgl_session_open(opened->share, "https://a.example", &session);
	if (error != 0)
		return NULL;
	if (session != opened->other)
		opened->differs = 1;
	webgl_session_close(session);
	return NULL;
}

/* One session an origin and thread, counted, eight at most. */
static void
test_sessions(
	struct gpu_share *share)
{
	struct webgl_session *sessions[WEBGL_SESSIONS];
	struct webgl_session *first;
	struct webgl_session *again;
	struct webgl_session *other;
	struct webgl_session *ninth;
	struct opened opened;
	pthread_t thread;
	char origin[64];
	unsigned index;
	unsigned opens;
	int error;

	/* The same origin and thread give the same session, another origin another. */
	error = webgl_session_open(share, "https://a.example", &first);
	check(error == 0, "a session opens");
	error = webgl_session_open(share, "https://a.example", &again);
	check(error == 0 && again == first, "the same origin and thread give the same session");
	error = webgl_session_open(share, "https://b.example", &other);
	check(error == 0 && other != first, "another origin gives another session");

	/* Another thread. */
	memset(&opened, 0, sizeof(opened));
	opened.share = share;
	opened.other = first;
	pthread_create(&thread, NULL, session_on_thread, &opened);
	pthread_join(thread, NULL);
	check(opened.differs == 1, "another thread gives another session");
	webgl_session_close(first);
	webgl_session_close(again);
	webgl_session_close(other);

	/* Eight are open at once, the ninth is refused, and closing one makes room. */
	opens = 0U;
	for (index = 0U; index < WEBGL_SESSIONS; index++) {
		snprintf(origin, sizeof(origin), "https://%u.example", index);
		error = webgl_session_open(share, origin, &sessions[index]);
		if (error == 0)
			opens++;
	}
	check(opens == WEBGL_SESSIONS, "eight sessions open");
	error = webgl_session_open(share, "https://ninth.example", &ninth);
	check(error == EBUSY && ninth == NULL, "the ninth session is EBUSY");
	webgl_session_close(sessions[3]);
	error = webgl_session_open(share, "https://ninth.example", &ninth);
	check(error == 0, "a closed one makes room");
	sessions[3] = ninth;
	for (index = 0U; index < WEBGL_SESSIONS; index++)
		webgl_session_close(sessions[index]);
}

/* Contexts of both versions with each attribute, which are really given. */
static void
test_attributes(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct webgl_attributes given;
	char name[96];
	unsigned version;
	unsigned which;
	int error;
	int same;

	/* A session for the contexts. */
	error = webgl_session_open(share, "https://a.example", &session);
	check(error == 0, "a session for the contexts");
	if (error != 0)
		return;

	/* Each version with each attribute alone. */
	for (version = 1U; version <= 2U; version++) {
		for (which = 0U; which < 6U; which++) {
			memset(&wanted, 0, sizeof(wanted));
			if (which == 0U)
				wanted.alpha = 1;
			if (which == 1U)
				wanted.antialias = 1;
			if (which == 2U)
				wanted.premultiplied_alpha = 1;
			if (which == 3U)
				wanted.preserve_drawing_buffer = 1;
			if (which == 4U)
				wanted.depth = 1;
			if (which == 5U)
				wanted.stencil = 1;
			error = webgl_context_create(session, version, &wanted, 300U, 150U, &context);
			same = 0;
			if (error == 0) {
				webgl_context_attributes(context, &given);
				if (memcmp(&wanted, &given, sizeof(wanted)) == 0)
					same = 1;
				webgl_context_destroy(context);
			}
			snprintf(name, sizeof(name), "a WebGL %u context with attribute set %u is made and given as asked", version, which);
			check(error == 0 && same, name);
		}
	}

	/* A version there is not. */
	attributes_all(&wanted);
	error = webgl_context_create(session, 3U, &wanted, 1U, 1U, &context);
	check(error == ENOTSUP && context == NULL, "a version that is not there is ENOTSUP");
	webgl_session_close(session);
}

/* The size asked for is held to what the device allows. */
static void
test_sizes(
	struct gpu_share *share)
{
	static const uint32_t wanted_sizes[3][2] = { { 0U, 0U }, { 20000U, 10U }, { 300U, 150U } };
	static const uint32_t real_sizes[3][2] = { { 1U, 1U }, { 8192U, 10U }, { 300U, 150U } };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	uint32_t width;
	uint32_t height;
	unsigned index;
	char name[96];
	int error;
	int right;

	attributes_all(&wanted);
	for (index = 0U; index < 3U; index++) {
		error = context_new(share, &wanted, wanted_sizes[index][0], wanted_sizes[index][1], &session, &context);
		right = 0;
		if (error == 0) {
			webgl_context_size(context, &width, &height);
			if (width == real_sizes[index][0] && height == real_sizes[index][1])
				right = 1;
			context_end(session, context);
		}
		snprintf(name, sizeof(name), "a buffer of %ux%u is %ux%u", wanted_sizes[index][0], wanted_sizes[index][1], real_sizes[index][0], real_sizes[index][1]);
		check(error == 0 && right, name);
	}
}

/* A session with one WebGL 1 context of the attributes, begun.  0 or an errno value. */
static int
context_new(
	struct gpu_share *share,
	const struct webgl_attributes *wanted,
	uint32_t width,
	uint32_t height,
	struct webgl_session **session,
	struct webgl_context **context)
{
	int error;

	error = webgl_session_open(share, "https://a.example", session);
	if (error != 0)
		return error;
	error = webgl_context_create(*session, 1U, wanted, width, height, context);
	if (error == 0)
		error = webgl_context_begin(*context);
	if (error != 0) {
		webgl_session_close(*session);
		return error;
	}

	/* Succeeded: it is current. */
	return 0;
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

/* A program that fills with a uniform colour, with its attribute at 0. */
static GLuint
fill_program(
	void)
{
	GLuint vertex;
	GLuint fragment;
	GLuint program;

	vertex = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(vertex, 1, &fill_vertex, NULL);
	glCompileShader(vertex);
	fragment = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(fragment, 1, &fill_fragment, NULL);
	glCompileShader(fragment);
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glBindAttribLocation(program, 0U, "position");
	glLinkProgram(program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	return program;
}

/* Draws the triangle over everything, as a page would: its own program and array in client memory. */
static void
fill_draw(
	GLuint program,
	float red,
	float green,
	float blue,
	float alpha)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	GLint place;

	glUseProgram(program);
	place = glGetUniformLocation(program, "colour");
	glUniform4f(place, red, green, blue, alpha);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray(0U);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray(0U);
}

/* Reads one pixel of the bound framebuffer; 0 when an error was recorded. */
static int
pixel_read(
	GLint x,
	GLint y,
	unsigned char *pixel)
{
	GLenum error;

	memset(pixel, 0x7f, 4U);
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	error = glGetError();
	if (error != GL_NO_ERROR)
		return 0;

	/* Succeeded: read. */
	return 1;
}

/* Tells whether a pixel is the colour, within one step. */
static int
pixel_is(
	const unsigned char *pixel,
	int red,
	int green,
	int blue,
	int alpha)
{
	int wanted[4];
	unsigned channel;
	int far;

	wanted[0] = red;
	wanted[1] = green;
	wanted[2] = blue;
	wanted[3] = alpha;
	for (channel = 0U; channel < 4U; channel++) {
		far = (int)pixel[channel] - wanted[channel];
		if (far < -1 || far > 1)
			return 0;
	}

	/* Succeeded: it is that colour. */
	return 1;
}

/* The buffer starts transparent black, or opaque black without alpha, where alpha stays 1. */
static void
test_first_contents(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	unsigned char pixel[4];
	GLuint program;
	int error;
	int read;
	int right;

	/* With alpha. */
	attributes_all(&wanted);
	error = context_new(share, &wanted, 16U, 16U, &session, &context);
	right = 0;
	if (error == 0) {
		read = pixel_read(3, 3, pixel);
		if (read)
			right = pixel_is(pixel, 0, 0, 0, 0);
		context_end(session, context);
	}
	check(error == 0 && right, "a buffer with alpha starts as transparent black");

	/* Without alpha. */
	wanted.alpha = 0;
	error = context_new(share, &wanted, 16U, 16U, &session, &context);
	if (error != 0) {
		check(0, "a context without alpha");
		return;
	}
	read = pixel_read(3, 3, pixel);
	right = 0;
	if (read)
		right = pixel_is(pixel, 0, 0, 0, 255);
	check(right, "a buffer without alpha starts as opaque black");

	/* A clear the page asks for with alpha 0 leaves 1: its values reach OpenGL ES through the layer's state. */
	context->state.clear_color[0] = 0.5f;
	context->state.clear_color[1] = 0.25f;
	context->state.clear_color[3] = 0.0f;
	webgl_state_restore(context);
	glClear(GL_COLOR_BUFFER_BIT);
	read = pixel_read(3, 3, pixel);
	right = 0;
	if (read)
		right = pixel_is(pixel, 128, 64, 0, 255);
	check(right, "without alpha a clear of alpha 0 reads alpha 1");

	/* Blending, which reads the destination's alpha, sees 1 and writes none. */
	program = fill_program();
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA);
	fill_draw(program, 0.0f, 0.0f, 1.0f, 0.25f);
	read = pixel_read(3, 3, pixel);
	right = 0;
	if (read)
		right = pixel_is(pixel, 0, 0, 255, 255);
	check(right, "without alpha blending sees a destination alpha of 1 and leaves it");
	glDeleteProgram(program);
	context_end(session, context);
}

/* A test of a buffer that was not asked for is off, whatever the page set. */
static void
test_missing_tests(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	unsigned char pixel[4];
	GLuint program;
	unsigned which;
	int error;
	int drawn;
	int expected;
	int read;
	char name[96];

	/* Depth alone, stencil alone, and both (where the stencil test does keep the triangle out). */
	for (which = 0U; which < 3U; which++) {
		memset(&wanted, 0, sizeof(wanted));
		wanted.alpha = 1;
		wanted.depth = 1;
		wanted.stencil = 1;
		if (which == 0U)
			wanted.stencil = 0;
		if (which == 1U)
			wanted.depth = 0;
		error = context_new(share, &wanted, 16U, 16U, &session, &context);
		if (error != 0) {
			check(0, "a context for the tests");
			continue;
		}

		/* The page turns on a test that never passes. */
		program = fill_program();
		if (which == 1U) {
			context->state.depth_test = 1;
			context->state.depth_function = GL_NEVER;
		} else {
			context->state.stencil_test = 1;
			context->state.stencil_function[0] = GL_NEVER;
			context->state.stencil_function[1] = GL_NEVER;
		}
		webgl_state_restore(context);
		fill_draw(program, 1.0f, 0.0f, 0.0f, 1.0f);
		read = pixel_read(3, 3, pixel);
		drawn = 0;
		if (read)
			drawn = pixel_is(pixel, 255, 0, 0, 255);
		expected = 1;
		if (which == 2U)
			expected = 0;
		if (which == 0U)
			snprintf(name, sizeof(name), "depth alone: a stencil test that never passes changes nothing");
		if (which == 1U)
			snprintf(name, sizeof(name), "stencil alone: a depth test that never passes changes nothing");
		if (which == 2U)
			snprintf(name, sizeof(name), "with a stencil buffer the stencil test does keep the triangle out");
		check(read && drawn == expected, name);
		glDeleteProgram(program);
		context_end(session, context);
	}
}

/* Every field with a value that is not its first one. */
static void
state_other(
	struct webgl_state *state)
{
	unsigned channel;

	state->blend = 1;
	state->cull_face = 1;
	state->depth_test = 1;
	state->dither = 0;
	state->polygon_offset_fill = 1;
	state->sample_alpha_to_coverage = 1;
	state->sample_coverage = 1;
	state->scissor_test = 1;
	state->stencil_test = 1;
	for (channel = 0U; channel < 4U; channel++) {
		state->viewport[channel] = (GLint)(1U + channel * 3U);
		state->scissor[channel] = (GLint)(2U + channel * 3U);
	}
	state->clear_color[0] = 0.25f;
	state->clear_color[1] = 0.5f;
	state->clear_color[2] = 0.75f;
	state->clear_color[3] = 0.125f;
	state->clear_depth = 0.5f;
	state->clear_stencil = 7;
	state->color_mask[0] = GL_FALSE;
	state->color_mask[2] = GL_FALSE;
	state->depth_mask = GL_FALSE;
	state->stencil_mask[0] = 0x5aU;
	state->stencil_mask[1] = 0xa5U;
	state->blend_source[0] = GL_SRC_ALPHA;
	state->blend_source[1] = GL_DST_ALPHA;
	state->blend_destination[0] = GL_ONE_MINUS_SRC_ALPHA;
	state->blend_destination[1] = GL_ONE;
	state->blend_equation[0] = GL_FUNC_SUBTRACT;
	state->blend_equation[1] = GL_FUNC_REVERSE_SUBTRACT;
	state->blend_color[0] = 0.125f;
	state->blend_color[1] = 0.25f;
	state->blend_color[2] = 0.5f;
	state->blend_color[3] = 0.75f;
	state->depth_function = GL_GREATER;
	state->depth_near = 0.25f;
	state->depth_far = 0.75f;
	state->stencil_function[0] = GL_NOTEQUAL;
	state->stencil_function[1] = GL_LEQUAL;
	state->stencil_reference[0] = 3;
	state->stencil_reference[1] = 5;
	state->stencil_value_mask[0] = 0x0fU;
	state->stencil_value_mask[1] = 0xf0U;
	state->stencil_fail[0] = GL_INCR;
	state->stencil_fail[1] = GL_DECR;
	state->stencil_depth_fail[0] = GL_REPLACE;
	state->stencil_depth_fail[1] = GL_INVERT;
	state->stencil_pass[0] = GL_INCR_WRAP;
	state->stencil_pass[1] = GL_DECR_WRAP;
	state->cull_mode = GL_FRONT;
	state->front_face = GL_CW;
	state->line_width = 2.0f;
	state->polygon_offset_factor = 1.5f;
	state->polygon_offset_units = 2.5f;
	state->sample_coverage_value = 0.5f;
	state->sample_coverage_invert = GL_TRUE;
	state->active_texture = GL_TEXTURE3;
}

/* Compares the float state of a name. */
static void
floats_check(
	GLenum name,
	const GLfloat *wanted,
	unsigned count,
	const char *label)
{
	GLfloat values[4];
	unsigned index;
	GLfloat far;
	int same;

	memset(values, 0, sizeof(values));
	glGetFloatv(name, values);
	same = 1;
	for (index = 0U; index < count; index++) {
		far = values[index] - wanted[index];
		if (far < -0.01f || far > 0.01f)
			same = 0;
	}
	check(same, label);
}

/* Compares the integer state of a name. */
static void
integer_check(
	GLenum name,
	GLint wanted,
	const char *label)
{
	GLint value;

	value = -12345;
	glGetIntegerv(name, &value);
	check(value == wanted, label);
}

/* What OpenGL ES holds is what the context's state says, and no binding of the layer's is left. */
static void
state_check(
	const struct webgl_context *context)
{
	const struct webgl_state *state;
	GLint rectangle[4];
	GLboolean mask[4];
	GLboolean depth_mask;
	GLfloat range[2];
	GLfloat invert;
	GLenum error;

	state = &context->state;

	/* The capabilities. */
	check(glIsEnabled(GL_BLEND) == GL_TRUE, "blend is on");
	check(glIsEnabled(GL_CULL_FACE) == GL_TRUE, "cull face is on");
	check(glIsEnabled(GL_DEPTH_TEST) == GL_TRUE, "the depth test is on");
	check(glIsEnabled(GL_DITHER) == GL_FALSE, "dither is off");
	check(glIsEnabled(GL_POLYGON_OFFSET_FILL) == GL_TRUE, "polygon offset is on");
	check(glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE) == GL_TRUE, "alpha to coverage is on");
	check(glIsEnabled(GL_SAMPLE_COVERAGE) == GL_TRUE, "sample coverage is on");
	check(glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE, "the scissor test is on");
	check(glIsEnabled(GL_STENCIL_TEST) == GL_TRUE, "the stencil test is on");

	/* The rectangles and the clear values. */
	glGetIntegerv(GL_VIEWPORT, rectangle);
	check(memcmp(rectangle, state->viewport, sizeof(rectangle)) == 0, "the viewport");
	glGetIntegerv(GL_SCISSOR_BOX, rectangle);
	check(memcmp(rectangle, state->scissor, sizeof(rectangle)) == 0, "the scissor box");
	floats_check(GL_COLOR_CLEAR_VALUE, state->clear_color, 4U, "the clear colour");
	floats_check(GL_DEPTH_CLEAR_VALUE, &state->clear_depth, 1U, "the clear depth");
	integer_check(GL_STENCIL_CLEAR_VALUE, state->clear_stencil, "the clear stencil");

	/* The masks. */
	glGetBooleanv(GL_COLOR_WRITEMASK, mask);
	check(memcmp(mask, state->color_mask, sizeof(mask)) == 0, "the colour mask");
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
	check(depth_mask == state->depth_mask, "the depth mask");
	integer_check(GL_STENCIL_WRITEMASK, (GLint)state->stencil_mask[0], "the front stencil mask");
	integer_check(GL_STENCIL_BACK_WRITEMASK, (GLint)state->stencil_mask[1], "the back stencil mask");

	/* Blending. */
	integer_check(GL_BLEND_SRC_RGB, (GLint)state->blend_source[0], "the colour source factor");
	integer_check(GL_BLEND_SRC_ALPHA, (GLint)state->blend_source[1], "the alpha source factor");
	integer_check(GL_BLEND_DST_RGB, (GLint)state->blend_destination[0], "the colour destination factor");
	integer_check(GL_BLEND_DST_ALPHA, (GLint)state->blend_destination[1], "the alpha destination factor");
	integer_check(GL_BLEND_EQUATION_RGB, (GLint)state->blend_equation[0], "the colour equation");
	integer_check(GL_BLEND_EQUATION_ALPHA, (GLint)state->blend_equation[1], "the alpha equation");
	floats_check(GL_BLEND_COLOR, state->blend_color, 4U, "the blend colour");

	/* The depth test. */
	integer_check(GL_DEPTH_FUNC, (GLint)state->depth_function, "the depth function");
	range[0] = state->depth_near;
	range[1] = state->depth_far;
	floats_check(GL_DEPTH_RANGE, range, 2U, "the depth range");

	/* The stencil test. */
	integer_check(GL_STENCIL_FUNC, (GLint)state->stencil_function[0], "the front stencil function");
	integer_check(GL_STENCIL_BACK_FUNC, (GLint)state->stencil_function[1], "the back stencil function");
	integer_check(GL_STENCIL_REF, state->stencil_reference[0], "the front reference");
	integer_check(GL_STENCIL_BACK_REF, state->stencil_reference[1], "the back reference");
	integer_check(GL_STENCIL_VALUE_MASK, (GLint)state->stencil_value_mask[0], "the front value mask");
	integer_check(GL_STENCIL_BACK_VALUE_MASK, (GLint)state->stencil_value_mask[1], "the back value mask");
	integer_check(GL_STENCIL_FAIL, (GLint)state->stencil_fail[0], "the front stencil fail");
	integer_check(GL_STENCIL_BACK_FAIL, (GLint)state->stencil_fail[1], "the back stencil fail");
	integer_check(GL_STENCIL_PASS_DEPTH_FAIL, (GLint)state->stencil_depth_fail[0], "the front depth fail");
	integer_check(GL_STENCIL_BACK_PASS_DEPTH_FAIL, (GLint)state->stencil_depth_fail[1], "the back depth fail");
	integer_check(GL_STENCIL_PASS_DEPTH_PASS, (GLint)state->stencil_pass[0], "the front pass");
	integer_check(GL_STENCIL_BACK_PASS_DEPTH_PASS, (GLint)state->stencil_pass[1], "the back pass");

	/* The rasterizer. */
	integer_check(GL_CULL_FACE_MODE, (GLint)state->cull_mode, "the cull mode");
	integer_check(GL_FRONT_FACE, (GLint)state->front_face, "the front face");
	floats_check(GL_LINE_WIDTH, &state->line_width, 1U, "the line width");
	floats_check(GL_POLYGON_OFFSET_FACTOR, &state->polygon_offset_factor, 1U, "the offset factor");
	floats_check(GL_POLYGON_OFFSET_UNITS, &state->polygon_offset_units, 1U, "the offset units");
	floats_check(GL_SAMPLE_COVERAGE_VALUE, &state->sample_coverage_value, 1U, "the coverage value");
	invert = (GLfloat)state->sample_coverage_invert;
	floats_check(GL_SAMPLE_COVERAGE_INVERT, &invert, 1U, "the coverage inversion");

	/* The bindings. */
	integer_check(GL_ACTIVE_TEXTURE, (GLint)state->active_texture, "the active texture");
	integer_check(GL_CURRENT_PROGRAM, 0, "no program is bound");
	integer_check(GL_VERTEX_ARRAY_BINDING, 0, "no vertex array is bound");
	integer_check(GL_ARRAY_BUFFER_BINDING, 0, "no array buffer is bound");
	integer_check(GL_RENDERBUFFER_BINDING, 0, "no renderbuffer is bound");
	integer_check(GL_TEXTURE_BINDING_2D, 0, "no texture is bound to the active unit");
	integer_check(GL_FRAMEBUFFER_BINDING, (GLint)context->drawbuffer.framebuffer, "the drawing buffer is bound");
	error = glGetError();
	check(error == GL_NO_ERROR, "no error is left");
}

/* The page's state comes back after the layer's own drawing. */
static void
test_state(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	int error;

	attributes_all(&wanted);
	error = context_new(share, &wanted, 64U, 64U, &session, &context);
	if (error != 0) {
		check(0, "a context for the state");
		return;
	}
	state_other(&context->state);
	webgl_state_restore(context);
	state_check(context);
	context_end(session, context);
}
