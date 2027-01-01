/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of reading back in WebGL's layer
 * (userland/desktop/libbrowser/webgl/): readPixels, copyTexImage2D,
 * copyTexSubImage2D, the whole drawing buffer for the browser, and the
 * checks of the textures a draw samples, with zedBSD's EGL and OpenGL ES
 * over the host's Vulkan (lavapipe).  What each byte and each answer should
 * be is worked out here from the rules of WebGL 1.  A Vulkan instance of its own stands for the page's renderer, to
 * make the maker of shared images.  Built and run by
 * webgl-read-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of a canvas, and of the textures copied into. */
#define SIDE			8
#define TEXELS			4

/* The side of the large faces of a cube map copied into. */
#define FACE_SIDE		64

/* The bytes kept before and after a view, and what fills them and the view. */
#define GUARD			16U
#define SENTINEL		0xa5U

/* One canvas under test. */
struct page {
	struct webgl_session *session;
	struct webgl_context *context;
};

/* One format of a copy: whether it needs alpha, and what a copy of the cleared source reads as with and without alpha. */
struct copied {
	const char *name;
	GLenum format;
	int alpha;
	unsigned with[4];
	unsigned without[4];
};

/* The five formats, copied from what was cleared to (64, 255, 191, 128). */
static const struct copied copies[] = {
	{ "ALPHA", GL_ALPHA, 1, { 0U, 0U, 0U, 128U }, { 0U, 0U, 0U, 0U } },
	{ "LUMINANCE", GL_LUMINANCE, 0, { 64U, 64U, 64U, 255U }, { 64U, 64U, 64U, 255U } },
	{ "LUMINANCE_ALPHA", GL_LUMINANCE_ALPHA, 1, { 64U, 64U, 64U, 128U }, { 0U, 0U, 0U, 0U } },
	{ "RGB", GL_RGB, 0, { 64U, 255U, 191U, 255U }, { 64U, 255U, 191U, 255U } },
	{ "RGBA", GL_RGBA, 1, { 64U, 255U, 191U, 128U }, { 0U, 0U, 0U, 0U } }
};

/* The checks that failed. */
static unsigned failures;

/* The WebGL version of the pages opened. */
static unsigned page_version = 1U;

/* The objects the case made, whose holds end with its page as a garbage-collected wrapper's would. */
static struct webgl_object *made[512];
static unsigned made_count;

/* A triangle over the whole canvas. */
static const float triangle[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

/* A texture drawn texel for texel over a square viewport. */
static const char *const sample_vertex =
	"attribute vec2 position;\n"
	"varying vec2 place;\n"
	"void main() { place = position * 0.5 + 0.5; gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const sample_fragment =
	"precision mediump float;\n"
	"uniform sampler2D picture;\n"
	"varying vec2 place;\n"
	"void main() { gl_FragColor = texture2D(picture, place); }\n";

/* A 2D texture and a cube map, two 2D textures of an array, and a cube map alone. */
static const char *const both_fragment =
	"precision mediump float;\n"
	"uniform sampler2D picture;\n"
	"uniform samplerCube box;\n"
	"varying vec2 place;\n"
	"void main() { gl_FragColor = texture2D(picture, place) + textureCube(box, vec3(1.0, 0.0, 0.0)); }\n";
static const char *const array_fragment =
	"precision mediump float;\n"
	"uniform sampler2D pictures[2];\n"
	"varying vec2 place;\n"
	"void main() { gl_FragColor = texture2D(pictures[0], place) + texture2D(pictures[1], place); }\n";
static const char *const cube_fragment =
	"precision mediump float;\n"
	"uniform samplerCube box;\n"
	"varying vec2 place;\n"
	"void main() { gl_FragColor = textureCube(box, vec3(1.0, place - 0.5)); }\n";

static void check(int passed, const char *name);
static struct webgl_object *keep(struct webgl_object *object);
static int page_open(struct gpu_share *share, struct page *page, int alpha, int antialias, int preserve);
static void page_close(struct page *page);
static void expect(struct webgl_context *context, GLenum wanted, const char *name);
static struct webgl_object *program_make(struct webgl_context *context, const char *vertex_source, const char *fragment_source);
static struct webgl_object *texture_make(struct webgl_context *context, GLsizei side, GLenum format, const void *data, size_t bytes);
static struct webgl_object *framebuffer_of(struct webgl_context *context, struct webgl_object *texture);
static void clear_to(struct webgl_context *context, double red, double green, double blue, double alpha);
static void grid_paint(struct webgl_context *context, int side, unsigned step_x, unsigned step_y, unsigned blue, unsigned alpha);
static int near_to(const unsigned char *got, const unsigned *wanted);
static void read_case(struct webgl_context *context, GLint x, GLint y, GLsizei width, GLsizei height, GLint alignment, int alpha, const char *name);
static void draw_read(struct webgl_context *context, struct webgl_object *target, unsigned char *texels);
static void sample_read(struct webgl_context *context, struct webgl_object *program, struct webgl_object *target, struct webgl_object *texture, unsigned char *texels);
static int all_are(const unsigned char *texels, unsigned red, unsigned green, unsigned blue, unsigned alpha);
static void bind_at(struct webgl_context *context, GLenum unit, GLenum target, struct webgl_object *texture);
static void set_units(struct webgl_context *context, struct webgl_object *program, const char *name, const GLint *units, size_t count);
static void draw_expect(struct webgl_context *context, GLenum wanted, const char *name);
static void test_feedback(struct gpu_share *share);
static void test_units(struct gpu_share *share);
static void test_power(struct gpu_share *share);
static void test_power_cube(struct gpu_share *share);
static void test_mipmaps(struct gpu_share *share);
static void test_read_places(struct gpu_share *share);
static void test_read_checks(struct gpu_share *share);
static void test_read_framebuffers(struct gpu_share *share);
static void test_copy_formats(struct gpu_share *share);
static void test_copy_places(struct gpu_share *share);
static void test_copy_sub(struct gpu_share *share);
static void test_copy_faces(struct gpu_share *share);
static void test_picture(struct gpu_share *share);
static void test_float_reads(struct gpu_share *share);
static int floats_are(const float *got, float red, float green, float blue, float alpha);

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

	/* The page's instance. */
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

	/* The maker of shared images on its first device. */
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
	test_read_places(share);
	test_read_checks(share);
	test_read_framebuffers(share);
	test_copy_formats(share);
	test_copy_places(share);
	test_copy_sub(share);
	test_copy_faces(share);
	test_picture(share);
	test_float_reads(share);
	test_feedback(share);
	test_units(share);
	test_power(share);
	test_power_cube(share);
	test_mipmaps(share);
	page_version = 2U;
	test_mipmaps(share);
	page_version = 1U;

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

/* A session and a context of page_version of SIDE by SIDE, begun.  0 or an errno value. */
static int
page_open(
	struct gpu_share *share,
	struct page *page,
	int alpha,
	int antialias,
	int preserve)
{
	struct webgl_attributes wanted;
	int error;

	/* What is asked of the context. */
	memset(page, 0, sizeof(*page));
	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = alpha;
	wanted.antialias = antialias;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = preserve;

	/* The session and the context in it. */
	error = webgl_session_open(share, share, "https://a.example", &page->session);
	if (error != 0) {
		check(0, "a session");
		return error;
	}
	error = webgl_context_create(page->session, page_version, &wanted, SIDE, SIDE, &page->context);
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

/* Checks that the context has the one error wanted (or none) and no more. */
static void
expect(
	struct webgl_context *context,
	GLenum wanted,
	const char *name)
{
	GLenum first;
	GLenum second;

	/* The first error and what comes after it. */
	first = webgl_get_error(context);
	second = webgl_get_error(context);
	if (first != wanted || second != GL_NO_ERROR)
		printf("errors 0x%x 0x%x\n", first, second);
	check(first == wanted && second == GL_NO_ERROR, name);
}

/* A linked program with position at attribute 0, in use with its triangle. */
static struct webgl_object *
program_make(
	struct webgl_context *context,
	const char *vertex_source,
	const char *fragment_source)
{
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *buffer;
	struct webgl_value value;

	/* The shaders and the program. */
	vertex = keep(webgl_create_shader(context, GL_VERTEX_SHADER));
	webgl_shader_source(context, vertex, vertex_source, strlen(vertex_source));
	webgl_compile_shader(context, vertex);
	fragment = keep(webgl_create_shader(context, GL_FRAGMENT_SHADER));
	webgl_shader_source(context, fragment, fragment_source, strlen(fragment_source));
	webgl_compile_shader(context, fragment);
	program = keep(webgl_create_program(context));
	webgl_attach_shader(context, program, vertex);
	webgl_attach_shader(context, program, fragment);
	webgl_bind_attrib_location(context, program, 0U, "position");
	webgl_link_program(context, program);
	webgl_get_program_parameter(context, program, GL_LINK_STATUS, &value);
	check(value.as.integers[0] == 1, "a program of the test links");
	webgl_use_program(context, program);

	/* The triangle. */
	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, triangle, sizeof(triangle), GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(context, 0U);

	/* Succeeded: the program. */
	return program;
}

/* A square texture bound to TEXTURE_2D, sampled texel for texel, with a level 0 of the bytes given (none for zeros). */
static struct webgl_object *
texture_make(
	struct webgl_context *context,
	GLsizei side,
	GLenum format,
	const void *data,
	size_t bytes)
{
	struct webgl_object *texture;
	struct webgl_bytes given;

	texture = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	memset(&given, 0, sizeof(given));
	given.data = data;
	given.count = bytes;
	given.element = GL_UNSIGNED_BYTE;
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, (GLint)format, side, side, 0, format, GL_UNSIGNED_BYTE, &given);

	/* Succeeded: the texture. */
	return texture;
}

/* A framebuffer with a texture's level 0 as its colour, bound. */
static struct webgl_object *
framebuffer_of(
	struct webgl_context *context,
	struct webgl_object *texture)
{
	struct webgl_object *framebuffer;

	framebuffer = keep(webgl_create_framebuffer(context));
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);

	/* Succeeded: the framebuffer. */
	return framebuffer;
}

