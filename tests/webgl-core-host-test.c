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
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest side of an image the reader reads. */
#define READ_SIDE		512U

/* The rounds each thread draws, and the rounds that make, show and end a context. */
#define THREAD_ROUNDS		50U
#define CYCLES			200U

/* The draws, each over a drawing buffer of this side, that still run when a wait for them is said to have run out. */
#define LONG_DRAWS		200U
#define LONG_SIDE		1024U

/* The device that stands for the page's renderer: it reads each presented image back into a buffer. */
struct reader {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkBuffer buffer;
	VkDeviceMemory buffer_memory;
	uint8_t *map;
	uint32_t width;
};

/* What a thread of the session cases finds: whether it is given the session it was told of. */
struct opened {
	struct gpu_share *share;
	const struct webgl_session *other;
	int same;
};

/* What a thread that ends makes, for the thread that draws with it afterwards. */
struct made {
	struct gpu_share *share;
	struct webgl_context *context;
};

/* What a drawing thread is given, and what it found wrong. */
struct painter {
	struct gpu_share *share;
	int green;
	unsigned wrong;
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

/* Nonzero makes the next wait for a fence say at once that its time ran out (vkWaitForFences below). */
static int wait_expires;

static void check(int passed, const char *name);
static int reader_open(struct reader *reader);
static void reader_close(struct reader *reader);
static void attributes_all(struct webgl_attributes *attributes);
static void *session_on_thread(void *argument);
static void *context_on_thread(void *argument);
static void test_sessions(struct gpu_share *share);
static void test_attributes(struct gpu_share *share);
static void test_sizes(struct gpu_share *share);
static int context_new(struct gpu_share *share, const void *agent, const struct webgl_attributes *wanted, uint32_t width, uint32_t height, struct webgl_session **session, struct webgl_context **context);
static void context_end(struct webgl_session *session, struct webgl_context *context);
static GLuint fill_program(void);
static void fill_draw(GLuint program, float red, float green, float blue, float alpha);
static GLuint corners_attribute(const GLfloat *corners, size_t bytes);
static int pixel_read(GLint x, GLint y, unsigned char *pixel);
static int pixel_is(const unsigned char *pixel, int red, int green, int blue, int alpha);
static void test_first_contents(struct gpu_share *share);
static void test_missing_tests(struct gpu_share *share);
static void state_other(struct webgl_state *state);
static void state_check(const struct webgl_context *context);
static void floats_check(GLenum name, const GLfloat *wanted, unsigned count, const char *label);
static void integer_check(GLenum name, GLint wanted, const char *label);
static void test_state(struct gpu_share *share, struct reader *reader);
static int reader_device(struct reader *reader);
static int reader_picture(struct reader *reader, const struct paint_shared_image *image);
static int reader_record(struct reader *reader, VkImage image, uint32_t width, uint32_t height);
static int reader_is(const struct reader *reader, uint32_t x, uint32_t y, int red, int green, int blue, int alpha);
static int frame(struct webgl_context *context, GLuint program, float red, float green, float blue, float alpha, struct paint_shared_image **image);
static void *paint_on_thread(void *argument);
static void test_threads(struct gpu_share *share);
static void test_picture(struct gpu_share *share, struct reader *reader);
static void test_antialias(struct gpu_share *share, struct reader *reader);
static void test_waiting(struct gpu_share *share, struct reader *reader);
static void test_preserve(struct gpu_share *share);
static void test_resize(struct gpu_share *share, struct reader *reader);
static int flying_take(struct webgl_context *context, struct paint_shared_image **image);
static void flying_draw(struct webgl_context *context, GLuint program, float red, float green, float blue, unsigned draws);
static int flying_holds_three(struct webgl_context *context, GLuint program);
static void test_flying(struct gpu_share *share, struct reader *reader);
static void test_flying_gone(struct gpu_share *share);
static unsigned count_descriptors(void);
static void test_work(struct gpu_share *share);
static void test_cycles(struct gpu_share *share);
static void test_lost(struct gpu_share *share, struct reader *reader);
static void test_lost_alone(struct gpu_share *share, struct reader *reader);
static void test_expired(struct gpu_share *share, struct reader *reader);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	struct reader reader;
	struct gpu_share *share;
	int error;

	/* The program's threads, with which the process's table of GPU sessions is locked. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("browser_threads_set: %s\n", strerror(error));
		return 1;
	}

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
	test_state(share, &reader);
	test_threads(share);
	test_picture(share, &reader);
	test_antialias(share, &reader);
	test_waiting(share, &reader);
	test_preserve(share);
	test_resize(share, &reader);
	test_flying(share, &reader);
	test_flying_gone(share);
	test_work(share);
	test_cycles(share);
	test_lost(share, &reader);
	test_lost_alone(share, &reader);
	test_expired(share, &reader);

	/* The end. */
	gpu_share_close(share);
	reader_close(&reader);
	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all held. */
	return 0;
}

/*
 * Takes the place of the Vulkan library's for the libraries under test: a
 * wait fails with its time run out when the test asks, while the device
 * still runs what was submitted.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkWaitForFences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout)
{
	PFN_vkWaitForFences wait;

	/* The one wait asked for. */
	if (wait_expires) {
		wait_expires = 0;
		return VK_TIMEOUT;
	}

	/* The library's own. */
	wait = (PFN_vkWaitForFences)vkGetDeviceProcAddr(device, "vkWaitForFences");
	return wait(device, count, fences, all, timeout);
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

	/* Succeeded: the device is chosen, and one is made to read with. */
	return reader_device(reader);
}

/* Ends the reader. */
static void
reader_close(
	struct reader *reader)
{
	vkDestroyBuffer(reader->device, reader->buffer, NULL);
	vkFreeMemory(reader->device, reader->buffer_memory, NULL);
	vkDestroyFence(reader->device, reader->fence, NULL);
	vkDestroyCommandPool(reader->device, reader->pool, NULL);
	vkDestroyDevice(reader->device, NULL);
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

/* Another thread of the same agent is given the same session of an origin. */
static void *
session_on_thread(
	void *argument)
{
	struct opened *opened;
	struct webgl_session *session;
	int error;

	opened = argument;
	error = webgl_session_open(opened->share, opened->share, "https://a.example", &session);
	if (error != 0)
		return NULL;
	if (session == opened->other)
		opened->same = 1;
	webgl_session_close(session);
	return NULL;
}

/* A thread makes a context in a session of an agent of its own, leaves it and ends. */
static void *
context_on_thread(
	void *argument)
{
	struct made *made;
	struct webgl_session *session;
	struct webgl_attributes wanted;
	int error;

	made = argument;
	attributes_all(&wanted);
	error = webgl_session_open(made->share, made, "https://a.example", &session);
	if (error != 0)
		return NULL;
	error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &made->context);
	if (error != 0)
		made->context = NULL;
	webgl_session_close(session);
	webgl_thread_leave();
	return NULL;
}

