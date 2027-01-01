/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the draws of WebGL's layer
 * (userland/desktop/libbrowser/webgl/), with zedBSD's EGL and OpenGL ES over
 * the host's Vulkan (lavapipe).  A software device reads past a buffer
 * harmlessly, so that a refused draw is one that records its error, does not
 * reach OpenGL ES (the test counts the draw calls on their way there) and
 * leaves the picture.  A Vulkan instance of its own stands for the page's
 * renderer, to make the maker of shared images.  Built and run by
 * webgl-draw-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of a canvas, the pixel of its middle and the bytes of a triangle's positions. */
#define SIDE			8U
#define MIDDLE			4
#define TRIANGLE_BYTES		24U

/* The vertices of the draw that fills the recording, and how often it is drawn. */
#define MANY_VERTICES		3000000
#define MANY_DRAWS		20

/* The vertices of the arrays that are spread, and the draws of three of them. */
#define SPREAD_VERTICES		2000000
#define SPREAD_DRAWS		12U

/* The vertices of a small mesh, and the draws of it. */
#define SMALL_VERTICES		36
#define SMALL_DRAWS		30000U

/* The side of the canvas of the draws of much work, and how often it is drawn whole. */
#define LARGE_SIDE		1024U
#define LARGE_DRAWS		1000U

/* A buffer larger than the most a recording holds, and the side of a texture of 4 bytes a texel larger than it. */
#define LARGE_BYTES		(160U << 20)
#define LARGE_TEXTURE_SIDE	6144

/* One canvas under test, and the draws OpenGL ES had when the case began. */
struct page {
	struct webgl_session *session;
	struct webgl_context *context;
	unsigned calls;
};

/* The draws OpenGL ES was given, counted by the functions below that stand for its own. */
static unsigned gles_draws;

/* Nonzero while OpenGL ES gives no name of a vertex array, or of a buffer, as it does without memory. */
static int no_vertex_array_name;
static int no_buffer_name;

/* The checks that failed. */
static unsigned failures;

/* The objects the case made, whose holds end with its page as a garbage-collected wrapper's would. */
static struct webgl_object *made[256];
static unsigned made_count;

/* A position and the colour of the vertex or instance. */
static const char *const tint_vertex =
	"attribute vec2 position;\n"
	"attribute vec4 tint;\n"
	"varying vec4 shade;\n"
	"void main() { shade = tint; gl_PointSize = 16.0; gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const shade_fragment =
	"precision mediump float;\n"
	"varying vec4 shade;\n"
	"void main() { gl_FragColor = shade; }\n";

/* A vertex shader with no attribute: every point is off the canvas. */
static const char *const away_vertex =
	"void main() { gl_PointSize = 1.0; gl_Position = vec4(3.0, 3.0, 0.0, 1.0); }\n";

static const char *const green_fragment =
	"precision mediump float;\n"
	"void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }\n";

/* The colour of the first of two textures. */
static const char *const sampler_fragment =
	"precision mediump float;\n"
	"uniform sampler2D maps[2];\n"
	"void main() { gl_FragColor = texture2D(maps[0], vec2(0.5)) + texture2D(maps[1], vec2(0.5)) * 0.0 + vec4(0.0, 1.0, 0.0, 1.0); }\n";

/* A fragment shader that writes no colour, for draws into depth alone. */
static const char *const silent_fragment =
	"precision mediump float;\n"
	"void main() {}\n";

/* The depth a texture has in its middle, as green. */
static const char *const depth_fragment =
	"precision mediump float;\n"
	"uniform sampler2D map;\n"
	"void main() { gl_FragColor = vec4(0.0, texture2D(map, vec2(0.5)).r, 0.0, 1.0); }\n";

/* A position and a matrix of four columns, which takes four places. */
static const char *const matrix_vertex =
	"attribute vec2 position;\n"
	"attribute mat4 shift;\n"
	"varying vec4 shade;\n"
	"void main() { shade = vec4(0.0, 1.0, 0.0, 1.0); gl_Position = vec4(position, 0.0, 1.0) + (shift[0] + shift[1] + shift[2] + shift[3]) * 0.0; }\n";

/* Attributes of integers, of GLSL ES 3.00. */
static const char *const integer_vertex =
	"#version 300 es\n"
	"in vec2 position;\n"
	"in ivec4 whole;\n"
	"in uvec4 part;\n"
	"out vec4 shade;\n"
	"void main() { shade = vec4(whole) + vec4(part) + vec4(0.0, 1.0, 0.0, 1.0); gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const integer_fragment =
	"#version 300 es\n"
	"precision mediump float;\n"
	"in vec4 shade;\n"
	"out vec4 colour;\n"
	"void main() { colour = shade; }\n";

/* A triangle over the whole canvas. */
static const float triangle[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

static void check(int passed, const char *name);
static struct webgl_object *keep(struct webgl_object *object);
static int page_open(struct gpu_share *share, unsigned version, int stencil, struct page *page);
static void page_close(struct page *page);
static struct webgl_object *shader_make(struct webgl_context *context, GLenum type, const char *source);
static struct webgl_object *program_make(struct webgl_context *context, const char *vertex_source, const char *fragment_source, const char *const *names);
static struct webgl_object *program_tint(struct webgl_context *context);
static struct webgl_object *array_make(struct webgl_context *context, GLuint index, GLint size, GLenum type, GLsizei stride, int64_t offset, const void *data, size_t bytes);
static struct webgl_object *elements_make(struct webgl_context *context, const void *data, size_t bytes);
static struct webgl_object *triangle_make(struct webgl_context *context);
static void tint_current(struct webgl_context *context, GLuint index, float red, float green);
static void begin(struct page *page);
static int pixel_is(int red, int green, int blue, int alpha);
static int refused(struct page *page, GLenum wanted);
static int ran(struct page *page);
static int drew_green(struct page *page);
static int quiet(struct page *page);
static void test_basic(struct gpu_share *share);
static void test_checks(struct gpu_share *share);
static void test_pairs(struct gpu_share *share);
static void test_bounds(struct gpu_share *share);
static void test_matrix(struct gpu_share *share);
static void test_large(struct gpu_share *share);
static void test_attributes(struct gpu_share *share);
static void test_integers(struct gpu_share *share);
static void test_indices(struct gpu_share *share);
static void test_replace(struct gpu_share *share);
static void test_ranges(struct gpu_share *share);
static void test_divisors(struct gpu_share *share);
static void test_stencil(struct gpu_share *share);
static void test_discard(struct gpu_share *share);
static void test_submit(struct gpu_share *share);
static uint64_t draw_spent(struct webgl_context *context, GLint first, GLsizei count);
static void test_spread(struct gpu_share *share);
static void test_many_draws(struct gpu_share *share);
static void test_work(struct gpu_share *share);
static void test_large_bytes(struct gpu_share *share);
static void test_lost(struct gpu_share *share);
static void test_initializers(struct gpu_share *share);
static void test_extensions(struct gpu_share *share);
static void test_spread_bound(struct gpu_share *share);
static void test_present_failure(struct gpu_share *share);
static void test_client_arrays(struct gpu_share *share);
static void test_sampler_units(struct gpu_share *share);
static void test_depth_texture(struct gpu_share *share);
static void uniform_float(struct webgl_context *context, struct webgl_object *program, const char *name, GLfloat value);
static int uniform_is_active(struct webgl_context *context, struct webgl_object *program, const char *name);

/*
 * The calls OpenGL ES draws by, counted on their way to the library's own.
 */
void
glDrawArrays(
	GLenum mode,
	GLint first,
	GLsizei count)
{
	static void (*real)(GLenum, GLint, GLsizei);

	/* The library's own, found once. */
	if (real == NULL)
		real = (void (*)(GLenum, GLint, GLsizei))dlsym(RTLD_NEXT, "glDrawArrays");
	gles_draws++;
	real(mode, first, count);
}

/*
 * glDrawElements, counted likewise.
 */
void
glDrawElements(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices)
{
	static void (*real)(GLenum, GLsizei, GLenum, const void *);

	/* The library's own, found once. */
	if (real == NULL)
		real = (void (*)(GLenum, GLsizei, GLenum, const void *))dlsym(RTLD_NEXT, "glDrawElements");
	gles_draws++;
	real(mode, count, type, indices);
}

/*
 * glDrawArraysInstanced, counted likewise.
 */
void
glDrawArraysInstanced(
	GLenum mode,
	GLint first,
	GLsizei count,
	GLsizei instances)
{
	static void (*real)(GLenum, GLint, GLsizei, GLsizei);

	/* The library's own, found once. */
	if (real == NULL)
		real = (void (*)(GLenum, GLint, GLsizei, GLsizei))dlsym(RTLD_NEXT, "glDrawArraysInstanced");
	gles_draws++;
	real(mode, first, count, instances);
}

/*
 * glDrawElementsInstanced, counted likewise.
 */
void
glDrawElementsInstanced(
	GLenum mode,
	GLsizei count,
	GLenum type,
	const void *indices,
	GLsizei instances)
{
	static void (*real)(GLenum, GLsizei, GLenum, const void *, GLsizei);

	/* The library's own, found once. */
	if (real == NULL)
		real = (void (*)(GLenum, GLsizei, GLenum, const void *, GLsizei))dlsym(RTLD_NEXT, "glDrawElementsInstanced");
	gles_draws++;
	real(mode, count, type, indices, instances);
}

/*
 * glGenVertexArrays, which gives no name while no_vertex_array_name is set.
 */
void
glGenVertexArrays(
	GLsizei n,
	GLuint *arrays)
{
	static void (*real)(GLsizei, GLuint *);

	if (no_vertex_array_name)
		return;

	/* The library's own, found once. */
	if (real == NULL)
		real = (void (*)(GLsizei, GLuint *))dlsym(RTLD_NEXT, "glGenVertexArrays");
	real(n, arrays);
}

/*
 * glGenBuffers, which gives no name while no_buffer_name is set.
 */
void
glGenBuffers(
	GLsizei n,
	GLuint *buffers)
{
	static void (*real)(GLsizei, GLuint *);

	if (no_buffer_name)
		return;

	/* The library's own, found once. */
	if (real == NULL)
		real = (void (*)(GLsizei, GLuint *))dlsym(RTLD_NEXT, "glGenBuffers");
	real(n, buffers);
}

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
	test_basic(share);
	test_checks(share);
	test_pairs(share);
	test_bounds(share);
	test_matrix(share);
	test_large(share);
	test_attributes(share);
	test_integers(share);
	test_indices(share);
	test_replace(share);
	test_ranges(share);
	test_divisors(share);
	test_stencil(share);
	test_discard(share);
	test_submit(share);
	test_spread(share);
	test_many_draws(share);
	test_work(share);
	test_large_bytes(share);
	test_lost(share);
	test_initializers(share);
	test_extensions(share);
	test_spread_bound(share);
	test_present_failure(share);
	test_client_arrays(share);
	test_sampler_units(share);
	test_depth_texture(share);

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

/* Holds an object until its page closes. */
static struct webgl_object *
keep(
	struct webgl_object *object)
{
	/* The list has room for every object of one page. */
	if (made_count == sizeof(made) / sizeof(made[0])) {
		check(0, "room for the objects of a page");
		return object;
	}
	made[made_count] = object;
	made_count++;

	/* Succeeded: the object, kept. */
	return object;
}

/* A session and a context of the version, begun.  0 or an errno value. */
static int
page_open(
	struct gpu_share *share,
	unsigned version,
	int stencil,
	struct page *page)
{
	struct webgl_attributes wanted;
	int error;

	memset(page, 0, sizeof(*page));
	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = 1;
	wanted.depth = 1;
	wanted.stencil = stencil;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = 1;

	/* The session and the context in it. */
	error = webgl_session_open(share, share, "https://a.example", &page->session);
	if (error != 0) {
		check(0, "a session");
		return error;
	}
	error = webgl_context_create(page->session, version, &wanted, SIDE, SIDE, &page->context);
	if (error == 0)
		error = webgl_context_begin(page->context);
	if (error != 0) {
		check(0, "a context");
		webgl_session_close(page->session);
		return error;
	}

	/* Succeeded: it is current. */
	return 0;
}

/* Ends a context and its session. */
static void
page_close(
	struct page *page)
{
	unsigned index;

	/* The objects first, then the context they are of. */
	for (index = 0U; index < made_count; index++)
		webgl_object_drop(made[index]);
	made_count = 0U;
	webgl_context_destroy(page->context);
	webgl_session_close(page->session);
}

/* A shader of a source, compiled. */
static struct webgl_object *
shader_make(
	struct webgl_context *context,
	GLenum type,
	const char *source)
{
	struct webgl_object *shader;

	shader = keep(webgl_create_shader(context, type));
	webgl_shader_source(context, shader, source, strlen(source));
	webgl_compile_shader(context, shader);

	/* Succeeded: the shader. */
	return shader;
}

/* A program of two sources with the names bound to places 0, 1 and on, linked and in use. */
static struct webgl_object *
program_make(
	struct webgl_context *context,
	const char *vertex_source,
	const char *fragment_source,
	const char *const *names)
{
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_value value;
	GLuint index;

	/* The shaders and the program. */
	vertex = shader_make(context, GL_VERTEX_SHADER, vertex_source);
	fragment = shader_make(context, GL_FRAGMENT_SHADER, fragment_source);
	program = keep(webgl_create_program(context));
	webgl_attach_shader(context, program, vertex);
	webgl_attach_shader(context, program, fragment);

	/* The places the page asks for. */
	for (index = 0U; names != NULL && names[index] != NULL; index++)
		webgl_bind_attrib_location(context, program, index, names[index]);
	webgl_link_program(context, program);
	webgl_get_program_parameter(context, program, GL_LINK_STATUS, &value);
	if (value.as.integers[0] != 1)
		check(0, "a program of the test links");
	webgl_use_program(context, program);

	/* Succeeded: it is in use. */
	return program;
}

/* The program of a position (place 0) and a tint (place 1). */
static struct webgl_object *
program_tint(
	struct webgl_context *context)
{
	static const char *const names[] = { "position", "tint", NULL };
	struct webgl_object *program;

	program = program_make(context, tint_vertex, shade_fragment, names);

	/* Succeeded: it is in use. */
	return program;
}

/* An attribute's array of floats or bytes in a buffer of its own, enabled. */
static struct webgl_object *
array_make(
	struct webgl_context *context,
	GLuint index,
	GLint size,
	GLenum type,
	GLsizei stride,
	int64_t offset,
	const void *data,
	size_t bytes)
{
	struct webgl_object *buffer;

	/* The buffer of the bytes (zeros when there are none given). */
	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	if (data == NULL)
		webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)bytes, GL_STATIC_DRAW);
	else
		webgl_buffer_data(context, GL_ARRAY_BUFFER, data, bytes, GL_STATIC_DRAW);

	/* The attribute reads it. */
	webgl_vertex_attrib_pointer(context, index, size, type, GL_FALSE, stride, offset);
	webgl_enable_vertex_attrib_array(context, index);

	/* Succeeded: the buffer. */
	return buffer;
}