/* Clears what is drawn to with a colour. */
static void
clear_to(
	struct webgl_context *context,
	double red,
	double green,
	double blue,
	double alpha)
{
	webgl_clear_color(context, (GLfloat)red, (GLfloat)green, (GLfloat)blue, (GLfloat)alpha);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
}

/* Clears each pixel of a square of what is drawn to with its own colour: (x * step_x, y * step_y, blue, alpha). */
static void
grid_paint(
	struct webgl_context *context,
	int side,
	unsigned step_x,
	unsigned step_y,
	unsigned blue,
	unsigned alpha)
{
	int x;
	int y;

	webgl_enable(context, GL_SCISSOR_TEST);
	for (y = 0; y < side; y++) {
		for (x = 0; x < side; x++) {
			webgl_scissor(context, x, y, 1, 1);
			clear_to(context, (double)((unsigned)x * step_x) / 255.0, (double)((unsigned)y * step_y) / 255.0,
			    (double)blue / 255.0, (double)alpha / 255.0);
		}
	}
	webgl_disable(context, GL_SCISSOR_TEST);
}

/* Whether four bytes are a colour, within a step. */
static int
near_to(
	const unsigned char *got,
	const unsigned *wanted)
{
	unsigned channel;
	int apart;

	for (channel = 0U; channel < 4U; channel++) {
		apart = (int)got[channel] - (int)wanted[channel];
		if (apart < -1 || apart > 1)
			return 0;
	}

	/* Succeeded: near. */
	return 1;
}

/*
 * Reads a rectangle of the drawing buffer painted by grid_paint(SIDE, 32, 32,
 * 64, 128) into a view of exactly the bytes it needs, with guards around it,
 * and checks every byte: the pixels inside, and the sentinel everywhere else.
 */
static void
read_case(
	struct webgl_context *context,
	GLint x,
	GLint y,
	GLsizei width,
	GLsizei height,
	GLint alignment,
	int alpha,
	const char *name)
{
	unsigned char bytes[1024];
	unsigned char wanted_byte[4];
	unsigned wanted[4];
	size_t row;
	size_t stride;
	size_t required;
	size_t index;
	size_t offset;
	int64_t px;
	int64_t py;
	GLsizei column;
	GLsizei line;
	int right;
	unsigned channel;

	/* The bytes the rectangle needs: every row but the last aligned. */
	row = (size_t)width * 4U;
	stride = (row + (size_t)alignment - 1U) / (size_t)alignment * (size_t)alignment;
	required = 0U;
	if (width > 0 && height > 0)
		required = stride * (size_t)(height - 1) + row;
	webgl_pixel_storei(context, GL_PACK_ALIGNMENT, alignment);
	memset(bytes, (int)SENTINEL, sizeof(bytes));
	webgl_read_pixels(context, x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, bytes + GUARD, required, GL_UNSIGNED_BYTE);
	expect(context, GL_NO_ERROR, name);

	/* Every byte: the pixels of the canvas in their places, the sentinel elsewhere. */
	right = 1;
	for (index = 0U; index < sizeof(bytes); index++) {
		offset = index - GUARD;
		if (index < GUARD || offset >= required || offset % stride >= row) {
			if (bytes[index] != SENTINEL)
				right = 0;
			continue;
		}
		line = (GLsizei)(offset / stride);
		column = (GLsizei)(offset % stride / 4U);
		px = (int64_t)x + column;
		py = (int64_t)y + line;
		channel = (unsigned)(offset % stride % 4U);
		if (px < 0 || px >= SIDE || py < 0 || py >= SIDE) {
			if (bytes[index] != SENTINEL)
				right = 0;
			continue;
		}
		if (channel != 0U)
			continue;
		wanted[0] = (unsigned)px * 32U;
		wanted[1] = (unsigned)py * 32U;
		wanted[2] = 64U;
		wanted[3] = 128U;
		if (!alpha)
			wanted[3] = 255U;
		memcpy(wanted_byte, bytes + index, sizeof(wanted_byte));
		if (!near_to(wanted_byte, wanted)) {
			printf("pixel %d,%d is %u %u %u %u\n", (int)px, (int)py, wanted_byte[0], wanted_byte[1], wanted_byte[2], wanted_byte[3]);
			right = 0;
		}
	}
	check(right, name);
	webgl_pixel_storei(context, GL_PACK_ALIGNMENT, 4);
}