/* One session an origin and agent, counted, sixteen at most, whichever thread asks. */
static void
test_sessions(
	struct gpu_share *share)
{
	struct webgl_session *sessions[WEBGL_SESSIONS];
	struct webgl_session *first;
	struct webgl_session *again;
	struct webgl_session *other;
	struct webgl_session *extra;
	struct webgl_session *stranger;
	struct gpu_session_place places[GPU_SESSIONS];
	struct opened opened;
	struct made made;
	pthread_t thread;
	unsigned char pixel[4];
	char origin[64];
	GLuint program;
	unsigned index;
	unsigned opens;
	int error;
	int right;
	int read;

	/* The same origin and agent give the same session, another origin or another agent another. */
	error = webgl_session_open(share, share, "https://a.example", &first);
	check(error == 0, "a session opens");
	error = webgl_session_open(share, share, "https://a.example", &again);
	check(error == 0 && again == first, "the same origin and agent give the same session");
	error = webgl_session_open(share, share, "https://b.example", &other);
	check(error == 0 && other != first, "another origin gives another session");
	error = webgl_session_open(share, &opened, "https://a.example", &stranger);
	check(error == 0 && stranger != first, "another agent on the same thread gives another session");

	/* Another thread. */
	memset(&opened, 0, sizeof(opened));
	opened.share = share;
	opened.other = first;
	pthread_create(&thread, NULL, session_on_thread, &opened);
	pthread_join(thread, NULL);
	check(opened.same == 1, "another thread of the agent gives the same session");
	webgl_session_close(first);
	webgl_session_close(again);
	webgl_session_close(other);
	webgl_session_close(stranger);

	/* A context made on a thread that has ended is drawn with and ended on this one. */
	memset(&made, 0, sizeof(made));
	made.share = share;
	pthread_create(&thread, NULL, context_on_thread, &made);
	pthread_join(thread, NULL);
	check(made.context != NULL, "a thread makes a context and ends");
	if (made.context != NULL) {
		right = 0;
		error = webgl_context_begin(made.context);
		if (error == 0) {
			program = fill_program();
			fill_draw(program, 0.0f, 1.0f, 0.0f, 1.0f);
			read = pixel_read(8, 8, pixel);
			if (read)
				right = pixel_is(pixel, 0, 255, 0, 255);
			glDeleteProgram(program);
		}
		check(right, "another thread draws with the context of an ended one");
		webgl_context_destroy(made.context);
	}

	/* Sixteen are open at once, the seventeenth is refused, and closing one makes room. */
	opens = 0U;
	for (index = 0U; index < WEBGL_SESSIONS; index++) {
		snprintf(origin, sizeof(origin), "https://%u.example", index);
		error = webgl_session_open(share, share, origin, &sessions[index]);
		if (error == 0)
			opens++;
	}
	check(opens == WEBGL_SESSIONS && opens == 16U, "sixteen sessions open");
	error = webgl_session_open(share, share, "https://extra.example", &extra);
	check(error == EBUSY && extra == NULL, "the seventeenth session is EBUSY");
	webgl_session_close(sessions[3]);
	error = webgl_session_open(share, share, "https://extra.example", &extra);
	check(error == 0, "a closed one makes room");
	sessions[3] = extra;
	for (index = 0U; index < WEBGL_SESSIONS; index++)
		webgl_session_close(sessions[index]);

	/* The places are the process's: those another layer holds leave none for WebGL, and a site that lost one is refused. */
	opens = 0U;
	for (index = 0U; index < GPU_SESSIONS; index++) {
		error = gpu_session_take("https://other.example", &places[index]);
		if (error == 0)
			opens++;
	}
	check(opens == GPU_SESSIONS, "the places of the process are taken");
	error = webgl_session_open(share, share, "https://a.example", &first);
	check(error == EBUSY && first == NULL, "no place is left for a WebGL session");
	for (index = 0U; index < GPU_SESSIONS; index++)
		gpu_session_give(&places[index]);
	gpu_session_blame("https://lost.example");
	error = webgl_session_open(share, share, "https://lost.example", &first);
	check(error == EPERM && first == NULL, "a site that lost a session is refused");
	gpu_session_forgive("https://lost.example");
	error = webgl_session_open(share, share, "https://lost.example", &first);
	check(error == 0, "a reload of its page lets it open again");
	webgl_session_close(first);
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
	error = webgl_session_open(share, share, "https://a.example", &session);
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
		error = context_new(share, share, &wanted, wanted_sizes[index][0], wanted_sizes[index][1], &session, &context);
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

/* A session of an agent with one WebGL 1 context of the attributes, begun.  0 or an errno value. */
static int
context_new(
	struct gpu_share *share,
	const void *agent,
	const struct webgl_attributes *wanted,
	uint32_t width,
	uint32_t height,
	struct webgl_session **session,
	struct webgl_context **context)
{
	int error;

	error = webgl_session_open(share, agent, "https://a.example", session);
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

/* Draws the triangle over everything, as a page would: its own program and array. */
static void
fill_draw(
	GLuint program,
	float red,
	float green,
	float blue,
	float alpha)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	GLuint buffer;
	GLint place;

	glUseProgram(program);
	place = glGetUniformLocation(program, "colour");
	glUniform4f(place, red, green, blue, alpha);
	buffer = corners_attribute(corners, sizeof(corners));
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray(0U);
	glDeleteBuffers(1, &buffer);
}

/* Attribute 0 reading corners from a buffer (the context reads no client arrays), enabled; gives the buffer. */
static GLuint
corners_attribute(
	const GLfloat *corners,
	size_t bytes)
{
	GLuint buffer;

	glGenBuffers(1, &buffer);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, corners, GL_STREAM_DRAW);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glBindBuffer(GL_ARRAY_BUFFER, 0U);
	glEnableVertexAttribArray(0U);

	/* Succeeded: the buffer it reads. */
	return buffer;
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
	error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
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
	error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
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
		error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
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

/* The page's state comes back after the layer's own drawing, which the page's state does not touch. */
static void
test_state(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLuint program;
	GLenum recorded;
	int error;
	int right;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 64U, 64U, &session, &context);
	if (error != 0) {
		check(0, "a context for the state");
		return;
	}
	program = fill_program();
	fill_draw(program, 1.0f, 0.0f, 0.0f, 1.0f);
	glDeleteProgram(program);
	webgl_context_drawn(context);
	state_other(&context->state);
	webgl_state_restore(context);
	state_check(context);

	/* A present, whose copy turns the page's state off and puts it back. */
	error = webgl_context_present(context, &image);
	check(error == 0, "a present with every state set");
	if (error == 0) {
		recorded = glGetError();
		check(recorded == GL_NO_ERROR, "the present records no error");
		state_check(context);
		error = reader_picture(reader, image);
		right = 0;
		if (error == 0)
			right = reader_is(reader, 63U, 63U, 255, 0, 0, 255) && reader_is(reader, 0U, 0U, 255, 0, 0, 255);
		check(right, "the picture is copied whole, whatever the page set");
		paint_shared_image_drop(image);
	}
	context_end(session, context);
}