/* An element buffer of the bytes. */
static struct webgl_object *
elements_make(
	struct webgl_context *context,
	const void *data,
	size_t bytes)
{
	struct webgl_object *buffer;

	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, buffer);
	webgl_buffer_data(context, GL_ELEMENT_ARRAY_BUFFER, data, bytes, GL_STATIC_DRAW);

	/* Succeeded: the buffer. */
	return buffer;
}

/* The positions of the triangle at place 0, and a green current tint at place 1. */
static struct webgl_object *
triangle_make(
	struct webgl_context *context)
{
	struct webgl_object *buffer;

	buffer = array_make(context, 0U, 2, GL_FLOAT, 0, 0, triangle, TRIANGLE_BYTES);
	tint_current(context, 1U, 0.0f, 1.0f);

	/* Succeeded: the buffer of positions. */
	return buffer;
}

/* The current value of an attribute: a colour of red and green. */
static void
tint_current(
	struct webgl_context *context,
	GLuint index,
	float red,
	float green)
{
	float value[4];

	value[0] = red;
	value[1] = green;
	value[2] = 0.0f;
	value[3] = 1.0f;
	webgl_vertex_attrib_floats(context, "vertexAttrib4fv", index, 4U, value, 4U);
}

/* Fills the canvas with red and notes the draws and the errors before the case. */
static void
begin(
	struct page *page)
{
	webgl_clear_color(page->context, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(page->context, GL_COLOR_BUFFER_BIT);
	page->context->drawn = 0;
	page->calls = gles_draws;
}

/* Whether the middle of the canvas is a colour, within one step. */
static int
pixel_is(
	int red,
	int green,
	int blue,
	int alpha)
{
	unsigned char pixel[4];
	int wanted[4];
	unsigned channel;
	int far;

	memset(pixel, 0x7f, sizeof(pixel));
	glReadPixels(MIDDLE, MIDDLE, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	wanted[0] = red;
	wanted[1] = green;
	wanted[2] = blue;
	wanted[3] = alpha;
	for (channel = 0U; channel < 4U; channel++) {
		far = (int)pixel[channel] - wanted[channel];
		if (far < -1 || far > 1) {
			printf("pixel %u %u %u %u\n", pixel[0], pixel[1], pixel[2], pixel[3]);
			return 0;
		}
	}

	/* Succeeded. */
	return 1;
}

/* Whether the draws since the case began were refused with an error, drew nothing and did not reach OpenGL ES. */
static int
refused(
	struct page *page,
	GLenum wanted)
{
	GLenum first;
	GLenum second;
	int red;

	/* The one error. */
	first = webgl_get_error(page->context);
	second = webgl_get_error(page->context);
	if (first != wanted || second != GL_NO_ERROR) {
		printf("errors 0x%x 0x%x\n", first, second);
		return 0;
	}

	/* Nothing reached OpenGL ES, nor the picture. */
	if (gles_draws != page->calls || page->context->drawn != 0) {
		printf("calls %u drawn %d\n", gles_draws - page->calls, page->context->drawn);
		return 0;
	}
	red = pixel_is(255, 0, 0, 255);

	/* Succeeded: whether the picture is as it was. */
	return red;
}

/* Whether one draw since the case began reached OpenGL ES without an error. */
static int
ran(
	struct page *page)
{
	GLenum error;

	error = webgl_get_error(page->context);
	if (error != GL_NO_ERROR) {
		printf("error 0x%x\n", error);
		return 0;
	}
	if (gles_draws != page->calls + 1U || page->context->drawn != 1) {
		printf("calls %u drawn %d\n", gles_draws - page->calls, page->context->drawn);
		return 0;
	}

	/* Succeeded: it ran. */
	return 1;
}

/* Whether the one draw ran and made the canvas green. */
static int
drew_green(
	struct page *page)
{
	int passed;

	passed = ran(page);
	if (passed)
		passed = pixel_is(0, 255, 0, 255);

	/* Succeeded: whether it is green. */
	return passed;
}

/* Whether a draw did nothing and recorded nothing. */
static int
quiet(
	struct page *page)
{
	GLenum error;

	error = webgl_get_error(page->context);
	if (error != GL_NO_ERROR || gles_draws != page->calls || page->context->drawn != 0) {
		printf("error 0x%x calls %u drawn %d\n", error, gles_draws - page->calls, page->context->drawn);
		return 0;
	}

	/* Succeeded: nothing happened. */
	return 1;
}

/* A triangle by each of the four calls and the three index types. */
static void
test_basic(
	struct gpu_share *share)
{
	static const uint8_t bytes[3] = { 0U, 1U, 2U };
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	static const uint32_t words[3] = { 0U, 1U, 2U };
	struct page page;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);

	/* Arrays. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a triangle of arrays");

	/* Elements of bytes and of shorts. */
	(void)elements_make(page.context, bytes, sizeof(bytes));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, 0);
	check(drew_green(&page), "a triangle of byte indices");
	(void)elements_make(page.context, shorts, sizeof(shorts));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "a triangle of short indices");

	/* 32-bit indices need the extension in WebGL 1. */
	(void)elements_make(page.context, words, sizeof(words));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0);
	check(refused(&page, GL_INVALID_ENUM), "32-bit indices without the extension");
	page.context->element_index_uint = 1;
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0);
	check(drew_green(&page), "32-bit indices with the extension");

	/* The instanced calls. */
	page.context->instanced_arrays = 1;
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, 2);
	check(drew_green(&page), "instanced arrays");
	begin(&page);
	webgl_draw_elements_instanced(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0, 2);
	check(drew_green(&page), "instanced elements");
	page_close(&page);
}