/* Draws over a target of TEXELS by TEXELS with what is in use and bound, and reads the target's texels. */
static void
draw_read(
	struct webgl_context *context,
	struct webgl_object *target,
	unsigned char *texels)
{
	struct webgl_value value;

	/* The framebuffer in use is put back after. */
	webgl_get_parameter(context, GL_FRAMEBUFFER_BINDING, &value);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, target);
	webgl_viewport(context, 0, 0, TEXELS, TEXELS);
	webgl_draw_arrays(context, GL_TRIANGLES, 0, 3);
	memset(texels, 0, TEXELS * TEXELS * 4);
	glReadPixels(0, 0, TEXELS, TEXELS, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, value.as.object);
	webgl_viewport(context, 0, 0, SIDE, SIDE);
}

/* Draws a texture over a target of TEXELS by TEXELS with the sampling program, and reads the target's texels. */
static void
sample_read(
	struct webgl_context *context,
	struct webgl_object *program,
	struct webgl_object *target,
	struct webgl_object *texture,
	unsigned char *texels)
{
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_use_program(context, program);
	draw_read(context, target, texels);
}

/* Whether every texel read is a colour, within a step. */
static int
all_are(
	const unsigned char *texels,
	unsigned red,
	unsigned green,
	unsigned blue,
	unsigned alpha)
{
	unsigned wanted[4];
	unsigned index;
	int near;

	wanted[0] = red;
	wanted[1] = green;
	wanted[2] = blue;
	wanted[3] = alpha;
	for (index = 0U; index < TEXELS * TEXELS; index++) {
		near = near_to(texels + index * 4U, wanted);
		if (!near) {
			printf("texel %u is %u %u %u %u\n", index, texels[index * 4U], texels[index * 4U + 1U], texels[index * 4U + 2U], texels[index * 4U + 3U]);
			return 0;
		}
	}

	/* Succeeded: all near. */
	return 1;
}

/* Binds a texture at a unit, the first unit active again after. */
static void
bind_at(
	struct webgl_context *context,
	GLenum unit,
	GLenum target,
	struct webgl_object *texture)
{
	webgl_active_texture(context, unit);
	webgl_bind_texture(context, target, texture);
	webgl_active_texture(context, GL_TEXTURE0);
}

/* Sets the units of a sampler of the program in use. */
static void
set_units(
	struct webgl_context *context,
	struct webgl_object *program,
	const char *name,
	const GLint *units,
	size_t count)
{
	struct webgl_uniform_location *location;

	location = webgl_get_uniform_location(context, program, name);
	check(location != NULL, "a sampler has a place");
	webgl_uniform_integers(context, "uniform1iv", location, 1U, 0, units, count);
	if (location != NULL)
		webgl_uniform_location_free(location);
}

/* Draws with what is in use and bound, and checks the error. */
static void
draw_expect(
	struct webgl_context *context,
	GLenum wanted,
	const char *name)
{
	webgl_draw_arrays(context, GL_TRIANGLES, 0, 3);
	expect(context, wanted, name);
}

/* readPixels of rectangles inside, partly outside and fully outside, at each alignment, with and without alpha and antialiasing. */
static void
test_read_places(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	char name[160];
	unsigned variant;
	int alpha;
	int antialias;
	GLint alignment;
	int error;

	for (variant = 0U; variant < 4U; variant++) {
		alpha = (int)(variant & 1U);
		antialias = (int)(variant >> 1);
		error = page_open(share, &page, alpha, antialias, 1);
		if (error != 0)
			return;
		context = page.context;
		grid_paint(context, SIDE, 32U, 32U, 64U, 128U);
		snprintf(name, sizeof(name), "alpha %d antialias %d: the whole canvas", alpha, antialias);
		read_case(context, 0, 0, SIDE, SIDE, 4, alpha, name);
		snprintf(name, sizeof(name), "alpha %d antialias %d: the bottom left corner", alpha, antialias);
		read_case(context, -2, -2, 4, 4, 4, alpha, name);
		snprintf(name, sizeof(name), "alpha %d antialias %d: the bottom right corner", alpha, antialias);
		read_case(context, 6, -2, 4, 4, 4, alpha, name);
		snprintf(name, sizeof(name), "alpha %d antialias %d: the top left corner", alpha, antialias);
		read_case(context, -2, 6, 4, 4, 4, alpha, name);
		snprintf(name, sizeof(name), "alpha %d antialias %d: the top right corner", alpha, antialias);
		read_case(context, 6, 6, 4, 4, 4, alpha, name);

		/* Rectangles wholly outside, up to the ends of int. */
		read_case(context, 8, 0, 2, 2, 4, alpha, "right of the canvas");
		read_case(context, 0, -5, 3, 3, 4, alpha, "below the canvas");
		read_case(context, -10, -10, 4, 4, 4, alpha, "below and left of the canvas");
		read_case(context, INT_MIN, INT_MIN, 3, 3, 4, alpha, "at INT_MIN");
		read_case(context, INT_MAX, INT_MAX, 3, 3, 4, alpha, "at INT_MAX");
		read_case(context, INT_MAX - 1, 0, 3, 1, 4, alpha, "just before INT_MAX");
		read_case(context, 0, INT_MIN, 3, 2, 4, alpha, "y at INT_MIN");

		/* Each alignment, with rows of 12 bytes. */
		for (alignment = 1; alignment <= 8; alignment *= 2) {
			snprintf(name, sizeof(name), "alpha %d antialias %d: rows aligned to %d", alpha, antialias, alignment);
			read_case(context, 1, 1, 3, 3, alignment, alpha, name);
			read_case(context, -1, 5, 3, 4, alignment, alpha, name);
		}
		page_close(&page);
	}
}

/* The calls readPixels refuses, and a view a byte short. */
static void
test_read_checks(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	unsigned char bytes[64];
	float numbers[16];
	unsigned index;
	int untouched;
	int error;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	clear_to(context, 1.0, 1.0, 1.0, 1.0);
	memset(bytes, (int)SENTINEL, sizeof(bytes));

	/* Formats and types. */
	webgl_read_pixels(context, 0, 0, 1, 1, GL_LUMINANCE, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_ENUM, "LUMINANCE is no format of readPixels");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_ENUM, "nor LUMINANCE_ALPHA");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_ENUM, "nor DEPTH_COMPONENT");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "RGB bytes are not read");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_ALPHA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "nor ALPHA bytes");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, numbers, sizeof(numbers), GL_FLOAT);
	expect(context, GL_INVALID_OPERATION, "nor RGBA floats");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, bytes, 4U, GL_UNSIGNED_SHORT);
	expect(context, GL_INVALID_OPERATION, "nor RGBA of 4444");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_SHORT, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_ENUM, "SHORT is no type of readPixels");

	/* The view and the size. */
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, NULL, 0U, 0U);
	expect(context, GL_INVALID_VALUE, "null pixels");
	webgl_read_pixels(context, 0, 0, -1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, sizeof(bytes), GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_VALUE, "a negative width");
	webgl_read_pixels(context, 0, 0, 1, -1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, sizeof(bytes), GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_VALUE, "a negative height");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, numbers, sizeof(numbers), GL_FLOAT);
	expect(context, GL_INVALID_OPERATION, "a view of floats");
	webgl_read_pixels(context, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 15U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "a view a byte short");
	webgl_read_pixels(context, 20, 20, 3, 2, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 23U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "a view a byte short outside the canvas");
	webgl_read_pixels(context, 0, 0, INT_MAX, INT_MAX, GL_RGBA, GL_UNSIGNED_BYTE, bytes, sizeof(bytes), GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "a rectangle of the largest size");

	/* Nothing to read is no error, even into an empty view. */
	webgl_read_pixels(context, 0, 0, 0, 5, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 0U, GL_UNSIGNED_BYTE);
	webgl_read_pixels(context, 0, 0, 5, 0, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 0U, GL_UNSIGNED_BYTE);
	expect(context, GL_NO_ERROR, "a size of 0 reads nothing");

	/* None of them wrote. */
	untouched = 1;
	for (index = 0U; index < sizeof(bytes); index++) {
		if (bytes[index] != SENTINEL)
			untouched = 0;
	}
	check(untouched, "the refused calls wrote nothing");
	page_close(&page);
}