/* Makes the reader's device, command buffer and the buffer it reads into. */
static int
reader_device(
	struct reader *reader)
{
	VkQueueFamilyProperties families[16];
	VkPhysicalDeviceMemoryProperties memory;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo commands;
	VkFenceCreateInfo fence;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkMemoryPropertyFlags wanted;
	float priority;
	uint32_t count;
	uint32_t index;
	uint32_t bit;
	void *map;
	VkResult result;

	/* A queue family that draws. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(reader->physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
			break;
	}
	if (index == count)
		return ENODEV;
	reader->family = index;

	/* The device, with the extensions that import. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = reader->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	create.enabledExtensionCount = GPU_SHARE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_extensions;
	result = vkCreateDevice(reader->physical, &create, NULL, &reader->device);
	if (result != VK_SUCCESS)
		return EIO;
	vkGetDeviceQueue(reader->device, reader->family, 0U, &reader->queue);

	/* The command buffer and its fence. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = reader->family;
	result = vkCreateCommandPool(reader->device, &pool, NULL, &reader->pool);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&commands, 0, sizeof(commands));
	commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	commands.commandPool = reader->pool;
	commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	commands.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(reader->device, &commands, &reader->command);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(reader->device, &fence, NULL, &reader->fence);
	if (result != VK_SUCCESS)
		return EIO;

	/* A buffer of the largest picture it reads, mapped. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = (VkDeviceSize)READ_SIDE * READ_SIDE * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	result = vkCreateBuffer(reader->device, &buffer, NULL, &reader->buffer);
	if (result != VK_SUCCESS)
		return EIO;
	vkGetBufferMemoryRequirements(reader->device, reader->buffer, &requirements);
	vkGetPhysicalDeviceMemoryProperties(reader->physical, &memory);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		bit = 1U << index;
		if ((requirements.memoryTypeBits & bit) != 0U && (memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}
	if (index == memory.memoryTypeCount)
		return ENODEV;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(reader->device, &allocate, NULL, &reader->buffer_memory);
	if (result != VK_SUCCESS)
		return ENOMEM;
	result = vkBindBufferMemory(reader->device, reader->buffer, reader->buffer_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkMapMemory(reader->device, reader->buffer_memory, 0U, VK_WHOLE_SIZE, 0U, &map);
	if (result != VK_SUCCESS)
		return EIO;
	reader->map = map;

	/* Succeeded: it can read. */
	return 0;
}

/* Imports a presented image as the page's renderer does, takes it and reads it into the buffer. */
static int
reader_picture(
	struct reader *reader,
	const struct paint_shared_image *image)
{
	VkImage imported;
	VkDeviceMemory memory;
	int error;

	/* Only pictures that fit the buffer are read. */
	if (image->layout.width > READ_SIDE || image->layout.height > READ_SIDE)
		return EINVAL;
	memset(reader->map, 0x7f, (size_t)READ_SIDE * READ_SIDE * 4U);
	error = gpu_share_import(reader->physical, reader->device, &image->layout, image->descriptor, &imported, &memory);
	if (error != 0)
		return error;
	error = reader_record(reader, imported, image->layout.width, image->layout.height);
	reader->width = image->layout.width;
	vkDestroyImage(reader->device, imported, NULL);
	vkFreeMemory(reader->device, memory, NULL);

	/* Succeeded when the copy ran. */
	return error;
}

/* Records the taking of the image and its copy, runs it and waits. */
static int
reader_record(
	struct reader *reader,
	VkImage image,
	uint32_t width,
	uint32_t height)
{
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier acquire;
	VkBufferMemoryBarrier written;
	VkBufferImageCopy copy;
	VkSubmitInfo submit;
	VkResult result;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(reader->command, &begin);
	if (result != VK_SUCCESS)
		return EIO;

	/* The pair of layouts the drawer released it with. */
	memset(&acquire, 0, sizeof(acquire));
	acquire.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	acquire.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	acquire.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	acquire.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	acquire.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	acquire.dstQueueFamilyIndex = reader->family;
	acquire.image = image;
	acquire.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	acquire.subresourceRange.levelCount = 1U;
	acquire.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(reader->command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &acquire);

	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = width;
	copy.imageExtent.height = height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(reader->command, image, VK_IMAGE_LAYOUT_GENERAL, reader->buffer, 1U, &copy);
	memset(&written, 0, sizeof(written));
	written.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	written.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	written.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.buffer = reader->buffer;
	written.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(reader->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 0U, NULL, 1U, &written, 0U, NULL);

	/* Run and waited for. */
	result = vkEndCommandBuffer(reader->command);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &reader->command;
	result = vkQueueSubmit(reader->queue, 1U, &submit, reader->fence);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkWaitForFences(reader->device, 1U, &reader->fence, VK_TRUE, UINT64_MAX);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkResetFences(reader->device, 1U, &reader->fence);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the buffer holds the picture. */
	return 0;
}

/* Tells whether a pixel of the picture read last is a colour; row 0 is the top. */
static int
reader_is(
	const struct reader *reader,
	uint32_t x,
	uint32_t y,
	int red,
	int green,
	int blue,
	int alpha)
{
	const uint8_t *pixel;

	pixel = reader->map + ((size_t)y * reader->width + x) * 4U;
	return pixel_is(pixel, red, green, blue, alpha);
}

/* One frame of a page: the whole buffer in one colour, presented. */
static int
frame(
	struct webgl_context *context,
	GLuint program,
	float red,
	float green,
	float blue,
	float alpha,
	struct paint_shared_image **image)
{
	int error;

	*image = NULL;
	error = webgl_context_begin(context);
	if (error != 0)
		return error;
	fill_draw(program, red, green, blue, alpha);
	webgl_context_drawn(context);
	error = webgl_context_present(context, image);

	/* Succeeded when presented. */
	return error;
}

/* A thread with a session and a reader of its own draws one colour and reads it, again and again. */
static void *
paint_on_thread(
	void *argument)
{
	struct painter *painter;
	struct reader reader;
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLuint program;
	float red;
	float green;
	unsigned round;
	int error;
	int right;

	painter = argument;
	red = 1.0f;
	green = 0.0f;
	if (painter->green) {
		red = 0.0f;
		green = 1.0f;
	}
	error = reader_open(&reader);
	if (error != 0) {
		painter->wrong = THREAD_ROUNDS;
		return NULL;
	}
	attributes_all(&wanted);
	error = context_new(painter->share, painter, &wanted, 32U, 32U, &session, &context);
	if (error != 0) {
		painter->wrong = THREAD_ROUNDS;
		reader_close(&reader);
		return NULL;
	}
	program = fill_program();
	for (round = 0U; round < THREAD_ROUNDS; round++) {
		error = frame(context, program, red, green, 0.0f, 1.0f, &image);
		right = 0;
		if (error == 0) {
			error = reader_picture(&reader, image);
			if (error == 0)
				right = reader_is(&reader, 16U, 16U, (int)(red * 255.0f), (int)(green * 255.0f), 0, 255);
			paint_shared_image_drop(image);
		}
		if (!right)
			painter->wrong++;
	}
	glDeleteProgram(program);
	context_end(session, context);
	reader_close(&reader);
	return NULL;
}