/* One refused case or more for every check, in the order of the checks. */
static void
test_checks(
	struct gpu_share *share)
{
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	struct webgl_object *elements;
	struct webgl_object *program;
	struct page page;
	uint32_t largest;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	program = program_tint(page.context);
	(void)triangle_make(page.context);
	elements = elements_make(page.context, shorts, sizeof(shorts));

	/* The mode. */
	begin(&page);
	webgl_draw_arrays(page.context, 0x0007U, 0, 3);
	check(refused(&page, GL_INVALID_ENUM), "a mode that is not a primitive");

	/* Negative numbers. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, -1, 3);
	check(refused(&page, GL_INVALID_VALUE), "a negative first");
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, -1);
	check(refused(&page, GL_INVALID_VALUE), "a negative count");
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, -1);
	check(refused(&page, GL_INVALID_VALUE), "negative instances");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, -2);
	check(refused(&page, GL_INVALID_VALUE), "a negative offset");

	/* The type, the offset and the element buffer. */
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_FLOAT, 0);
	check(refused(&page, GL_INVALID_ENUM), "a type of indices there is not");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 1);
	check(refused(&page, GL_INVALID_OPERATION), "an offset between two indices");
	webgl_bind_buffer(page.context, GL_ELEMENT_ARRAY_BUFFER, NULL);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "no element array buffer");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 0, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "no element array buffer for a count of 0");
	webgl_bind_buffer(page.context, GL_ELEMENT_ARRAY_BUFFER, elements);

	/* No program. */
	webgl_use_program(page.context, NULL);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "no program in use");
	webgl_use_program(page.context, program);

	/* An attribute that is on without a buffer, used by no program. */
	webgl_enable_vertex_attrib_array(page.context, 5U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "an enabled attribute without a buffer");
	webgl_disable_vertex_attrib_array(page.context, 5U);

	/* WebGL 1's extension needs an attribute that advances a vertex. */
	page.context->instanced_arrays = 1;
	webgl_vertex_attrib_divisor(page.context, 0U, 1U);
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, 2);
	check(refused(&page, GL_INVALID_OPERATION), "instanced arrays with every attribute advancing per instance");
	webgl_vertex_attrib_divisor(page.context, 0U, 0U);

	/* Nothing to draw. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 0);
	check(quiet(&page), "a count of 0");
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, 0);
	check(quiet(&page), "no instances");

	/* The extent. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, INT32_MAX, 2);
	check(refused(&page, GL_INVALID_OPERATION), "vertices past a GLint");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2);
	check(refused(&page, GL_INVALID_OPERATION), "indices past their buffer");
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, (1 << 24) + 1);
	check(refused(&page, GL_OUT_OF_MEMORY), "a count past the most");

	/* The largest index of the device. */
	largest = page.context->limits.largest_index;
	page.context->limits.largest_index = 1U;
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "a vertex past the largest index");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "an index past the largest index");
	page.context->limits.largest_index = largest;

	/* A buffer too short. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 1, 3);
	check(refused(&page, GL_INVALID_OPERATION), "arrays one vertex short");
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "the triangle draws after the refusals");
	page_close(&page);
}

/* Two wrongs at once: only the error of the first check is recorded. */
static void
test_pairs(
	struct gpu_share *share)
{
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	struct webgl_object *elements;
	struct page page;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	elements = elements_make(page.context, shorts, sizeof(shorts));

	begin(&page);
	webgl_draw_arrays(page.context, 0x0007U, -1, 3);
	check(refused(&page, GL_INVALID_ENUM), "the mode before the numbers");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_FLOAT, -1);
	check(refused(&page, GL_INVALID_VALUE), "the numbers before the type");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_FLOAT, 1);
	check(refused(&page, GL_INVALID_ENUM), "the type before the offset");
	webgl_bind_buffer(page.context, GL_ELEMENT_ARRAY_BUFFER, NULL);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, -2);
	check(refused(&page, GL_INVALID_VALUE), "the numbers before the element buffer");
	webgl_bind_buffer(page.context, GL_ELEMENT_ARRAY_BUFFER, elements);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, (1 << 24) + 1, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the indices before the size");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 0, GL_UNSIGNED_SHORT, 1024);
	check(quiet(&page), "a count of 0 before the indices");
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, (1 << 24) + 1, 0);
	check(quiet(&page), "no instances before the size");
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 1, (1 << 24) + 1);
	check(refused(&page, GL_OUT_OF_MEMORY), "the size before the buffers");
	page.context->instanced_arrays = 1;
	webgl_vertex_attrib_divisor(page.context, 0U, 1U);
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 0, 2);
	check(refused(&page, GL_INVALID_OPERATION), "the divisors before a count of 0");
	page_close(&page);
}

/* A buffer that ends exactly where the draw does passes; one byte less does not. */
static void
test_bounds(
	struct gpu_share *share)
{
	static const struct {
		GLint size;
		GLenum type;
		GLsizei stride;
		int64_t offset;
		size_t bytes;
		const char *name;
	} cases[] = {
		{ 2, GL_FLOAT, 0, 0, 24U, "a stride of 0" },
		{ 2, GL_FLOAT, 8, 16, 40U, "a packed stride and an offset" },
		{ 2, GL_FLOAT, 12, 4, 36U, "a stride past the element and an offset" },
		{ 2, GL_UNSIGNED_BYTE, 255, 0, 512U, "a stride of 255" },
		{ 3, GL_UNSIGNED_BYTE, 4, 1, 12U, "three bytes of a stride of four" }
	};
	struct page page;
	char name[128];
	unsigned index;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	tint_current(page.context, 1U, 0.0f, 1.0f);

	/* Each layout of the positions, exactly and a byte short. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)array_make(page.context, 0U, cases[index].size, cases[index].type, cases[index].stride, cases[index].offset, NULL, cases[index].bytes);
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		(void)snprintf(name, sizeof(name), "%s up to the end of its buffer", cases[index].name);
		check(ran(&page), name);
		(void)array_make(page.context, 0U, cases[index].size, cases[index].type, cases[index].stride, cases[index].offset, NULL, cases[index].bytes - 1U);
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		(void)snprintf(name, sizeof(name), "%s a byte past the end", cases[index].name);
		check(refused(&page, GL_INVALID_OPERATION), name);
	}

	/* Two buffers: the tint's too short is enough. */
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, triangle, TRIANGLE_BYTES);
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, NULL, 48U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(ran(&page), "two arrays up to their ends");
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, NULL, 47U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "the second array a byte short");
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, NULL, 48U);
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, triangle, TRIANGLE_BYTES - 1U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "the first array a byte short");

	/* An offset past the whole buffer. */
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, (int64_t)1 << 40, triangle, TRIANGLE_BYTES);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "an offset of 2^40");
	page_close(&page);
}

/* A matrix takes a place a column, and each column's buffer is checked. */
static void
test_matrix(
	struct gpu_share *share)
{
	static const char *const names[] = { "position", "shift", NULL };
	struct page page;
	char name[64];
	GLuint column;
	GLuint other;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_make(page.context, matrix_vertex, shade_fragment, names);
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, triangle, TRIANGLE_BYTES);
	for (column = 1U; column <= 4U; column++)
		(void)array_make(page.context, column, 4, GL_FLOAT, 0, 0, NULL, 48U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a matrix of four columns");

	/* One column a byte short at a time. */
	for (column = 1U; column <= 4U; column++) {
		for (other = 1U; other <= 4U; other++)
			(void)array_make(page.context, other, 4, GL_FLOAT, 0, 0, NULL, 48U);
		(void)array_make(page.context, column, 4, GL_FLOAT, 0, 0, NULL, 47U);
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		(void)snprintf(name, sizeof(name), "column %u of a matrix a byte short", column);
		check(refused(&page, GL_INVALID_OPERATION), name);
	}
	page_close(&page);
}

/* Large numbers, with points off the canvas and no attribute. */
static void
test_large(
	struct gpu_share *share)
{
	static const uint16_t shorts[1] = { 0U };
	static const char *const no_names[] = { NULL };
	struct page page;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_make(page.context, away_vertex, green_fragment, no_names);
	(void)elements_make(page.context, shorts, sizeof(shorts));

	begin(&page);
	webgl_draw_arrays(page.context, GL_POINTS, INT32_MAX, 1);
	check(ran(&page), "the vertex 2^31-1");
	begin(&page);
	webgl_draw_arrays(page.context, GL_POINTS, INT32_MAX, 2);
	check(refused(&page, GL_INVALID_OPERATION), "a vertex past 2^31-1");
	begin(&page);
	webgl_draw_arrays(page.context, GL_POINTS, 0, 4000000);
	check(ran(&page), "4,000,000 points");
	begin(&page);
	webgl_draw_arrays(page.context, GL_POINTS, 0, 1 << 24);
	check(ran(&page), "2^24 points");
	begin(&page);
	webgl_draw_arrays(page.context, GL_POINTS, 0, (1 << 24) + 1);
	check(refused(&page, GL_OUT_OF_MEMORY), "2^24+1 points");
	page.context->instanced_arrays = 1;
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_POINTS, 0, 1, (1 << 24) + 1);
	check(refused(&page, GL_OUT_OF_MEMORY), "2^24+1 instances");
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_POINTS, 0, 1 << 24, 65);
	check(refused(&page, GL_OUT_OF_MEMORY), "2^24 points 65 times over");
	begin(&page);
	webgl_draw_elements(page.context, GL_POINTS, 1, GL_UNSIGNED_SHORT, INT64_MAX - 7);
	check(refused(&page, GL_INVALID_OPERATION), "an offset of 2^63-8");
	page_close(&page);
}

/* Used and unused attributes, attribute 0 off, and every array off. */
static void
test_attributes(
	struct gpu_share *share)
{
	static const char *const swapped[] = { "tint", "position", NULL };
	struct page page;
	float middle[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);

	/* An array of a place the program does not read may be too short. */
	(void)array_make(page.context, 5U, 4, GL_FLOAT, 0, 0, NULL, 1U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "an unused attribute's short buffer");
	webgl_disable_vertex_attrib_array(page.context, 5U);