/* readPixels of framebuffers of the page's: without alpha, without colour, incomplete. */
static void
test_read_framebuffers(
	struct gpu_share *share)
{
	static const unsigned opaque[4] = { 64U, 128U, 191U, 255U };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_object *renderbuffer;
	unsigned char bytes[64];
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;

	/* An RGB texture reads alpha 1, whatever was cleared. */
	texture = texture_make(context, TEXELS, GL_RGB, NULL, 0U);
	(void)framebuffer_of(context, texture);
	clear_to(context, 0.25, 0.5, 0.75, 0.0);
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	right = near_to(bytes, opaque);
	expect(context, GL_NO_ERROR, "an RGB framebuffer is read");
	check(right, "with alpha 1");

	/* RGB565 renderbuffers too. */
	renderbuffer = keep(webgl_create_renderbuffer(context));
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGB565, TEXELS, TEXELS);
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	clear_to(context, 1.0, 1.0, 1.0, 0.0);
	webgl_read_pixels(context, 3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_NO_ERROR, "an RGB565 framebuffer is read");
	check(bytes[0] == 255U && bytes[3] == 255U, "with alpha 1 too");

	/* Depth alone has no colour to read; nothing at all is incomplete. */
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, NULL);
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, TEXELS, TEXELS);
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, renderbuffer);
	expect(context, GL_NO_ERROR, "a framebuffer of depth alone");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "has no colour to read");
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, NULL);
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_FRAMEBUFFER_OPERATION, "an incomplete framebuffer is not read");
	page_close(&page);
}

/* Each source with each format: allowed ones read as the source, the others are refused and make no level. */
static void
test_copy_formats(
	struct gpu_share *share)
{
	static const char *const sources[3] = { "an RGBA framebuffer", "an RGB framebuffer", "the drawing buffer" };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *program;
	struct webgl_object *source;
	struct webgl_object *source_texture;
	struct webgl_object *target;
	struct webgl_object *texture;
	const struct webgl_texture_level *level;
	const struct copied *copy;
	const unsigned *wanted;
	unsigned char texels[TEXELS * TEXELS * 4];
	char name[160];
	unsigned variant;
	unsigned kind;
	unsigned index;
	unsigned texel;
	int alpha;
	int antialias;
	int has_alpha;
	int error;
	int right;

	for (variant = 0U; variant < 3U; variant++) {
		alpha = variant != 1U;
		antialias = variant == 2U;
		error = page_open(share, &page, alpha, antialias, 1);
		if (error != 0)
			return;
		context = page.context;
		program = program_make(context, sample_vertex, sample_fragment);
		target = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
		for (kind = 0U; kind < 3U; kind++) {
			source = NULL;
			has_alpha = alpha;
			if (kind < 2U) {
				source_texture = texture_make(context, TEXELS, kind == 0U ? GL_RGBA : GL_RGB, NULL, 0U);
				source = framebuffer_of(context, source_texture);
				has_alpha = kind == 0U;
			}
			webgl_bind_framebuffer(context, GL_FRAMEBUFFER, source);
			clear_to(context, 0.25, 1.0, 0.75, 0.5);
			for (index = 0U; index < sizeof(copies) / sizeof(copies[0]); index++) {
				copy = &copies[index];
				texture = keep(webgl_create_texture(context));
				webgl_bind_texture(context, GL_TEXTURE_2D, texture);
				webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
				webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
				webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, copy->format, 0, 0, TEXELS, TEXELS, 0);
				level = webgl_texture_level_find((const struct webgl_texture *)texture, GL_TEXTURE_2D, 0);
				if (copy->alpha && !has_alpha) {
					snprintf(name, sizeof(name), "%s from %s (alpha %d) is refused", copy->name, sources[kind], alpha);
					expect(context, GL_INVALID_OPERATION, name);
					check(level == NULL, "and makes no level");
					continue;
				}
				snprintf(name, sizeof(name), "%s from %s (alpha %d)", copy->name, sources[kind], alpha);
				expect(context, GL_NO_ERROR, name);
				check(level != NULL && level->width == TEXELS && level->format == copy->format && level->type == GL_UNSIGNED_BYTE, "makes its level");
				wanted = has_alpha ? copy->with : copy->without;
				sample_read(context, program, target, texture, texels);
				right = 1;
				for (texel = 0U; texel < TEXELS * TEXELS; texel++) {
					if (!near_to(texels + texel * 4U, wanted)) {
						printf("texel %u is %u %u %u %u\n", texel, texels[texel * 4U], texels[texel * 4U + 1U], texels[texel * 4U + 2U], texels[texel * 4U + 3U]);
						right = 0;
						break;
					}
				}
				check(right, "and its picture");
				webgl_bind_framebuffer(context, GL_FRAMEBUFFER, source);
			}
		}
		expect(context, GL_NO_ERROR, "no error after the formats");
		page_close(&page);
	}
}

/* The formats and targets copyTexImage2D refuses, outside pixels, size 0, the level read and the other ones, and flip. */
static void
test_copy_places(
	struct gpu_share *share)
{
	static const unsigned zero[4] = { 0U, 0U, 0U, 0U };
	static const unsigned black[4] = { 0U, 0U, 0U, 255U };
	static const unsigned cleared[4] = { 64U, 255U, 191U, 128U };
	static const unsigned luminance[4] = { 64U, 64U, 64U, 255U };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *program;
	struct webgl_object *source;
	struct webgl_object *source_texture;
	struct webgl_object *target;
	struct webgl_object *texture;
	struct webgl_object *cube;
	const struct webgl_texture_level *level;
	const unsigned *wanted;
	struct webgl_bytes none;
	unsigned char texels[TEXELS * TEXELS * 4];
	unsigned grid[4];
	unsigned face;
	int column;
	int row;
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	program = program_make(context, sample_vertex, sample_fragment);
	target = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	source_texture = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	source = framebuffer_of(context, source_texture);
	clear_to(context, 0.25, 1.0, 0.75, 0.5);