/* Two threads, each with its own session, do not mix their pictures. */
static void
test_threads(
	struct gpu_share *share)
{
	struct painter painters[2];
	pthread_t threads[2];
	unsigned index;

	for (index = 0U; index < 2U; index++) {
		memset(&painters[index], 0, sizeof(painters[index]));
		painters[index].share = share;
		painters[index].green = (int)index;
		pthread_create(&threads[index], NULL, paint_on_thread, &painters[index]);
	}
	for (index = 0U; index < 2U; index++)
		pthread_join(threads[index], NULL);
	check(painters[0].wrong == 0U && painters[1].wrong == 0U, "two threads draw 50 pictures each in their own colours");
}

/* The presented picture: its rows from the top, premultiplied, and opaque without alpha. */
static void
test_picture(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLenum recorded;
	int error;
	int right;

	/* The upper half of the canvas red, the lower green. */
	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 64U, 64U, &session, &context);
	if (error != 0) {
		check(0, "a context for the picture");
		return;
	}
	glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 32, 64, 32);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	webgl_context_drawn(context);
	error = webgl_context_present(context, &image);
	right = 0;
	if (error == 0) {
		recorded = glGetError();
		error = reader_picture(reader, image);
		if (error == 0 && recorded == GL_NO_ERROR)
			right = reader_is(reader, 5U, 0U, 255, 0, 0, 255) && reader_is(reader, 5U, 31U, 255, 0, 0, 255) &&
				reader_is(reader, 5U, 32U, 0, 255, 0, 255) && reader_is(reader, 5U, 63U, 0, 255, 0, 255);
		paint_shared_image_drop(image);
	}
	check(right, "the image's row 0 is the top of the canvas");
	context_end(session, context);

	/* Colours the page does not premultiply are premultiplied. */
	wanted.premultiplied_alpha = 0;
	error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
	if (error != 0) {
		check(0, "a context without premultiplied alpha");
		return;
	}
	glClearColor(1.0f, 0.0f, 0.0f, 0.5f);
	glClear(GL_COLOR_BUFFER_BIT);
	webgl_context_drawn(context);
	error = webgl_context_present(context, &image);
	right = 0;
	if (error == 0) {
		error = reader_picture(reader, image);
		if (error == 0)
			right = reader_is(reader, 8U, 8U, 128, 0, 0, 128);
		paint_shared_image_drop(image);
	}
	check(right, "(1, 0, 0, 0.5) not premultiplied is shown as (128, 0, 0, 128)");
	context_end(session, context);

	/* Without alpha the picture is opaque. */
	wanted.alpha = 0;
	error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
	if (error != 0) {
		check(0, "a context without alpha for the picture");
		return;
	}
	webgl_context_drawn(context);
	error = webgl_context_present(context, &image);
	right = 0;
	if (error == 0) {
		error = reader_picture(reader, image);
		if (error == 0)
			right = reader_is(reader, 8U, 8U, 0, 0, 0, 255);
		paint_shared_image_drop(image);
	}
	check(right, "without alpha the picture is opaque");
	context_end(session, context);
}

/* With antialiasing a slanted edge has colours in between. */
static void
test_antialias(
	struct gpu_share *share,
	struct reader *reader)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 1.0f, -0.7f, -1.0f, 0.9f };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct webgl_attributes given;
	struct paint_shared_image *image;
	GLuint buffer;
	GLuint program;
	GLint place;
	GLenum recorded;
	uint32_t index;
	unsigned between;
	uint8_t alpha;
	int error;

	attributes_all(&wanted);
	wanted.antialias = 1;
	error = context_new(share, share, &wanted, 64U, 64U, &session, &context);
	if (error != 0) {
		check(0, "a context with antialiasing");
		return;
	}
	webgl_context_attributes(context, &given);
	check(given.antialias == 1, "antialiasing is given");
	program = fill_program();
	glUseProgram(program);
	place = glGetUniformLocation(program, "colour");
	glUniform4f(place, 1.0f, 0.0f, 0.0f, 1.0f);
	buffer = corners_attribute(corners, sizeof(corners));
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray(0U);
	glDeleteBuffers(1, &buffer);
	webgl_context_drawn(context);
	between = 0U;
	error = webgl_context_present(context, &image);
	if (error == 0) {
		recorded = glGetError();
		error = reader_picture(reader, image);
		if (error == 0 && recorded == GL_NO_ERROR) {
			for (index = 0U; index < 64U * 64U; index++) {
				alpha = reader->map[index * 4U + 3U];
				if (alpha > 16U && alpha < 240U)
					between++;
			}
		}
		paint_shared_image_drop(image);
	}
	check(between > 8U, "an antialiased edge has colours in between");
	glDeleteProgram(program);
	context_end(session, context);
}

/* Three images held: the fourth present waits and gives EAGAIN, keeps the drawing, and succeeds once one is let go. */
static void
test_waiting(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *images[3];
	struct paint_shared_image *fourth;
	struct paint_shared_image *freed;
	struct timespec before;
	struct timespec after;
	GLuint program;
	long waited;
	unsigned index;
	int error;
	int right;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
	if (error != 0) {
		check(0, "a context for the waiting");
		return;
	}
	program = fill_program();
	for (index = 0U; index < 3U; index++) {
		error = frame(context, program, (float)index * 0.25f, 0.0f, 0.0f, 1.0f, &images[index]);
		if (error != 0)
			break;
	}
	check(index == 3U, "three pictures are held at once");
	if (index != 3U) {
		context_end(session, context);
		return;
	}
	check(images[0] != images[1] && images[1] != images[2] && images[0] != images[2], "each in an image of its own");

	/* The fourth finds none free. */
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = frame(context, program, 0.0f, 0.0f, 1.0f, 1.0f, &fourth);
	clock_gettime(CLOCK_MONOTONIC, &after);
	waited = (long)(after.tv_sec - before.tv_sec) * 1000L + (after.tv_nsec - before.tv_nsec) / 1000000L;
	check(error == EAGAIN && fourth == NULL, "the fourth present is EAGAIN");
	check(waited >= 100L && waited < 5000L, "after about 100 ms");

	/* One let go: the drawing that stayed is presented into it. */
	freed = images[1];
	paint_shared_image_drop(images[1]);
	error = webgl_context_present(context, &fourth);
	check(error == 0 && fourth == freed, "a present succeeds into the image let go");
	right = 0;
	if (error == 0) {
		error = reader_picture(reader, fourth);
		if (error == 0)
			right = reader_is(reader, 8U, 8U, 0, 0, 255, 255);
		paint_shared_image_drop(fourth);
	}
	check(right, "and it holds the fourth drawing");

	/* The first two pictures were not written over. */
	error = reader_picture(reader, images[2]);
	right = 0;
	if (error == 0)
		right = reader_is(reader, 8U, 8U, 128, 0, 0, 255);
	check(right, "a held picture is left as it was");
	paint_shared_image_drop(images[0]);
	paint_shared_image_drop(images[2]);
	glDeleteProgram(program);
	context_end(session, context);
}