	/* The tint in place 0, off: the positions in place 1. */
	(void)program_make(page.context, tint_vertex, shade_fragment, swapped);
	webgl_disable_vertex_attrib_array(page.context, 0U);
	tint_current(page.context, 0U, 0.0f, 1.0f);
	(void)array_make(page.context, 1U, 2, GL_FLOAT, 0, 0, triangle, TRIANGLE_BYTES);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "attribute 0 off");

	/* Every array off: a point at the current position in the current colour. */
	webgl_disable_vertex_attrib_array(page.context, 1U);
	webgl_vertex_attrib_floats(page.context, "vertexAttrib4fv", 1U, 4U, middle, 4U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_POINTS, 0, 1);
	check(drew_green(&page), "every array off: the current values");
	page_close(&page);
}

/* WebGL 2 refuses floats for integer attributes. */
static void
test_integers(
	struct gpu_share *share)
{
	static const char *const names[] = { "position", "whole", "part", NULL };
	struct page page;
	int error;

	error = page_open(share, 2U, 0, &page);
	if (error != 0)
		return;
	(void)program_make(page.context, integer_vertex, integer_fragment, names);
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, triangle, TRIANGLE_BYTES);

	/* The current values are floats. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "float current values for integer attributes");

	/* Current values of the program's kinds draw. */
	page.context->current_base[1] = GL_INT;
	page.context->current_base[2] = GL_UNSIGNED_INT;
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(ran(&page), "current values of the attributes' kinds");

	/* Arrays of floats are refused. */
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, NULL, 48U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "a float array for an ivec4");
	webgl_disable_vertex_attrib_array(page.context, 1U);
	(void)array_make(page.context, 2U, 4, GL_FLOAT, 0, 0, NULL, 48U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(refused(&page, GL_INVALID_OPERATION), "a float array for a uvec4");
	page_close(&page);
}

/* The indices' ranges: the last one, the restart index of each version. */
static void
test_indices(
	struct gpu_share *share)
{
	static const uint16_t past[3] = { 0U, 1U, 3U };
	static const uint16_t every[3] = { 0U, 1U, 0xffffU };
	static const uint8_t past_bytes[3] = { 0U, 1U, 3U };
	static const uint32_t past_words[3] = { 0U, 1U, 3U };
	static const uint32_t words[4] = { 0U, 1U, 2U, 0U };
	static const uint16_t split[4] = { 0U, 1U, 2U, 0xffffU };
	static const uint16_t cuts[3] = { 0xffffU, 0xffffU, 0xffffU };
	static const uint8_t split_bytes[4] = { 0U, 1U, 2U, 0xffU };
	static const uint32_t split_words[4] = { 0U, 1U, 2U, 0xffffffffU };
	struct page page;
	int error;

	/* WebGL 1: the last index alone is out of range, and 0xffff is a vertex. */
	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	(void)elements_make(page.context, past, sizeof(past));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the last short index past the vertices");
	(void)elements_make(page.context, past_bytes, sizeof(past_bytes));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the last byte index past the vertices");
	(void)elements_make(page.context, past_words, sizeof(past_words));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0);
	check(refused(&page, GL_INVALID_ENUM), "32-bit indices before the extension");
	check(webgl_extension_offered(page.context, WEBGL_EXT_INDEX_UINT), "32-bit indices are offered");
	webgl_extension_enable(page.context, WEBGL_EXT_INDEX_UINT);
	(void)elements_make(page.context, words, sizeof(words));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0);
	check(drew_green(&page), "32-bit indices");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 2);
	check(refused(&page, GL_INVALID_OPERATION), "a 32-bit offset not of four bytes");
	(void)elements_make(page.context, past_words, sizeof(past_words));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the last 32-bit index past the vertices");
	(void)elements_make(page.context, every, sizeof(every));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "0xffff is a vertex in WebGL 1");
	page_close(&page);

	/* WebGL 2: the largest of a type ends the primitive. */
	error = page_open(share, 2U, 0, &page);
	if (error != 0)
		return;
	check(!webgl_extension_offered(page.context, WEBGL_EXT_INDEX_UINT), "WebGL 2 has 32-bit indices of its own");
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	(void)elements_make(page.context, split, sizeof(split));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 4, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "a short restart index");
	(void)elements_make(page.context, split_bytes, sizeof(split_bytes));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 4, GL_UNSIGNED_BYTE, 0);
	check(drew_green(&page), "a byte restart index");
	(void)elements_make(page.context, split_words, sizeof(split_words));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 4, GL_UNSIGNED_INT, 0);
	check(drew_green(&page), "a 32-bit restart index");
	(void)elements_make(page.context, cuts, sizeof(cuts));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(quiet(&page), "nothing but restart indices");
	page_close(&page);
}

/* What is changed after a draw is what the next draw is checked against. */
static void
test_replace(
	struct gpu_share *share)
{
	static const char *const moved[] = { "position", "unused", "tint", NULL };
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	static const uint16_t past[3] = { 0U, 1U, 3U };
	static const uint16_t three = 3U;
	static const uint16_t two = 2U;
	static const char *const places[] = { "position", "shift", NULL };
	struct webgl_object *positions;
	struct webgl_object *elements;
	struct webgl_object *program;
	struct webgl_object *matrix;
	struct page page;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	matrix = program_make(page.context, matrix_vertex, shade_fragment, places);
	program = program_tint(page.context);
	positions = triangle_make(page.context);
	elements = elements_make(page.context, shorts, sizeof(shorts));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the triangle before anything changes");

	/* An index rewritten out of range. */
	webgl_buffer_sub_data(page.context, GL_ELEMENT_ARRAY_BUFFER, 4, &three, sizeof(three));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "an index rewritten past the vertices");
	webgl_buffer_sub_data(page.context, GL_ELEMENT_ARRAY_BUFFER, 4, &two, sizeof(two));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the index back");

	/* The vertex buffer made smaller. */
	webgl_bind_buffer(page.context, GL_ARRAY_BUFFER, positions);
	webgl_buffer_data(page.context, GL_ARRAY_BUFFER, triangle, 16U, GL_STATIC_DRAW);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the vertices made shorter");
	webgl_buffer_data(page.context, GL_ARRAY_BUFFER, triangle, TRIANGLE_BYTES, GL_STATIC_DRAW);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the vertices back");

	/* The element buffer deleted, and another one bound. */
	webgl_delete_buffer(page.context, elements);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the element buffer deleted");
	elements = elements_make(page.context, shorts, sizeof(shorts));
	(void)elements_make(page.context, past, sizeof(past));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "another element buffer bound");
	webgl_bind_buffer(page.context, GL_ELEMENT_ARRAY_BUFFER, elements);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the element buffer back");

	/* Another buffer for the positions. */
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, triangle, 8U);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "a shorter buffer for the positions");
	webgl_bind_buffer(page.context, GL_ARRAY_BUFFER, positions);
	webgl_vertex_attrib_pointer(page.context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the positions back");

	/* A program that reads more attributes than the last. */
	(void)array_make(page.context, 2U, 4, GL_FLOAT, 0, 0, NULL, 1U);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "a short array of a place not read");
	webgl_use_program(page.context, matrix);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "a program that reads the short array");
	webgl_use_program(page.context, program);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the program back");

	/* The same program linked again, its tint moved to the short array. */
	webgl_bind_attrib_location(page.context, program, 2U, moved[2]);
	webgl_link_program(page.context, program);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "a link that reads the short array");
	webgl_bind_attrib_location(page.context, program, 1U, moved[2]);
	webgl_link_program(page.context, program);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "linked back");
	page_close(&page);
}

/* How many ranges of one buffer of indices are drawn: more than any one set of kept answers holds. */
#define RANGES		12U

/* A range of indices asked about before is checked again once the buffer's bytes change. */
static void
test_ranges(
	struct gpu_share *share)
{
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	static const uint16_t past[3] = { 0U, 1U, 3U };
	static const uint16_t longer[4] = { 0U, 1U, 2U, 3U };
	static const uint8_t typed[6] = { 0U, 1U, 2U, 0U, 1U, 2U };
	static const uint16_t cuts[3] = { 0xffffU, 0xffffU, 0xffffU };
	static const uint16_t three = 3U;
	static const uint16_t two = 2U;
	uint16_t many[RANGES * 3U];
	struct page page;
	unsigned range;
	unsigned pass;
	unsigned drawn;
	unsigned turned_away;
	int green;
	int no;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);

	/* The same range twice, then an index of it rewritten in place. */
	(void)elements_make(page.context, shorts, sizeof(shorts));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "a range drawn once");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the range drawn again");
	webgl_buffer_sub_data(page.context, GL_ELEMENT_ARRAY_BUFFER, 4, &three, sizeof(three));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "a range drawn before, then rewritten past the vertices");
	webgl_buffer_sub_data(page.context, GL_ELEMENT_ARRAY_BUFFER, 4, &two, sizeof(two));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the range rewritten back");

	/* All of the buffer's bytes replaced. */
	webgl_buffer_data(page.context, GL_ELEMENT_ARRAY_BUFFER, past, sizeof(past), GL_STATIC_DRAW);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "a range drawn before, then the buffer filled anew");

	/* The count and the type are parts of what a range is. */
	(void)elements_make(page.context, longer, sizeof(longer));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "the first three of four indices");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 4, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "all four of them");
	(void)elements_make(page.context, typed, sizeof(typed));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, 0);
	check(drew_green(&page), "three bytes as indices");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "the same bytes as shorts");

	/* Many ranges, one of them past the vertices, asked about twice over. */
	for (range = 0U; range < RANGES; range++) {
		many[range * 3U] = 0U;
		many[range * 3U + 1U] = 1U;
		many[range * 3U + 2U] = 2U;
	}
	many[5U * 3U + 2U] = 3U;
	(void)elements_make(page.context, many, sizeof(many));
	drawn = 0U;
	turned_away = 0U;
	for (pass = 0U; pass < 2U; pass++) {
		for (range = 0U; range < RANGES; range++) {
			begin(&page);
			webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (int64_t)(range * 6U));
			if (range == 5U) {
				no = refused(&page, GL_INVALID_OPERATION);
				if (no)
					turned_away++;
			} else {
				green = drew_green(&page);
				if (green)
					drawn++;
			}
		}
	}
	check(drawn == 2U * (RANGES - 1U), "twelve ranges drawn twice over");
	check(turned_away == 2U, "the one past the vertices refused each time");
	page_close(&page);

	/* WebGL 2: a range of nothing but restart indices, then rewritten. */
	error = page_open(share, 2U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	(void)elements_make(page.context, cuts, sizeof(cuts));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(quiet(&page), "restart indices only");
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(quiet(&page), "restart indices only, again");
	webgl_buffer_sub_data(page.context, GL_ELEMENT_ARRAY_BUFFER, 0, &three, sizeof(three));
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(refused(&page, GL_INVALID_OPERATION), "one of them rewritten past the vertices");
	page_close(&page);
}