	/* What is refused. */
	texture = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 0, 0, 4, 4, 0);
	expect(context, GL_INVALID_ENUM, "a depth internal format");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA4, 0, 0, 4, 4, 0);
	expect(context, GL_INVALID_ENUM, "a sized internal format");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_CUBE_MAP, 0, GL_RGBA, 0, 0, 4, 4, 0);
	expect(context, GL_INVALID_ENUM, "the cube map is no image target");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, -1, GL_RGBA, 0, 0, 4, 4, 0);
	expect(context, GL_INVALID_VALUE, "a negative level");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, -1, 4, 0);
	expect(context, GL_INVALID_VALUE, "a negative size");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 4, 4, 1);
	expect(context, GL_INVALID_VALUE, "a border");

	/* Outside what is read is 0, without alpha 1. */
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, -2, -2, 4, 4, 0);
	expect(context, GL_NO_ERROR, "a copy partly outside");
	sample_read(context, program, target, texture, texels);
	right = 1;
	for (row = 0; row < TEXELS; row++) {
		for (column = 0; column < TEXELS; column++) {
			wanted = column < 2 || row < 2 ? zero : cleared;
			if (!near_to(texels + (row * TEXELS + column) * 4, wanted))
				right = 0;
		}
	}
	check(right, "its outside texels are 0");
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, -2, 4, 4, 0);
	sample_read(context, program, target, texture, texels);
	right = 1;
	for (row = 0; row < TEXELS; row++) {
		for (column = 0; column < TEXELS; column++) {
			wanted = column >= 2 || row < 2 ? black : luminance;
			if (!near_to(texels + (row * TEXELS + column) * 4, wanted))
				right = 0;
		}
	}
	check(right, "and a luminance level's are black");

	/* Size 0 makes an empty level. */
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 0, 0, 0);
	expect(context, GL_NO_ERROR, "a copy of size 0");
	level = webgl_texture_level_find((const struct webgl_texture *)texture, GL_TEXTURE_2D, 0);
	check(level != NULL && level->width == 0 && level->height == 0, "makes an empty level");

	/* The level read cannot be written; another level of the same texture can. */
	webgl_bind_texture(context, GL_TEXTURE_2D, source_texture);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, TEXELS, TEXELS, 0);
	expect(context, GL_INVALID_OPERATION, "copyTexImage2D into the level read");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	expect(context, GL_INVALID_OPERATION, "copyTexSubImage2D into the level read");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 1, GL_RGBA, 0, 0, 2, 2, 0);
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 1, 0, 0, 0, 0, 2, 2);
	expect(context, GL_NO_ERROR, "another level of the texture read is written");

	/* And another face of a cube map read from one. */
	cube = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	memset(&none, 0, sizeof(none));
	for (face = 0U; face < 6U; face++)
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, TEXELS, TEXELS, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X, cube, 0);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_RGBA, 0, 0, TEXELS, TEXELS, 0);
	expect(context, GL_INVALID_OPERATION, "a copy into the face read");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_X, 0, GL_RGBA, 0, 0, TEXELS, TEXELS, 0);
	expect(context, GL_NO_ERROR, "a copy into another face of it");
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source_texture, 0);

	/* Flip and premultiply do not change what is copied. */
	grid_paint(context, TEXELS, 64U, 64U, 128U, 128U);
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 1);
	webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 1);
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, TEXELS, TEXELS, 0);
	expect(context, GL_NO_ERROR, "a copy with flip and premultiply set");
	sample_read(context, program, target, texture, texels);
	right = 1;
	for (row = 0; row < TEXELS; row++) {
		for (column = 0; column < TEXELS; column++) {
			grid[0] = (unsigned)column * 64U;
			grid[1] = (unsigned)row * 64U;
			grid[2] = 128U;
			grid[3] = 128U;
			if (!near_to(texels + (row * TEXELS + column) * 4, grid))
				right = 0;
		}
	}
	check(right, "is the picture as it is");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, source);
	expect(context, GL_NO_ERROR, "no error after the places");
	page_close(&page);
}

/* copyTexSubImage2D: its refusals, its component rule, and texels outside what is read left as they were. */
static void
test_copy_sub(
	struct gpu_share *share)
{
	static const unsigned kept[4] = { 10U, 20U, 30U, 40U };
	static const unsigned cleared[4] = { 64U, 255U, 191U, 128U };
	static const unsigned alone[4] = { 0U, 0U, 0U, 128U };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *program;
	struct webgl_object *source;
	struct webgl_object *plain;
	struct webgl_object *target;
	struct webgl_object *texture;
	struct webgl_object *alphas;
	const unsigned *wanted;
	unsigned char filled[TEXELS * TEXELS * 4];
	unsigned char texels[TEXELS * TEXELS * 4];
	unsigned index;
	int column;
	int row;
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	program = program_make(context, sample_vertex, sample_fragment);
	target = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	plain = framebuffer_of(context, texture_make(context, TEXELS, GL_RGB, NULL, 0U));
	clear_to(context, 0.25, 1.0, 0.75, 0.5);
	source = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	clear_to(context, 0.25, 1.0, 0.75, 0.5);
	for (index = 0U; index < TEXELS * TEXELS; index++) {
		filled[index * 4U] = 10U;
		filled[index * 4U + 1U] = 20U;
		filled[index * 4U + 2U] = 30U;
		filled[index * 4U + 3U] = 40U;
	}

	/* A copy partly outside what is read, into the lower left of the level. */
	texture = texture_make(context, TEXELS, GL_RGBA, filled, sizeof(filled));
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, -1, -1, 3, 3);
	expect(context, GL_NO_ERROR, "a copy of a part partly outside");
	sample_read(context, program, target, texture, texels);
	right = 1;
	for (row = 0; row < TEXELS; row++) {
		for (column = 0; column < TEXELS; column++) {
			wanted = column >= 1 && column < 3 && row >= 1 && row < 3 ? cleared : kept;
			if (!near_to(texels + (row * TEXELS + column) * 4, wanted))
				right = 0;
		}
	}
	check(right, "writes only what lies inside what is read");

	/* Its refusals. */
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 2, 2, 0, 0, 3, 3);
	expect(context, GL_INVALID_VALUE, "past the end of the level");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 1, 1, 0, 0, INT_MAX, 1);
	expect(context, GL_INVALID_VALUE, "far past the end of the level");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, -1, 0, 0, 0, 1, 1);
	expect(context, GL_INVALID_VALUE, "a negative offset");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, -1, 1);
	expect(context, GL_INVALID_VALUE, "a negative size of a part");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 1, 0, 0, 0, 0, 1, 1);
	expect(context, GL_INVALID_OPERATION, "a level with no image");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 0, 0);
	expect(context, GL_NO_ERROR, "a part of size 0");

	/* The level's format takes only what is read. */
	alphas = texture_make(context, TEXELS, GL_ALPHA, NULL, 0U);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, plain);
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	expect(context, GL_INVALID_OPERATION, "alpha from what has none");
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	expect(context, GL_INVALID_OPERATION, "RGBA from what has no alpha");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, source);
	webgl_bind_texture(context, GL_TEXTURE_2D, alphas);
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, TEXELS, TEXELS);
	expect(context, GL_NO_ERROR, "alpha from what has alpha");
	sample_read(context, program, target, alphas, texels);
	right = near_to(texels, alone) && near_to(texels + (TEXELS * TEXELS - 1) * 4, alone);
	check(right, "is the alpha alone");
	page_close(&page);
}

/*
 * Copies into a face of a cube map whose faces have other sizes or types:
 * the face takes the copy, and once the others are like it, it reads as it
 * was left.
 */