/* A second present without a drawing gives nothing; an unpreserved buffer is cleared before its next use. */
static void
test_preserve(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	struct paint_shared_image *again;
	unsigned char pixel[4];
	GLuint program;
	int preserve;
	int error;
	int read;
	int right;
	char name[96];

	for (preserve = 0; preserve < 2; preserve++) {
		attributes_all(&wanted);
		wanted.preserve_drawing_buffer = preserve;
		error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
		if (error != 0) {
			check(0, "a context for the preserving");
			continue;
		}
		program = fill_program();
		error = frame(context, program, 1.0f, 0.0f, 0.0f, 1.0f, &image);
		check(error == 0, "a first present");
		if (error == 0)
			paint_shared_image_drop(image);
		error = webgl_context_present(context, &again);
		check(error == EALREADY && again == NULL, "a present without a drawing is EALREADY");
		error = webgl_context_begin(context);
		right = 0;
		read = 0;
		if (error == 0)
			read = pixel_read(8, 8, pixel);
		if (read && preserve)
			right = pixel_is(pixel, 255, 0, 0, 255);
		if (read && !preserve)
			right = pixel_is(pixel, 0, 0, 0, 0);
		snprintf(name, sizeof(name), "with preserveDrawingBuffer %d the next frame starts as it should", preserve);
		check(right, name);
		glDeleteProgram(program);
		context_end(session, context);
	}
}

/* New sizes: the buffer starts cleared, and pictures of the old sizes stay readable. */
static void
test_resize(
	struct gpu_share *share,
	struct reader *reader)
{
	static const uint32_t sizes[3][2] = { { 300U, 150U }, { 64U, 64U }, { 300U, 150U } };
	static const float colours[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *images[3];
	struct paint_shared_image *cleared;
	GLuint program;
	GLenum recorded;
	uint32_t width;
	uint32_t height;
	unsigned index;
	unsigned made;
	int error;
	int right;

	attributes_all(&wanted);
	wanted.antialias = 1;
	error = context_new(share, share, &wanted, 300U, 150U, &session, &context);
	if (error != 0) {
		check(0, "a context for the sizes");
		return;
	}
	program = fill_program();
	made = 0U;
	for (index = 0U; index < 3U; index++) {
		if (index != 0U) {
			/* A drawing not yet submitted goes with the old buffer. */
			fill_draw(program, 1.0f, 1.0f, 1.0f, 1.0f);
			webgl_context_drawn(context);
			error = webgl_context_resize(context, sizes[index][0], sizes[index][1]);
			recorded = glGetError();
			webgl_context_size(context, &width, &height);
			check(error == 0 && recorded == GL_NO_ERROR && width == sizes[index][0] && height == sizes[index][1], "a new size is given");
			webgl_context_drawn(context);
			right = 0;
			error = webgl_context_present(context, &cleared);
			if (error == 0) {
				error = reader_picture(reader, cleared);
				if (error == 0)
					right = reader_is(reader, 1U, 1U, 0, 0, 0, 0);
				paint_shared_image_drop(cleared);
			}
			check(right, "and the new buffer is cleared");
		}
		error = frame(context, program, colours[index][0], colours[index][1], colours[index][2], 1.0f, &images[index]);
		if (error != 0)
			break;
		made++;
	}
	check(made == 3U, "each size is presented");
	for (index = 0U; index < made; index++) {
		error = reader_picture(reader, images[index]);
		right = 0;
		if (error == 0 && images[index]->layout.width == sizes[index][0] && images[index]->layout.height == sizes[index][1])
			right = reader_is(reader, sizes[index][0] - 1U, sizes[index][1] - 1U,
				(int)(colours[index][0] * 255.0f), (int)(colours[index][1] * 255.0f), (int)(colours[index][2] * 255.0f), 255);
		check(right, "a picture of an earlier size is still read");
		paint_shared_image_drop(images[index]);
	}
	glDeleteProgram(program);
	context_end(session, context);
}

/* Takes the picture that runs, asking again while the device works on it; what the last take reported. */
static int
flying_take(
	struct webgl_context *context,
	struct paint_shared_image **image)
{
	struct timespec pause;
	unsigned tries;
	int error;

	/* Asked for 20 seconds at most. */
	pause.tv_sec = 0;
	pause.tv_nsec = 1000000L;
	error = EBUSY;
	for (tries = 0U; tries < 20000U && error == EBUSY; tries++) {
		error = webgl_context_present_take(context, image);
		if (error == EBUSY)
			(void)nanosleep(&pause, NULL);
	}

	/* The last answer. */
	return error;
}

/* Draws the whole buffer in one colour, as many times as asked. */
static void
flying_draw(
	struct webgl_context *context,
	GLuint program,
	float red,
	float green,
	float blue,
	unsigned draws)
{
	unsigned index;
	int error;

	error = webgl_context_begin(context);
	if (error != 0)
		return;
	for (index = 0U; index < draws; index++)
		fill_draw(program, red, green, blue, 1.0f);
	webgl_context_drawn(context);
}

/* Whether three pictures can be held at once, which takes every image of the context. */
static int
flying_holds_three(
	struct webgl_context *context,
	GLuint program)
{
	struct paint_shared_image *images[3];
	unsigned made;
	unsigned index;
	int error;

	made = 0U;
	for (index = 0U; index < 3U; index++) {
		error = frame(context, program, 0.5f, 0.5f, 0.5f, 1.0f, &images[index]);
		if (error != 0)
			break;
		made++;
	}
	for (index = 0U; index < made; index++)
		paint_shared_image_drop(images[index]);

	/* Succeeded when all three were given. */
	return made == 3U;
}

/* A picture begun runs while the page goes on, is taken when the device is done, and one runs at a time. */
static void
test_flying(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	struct paint_shared_image *other;
	GLuint program;
	unsigned char pixel[4];
	int error;
	int first;
	int read;
	int right;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 256U, 256U, &session, &context);
	if (error != 0) {
		check(0, "a context for the pictures that run");
		return;
	}
	program = fill_program();
	image = NULL;
	error = webgl_context_present_take(context, &image);
	check(error == EALREADY && image == NULL, "a take with no picture begun is EALREADY");
	error = webgl_context_present_begin(context);
	check(error == EALREADY, "a begin with nothing drawn is EALREADY");