/* How many elements of an array each divisor and number of instances need. */
static void
test_divisors(
	struct gpu_share *share)
{
	static const GLuint divisors[4] = { 0U, 1U, 2U, 3U };
	static const GLsizei numbers[4] = { 0, 1, 4, 5 };
	static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	float greens[20];
	struct page page;
	char name[128];
	size_t elements;
	unsigned which;
	unsigned number;
	unsigned index;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	check(webgl_extension_offered(page.context, WEBGL_EXT_INSTANCED), "instanced arrays are offered");
	webgl_extension_enable(page.context, WEBGL_EXT_INSTANCED);
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	for (index = 0U; index < 5U; index++)
		memcpy(greens + index * 4U, green, sizeof(green));

	/* A tint of each divisor, drawn each number of times, exactly long enough and a byte short. */
	for (which = 0U; which < 4U; which++) {
		for (number = 0U; number < 4U; number++) {
			elements = 3U;
			if (divisors[which] != 0U && numbers[number] != 0)
				elements = (size_t)(numbers[number] - 1) / divisors[which] + 1U;
			(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, greens, elements * 16U);
			webgl_vertex_attrib_divisor(page.context, 1U, divisors[which]);
			begin(&page);
			webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, numbers[number]);
			(void)snprintf(name, sizeof(name), "divisor %u, %d instances, %zu elements", divisors[which], numbers[number], elements);
			if (numbers[number] == 0) {
				check(quiet(&page), name);
				continue;
			}
			check(drew_green(&page), name);
			(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, greens, elements * 16U - 1U);
			webgl_vertex_attrib_divisor(page.context, 1U, divisors[which]);
			begin(&page);
			webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, numbers[number]);
			(void)snprintf(name, sizeof(name), "divisor %u, %d instances, a byte short", divisors[which], numbers[number]);
			check(refused(&page, GL_INVALID_OPERATION), name);
		}
	}

	/* A huge divisor needs one element, and a plain draw of a divisor likewise. */
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, green, sizeof(green));
	webgl_vertex_attrib_divisor(page.context, 1U, 131072U);
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, 5);
	check(drew_green(&page), "a divisor of 131072");
	webgl_vertex_attrib_divisor(page.context, 1U, 1U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a plain draw reads one element of a divisor");
	page_close(&page);
}

/* A stencil test that treats the front and the back differently is refused. */
static void
test_stencil(
	struct gpu_share *share)
{
	static const char *const what[3] = { "write masks", "value masks", "references" };
	struct webgl_object *framebuffer;
	struct webgl_object *colour;
	struct webgl_object *held;
	struct page page;
	GLenum recorded;
	char name[128];
	unsigned which;
	int stencil;
	int error;
	int passed;

	/* With a stencil buffer and without one. */
	for (stencil = 1; stencil >= 0; stencil--) {
		error = page_open(share, 1U, stencil, &page);
		if (error != 0)
			return;
		(void)program_tint(page.context);
		(void)triangle_make(page.context);
		for (which = 0U; which < 3U; which++) {
			webgl_stencil_mask(page.context, 0xffU);
			webgl_stencil_func(page.context, GL_ALWAYS, 0, 0xffU);
			if (which == 0U)
				webgl_stencil_mask_separate(page.context, GL_BACK, 0x0fU);
			else if (which == 1U)
				webgl_stencil_func_separate(page.context, GL_BACK, GL_ALWAYS, 0, 0x0fU);
			else
				webgl_stencil_func_separate(page.context, GL_BACK, GL_ALWAYS, 1, 0xffU);

			/* Off, nothing matters. */
			webgl_disable(page.context, GL_STENCIL_TEST);
			begin(&page);
			webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
			(void)snprintf(name, sizeof(name), "different %s, stencil test off (buffer %d)", what[which], stencil);
			check(drew_green(&page), name);

			/* On, refused, unless there is no stencil buffer. */
			webgl_enable(page.context, GL_STENCIL_TEST);
			begin(&page);
			webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
			(void)snprintf(name, sizeof(name), "different %s, stencil test on (buffer %d)", what[which], stencil);
			if (stencil)
				check(refused(&page, GL_INVALID_OPERATION), name);
			else
				check(drew_green(&page), name);
		}

		/* Only the low 8 bits of the masks count, and the references are held to 255. */
		webgl_stencil_mask_separate(page.context, GL_FRONT, 0x1ffU);
		webgl_stencil_mask_separate(page.context, GL_BACK, 0xffU);
		webgl_stencil_func_separate(page.context, GL_FRONT, GL_ALWAYS, 256, 0x3ffU);
		webgl_stencil_func_separate(page.context, GL_BACK, GL_ALWAYS, 300, 0xffU);
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		(void)snprintf(name, sizeof(name), "the same low bits and references held to 255 (buffer %d)", stencil);
		check(drew_green(&page), name);
		page_close(&page);
	}

	/* A framebuffer of the page's: the stencil in it decides, not the drawing buffer's. */
	for (stencil = 1; stencil >= 0; stencil--) {
		error = page_open(share, 1U, stencil, &page);
		if (error != 0)
			return;
		(void)program_tint(page.context);
		(void)triangle_make(page.context);
		framebuffer = keep(webgl_create_framebuffer(page.context));
		colour = keep(webgl_create_renderbuffer(page.context));
		held = keep(webgl_create_renderbuffer(page.context));
		webgl_bind_renderbuffer(page.context, GL_RENDERBUFFER, colour);
		webgl_renderbuffer_storage(page.context, GL_RENDERBUFFER, GL_RGBA4, SIDE, SIDE);
		webgl_bind_framebuffer(page.context, GL_FRAMEBUFFER, framebuffer);
		webgl_framebuffer_renderbuffer(page.context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colour);
		webgl_stencil_func_separate(page.context, GL_BACK, GL_ALWAYS, 1, 0xffU);
		webgl_enable(page.context, GL_STENCIL_TEST);

		/* Without a stencil in it, faces that differ draw. */
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		(void)snprintf(name, sizeof(name), "the page's framebuffer without stencil draws (buffer %d)", stencil);
		recorded = webgl_get_error(page.context);
		passed = 0;
		if (recorded == GL_NO_ERROR && gles_draws == page.calls + 1U)
			passed = pixel_is(0, 255, 0, 255);
		check(passed, name);

		/* With a depth and stencil renderbuffer in it, they are refused. */
		webgl_bind_renderbuffer(page.context, GL_RENDERBUFFER, held);
		webgl_renderbuffer_storage(page.context, GL_RENDERBUFFER, GL_DEPTH_STENCIL, SIDE, SIDE);
		webgl_framebuffer_renderbuffer(page.context, GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, held);
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		(void)snprintf(name, sizeof(name), "the page's framebuffer with a stencil refuses (buffer %d)", stencil);
		check(refused(&page, GL_INVALID_OPERATION), name);
		page_close(&page);
	}
}

/* Rasterizer discard leaves the picture, the present and the size as they are. */
static void
test_discard(
	struct gpu_share *share)
{
	struct paint_shared_image *image;
	struct page page;
	GLint bound;
	GLint active;
	unsigned index;
	unsigned unit;
	int enabled;
	int error;
	int right;

	error = page_open(share, 2U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a triangle before discard");

	/* A draw with discard on changes neither the picture nor the mark. */
	webgl_enable(page.context, GL_RASTERIZER_DISCARD);
	tint_current(page.context, 1U, 1.0f, 0.0f);
	page.context->drawn = 0;
	page.calls = gles_draws;
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(gles_draws == page.calls + 1U && page.context->drawn == 0 && pixel_is(0, 255, 0, 255), "a discarded draw changes nothing");
	check(webgl_get_error(page.context) == GL_NO_ERROR, "a discarded draw records no error");

	/* A present with discard on shows the last picture, and discard stays on. */
	page.context->drawn = 1;
	error = webgl_context_present(page.context, &image);
	right = 0;
	if (error == 0) {
		for (index = 0U; index < WEBGL_IMAGES; index++) {
			if (page.context->images[index].shared != image)
				continue;
			glBindFramebuffer(GL_FRAMEBUFFER, page.context->images[index].framebuffer);
			right = pixel_is(0, 255, 0, 255);
			glBindFramebuffer(GL_FRAMEBUFFER, page.context->drawbuffer.framebuffer);
		}
		paint_shared_image_drop(image);
	}
	check(right, "a present with discard on shows the picture");
	enabled = webgl_is_enabled(page.context, GL_RASTERIZER_DISCARD);
	check(enabled == 1, "discard is still on after a present");

	/* No texture of the drawing buffer is left bound after a present. */
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	right = 1;
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		if ((GLuint)bound == page.context->drawbuffer.texture)
			right = 0;
		if (unit == 0U && bound != 0)
			right = 0;
	}
	glActiveTexture((GLenum)active);
	check(right, "the drawing buffer's texture is on no unit after a present");

	/* Off again, the next draw shows. */
	webgl_disable(page.context, GL_RASTERIZER_DISCARD);
	page.context->drawn = 0;
	page.calls = gles_draws;
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(ran(&page) && pixel_is(255, 0, 0, 255), "a draw after discard is off");

	/* A new size with discard on starts cleared. */
	webgl_enable(page.context, GL_RASTERIZER_DISCARD);
	error = webgl_context_resize(page.context, SIDE * 2U, SIDE * 2U);
	check(error == 0, "a resize with discard on");
	check(pixel_is(0, 0, 0, 0), "the new buffer starts cleared");
	enabled = webgl_is_enabled(page.context, GL_RASTERIZER_DISCARD);
	check(enabled == 1, "discard is still on after a resize");
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	right = 1;
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		if ((GLuint)bound == page.context->drawbuffer.texture)
			right = 0;
		if (unit == 0U && bound != 0)
			right = 0;
	}
	glActiveTexture((GLenum)active);
	check(right, "the drawing buffer's texture is on no unit after a resize");
	page_close(&page);
}