static void
test_copy_faces(
	struct gpu_share *share)
{
	static const unsigned kept[4] = { 10U, 20U, 30U, 40U };
	static const unsigned cleared[4] = { 64U, 255U, 191U, 128U };
	static const GLsizei first_sides[3] = { 1, FACE_SIDE, FACE_SIDE * 2 };
	static const GLenum first_types[3] = { GL_UNSIGNED_BYTE, GL_FLOAT, GL_UNSIGNED_BYTE };
	static unsigned char filled[FACE_SIDE * FACE_SIDE * 4];
	static unsigned char texels[FACE_SIDE * FACE_SIDE * 4];
	struct page page;
	struct webgl_context *context;
	struct webgl_object *source;
	struct webgl_object *cube;
	struct webgl_object *target;
	struct webgl_bytes bytes;
	struct webgl_bytes none;
	const unsigned *wanted;
	GLenum status;
	GLenum face;
	unsigned index;
	unsigned kind;
	int whole;
	int column;
	int row;
	int same;
	int right;
	int error;

	/* A source of one colour to copy from, and the texels of the large faces. */
	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	source = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	clear_to(context, 0.25, 1.0, 0.75, 0.5);
	target = keep(webgl_create_framebuffer(context));
	for (index = 0U; index < sizeof(filled); index++)
		filled[index] = (unsigned char)kept[index % 4U];
	memset(&none, 0, sizeof(none));
	bytes.data = filled;
	bytes.count = sizeof(filled);
	bytes.element = GL_UNSIGNED_BYTE;

	/* Each first face, with a part of a later face replaced (whole 0) or the later face made by the copy (whole 1). */
	for (index = 0U; index < 6U; index++) {
		kind = index / 2U;
		whole = (int)(index % 2U);
		cube = keep(webgl_create_texture(context));
		webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_RGBA, first_sides[kind], first_sides[kind], 0, GL_RGBA, first_types[kind], &none);
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_X, 0, GL_RGBA, FACE_SIDE, FACE_SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
		webgl_bind_framebuffer(context, GL_FRAMEBUFFER, source);
		if (whole) {
			webgl_copy_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_X, 0, GL_RGBA, 0, 0, TEXELS, TEXELS, 0);
		} else {
			webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_X, 0, 1, 2, 0, 0, TEXELS, TEXELS);
		}
		expect(context, GL_NO_ERROR, "a copy into a face unlike the first");

		/* The other faces like it, with which the cube map is whole. */
		for (face = GL_TEXTURE_CUBE_MAP_POSITIVE_X; face <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z; face++) {
			if (face == GL_TEXTURE_CUBE_MAP_NEGATIVE_X)
				continue;
			if (whole) {
				webgl_tex_image_2d(context, face, 0, GL_RGBA, TEXELS, TEXELS, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
			} else {
				webgl_tex_image_2d(context, face, 0, GL_RGBA, FACE_SIDE, FACE_SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
			}
		}

		/* The face copied into, read back. */
		webgl_bind_framebuffer(context, GL_FRAMEBUFFER, target);
		webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_NEGATIVE_X, cube, 0);
		status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
		check(status == GL_FRAMEBUFFER_COMPLETE, "the faces made alike are whole");
		memset(texels, 0, sizeof(texels));
		right = 1;
		if (whole) {
			webgl_read_pixels(context, 0, 0, TEXELS, TEXELS, GL_RGBA, GL_UNSIGNED_BYTE, texels, sizeof(texels), GL_UNSIGNED_BYTE);
			right = all_are(texels, cleared[0], cleared[1], cleared[2], cleared[3]);
		} else {
			webgl_read_pixels(context, 0, 0, FACE_SIDE, FACE_SIDE, GL_RGBA, GL_UNSIGNED_BYTE, texels, sizeof(texels), GL_UNSIGNED_BYTE);
			for (row = 0; row < FACE_SIDE; row++) {
				for (column = 0; column < FACE_SIDE; column++) {
					wanted = kept;
					if (column >= 1 && column < 1 + TEXELS && row >= 2 && row < 2 + TEXELS)
						wanted = cleared;
					same = near_to(texels + (row * FACE_SIDE + column) * 4, wanted);
					if (!same)
						right = 0;
				}
			}
		}
		expect(context, GL_NO_ERROR, "the face is read");
		check(right, "and holds its texels and the copy");
	}

	page_close(&page);
}

/* webgl_read_picture: the drawing buffer whatever is bound, the page's state and errors kept, after a present and a short buffer. */
static void
test_picture(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_value value;
	struct paint_shared_image *image;
	unsigned char picture[SIDE * SIDE * 4];
	unsigned wanted[4];
	unsigned variant;
	int alpha;
	int antialias;
	int preserve;
	int column;
	int row;
	int error;
	int right;
	unsigned index;

	for (variant = 0U; variant < 4U; variant++) {
		/* Both values of alpha and of preserve, antialiased where they agree or differ. */
		alpha = (int)(variant & 1U);
		preserve = (int)(variant >> 1);
		antialias = alpha == preserve;
		error = page_open(share, &page, alpha, antialias, preserve);
		if (error != 0)
			return;
		context = page.context;
		grid_paint(context, SIDE, 32U, 32U, 64U, 128U);
		framebuffer = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
		clear_to(context, 1.0, 0.0, 0.0, 1.0);
		webgl_enable(context, 0xdeadU);

		/* The drawing buffer is read, the framebuffer and the error stay. */
		error = webgl_read_picture(context, picture, sizeof(picture));
		check(error == 0, "the picture is read");
		right = 1;
		for (row = 0; row < SIDE; row++) {
			for (column = 0; column < SIDE; column++) {
				wanted[0] = (unsigned)column * 32U;
				wanted[1] = (unsigned)row * 32U;
				wanted[2] = 64U;
				wanted[3] = alpha ? 128U : 255U;
				if (!near_to(picture + (row * SIDE + column) * 4, wanted))
					right = 0;
			}
		}
		check(right, "it is the drawing buffer, lowest row first");
		webgl_get_parameter(context, GL_FRAMEBUFFER_BINDING, &value);
		check(value.as.object == framebuffer, "the framebuffer stays bound");
		expect(context, GL_INVALID_ENUM, "and the page's error stays");
		webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, picture, 4U, GL_UNSIGNED_BYTE);
		check(picture[0] == 255U && picture[1] == 0U, "and reads go on from it");
		error = webgl_read_picture(context, picture, sizeof(picture) - 1U);
		check(error == EINVAL, "a buffer a byte short");

		/* Reading marks nothing drawn: after a present there is nothing more to present. */
		image = NULL;
		error = webgl_context_present(context, &image);
		check(error == 0, "a present");
		if (error == 0)
			paint_shared_image_drop(image);
		error = webgl_read_picture(context, picture, sizeof(picture));
		check(error == 0, "the picture is read after a present");
		image = NULL;
		error = webgl_context_present(context, &image);
		check(error == EALREADY, "reading it drew nothing");

		/* Without preserve the buffer a present left is clear. */
		if (!preserve) {
			right = 1;
			for (index = 0U; index < sizeof(picture); index++) {
				if (picture[index] != (index % 4U == 3U && !alpha ? 255U : 0U))
					right = 0;
			}
			check(right, "after a present without preserve it is clear");
		}
		expect(context, GL_NO_ERROR, "no error after them");

		/* A lost context has none. */
		webgl_session_lose(context->session);
		error = webgl_read_picture(context, picture, sizeof(picture));
		check(error == EIO, "a lost context has no picture");
		webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, picture, 4U, GL_UNSIGNED_BYTE);
		webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 1, 1, 0);
		webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
		page_close(&page);
	}
}