	/* A long drawing, whose picture is still running at first. */
	flying_draw(context, program, 1.0f, 0.0f, 0.0f, 60U);
	error = webgl_context_present_begin(context);
	check(error == 0, "a picture is begun");
	error = webgl_context_present_begin(context);
	check(error == EBUSY, "a second begin is EBUSY while one runs");
	first = webgl_context_present_take(context, &image);
	check(first == 0 || first == EBUSY, "a take right after is the picture or EBUSY");
	printf("note: the take right after the begin reported %s\n", first == EBUSY ? "EBUSY" : "the picture");

	/* What is drawn while it runs is the next picture, not this one; an unpreserved buffer is cleared first. */
	right = 0;
	read = 0;
	error = webgl_context_begin(context);
	if (error == 0)
		read = pixel_read(8, 8, pixel);
	if (read)
		right = pixel_is(pixel, 0, 0, 0, 0);
	check(right, "the buffer drawn after a begin starts cleared");
	flying_draw(context, program, 0.0f, 1.0f, 0.0f, 1U);
	if (first == EBUSY)
		first = flying_take(context, &image);
	check(first == 0 && image != NULL, "the picture is taken in the end");
	if (first == 0) {
		right = 0;
		error = reader_picture(reader, image);
		if (error == 0)
			right = reader_is(reader, 8U, 8U, 255, 0, 0, 255);
		check(right, "and holds what was drawn before the begin");
		paint_shared_image_drop(image);
	}
	error = webgl_context_present_take(context, &image);
	check(error == EALREADY, "a picture is taken once");

	/* The next one, in order. */
	error = webgl_context_present_begin(context);
	check(error == 0, "the next picture is begun");
	image = NULL;
	error = flying_take(context, &image);
	right = 0;
	if (error == 0)
		error = reader_picture(reader, image);
	if (error == 0)
		right = reader_is(reader, 8U, 8U, 0, 255, 0, 255);
	check(right, "and holds the drawing made while the first ran");
	paint_shared_image_drop(image);

	/* The waiting present: a picture still running is given when nothing came after it, else replaced. */
	flying_draw(context, program, 0.0f, 0.0f, 1.0f, 1U);
	error = webgl_context_present_begin(context);
	check(error == 0, "a picture for the waiting present");
	image = NULL;
	error = webgl_context_present(context, &image);
	right = 0;
	if (error == 0)
		error = reader_picture(reader, image);
	if (error == 0)
		right = reader_is(reader, 8U, 8U, 0, 0, 255, 255);
	check(right, "the waiting present gives the one that runs");
	paint_shared_image_drop(image);
	flying_draw(context, program, 1.0f, 0.0f, 0.0f, 1U);
	error = webgl_context_present_begin(context);
	check(error == 0, "another picture runs");
	flying_draw(context, program, 1.0f, 1.0f, 0.0f, 1U);
	other = NULL;
	error = webgl_context_present(context, &other);
	right = 0;
	if (error == 0)
		error = reader_picture(reader, other);
	if (error == 0)
		right = reader_is(reader, 8U, 8U, 255, 255, 0, 255);
	check(right, "the waiting present replaces a picture drawn over");
	paint_shared_image_drop(other);
	right = flying_holds_three(context, program);
	check(right, "no image is left busy by the pictures replaced");
	glDeleteProgram(program);
	context_end(session, context);
}

/* A picture that runs as the drawing buffer is resized, the context ends or is lost is let go, and no image with it. */
static void
test_flying_gone(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *second;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLuint program;
	GLuint program_second;
	int error;
	int right;
	int round;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 256U, 256U, &session, &context);
	if (error != 0) {
		check(0, "a context for the pictures let go");
		return;
	}
	program = fill_program();

	/* Resized while a picture runs, again and again. */
	image = NULL;
	for (round = 0; round < 5; round++) {
		flying_draw(context, program, 1.0f, 0.0f, 0.0f, 20U);
		error = webgl_context_present_begin(context);
		if (error != 0)
			break;
		error = webgl_context_resize(context, 128U + (uint32_t)(round & 1) * 128U, 256U);
		if (error != 0)
			break;
		error = webgl_context_present_take(context, &image);
		if (error != EALREADY)
			break;
	}
	check(round == 5, "a resize lets the running picture go");
	right = flying_holds_three(context, program);
	check(right, "and every image can still be held");

	/* A context lost by the page while its picture runs. */
	error = webgl_context_create(session, 1U, &wanted, 256U, 256U, &second);
	if (error != 0) {
		check(0, "a second context that is lost");
	} else {
		program_second = 0U;
		error = webgl_context_begin(second);
		if (error == 0)
			program_second = fill_program();
		flying_draw(second, program_second, 0.0f, 1.0f, 0.0f, 20U);
		error = webgl_context_present_begin(second);
		check(error == 0, "a picture runs on a context to be lost");
		webgl_context_lose(second);
		error = webgl_context_present_take(second, &image);
		check(error == EIO && image == NULL, "its take is EIO");
		webgl_context_destroy(second);
	}
	right = flying_holds_three(context, program);
	check(right, "the other context of the session still presents");

	/* Ended while a picture runs. */
	flying_draw(context, program, 1.0f, 0.0f, 0.0f, 20U);
	error = webgl_context_present_begin(context);
	check(error == 0, "a picture runs on a context to end");
	glDeleteProgram(program);
	context_end(session, context);

	/* The device lost while a picture runs. */
	error = context_new(share, share, &wanted, 64U, 64U, &session, &context);
	if (error != 0) {
		check(0, "a context whose device goes");
		return;
	}
	program = fill_program();
	flying_draw(context, program, 1.0f, 0.0f, 0.0f, 1U);
	error = webgl_context_present_begin(context);
	check(error == 0, "a picture runs on a session to be lost");
	webgl_session_lose(context->session);
	error = webgl_context_present_take(context, &image);
	check(error == EIO && image == NULL, "the take of a lost session is EIO");
	context_end(session, context);
}

/* The open descriptors of the process. */
static unsigned
count_descriptors(
	void)
{
	DIR *directory;
	struct dirent *entry;
	unsigned count;

	count = 0U;
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}
	closedir(directory);
	return count;
}