/* Draws without a present submit the recording once it holds enough. */
static void
test_submit(
	struct gpu_share *share)
{
	struct page page;
	float *positions;
	uint64_t before;
	unsigned submits;
	unsigned draw;
	size_t bytes;
	size_t index;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);

	/* The first three vertices cover the canvas; the rest are one point. */
	bytes = (size_t)MANY_VERTICES * 2U * sizeof(float);
	positions = malloc(bytes);
	if (positions == NULL) {
		check(0, "memory for many vertices");
		page_close(&page);
		return;
	}
	for (index = 0U; index < (size_t)MANY_VERTICES * 2U; index++)
		positions[index] = -1.0f;
	memcpy(positions, triangle, sizeof(triangle));
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, positions, bytes);
	free(positions);

	/* Green of 10 of 255 added each time. */
	tint_current(page.context, 1U, 0.0f, 10.0f / 255.0f);
	webgl_clear_color(page.context, 0.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(page.context, GL_COLOR_BUFFER_BIT);
	webgl_enable(page.context, GL_BLEND);
	webgl_blend_func(page.context, GL_ONE, GL_ONE);

	/* Twenty draws without a present. */
	submits = 0U;
	for (draw = 0U; draw < MANY_DRAWS; draw++) {
		before = page.context->spent;
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, MANY_VERTICES);
		if (page.context->spent < before)
			submits++;
	}
	check(submits >= 1U, "the draws submit the recording");
	check(webgl_get_error(page.context) == GL_NO_ERROR, "the draws run without an error");
	check(pixel_is(0, 200, 0, 255), "every draw of the many arrived");

	/* The attributes and the bindings are still there. */
	webgl_disable(page.context, GL_BLEND);
	tint_current(page.context, 1U, 0.0f, 1.0f);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a draw after the submits");
	page_close(&page);
}

/* What a draw of arrays adds to the bytes the recording holds, from an empty one. */
static uint64_t
draw_spent(
	struct webgl_context *context,
	GLint first,
	GLsizei count)
{
	context->spent = 0U;
	webgl_draw_arrays(context, GL_TRIANGLES, first, count);

	/* Succeeded: the estimate. */
	return context->spent;
}

/*
 * An array that OpenGL ES may spread into its stream is counted by the
 * elements the draw reaches, however few it draws; one of 32-bit floats is
 * not.  Such draws without a present submit the recording.
 */
static void
test_spread(
	struct gpu_share *share)
{
	static const uint32_t far[3] = { 0U, 1U, SPREAD_VERTICES - 1U };
	struct page page;
	uint64_t plain;
	uint64_t spent;
	uint64_t before;
	unsigned submits;
	unsigned draw;
	int error;

	error = page_open(share, 2U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);

	/* Two arrays of floats: the same for three vertices anywhere. */
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, NULL, (size_t)SPREAD_VERTICES * 8U);
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, NULL, (size_t)SPREAD_VERTICES * 16U);
	plain = draw_spent(page.context, 0, 3);
	spent = draw_spent(page.context, SPREAD_VERTICES - 3, 3);
	check(plain != 0U && spent == plain, "arrays of floats count no elements");

	/* A tint of three bytes: every element up to the last vertex. */
	(void)array_make(page.context, 1U, 3, GL_UNSIGNED_BYTE, 0, 0, NULL, (size_t)SPREAD_VERTICES * 3U);
	spent = draw_spent(page.context, 0, 3);
	check(spent == plain + 3U * 16U, "three elements of bytes");
	spent = draw_spent(page.context, SPREAD_VERTICES - 3, 3);
	check(spent == plain + (uint64_t)SPREAD_VERTICES * 16U, "the elements before the first vertex");

	/* The largest index says how many. */
	(void)elements_make(page.context, far, sizeof(far));
	page.context->spent = 0U;
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_INT, 0);
	check(page.context->spent == plain + (uint64_t)SPREAD_VERTICES * 16U, "the elements up to the largest index");

	/* With a divisor of 1 or more, one an instance. */
	webgl_vertex_attrib_divisor(page.context, 1U, 1U);
	page.context->spent = 0U;
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, SPREAD_VERTICES - 3, 3, 5);
	check(page.context->spent == plain + 5U * 16U, "an element an instance");
	webgl_vertex_attrib_divisor(page.context, 1U, 0U);

	/* Draws of three vertices without a present. */
	page.context->spent = 0U;
	submits = 0U;
	for (draw = 0U; draw < SPREAD_DRAWS; draw++) {
		before = page.context->spent;
		webgl_draw_arrays(page.context, GL_TRIANGLES, SPREAD_VERTICES - 3, 3);
		if (page.context->spent < before)
			submits++;
	}
	check(submits >= 2U, "draws that spread much submit the recording");
	check(webgl_get_error(page.context) == GL_NO_ERROR, "the spread draws run without an error");
	page_close(&page);
}

/* Tens of thousands of draws of small meshes, floats and normalized bytes, are all taken, with few submits. */
static void
test_many_draws(
	struct gpu_share *share)
{
	struct page page;
	uint64_t before;
	unsigned submits;
	unsigned draw;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, NULL, (size_t)SMALL_VERTICES * 8U);
	(void)array_make(page.context, 1U, 4, GL_UNSIGNED_BYTE, 0, 0, NULL, (size_t)SMALL_VERTICES * 4U);

	/* Each of the draws reaches OpenGL ES. */
	page.calls = gles_draws;
	submits = 0U;
	for (draw = 0U; draw < SMALL_DRAWS; draw++) {
		before = page.context->spent;
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, SMALL_VERTICES);
		if (page.context->spent < before)
			submits++;
	}
	check(gles_draws == page.calls + SMALL_DRAWS, "every small draw is taken");
	check(submits <= 2U, "the small draws submit seldom");
	check(webgl_get_error(page.context) == GL_NO_ERROR, "the small draws run without an error");
	page_close(&page);
}

/*
 * Draws without a present submit the recording once its work is much: each
 * draw counts the pixels it may write and 16 for each vertex, and a long run
 * of whole draws of a large multisampled canvas is split without losing what
 * was drawn.
 */