/* A draw may not sample the texture it draws into; other units and unread textures may hold it. */
static void
test_feedback(
	struct gpu_share *share)
{
	static const GLint second = 1;
	struct page page;
	struct webgl_context *context;
	struct webgl_object *program;
	struct webgl_object *drawn;
	struct webgl_object *other;
	struct webgl_object *framebuffer;
	int error;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	program = program_make(context, sample_vertex, sample_fragment);
	other = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	drawn = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	framebuffer = framebuffer_of(context, drawn);

	/* The texture drawn into is sampled. */
	draw_expect(context, GL_INVALID_OPERATION, "a draw that samples what it draws into");

	/* At a unit the program does not read, it is no loop. */
	webgl_bind_texture(context, GL_TEXTURE_2D, other);
	bind_at(context, GL_TEXTURE1, GL_TEXTURE_2D, drawn);
	draw_expect(context, GL_NO_ERROR, "the texture drawn into at a unit not read");
	set_units(context, program, "picture", &second, 1U);
	draw_expect(context, GL_INVALID_OPERATION, "and at the unit the sampler is set to");

	/* A link sets every sampler to unit 0 again. */
	webgl_link_program(context, program);
	draw_expect(context, GL_NO_ERROR, "after a link the sampler reads unit 0 again");

	/* Without the framebuffer of it, sampling it is no loop. */
	webgl_bind_texture(context, GL_TEXTURE_2D, drawn);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	draw_expect(context, GL_NO_ERROR, "sampled into the drawing buffer");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);

	/* A mipmap filter over a chain that is not whole reads black, no loop; over a whole chain it reads the texture. */
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	draw_expect(context, GL_NO_ERROR, "with mipmaps missing it is not sampled");
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	draw_expect(context, GL_INVALID_OPERATION, "with its mipmaps it is");
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	draw_expect(context, GL_INVALID_OPERATION, "and without a mipmap filter");

	/* Refused, it drew nothing and nothing was marked drawn. */
	webgl_bind_texture(context, GL_TEXTURE_2D, other);
	draw_expect(context, GL_NO_ERROR, "no error after them");
	page_close(&page);
}

/* A unit read by a 2D and a cube map sampler refuses the draw; the elements of a sampler array are each checked. */
static void
test_units(
	struct gpu_share *share)
{
	static const GLint one = 1;
	static const GLint zero = 0;
	static const GLint pair[2] = { 1, 2 };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *both;
	struct webgl_object *array;
	struct webgl_object *drawn;
	struct webgl_object *other;
	struct webgl_object *framebuffer;
	unsigned char texels[TEXELS * TEXELS * 4];
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;

	/* Both kinds at unit 0, as a link leaves them. */
	both = program_make(context, sample_vertex, both_fragment);
	draw_expect(context, GL_INVALID_OPERATION, "a 2D and a cube map sampler at one unit");
	set_units(context, both, "box", &one, 1U);
	draw_expect(context, GL_NO_ERROR, "at units of their own");

	/* A unit with no texture reads (0, 0, 0, 1). */
	other = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	framebuffer = framebuffer_of(context, other);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	webgl_bind_texture(context, GL_TEXTURE_2D, NULL);
	draw_read(context, framebuffer, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "units with no texture read black");
	expect(context, GL_NO_ERROR, "no error from them");

	/* The array's elements, each at its unit. */
	array = program_make(context, sample_vertex, array_fragment);
	set_units(context, array, "pictures", pair, 2U);
	drawn = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	framebuffer = framebuffer_of(context, drawn);
	bind_at(context, GL_TEXTURE2, GL_TEXTURE_2D, drawn);
	webgl_bind_texture(context, GL_TEXTURE_2D, other);
	draw_expect(context, GL_INVALID_OPERATION, "the second element reads the texture drawn into");
	bind_at(context, GL_TEXTURE2, GL_TEXTURE_2D, other);
	webgl_bind_texture(context, GL_TEXTURE_2D, drawn);
	draw_expect(context, GL_NO_ERROR, "no element reads unit 0");
	set_units(context, array, "pictures[1]", &zero, 1U);
	draw_expect(context, GL_INVALID_OPERATION, "one element set to it alone");
	page_close(&page);
}

/* A 2D texture of sides 3 samples black where WebGL 1 does not allow it, and the page's bindings stay after the draw. */
static void
test_power(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *target;
	struct webgl_object *uneven;
	struct webgl_object *kept;
	struct webgl_bytes given;
	unsigned char green[3 * 3 * 4];
	unsigned char blue[3 * 3 * 4];
	unsigned char texels[TEXELS * TEXELS * 4];
	unsigned index;
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	(void)program_make(context, sample_vertex, sample_fragment);
	target = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	for (index = 0U; index < 9U; index++) {
		green[index * 4U] = 0U;
		green[index * 4U + 1U] = 255U;
		green[index * 4U + 2U] = 0U;
		green[index * 4U + 3U] = 255U;
		blue[index * 4U] = 0U;
		blue[index * 4U + 1U] = 0U;
		blue[index * 4U + 2U] = 255U;
		blue[index * 4U + 3U] = 255U;
	}
	memset(&given, 0, sizeof(given));
	given.data = blue;
	given.count = sizeof(blue);
	given.element = GL_UNSIGNED_BYTE;

	/* As a texture is made: mipmaps and repeating. */
	uneven = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_2D, uneven);
	given.data = green;
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 3, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "sides of 3 with the first sampling read black");
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "repeating reads black without mipmaps too");
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "and repeating in t alone");

	/* A texture at another unit, that unit active, stays bound after the draw that reads black. */
	kept = texture_make(context, TEXELS, GL_RGBA, NULL, 0U);
	webgl_bind_texture(context, GL_TEXTURE_2D, uneven);
	bind_at(context, GL_TEXTURE3, GL_TEXTURE_2D, kept);
	webgl_active_texture(context, GL_TEXTURE3);
	draw_read(context, target, texels);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	webgl_active_texture(context, GL_TEXTURE0);

	/* The page's texture is bound again after the black draw: it takes what is uploaded and set, and then samples. */
	given.data = blue;
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 3, 3, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 255U, 255U);
	check(right, "clamped and linear it samples, with what was uploaded after the black draw");
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "a mipmap filter reads black");

	page_close(&page);
}

/* The cube map of sides 3 the same way. */
static void
test_power_cube(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *target;
	struct webgl_object *cube;
	struct webgl_bytes given;
	unsigned char green[3 * 3 * 4];
	unsigned char blue[3 * 3 * 4];
	unsigned char texels[TEXELS * TEXELS * 4];
	unsigned index;
	unsigned face;
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	(void)program_make(context, sample_vertex, cube_fragment);
	target = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	for (index = 0U; index < 9U; index++) {
		green[index * 4U] = 0U;
		green[index * 4U + 1U] = 255U;
		green[index * 4U + 2U] = 0U;
		green[index * 4U + 3U] = 255U;
		blue[index * 4U] = 0U;
		blue[index * 4U + 1U] = 0U;
		blue[index * 4U + 2U] = 255U;
		blue[index * 4U + 3U] = 255U;
	}
	memset(&given, 0, sizeof(given));
	given.data = green;
	given.count = sizeof(green);
	given.element = GL_UNSIGNED_BYTE;

	cube = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	for (face = 0U; face < 6U; face++)
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, 3, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "a cube map of sides 3 with the first sampling reads black");

	/* Bound again after the black draw, it takes what is uploaded and set. */
	given.data = blue;
	webgl_tex_sub_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, 0, 0, 3, 3, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 255U, 255U);
	check(right, "clamped and without mipmaps it samples");
	expect(context, GL_NO_ERROR, "no error from the cube map");
	page_close(&page);
}