/* What the calls leave in a recording is submitted past a limit of bytes or of work, and not before. */
static void
test_work(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	unsigned draw;
	int lost;
	int error;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 64U, 64U, &session, &context);
	if (error != 0) {
		check(0, "a context for the work");
		return;
	}

	/* A thousand small draws of 16 pixels and 3 vertices each stay in one recording. */
	context->spent = 0U;
	context->work = 0U;
	for (draw = 0U; draw < 1000U; draw++)
		webgl_context_spend(context, 0U, 64U);
	check(context->work == 64000U, "small draws are not submitted");

	/* The limit of 2^26 itself is not past it; one pixel more is. */
	context->work = 0U;
	webgl_context_spend(context, 0U, UINT64_C(1) << 26);
	check(context->work == (UINT64_C(1) << 26), "the most work is not past the limit");
	webgl_context_spend(context, 0U, 1U);
	check(context->work == 0U, "work past the limit is submitted");

	/* Bytes past 128 MiB submit the work too, and a sum past the largest number is past the limit. */
	webgl_context_spend(context, 0U, 100U);
	webgl_context_spend(context, (UINT64_C(128) << 20) + 1U, 0U);
	check(context->spent == 0U && context->work == 0U, "bytes past the limit are submitted");
	webgl_context_spend(context, 0U, 100U);
	webgl_context_spend(context, 0U, UINT64_MAX - 10U);
	check(context->work == 0U, "a sum past the largest number is submitted");

	/* A picture given away takes the work with it. */
	webgl_context_spend(context, 0U, 100U);
	webgl_context_shown(context);
	check(context->work == 0U, "a shown picture starts the work again");
	lost = webgl_context_lost(context);
	check(!lost, "the submits lose nothing");
	context_end(session, context);
}

/* Contexts made, shown and ended again and again leave no descriptor, whether the page drops its picture first or last. */
static void
test_cycles(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	GLuint program;
	unsigned before;
	unsigned after;
	unsigned round;
	unsigned wrong;
	int error;

	error = webgl_session_open(share, share, "https://a.example", &session);
	if (error != 0) {
		check(0, "a session for the cycles");
		return;
	}
	attributes_all(&wanted);
	before = 0U;
	wrong = 0U;
	for (round = 0U; round < CYCLES + 4U; round++) {
		/* The first rounds make what is made once. */
		if (round == 4U)
			before = count_descriptors();
		error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &context);
		if (error != 0) {
			wrong++;
			continue;
		}
		error = webgl_context_begin(context);
		program = 0U;
		if (error == 0) {
			program = fill_program();
			error = frame(context, program, 1.0f, 0.0f, 0.0f, 1.0f, &image);
		}
		if (error != 0) {
			wrong++;
			webgl_context_destroy(context);
			continue;
		}
		glDeleteProgram(program);
		if ((round & 1U) == 0U) {
			paint_shared_image_drop(image);
			webgl_context_destroy(context);
		} else {
			webgl_context_destroy(context);
			paint_shared_image_drop(image);
		}
	}
	after = count_descriptors();
	printf("descriptors: %u before, %u after\n", before, after);
	check(wrong == 0U, "200 contexts are made, shown and ended");
	check(before == after, "no descriptor is left open");
	webgl_session_close(session);
}

/* A loss takes every context of the session; a session opened after all closed draws again. */
static void
test_lost(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_session *again;
	struct webgl_context *first;
	struct webgl_context *second;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	struct paint_shared_image *other;
	GLuint program;
	GLuint program_second;
	int error;
	int lost;
	int right;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 16U, 16U, &session, &first);
	if (error != 0) {
		check(0, "a context to lose");
		return;
	}
	error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &second);
	if (error != 0) {
		check(0, "a second context of the session");
		context_end(session, first);
		return;
	}

	/* Two contexts drawn in turn before either is presented; each makes its program while it is current. */
	error = webgl_context_begin(second);
	program_second = 0U;
	if (error == 0) {
		program_second = fill_program();
		fill_draw(program_second, 0.0f, 1.0f, 0.0f, 1.0f);
		webgl_context_drawn(second);
	}
	error = webgl_context_begin(first);
	program = 0U;
	if (error == 0) {
		program = fill_program();
		fill_draw(program, 1.0f, 0.0f, 0.0f, 1.0f);
		webgl_context_drawn(first);
	}
	image = NULL;
	other = NULL;
	right = 0;
	error = webgl_context_present(second, &other);
	if (error == 0)
		error = webgl_context_present(first, &image);
	if (error == 0) {
		error = reader_picture(reader, image);
		if (error == 0)
			right = reader_is(reader, 8U, 8U, 255, 0, 0, 255);
		error = reader_picture(reader, other);
		if (error == 0 && right)
			right = reader_is(reader, 8U, 8U, 0, 255, 0, 255);
	}
	check(right, "two contexts of a session keep their own pictures");

	/* Lost: every context of the session, and no call draws any more. */
	webgl_session_lose(first->session);
	lost = webgl_context_lost(first) && webgl_context_lost(second);
	check(lost, "both contexts are lost");
	error = webgl_context_begin(second);
	check(error == EIO, "begin is EIO");
	webgl_context_drawn(second);
	paint_shared_image_drop(other);
	error = webgl_context_present(second, &other);
	check(error == EIO && other == NULL, "present is EIO");
	error = webgl_context_resize(second, 8U, 8U);
	check(error == EIO, "resize is EIO");
	error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &context);
	check(error == EIO && context == NULL, "no context is made on a lost session");
	webgl_context_destroy(first);
	webgl_context_destroy(second);
	webgl_session_close(session);
	paint_shared_image_drop(image);

	/* A new session draws. */
	error = context_new(share, share, &wanted, 16U, 16U, &again, &context);
	right = 0;
	if (error == 0) {
		program = fill_program();
		error = frame(context, program, 0.0f, 0.0f, 1.0f, 1.0f, &image);
		if (error == 0) {
			error = reader_picture(reader, image);
			if (error == 0)
				right = reader_is(reader, 8U, 8U, 0, 0, 255, 255);
			paint_shared_image_drop(image);
		}
		glDeleteProgram(program);
		context_end(again, context);
	}
	check(right, "a session opened afterwards draws");
}