static void
test_work(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_attributes wanted;
	unsigned char pixel[4];
	uint64_t before;
	unsigned submits;
	unsigned draw;
	int lost;
	int right;
	int error;

	memset(&page, 0, sizeof(page));
	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = 1;
	wanted.depth = 1;
	wanted.antialias = 1;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = 1;
	error = webgl_session_open(share, share, "https://a.example", &page.session);
	if (error != 0) {
		check(0, "a session for the work");
		return;
	}
	error = webgl_context_create(page.session, 1U, &wanted, LARGE_SIDE, LARGE_SIDE, &page.context);
	if (error == 0)
		error = webgl_context_begin(page.context);
	if (error != 0) {
		check(0, "a large context");
		webgl_session_close(page.session);
		return;
	}
	(void)program_tint(page.context);
	(void)triangle_make(page.context);

	/* A clear is an eighth of the pixels. */
	page.context->work = 0U;
	webgl_clear_color(page.context, 0.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(page.context, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	check(page.context->work == 1024U * 1024U / 8U, "a clear's work");

	/* The viewport, the scissor box and the vertices: 4 by 4, then 2 by 2 of one partly outside, then a box of 10 by 10. */
	page.context->work = 0U;
	webgl_viewport(page.context, 0, 0, 4, 4);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(page.context->work == 16U + 3U * 16U, "a small viewport's work");
	page.context->work = 0U;
	webgl_viewport(page.context, -2, -2, 4, 4);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(page.context->work == 4U + 3U * 16U, "a viewport partly outside");
	page.context->work = 0U;
	webgl_viewport(page.context, 0, 0, (GLsizei)LARGE_SIDE, (GLsizei)LARGE_SIDE);
	webgl_enable(page.context, GL_SCISSOR_TEST);
	webgl_scissor(page.context, 1000, 1000, 100, 100);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(page.context->work == 24U * 24U + 3U * 16U, "a scissor box partly outside");
	webgl_disable(page.context, GL_SCISSOR_TEST);

	/* A depth of 0 written first, which the draws after the splits must still find. */
	webgl_clear(page.context, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	webgl_enable(page.context, GL_DEPTH_TEST);
	webgl_depth_range(page.context, 0.0f, 0.0f);
	tint_current(page.context, 1U, 0.0f, 0.0f);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	webgl_disable(page.context, GL_DEPTH_TEST);

	/* A thousand whole draws: every fifth adds 1 of 255 of green.  The 64th draw of each run is past 2^26. */
	webgl_enable(page.context, GL_BLEND);
	webgl_blend_func(page.context, GL_ONE, GL_ONE);
	page.context->work = 0U;
	submits = 0U;
	for (draw = 0U; draw < LARGE_DRAWS; draw++) {
		tint_current(page.context, 1U, 0.0f, draw % 5U == 0U ? 1.0f / 255.0f : 0.0f);
		before = page.context->work;
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		if (page.context->work < before)
			submits++;
	}
	check(submits == LARGE_DRAWS / 64U, "the whole draws are split");

	/* A red draw farther than the depth written first is refused by it, so the depth lasted the splits. */
	webgl_disable(page.context, GL_BLEND);
	webgl_enable(page.context, GL_DEPTH_TEST);
	webgl_depth_range(page.context, 1.0f, 1.0f);
	tint_current(page.context, 1U, 1.0f, 0.0f);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);

	memset(pixel, 0x7f, sizeof(pixel));
	webgl_read_pixels(page.context, (GLint)LARGE_SIDE / 2, (GLint)LARGE_SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel, sizeof(pixel), GL_UNSIGNED_BYTE);
	right = pixel[0] == 0U && pixel[1] >= 199U && pixel[1] <= 201U && pixel[2] == 0U && pixel[3] == 255U;
	if (!right)
		printf("pixel %u %u %u %u\n", pixel[0], pixel[1], pixel[2], pixel[3]);
	check(right, "every split draw and the depth are there");
	lost = webgl_context_lost(page.context);
	check(!lost, "the device is not lost");
	check(webgl_get_error(page.context) == GL_NO_ERROR, "the whole draws run without an error");
	page_close(&page);
}

/*
 * A buffer or a texture larger than the most a recording holds is made again
 * and again: each call is submitted at once, the next waits only for the one
 * before it, and the context goes on drawing.
 */
static void
test_large_bytes(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_object *buffer;
	struct webgl_object *texture;
	struct webgl_bytes none;
	unsigned round;
	int error;
	int lost;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	buffer = keep(webgl_create_buffer(page.context));
	webgl_bind_buffer(page.context, GL_ARRAY_BUFFER, buffer);
	webgl_vertex_attrib_pointer(page.context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(page.context, 0U);
	tint_current(page.context, 1U, 0.0f, 1.0f);

	/* The same buffer made large again three times, drawn from each time. */
	for (round = 0U; round < 3U; round++) {
		begin(&page);
		webgl_buffer_data_size(page.context, GL_ARRAY_BUFFER, (int64_t)LARGE_BYTES, GL_STATIC_DRAW);
		check(page.context->spent == 0U, "a large buffer is submitted at once");
		webgl_buffer_sub_data(page.context, GL_ARRAY_BUFFER, 0, triangle, TRIANGLE_BYTES);
		page.calls = gles_draws;
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		check(drew_green(&page), "a draw from a large buffer");
	}

	/* A large texture, which the draws do not sample. */
	if (page.context->limits.texture_size >= LARGE_TEXTURE_SIDE) {
		texture = keep(webgl_create_texture(page.context));
		webgl_bind_texture(page.context, GL_TEXTURE_2D, texture);
		memset(&none, 0, sizeof(none));
		webgl_tex_image_2d(page.context, GL_TEXTURE_2D, 0, GL_RGBA, LARGE_TEXTURE_SIDE, LARGE_TEXTURE_SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
		check(page.context->spent == 0U, "a large texture is submitted at once");
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		check(drew_green(&page), "a draw after a large texture");
	}

	lost = webgl_context_lost(page.context);
	check(!lost, "the large calls lose nothing");
	page_close(&page);
}

/* A lost context draws nothing. */
static void
test_lost(
	struct gpu_share *share)
{
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	struct page page;
	GLenum first;
	GLenum second;
	int error;

	error = page_open(share, 2U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	(void)elements_make(page.context, shorts, sizeof(shorts));
	webgl_session_lose(page.context->session);
	page.context->drawn = 0;
	page.calls = gles_draws;
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	webgl_draw_arrays_instanced(page.context, GL_TRIANGLES, 0, 3, 2);
	webgl_draw_elements_instanced(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0, 2);
	webgl_draw_arrays(page.context, 0x0007U, -1, -1);
	first = webgl_get_error(page.context);
	second = webgl_get_error(page.context);
	check(first == WEBGL_CONTEXT_LOST_WEBGL && second == GL_NO_ERROR, "a lost context's draws record nothing but the loss");
	check(gles_draws == page.calls && page.context->drawn == 0, "a lost context's draws reach nothing");
	page_close(&page);
}

/* Sets a float uniform of a program by its name. */
static void
uniform_float(
	struct webgl_context *context,
	struct webgl_object *program,
	const char *name,
	GLfloat value)
{
	struct webgl_uniform_location *location;

	/* The place of the name, and the value in it. */
	location = webgl_get_uniform_location(context, program, name);
	if (location == NULL) {
		printf("no location for %s\n", name);
		check(0, "a location of a uniform");
		return;
	}
	webgl_uniform_floats(context, "uniform1fv", location, 1U, 0, &value, 1U);
	webgl_uniform_location_free(location);
}

/* Whether a program has an active uniform of a name. */
static int
uniform_is_active(
	struct webgl_context *context,
	struct webgl_object *program,
	const char *name)
{
	struct webgl_active active;
	unsigned index;
	int answered;
	int differs;
	int found;

	/* Each active uniform until there are no more. */
	found = 0;
	for (index = 0U; index < 32U; index++) {
		answered = webgl_get_active_uniform(context, program, index, &active);
		if (!answered)
			break;
		differs = strcmp(active.name, name);
		if (differs == 0)
			found = 1;
		free(active.name);
	}
	(void)webgl_get_error(context);

	/* Succeeded: whether it is there. */
	return found;
}

/*
 * A 1.00 shader's globals that start from uniforms: each draw computes them
 * afresh from the uniforms' values, a main that writes one starts the next
 * draw from the same value, and a uniform only an initializer reads is
 * active and set as any other.
 */
static void
test_initializers(
	struct gpu_share *share)
{
	static const char *const names[] = { "position", NULL };
	static const char *const vertex =
		"attribute vec2 position;\n"
		"uniform float scale;\n"
		"float reach = scale * 2.0;\n"
		"void main() { gl_Position = vec4(position * reach, 0.0, 1.0); }\n";
	static const char *const fragment =
		"precision mediump float;\n"
		"struct S { float zero; int one; };\n"
		"uniform S us;\n"
		"uniform float u;\n"
		"uniform float idle;\n"
		"float a = u;\n"
		"float b = a + 0.5;\n"
		"S copy = us;\n"
		"float unused = idle;\n"
		"void main() { float g = (copy.one == 1) ? b : 0.0; b = 0.0; gl_FragColor = vec4(copy.zero, g, 0.0, 1.0); }\n";
	struct webgl_uniform_location *location;
	struct webgl_object *program;
	struct page page;
	GLint one;
	int error;
	int active;
	int passed;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	program = program_make(page.context, vertex, fragment, names);
	(void)triangle_make(page.context);

	/* What only an initializer reads is active; what an unused global reads is not. */
	active = uniform_is_active(page.context, program, "scale");
	check(active, "a uniform only an initializer of the vertex shader reads is active");
	active = uniform_is_active(page.context, program, "u");
	check(active, "a uniform only an initializer reads is active");
	active = uniform_is_active(page.context, program, "us.one");
	check(active, "a member of a uniform struct an initializer copies is active");
	active = uniform_is_active(page.context, program, "idle");
	check(!active, "a uniform an unused global reads is not active");

	/* scale 0.5 makes reach 1; b starts at u + 0.5 = 1 and us.one lets it through. */
	uniform_float(page.context, program, "scale", 0.5f);
	uniform_float(page.context, program, "u", 0.5f);
	location = webgl_get_uniform_location(page.context, program, "us.one");
	if (location != NULL) {
		one = 1;
		webgl_uniform_integers(page.context, "uniform1iv", location, 1U, 0, &one, 1U);
		webgl_uniform_location_free(location);
	} else {
		check(0, "a location of us.one");
	}
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "globals that start from uniforms");

	/* main wrote b: the next draw starts it again. */
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a global main writes starts again in the next draw");

	/* Another value of u: b starts at 0.5. */
	uniform_float(page.context, program, "u", 0.0f);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	passed = ran(&page);
	if (passed)
		passed = pixel_is(0, 128, 0, 255);
	check(passed, "a global follows the uniform it starts from");
	page_close(&page);
}

/* What an extension adds is refused until it is turned on: the minimum and maximum equations and the derivatives. */
static void
test_extensions(
	struct gpu_share *share)
{
	static const char *const derivative_fragment =
		"#extension GL_OES_standard_derivatives : enable\n"
		"precision mediump float;\n"
		"void main() { gl_FragColor = vec4(0.0, 1.0, fwidth(gl_FragCoord.x) - 1.0, 1.0); }\n";
	static const char *const places[] = { "position", NULL };
	static const uint16_t shorts[3] = { 0U, 1U, 2U };
	struct webgl_object *array;
	struct webgl_object *positions;
	struct webgl_object *elements;
	struct webgl_object *shader;
	struct webgl_value value;
	struct page page;
	int matched;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;

	/* The minimum of red and green is black, the maximum yellow. */
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	webgl_enable(page.context, GL_BLEND);
	webgl_blend_equation(page.context, 0x8007U);
	check(webgl_get_error(page.context) == GL_INVALID_ENUM, "MIN_EXT before the extension");
	check(webgl_extension_offered(page.context, WEBGL_EXT_MINMAX), "the minimum and maximum are offered");
	webgl_extension_enable(page.context, WEBGL_EXT_MINMAX);
	webgl_blend_equation(page.context, 0x8007U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	matched = ran(&page);
	if (matched)
		matched = pixel_is(0, 0, 0, 255);
	check(matched, "MIN_EXT");
	webgl_blend_equation(page.context, 0x8008U);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	matched = ran(&page);
	if (matched)
		matched = pixel_is(255, 255, 0, 255);
	check(matched, "MAX_EXT");
	webgl_disable(page.context, GL_BLEND);

	/* The derivatives of a shader and their hint. */
	shader = shader_make(page.context, GL_FRAGMENT_SHADER, derivative_fragment);
	webgl_get_shader_parameter(page.context, shader, GL_COMPILE_STATUS, &value);
	check(value.as.integers[0] == 0, "a shader of derivatives before the extension");
	webgl_hint(page.context, 0x8b8bU, GL_NICEST);
	check(webgl_get_error(page.context) == GL_INVALID_ENUM, "the derivative hint before the extension");
	webgl_extension_enable(page.context, WEBGL_EXT_DERIVATIVES);
	webgl_hint(page.context, 0x8b8bU, GL_NICEST);
	webgl_get_parameter(page.context, 0x8b8bU, &value);
	check(value.as.unsigneds[0] == GL_NICEST, "the derivative hint");
	(void)program_make(page.context, "attribute vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n",
	    derivative_fragment, places);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "fwidth");

	/* A vertex array draws from buffers deleted while it was not bound. */
	webgl_extension_enable(page.context, WEBGL_EXT_VERTEX_ARRAY);
	(void)program_tint(page.context);
	array = keep(webgl_create_vertex_array(page.context));
	webgl_bind_vertex_array(page.context, array);
	positions = triangle_make(page.context);
	elements = elements_make(page.context, shorts, sizeof(shorts));
	webgl_bind_vertex_array(page.context, NULL);
	webgl_disable_vertex_attrib_array(page.context, 0U);
	webgl_delete_buffer(page.context, positions);
	webgl_delete_buffer(page.context, elements);
	webgl_bind_vertex_array(page.context, array);
	begin(&page);
	webgl_draw_elements(page.context, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
	check(drew_green(&page), "a vertex array draws from deleted buffers");
	webgl_bind_vertex_array(page.context, NULL);
	page_close(&page);
}

/*
 * A draw may have OpenGL ES spread the arrays into 256 MiB at most, at 16
 * bytes an element: at the most it is drawn, past it it is refused with
 * OUT_OF_MEMORY and draws nothing.  What is drawn is three points, one of
 * them the last element: a software device takes longer over 2^24 vertices or
 * instances than a fence is waited for.
 */
static void
test_spread_bound(
	struct gpu_share *share)
{
	static const float outside[2] = { 2.0f, 2.0f };
	static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	static const int16_t corner[2] = { 2, 2 };
	static const uint32_t ends[3] = { 0U, 1U, (1U << 24) - 1U };
	static const uint32_t fewer[3] = { 0U, 1U, (1U << 24) - 2U };
	struct page page;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	webgl_extension_enable(page.context, WEBGL_EXT_INSTANCED);
	webgl_extension_enable(page.context, WEBGL_EXT_INDEX_UINT);
	(void)program_tint(page.context);
	(void)array_make(page.context, 0U, 2, GL_FLOAT, 0, 0, outside, sizeof(outside));
	webgl_vertex_attrib_divisor(page.context, 0U, 1U);
	(void)array_make(page.context, 1U, 1, GL_UNSIGNED_BYTE, 0, 0, NULL, (size_t)1U << 24);

	/* 2^24 bytes of the tint are spread to 256 MiB; a position of floats is not spread. */
	(void)elements_make(page.context, ends, sizeof(ends));
	begin(&page);
	webgl_draw_elements_instanced(page.context, GL_POINTS, 3, GL_UNSIGNED_INT, 0, 1);
	check(ran(&page), "256 MiB of spread arrays");

	/* A position of shorts adds its one element, past the most. */
	(void)array_make(page.context, 0U, 2, GL_SHORT, 0, 0, corner, sizeof(corner));
	begin(&page);
	webgl_draw_elements_instanced(page.context, GL_POINTS, 3, GL_UNSIGNED_INT, 0, 1);
	check(refused(&page, GL_OUT_OF_MEMORY), "16 bytes past the most");
	(void)elements_make(page.context, fewer, sizeof(fewer));
	begin(&page);
	webgl_draw_elements_instanced(page.context, GL_POINTS, 3, GL_UNSIGNED_INT, 0, 1);
	check(ran(&page), "one element of the tint fewer, at the most again");

	/* The elements of a divisor above 1 count by the instances. */
	webgl_vertex_attrib_divisor(page.context, 0U, 0U);
	(void)array_make(page.context, 1U, 4, GL_FLOAT, 0, 0, green, sizeof(green));
	webgl_vertex_attrib_divisor(page.context, 1U, 1U << 24);
	begin(&page);
	webgl_draw_arrays_instanced(page.context, GL_POINTS, 0, 1, 1 << 24);
	check(refused(&page, GL_OUT_OF_MEMORY), "16 bytes past the most by the instances");
	page_close(&page);
}

/*
 * Without a name for the copy's vertex array or buffer a present fails with
 * ENOMEM and leaves the page's default arrays as they were; once there are
 * names again it succeeds.
 */
static void
test_present_failure(
	struct gpu_share *share)
{
	struct paint_shared_image *image;
	struct webgl_object *positions;
	struct page page;
	GLint bound;
	GLint size;
	unsigned which;
	int error;

	for (which = 0U; which < 2U; which++) {
		error = page_open(share, 2U, 0, &page);
		if (error != 0)
			return;
		(void)program_tint(page.context);
		positions = triangle_make(page.context);
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		check(drew_green(&page), "a draw before the present");

		/* The present without a name. */
		no_vertex_array_name = which == 0U;
		no_buffer_name = which == 1U;
		error = webgl_context_present(page.context, &image);
		no_vertex_array_name = 0;
		no_buffer_name = 0;
		check(error == ENOMEM, "a present without a name fails with ENOMEM");

		/* Attribute 0 of the default arrays still reads the page's buffer. */
		bound = 0;
		size = 0;
		glGetVertexAttribiv(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &bound);
		glGetVertexAttribiv(0U, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
		check((GLuint)bound == positions->name && size == 2, "the page's attribute 0 is as it was");
		begin(&page);
		webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
		check(drew_green(&page), "a draw after the failed present");

		/* With names again. */
		error = webgl_context_present(page.context, &image);
		check(error == 0 && image != NULL, "the next present succeeds");
		if (error == 0)
			paint_shared_image_drop(image);
		page_close(&page);
	}
}

/* The OpenGL ES context of a page is made without client arrays: a draw that would read the program's memory is refused. */
static void
test_client_arrays(
	struct gpu_share *share)
{
	struct page page;
	GLenum recorded;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	(void)program_tint(page.context);
	(void)triangle_make(page.context);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(drew_green(&page), "a draw from a buffer");

	/* Given straight to OpenGL ES, past the layer: an array of the program's memory. */
	glBindBuffer(GL_ARRAY_BUFFER, 0U);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, triangle);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	recorded = glGetError();
	check(recorded == GL_INVALID_OPERATION, "the context reads no client arrays");
	page_close(&page);
}

/*
 * A sampler array's units: all the values given must be units, those past the
 * array's end too, and only the array's are written.  A unit the table has no
 * place for is passed over by the check of a draw.
 */
static void
test_sampler_units(
	struct gpu_share *share)
{
	static const char *const names[] = { "position", NULL };
	struct webgl_uniform_location *location;
	struct webgl_object *program;
	struct webgl_link *link;
	struct page page;
	GLint units[3];
	GLint *kept;
	unsigned index;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	program = program_make(page.context, tint_vertex, sampler_fragment, names);
	(void)triangle_make(page.context);
	location = webgl_get_uniform_location(page.context, program, "maps[0]");
	link = webgl_program_current_link(page.context);
	kept = NULL;
	for (index = 0U; link != NULL && index < link->uniform_count; index++) {
		if (link->uniforms[index].units != NULL && link->uniforms[index].size == 2)
			kept = link->uniforms[index].units;
	}
	if (location == NULL || kept == NULL) {
		check(0, "an array of samplers");
		webgl_uniform_location_free(location);
		page_close(&page);
		return;
	}

	/* Three values into two places: the third is checked and not written. */
	units[0] = 1;
	units[1] = 2;
	units[2] = 3;
	webgl_uniform_integers(page.context, "uniform1iv", location, 1U, 0, units, 3U);
	check(webgl_get_error(page.context) == GL_NO_ERROR && kept[0] == 1 && kept[1] == 2, "the array's units are written");
	units[0] = 4;
	units[1] = 5;
	units[2] = page.context->limits.combined_units;
	webgl_uniform_integers(page.context, "uniform1iv", location, 1U, 0, units, 3U);
	check(webgl_get_error(page.context) == GL_INVALID_VALUE && kept[0] == 1 && kept[1] == 2,
	      "a value past the units among the extra ones writes nothing");
	webgl_uniform_location_free(location);

	/* A number in the table with no unit to it takes no part in the check of a draw. */
	kept[1] = 1 << 20;
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(ran(&page), "a unit past the table's end is passed over");
	page_close(&page);
}

/* A draw into a depth texture, then draws that sample it, and one that would read what it draws into. */
static void
test_depth_texture(
	struct gpu_share *share)
{
	static const char *const names[] = { "position", NULL };
	struct webgl_object *texture;
	struct webgl_object *framebuffer;
	struct webgl_object *depth_program;
	struct webgl_object *read_program;
	struct webgl_bytes none;
	struct page page;
	GLenum error_first;
	GLenum error_second;
	unsigned calls;
	int green;
	int error;

	error = page_open(share, 1U, 0, &page);
	if (error != 0)
		return;
	webgl_extension_enable(page.context, WEBGL_EXT_DEPTH_TEXTURE);
	read_program = program_make(page.context, tint_vertex, depth_fragment, names);
	depth_program = program_make(page.context, tint_vertex, silent_fragment, names);
	(void)triangle_make(page.context);

	/* A depth texture with the filters a new texture has, and a framebuffer of it alone. */
	memset(&none, 0, sizeof(none));
	texture = keep(webgl_create_texture(page.context));
	webgl_bind_texture(page.context, GL_TEXTURE_2D, texture);
	webgl_tex_image_2d(page.context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, SIDE, SIDE, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &none);
	framebuffer = keep(webgl_create_framebuffer(page.context));
	webgl_bind_framebuffer(page.context, GL_FRAMEBUFFER, framebuffer);
	webgl_framebuffer_texture_2d(page.context, GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, texture, 0);

	/* The triangle at the middle of the depth range, with the texture still bound but not sampled. */
	webgl_clear(page.context, GL_DEPTH_BUFFER_BIT);
	webgl_enable(page.context, GL_DEPTH_TEST);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(webgl_get_error(page.context) == GL_NO_ERROR, "a draw into a depth texture runs");

	/* The same texture read while it is drawn into is refused. */
	webgl_use_program(page.context, read_program);
	webgl_tex_parameter(page.context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	calls = gles_draws;
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	error_first = webgl_get_error(page.context);
	error_second = webgl_get_error(page.context);
	check(error_first == GL_INVALID_OPERATION && error_second == GL_NO_ERROR && gles_draws == calls,
	      "a depth texture drawn into is not sampled");

	/* Sampled from the canvas, linearly, it gives the depth the draw left: half of the range. */
	webgl_bind_framebuffer(page.context, GL_FRAMEBUFFER, NULL);
	webgl_disable(page.context, GL_DEPTH_TEST);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(ran(&page), "a draw that samples depth runs");
	green = pixel_is(0, 128, 0, 255);
	check(green, "the depth drawn is read");

	/* With the mipmap filter a new texture has, it reads black, having level 0 alone. */
	webgl_tex_parameter(page.context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
	begin(&page);
	webgl_draw_arrays(page.context, GL_TRIANGLES, 0, 3);
	check(ran(&page), "a draw of an incomplete depth texture runs");
	green = pixel_is(0, 0, 0, 255);
	check(green, "which reads black");
	check(depth_program != NULL, "the programs were made");
	page_close(&page);
}