/*
 * A mipmap filter over a chain that is not whole reads (0, 0, 0, 1), and the
 * chain is looked for again after each change of a level, of a 2D texture and
 * of a cube map.
 */
static void
test_mipmaps(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *target;
	struct webgl_object *texture;
	struct webgl_object *cube;
	struct webgl_bytes given;
	unsigned char green[4 * 4 * 4];
	unsigned char texels[TEXELS * TEXELS * 4];
	unsigned index;
	unsigned face;
	int error;
	int right;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	printf("mipmaps of WebGL %u\n", page_version);
	(void)program_make(context, sample_vertex, sample_fragment);
	target = framebuffer_of(context, texture_make(context, TEXELS, GL_RGBA, NULL, 0U));
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	for (index = 0U; index < 16U; index++) {
		green[index * 4U] = 0U;
		green[index * 4U + 1U] = 255U;
		green[index * 4U + 2U] = 0U;
		green[index * 4U + 3U] = 255U;
	}
	memset(&given, 0, sizeof(given));
	given.data = green;
	given.count = sizeof(green);
	given.element = GL_UNSIGNED_BYTE;

	/* A 2D texture of level 0 alone, then with its chain, then with level 1 of another size and of another format. */
	texture = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "mipmaps missing read black");
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 255U, 0U, 255U);
	check(right, "with its mipmaps it samples");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 1, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "a level of a wrong size reads black");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 1, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 255U, 0U, 255U);
	check(right, "made again at its size it samples");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 2, GL_RGB, 0, 0, 1, 1, 0);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "a level of another format copied over reads black");

	/* A cube map: one face without its mipmaps, then all, then one face of another size. */
	(void)program_make(context, sample_vertex, cube_fragment);
	cube = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	for (face = 0U; face < 6U; face++)
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	for (face = 0U; face < 5U; face++)
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 1, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "a cube map with a face short of a level reads black");
	webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 1, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 255U, 0U, 255U);
	check(right, "with every face's chain it samples");
	webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &given);
	draw_read(context, target, texels);
	right = all_are(texels, 0U, 0U, 0U, 255U);
	check(right, "a face of another size reads black");
	expect(context, GL_NO_ERROR, "no error from the mipmaps");
	page_close(&page);
}

/* readPixels and copies of targets of floats and halves. */
static void
test_float_reads(
	struct gpu_share *share)
{
	static const GLenum types[2] = { GL_FLOAT, GL_HALF_FLOAT_OES };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *source;
	struct webgl_object *copy;
	struct webgl_object *framebuffer;
	const struct webgl_texture_level *level;
	struct webgl_bytes none;
	float numbers[32];
	unsigned char bytes[64];
	unsigned kind;
	int untouched;
	int right;
	int error;

	error = page_open(share, &page, 1, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	memset(&none, 0, sizeof(none));

	for (kind = 0U; kind < 2U; kind++) {
		/* A target of values past 0..1. */
		source = keep(webgl_create_texture(context));
		webgl_bind_texture(context, GL_TEXTURE_2D, source);
		webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, TEXELS, TEXELS, 0, GL_RGBA, types[kind], &none);
		framebuffer = framebuffer_of(context, source);
		clear_to(context, 4.0, -2.0, 0.25, 8.0);
		expect(context, GL_NO_ERROR, "a target of floats or halves");

		/* FLOAT alone reads it, into a view of floats that holds it. */
		memset(bytes, (int)SENTINEL, sizeof(bytes));
		webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, 4U, GL_UNSIGNED_BYTE);
		expect(context, GL_INVALID_OPERATION, "bytes are not read from floats");
		webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, bytes, 16U, GL_UNSIGNED_BYTE);
		expect(context, GL_INVALID_OPERATION, "nor floats into bytes");
		webgl_read_pixels(context, 0, 0, 2, 2, GL_RGBA, GL_FLOAT, numbers, 63U, GL_FLOAT);
		expect(context, GL_INVALID_OPERATION, "a float view a byte short");
		webgl_read_pixels(context, 0, 0, INT_MAX, INT_MAX, GL_RGBA, GL_FLOAT, numbers, sizeof(numbers), GL_FLOAT);
		expect(context, GL_INVALID_OPERATION, "floats of the largest size");
		memset(numbers, 0, sizeof(numbers));
		webgl_read_pixels(context, -1, TEXELS - 1, 2, 2, GL_RGBA, GL_FLOAT, numbers, 64U, GL_FLOAT);
		expect(context, GL_NO_ERROR, "a rectangle past the corner");
		untouched = floats_are(numbers, 0.0f, 0.0f, 0.0f, 0.0f) && floats_are(numbers + 8, 0.0f, 0.0f, 0.0f, 0.0f) &&
			floats_are(numbers + 12, 0.0f, 0.0f, 0.0f, 0.0f);
		check(untouched, "pixels outside are left as they are");
		right = floats_are(numbers + 4, 4.0f, -2.0f, 0.25f, 8.0f);
		check(right, "the pixel inside is read in its place");

		/* A copy makes a level of the target's type, keeping the values. */
		copy = keep(webgl_create_texture(context));
		webgl_bind_texture(context, GL_TEXTURE_2D, copy);
		webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, TEXELS, TEXELS, 0);
		expect(context, GL_NO_ERROR, "a copy of a float target");
		level = webgl_texture_level_find((const struct webgl_texture *)copy, GL_TEXTURE_2D, 0);
		check(level != NULL && level->type == types[kind] && level->format == GL_RGBA, "of its type");
		webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
		expect(context, GL_NO_ERROR, "a sub copy into it");
		webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy, 0);
		memset(numbers, 0, sizeof(numbers));
		webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, numbers, 16U, GL_FLOAT);
		right = floats_are(numbers, 4.0f, -2.0f, 0.25f, 8.0f);
		check(right, "the copy holds the values past 1");

		/* A luminance copy and an empty one take the type too. */
		webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
		webgl_bind_texture(context, GL_TEXTURE_2D, copy);
		webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_LUMINANCE, 0, 0, TEXELS, TEXELS, 0);
		level = webgl_texture_level_find((const struct webgl_texture *)copy, GL_TEXTURE_2D, 0);
		check(level != NULL && level->type == types[kind] && level->format == GL_LUMINANCE, "a luminance copy too");
		webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 0, 0, 0);
		level = webgl_texture_level_find((const struct webgl_texture *)copy, GL_TEXTURE_2D, 0);
		check(level != NULL && level->type == types[kind], "and an empty one");
		expect(context, GL_NO_ERROR, "the copies record nothing");
		(void)framebuffer;
	}

	/* The drawing buffer and a fixed target are not read as floats. */
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, numbers, 16U, GL_FLOAT);
	expect(context, GL_INVALID_OPERATION, "the drawing buffer is not read as floats");
	page_close(&page);
}

/* Whether four floats are a colour. */
static int
floats_are(
	const float *got,
	float red,
	float green,
	float blue,
	float alpha)
{
	/* Each part. */
	if (got[0] != red || got[1] != green || got[2] != blue || got[3] != alpha)
		return 0;

	/* Succeeded: it is. */
	return 1;
}