/* A context lost alone leaves the other one of its session drawing, and makes objects that nothing takes. */
static void
test_lost_alone(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_context *first;
	struct webgl_context *second;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	struct paint_shared_image *other;
	struct webgl_object *buffer;
	struct webgl_object *texture;
	struct webgl_object *shader;
	struct webgl_object *program;
	struct webgl_object *framebuffer;
	struct webgl_object *renderbuffer;
	GLuint fill;
	GLenum reported;
	GLenum again;
	int error;
	int right;
	int is;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, 16U, 16U, &session, &first);
	if (error != 0) {
		check(0, "a context to lose alone");
		return;
	}
	error = webgl_context_create(session, 1U, &wanted, 16U, 16U, &second);
	if (error != 0) {
		check(0, "a second context to keep");
		context_end(session, first);
		return;
	}

	/* A picture of the first before it is lost, which the page keeps. */
	fill = 0U;
	image = NULL;
	error = webgl_context_begin(first);
	if (error == 0) {
		fill = fill_program();
		error = frame(first, fill, 1.0f, 0.0f, 0.0f, 1.0f, &image);
	}
	check(error == 0, "a picture of the context before it is lost");

	/* Only the first goes, and losing it again does nothing. */
	webgl_context_lose(first);
	webgl_context_lose(first);
	check(webgl_context_lost(first), "the context that was lost is lost");
	check(!webgl_context_lost(second), "the other context of the session is not");
	check(!webgl_context_device_lost(first), "the device did not go");
	error = webgl_context_begin(first);
	check(error == EIO, "begin of the lost one is EIO");
	error = webgl_context_resize(first, 8U, 8U);
	check(error == EIO, "resize of the lost one is EIO");
	paint_shared_image_drop(image);
	image = NULL;
	error = webgl_context_present(first, &image);
	check(error == EIO && image == NULL, "present of the lost one is EIO");
	reported = webgl_get_error(first);
	again = webgl_get_error(first);
	check(reported == WEBGL_CONTEXT_LOST_WEBGL && again == GL_NO_ERROR, "its getError tells of the loss once");

	/* What a lost context makes is there, is nothing, and nothing takes it. */
	buffer = webgl_create_buffer(first);
	texture = webgl_create_texture(first);
	shader = webgl_create_shader(first, GL_VERTEX_SHADER);
	program = webgl_create_program(first);
	framebuffer = webgl_create_framebuffer(first);
	renderbuffer = webgl_create_renderbuffer(first);
	check(buffer != NULL && texture != NULL && shader != NULL, "a lost context makes buffers, textures and shaders");
	check(program != NULL && framebuffer != NULL && renderbuffer != NULL, "a lost context makes programs, framebuffers and renderbuffers");
	is = 0;
	if (buffer != NULL && texture != NULL && shader != NULL && program != NULL && framebuffer != NULL && renderbuffer != NULL) {
		is = webgl_is_buffer(first, buffer) || webgl_is_texture(first, texture) || webgl_is_shader(first, shader);
		is = is || webgl_is_program(first, program) || webgl_is_framebuffer(first, framebuffer) || webgl_is_renderbuffer(first, renderbuffer);
		check(buffer->name == 0U && program->name == 0U && buffer->deleted, "they have no GL name and count as deleted");
		webgl_delete_buffer(first, buffer);
		webgl_delete_texture(first, texture);
		webgl_delete_shader(first, shader);
		webgl_delete_program(first, program);
		webgl_delete_framebuffer(first, framebuffer);
		webgl_delete_renderbuffer(first, renderbuffer);
		check(webgl_get_error(first) == GL_NO_ERROR, "deleting them does nothing and records nothing");
		webgl_object_drop(buffer);
		webgl_object_drop(texture);
		webgl_object_drop(shader);
		webgl_object_drop(program);
		webgl_object_drop(framebuffer);
		webgl_object_drop(renderbuffer);
	}
	check(!is, "none of them is an object of the context");

	/* The second still draws its own picture. */
	other = NULL;
	right = 0;
	error = webgl_context_begin(second);
	if (error == 0) {
		fill = fill_program();
		error = frame(second, fill, 0.0f, 1.0f, 0.0f, 1.0f, &other);
	}
	if (error == 0) {
		error = reader_picture(reader, other);
		if (error == 0)
			right = reader_is(reader, 8U, 8U, 0, 255, 0, 255);
		paint_shared_image_drop(other);
	}
	check(right, "the other context draws after the loss");

	/* The end of the lost one and of the other. */
	webgl_context_destroy(first);
	webgl_context_destroy(second);
	webgl_session_close(session);
	check(1, "the lost context ends");
}

/* A submission that does not end in time loses the context: nothing it still uses is recorded into or freed. */
static void
test_expired(
	struct gpu_share *share,
	struct reader *reader)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_attributes wanted;
	struct paint_shared_image *image;
	unsigned char pixel[4];
	unsigned char *picture;
	GLuint program;
	GLenum reported;
	unsigned index;
	int error;
	int lost;
	int right;

	attributes_all(&wanted);
	error = context_new(share, share, &wanted, LONG_SIDE, LONG_SIDE, &session, &context);
	if (error != 0) {
		check(0, "a context to draw long with");
		return;
	}

	/* A long recording, whose reading back runs out of time. */
	program = fill_program();
	for (index = 0U; index < LONG_DRAWS; index++)
		fill_draw(program, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_context_drawn(context);
	memset(pixel, 7, sizeof(pixel));
	wait_expires = 1;
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel, sizeof(pixel), GL_UNSIGNED_BYTE);
	check(!wait_expires && pixel[0] == 7U, "a reading whose wait runs out reads nothing");
	lost = webgl_context_lost(context);
	check(lost, "the context is lost as soon as the reading returns");
	reported = webgl_get_error(context);
	check(reported == WEBGL_CONTEXT_LOST_WEBGL, "and getError tells of the loss, not of a want of memory");

	/* The page goes on: draws and readings, then the picture, which is refused. */
	for (index = 0U; index < 3U; index++) {
		error = webgl_context_begin(context);
		if (error != 0)
			break;
		fill_draw(program, 0.0f, 1.0f, 0.0f, 1.0f);
		webgl_context_drawn(context);
		webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel, sizeof(pixel), GL_UNSIGNED_BYTE);
	}
	error = webgl_context_present(context, &image);
	lost = webgl_context_lost(context);
	check(error == EIO && image == NULL && lost, "the next picture is EIO and the context lost");
	context_end(session, context);

	/* The same of the browser's own reading of the whole picture. */
	error = context_new(share, share, &wanted, LONG_SIDE, LONG_SIDE, &session, &context);
	picture = malloc((size_t)LONG_SIDE * LONG_SIDE * 4U);
	if (error == 0 && picture != NULL) {
		program = fill_program();
		fill_draw(program, 1.0f, 0.0f, 0.0f, 1.0f);
		webgl_context_drawn(context);
		wait_expires = 1;
		error = webgl_read_picture(context, picture, (size_t)LONG_SIDE * LONG_SIDE * 4U);
		lost = webgl_context_lost(context);
		check(error == EIO && lost, "a picture whose wait runs out is EIO and the context lost");
		context_end(session, context);
	} else {
		check(0, "a context whose picture is read");
	}
	free(picture);

	/* A new session, whose device is made anew, draws. */
	error = context_new(share, share, &wanted, 16U, 16U, &session, &context);
	right = 0;
	if (error == 0) {
		program = fill_program();
		error = frame(context, program, 0.0f, 0.0f, 1.0f, 1.0f, &image);
		if (error == 0) {
			error = reader_picture(reader, image);
			if (error == 0)
				right = reader_is(reader, 8U, 8U, 0, 0, 255, 255);
			paint_shared_image_drop(image);
		}
		glDeleteProgram(program);
		context_end(session, context);
	}
	check(right, "a session opened after the loss draws");
}
