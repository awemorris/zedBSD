/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the framebuffers and renderbuffers of WebGL's layer
 * (userland/desktop/libbrowser/webgl/), with zedBSD's EGL and OpenGL ES over
 * the host's Vulkan (lavapipe).  Framebuffers are filled and drawn into and
 * read back with glReadPixels; what each pixel and each answer should be is
 * worked out here from the rules of WebGL 1.  A Vulkan instance of its own
 * stands for the page's renderer, to make the maker of shared images.  Built
 * and run by webgl-framebuffer-host-test.sh.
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

/* The side of a canvas, and of the large renderbuffers of the first contents. */
#define SIDE			8U
#define LARGE			64

/* The names WebGL 1 has not but a page may ask with. */
#define READ_FRAMEBUFFER_NAME		0x8ca8U
#define COLOR_ENCODING_NAME		0x8210U
#define RGBA8_NAME			0x8058U

/* One canvas under test. */
struct page {
	struct webgl_session *session;
	struct webgl_context *context;
};

/* One format of a renderbuffer, its parts' bits and the bytes of a pixel. */
struct format {
	const char *name;
	GLenum format;
	GLint bits[6];
	unsigned bytes;
};

/* The six formats of WebGL 1. */
static const struct format formats[] = {
	{ "RGBA4", GL_RGBA4, { 4, 4, 4, 4, 0, 0 }, 4U },
	{ "RGB565", GL_RGB565, { 5, 6, 5, 0, 0, 0 }, 4U },
	{ "RGB5_A1", GL_RGB5_A1, { 5, 5, 5, 1, 0, 0 }, 4U },
	{ "DEPTH_COMPONENT16", GL_DEPTH_COMPONENT16, { 0, 0, 0, 0, 16, 0 }, 2U },
	{ "STENCIL_INDEX8", GL_STENCIL_INDEX8, { 0, 0, 0, 0, 0, 8 }, 8U },
	{ "DEPTH_STENCIL", GL_DEPTH_STENCIL, { 0, 0, 0, 0, 24, 8 }, 8U }
};

/* The checks that failed. */
static unsigned failures;

/* The objects the case made, whose holds end with its page as a garbage-collected wrapper's would. */
static struct webgl_object *made[512];
static unsigned made_count;

/* A position that fills the canvas at a depth, and one colour. */
static const char *const quad_vertex =
	"attribute vec2 position;\n"
	"uniform float depth;\n"
	"void main() { gl_Position = vec4(position, depth, 1.0); }\n";
static const char *const quad_fragment =
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { gl_FragColor = colour; }\n";

/* A triangle over the whole canvas. */
static const float triangle[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

/* The shaders of the draw buffers: two colours written apart, one broadcast to all, and a texture read into both. */
static const char *const two_fragment =
	"#extension GL_EXT_draw_buffers : require\n"
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { gl_FragData[0] = colour; gl_FragData[1] = colour.gbra; }\n";
static const char *const broadcast_fragment =
	"#extension GL_EXT_draw_buffers : require\n"
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { gl_FragColor = colour; }\n";
static const char *const sampling_fragment =
	"#extension GL_EXT_draw_buffers : require\n"
	"precision mediump float;\n"
	"uniform sampler2D image;\n"
	"void main() { gl_FragColor = texture2D(image, vec2(0.5)); }\n";

/* The program of the case that draws, and its two uniforms. */
static struct webgl_uniform_location *colour_place;
static struct webgl_uniform_location *depth_place;

static void check(int passed, const char *name);
static struct webgl_object *keep(struct webgl_object *object);
static void forget(struct webgl_object *object);
static int page_open(struct gpu_share *share, struct page *page, int alpha, int depth, int stencil, int preserve);
static void page_close(struct page *page);
static void expect(struct webgl_context *context, GLenum wanted, const char *name);
static void program_make(struct webgl_context *context);
static void paint(struct webgl_context *context, float red, float green, float blue, float alpha, float depth);
static int pixel_is(GLint x, GLint y, unsigned red, unsigned green, unsigned blue, unsigned alpha);
static int area_is(GLsizei side, unsigned red, unsigned green, unsigned blue, unsigned alpha);
static struct webgl_object *renderbuffer_make(struct webgl_context *context, GLenum format, GLsizei width, GLsizei height);
static struct webgl_object *texture_make(struct webgl_context *context, GLsizei width, GLsizei height, GLenum format, GLenum type);
static struct webgl_object *framebuffer_make(struct webgl_context *context);
static void give_renderbuffer(struct webgl_context *context, GLenum point, struct webgl_object *renderbuffer);
static void give_texture(struct webgl_context *context, struct webgl_object *texture);
static GLenum status_of(struct webgl_context *context);
static GLint renderbuffer_answer(struct webgl_context *context, GLenum parameter);
static GLint bits_of(struct webgl_context *context, GLenum name);
static struct webgl_value attachment_answer(struct webgl_context *context, GLenum point, GLenum parameter);
static void test_renderbuffers(struct gpu_share *share);
static void test_first_contents(struct gpu_share *share);
static void test_completeness(struct gpu_share *share);
static void test_conflicts(struct gpu_share *share);
static void test_incomplete_draws(struct gpu_share *share);
static void test_checks(struct gpu_share *share);
static void test_lifetime(struct gpu_share *share);
static void test_lifetime_orders(struct gpu_share *share);
static void test_state(struct gpu_share *share);
static void test_present(struct gpu_share *share);
static void test_queries(struct gpu_share *share);
static void test_lost(struct gpu_share *share);
static void test_float_targets(struct gpu_share *share);
static void test_float_blend(struct gpu_share *share);
static void test_depth_textures(struct gpu_share *share);
static void test_draw_buffers(struct gpu_share *share);
static void test_draw_buffers_back(struct gpu_share *share);
static void program_use(struct webgl_context *context, const char *source);
static int texture_is(struct webgl_context *context, struct webgl_object *texture, unsigned red, unsigned green, unsigned blue);
static void draw_buffers_two(struct webgl_context *context, GLenum first, GLenum second);
static GLint draw_buffer_of(struct webgl_context *context, unsigned index);
static GLint component_of(struct webgl_context *context);
static GLint read_type_of(struct webgl_context *context);
static int float_is(struct webgl_context *context, float red, float green, float blue, float alpha);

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
	test_renderbuffers(share);
	test_first_contents(share);
	test_completeness(share);
	test_conflicts(share);
	test_incomplete_draws(share);
	test_checks(share);
	test_lifetime(share);
	test_lifetime_orders(share);
	test_state(share);
	test_present(share);
	test_queries(share);
	test_lost(share);
	test_float_targets(share);
	test_float_blend(share);
	test_depth_textures(share);
	test_draw_buffers(share);
	test_draw_buffers_back(share);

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

/* Lets the list's hold of an object go now, as a wrapper collected early would. */
static void
forget(
	struct webgl_object *object)
{
	unsigned index;

	/* The object's place in the list. */
	for (index = 0U; index < made_count; index++) {
		if (made[index] != object)
			continue;
		made_count--;
		made[index] = made[made_count];
		webgl_object_drop(object);
		return;
	}
}

/* A session and a context of WebGL 1 with the buffers asked for, begun.  0 or an errno value. */
static int
page_open(
	struct gpu_share *share,
	struct page *page,
	int alpha,
	int depth,
	int stencil,
	int preserve)
{
	struct webgl_attributes wanted;
	int error;

	/* What is asked of the context. */
	memset(page, 0, sizeof(*page));
	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = alpha;
	wanted.depth = depth;
	wanted.stencil = stencil;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = preserve;

	/* The session and the context in it. */
	error = webgl_session_open(share, share, "https://a.example", &page->session);
	if (error != 0) {
		check(0, "a session");
		return error;
	}
	error = webgl_context_create(page->session, 1U, &wanted, SIDE, SIDE, &page->context);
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

	/* The places of the program's uniforms hold the program. */
	if (colour_place != NULL)
		webgl_uniform_location_free(colour_place);
	if (depth_place != NULL)
		webgl_uniform_location_free(depth_place);
	colour_place = NULL;
	depth_place = NULL;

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

/* The program that paints a colour at a depth, in use with its triangle. */
static void
program_make(
	struct webgl_context *context)
{
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *buffer;
	struct webgl_value value;

	/* The shaders and the program. */
	vertex = keep(webgl_create_shader(context, GL_VERTEX_SHADER));
	webgl_shader_source(context, vertex, quad_vertex, strlen(quad_vertex));
	webgl_compile_shader(context, vertex);
	fragment = keep(webgl_create_shader(context, GL_FRAGMENT_SHADER));
	webgl_shader_source(context, fragment, quad_fragment, strlen(quad_fragment));
	webgl_compile_shader(context, fragment);
	program = keep(webgl_create_program(context));
	webgl_attach_shader(context, program, vertex);
	webgl_attach_shader(context, program, fragment);
	webgl_bind_attrib_location(context, program, 0U, "position");
	webgl_link_program(context, program);
	webgl_get_program_parameter(context, program, GL_LINK_STATUS, &value);
	check(value.as.integers[0] == 1, "the program of the test links");
	webgl_use_program(context, program);
	colour_place = webgl_get_uniform_location(context, program, "colour");
	depth_place = webgl_get_uniform_location(context, program, "depth");

	/* The triangle. */
	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, triangle, sizeof(triangle), GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(context, 0U);
}

/* Draws the triangle in a colour at a depth of clip space, over the large viewport. */
static void
paint(
	struct webgl_context *context,
	float red,
	float green,
	float blue,
	float alpha,
	float depth)
{
	GLfloat colour[4];

	/* The uniforms, then the draw. */
	colour[0] = red;
	colour[1] = green;
	colour[2] = blue;
	colour[3] = alpha;
	webgl_uniform_floats(context, "uniform4f", colour_place, 4U, 1, colour, 4U);
	webgl_uniform_floats(context, "uniform1f", depth_place, 1U, 1, &depth, 1U);
	webgl_viewport(context, 0, 0, LARGE, LARGE);
	webgl_draw_arrays(context, GL_TRIANGLES, 0, 3);
}

/* Whether the pixel of what is bound to read is a colour, within a step. */
static int
pixel_is(
	GLint x,
	GLint y,
	unsigned red,
	unsigned green,
	unsigned blue,
	unsigned alpha)
{
	unsigned char got[4];
	unsigned wanted[4];
	unsigned channel;
	int apart;

	/* The one pixel. */
	memset(got, 0x7f, sizeof(got));
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
	wanted[0] = red;
	wanted[1] = green;
	wanted[2] = blue;
	wanted[3] = alpha;
	for (channel = 0U; channel < 4U; channel++) {
		apart = (int)got[channel] - (int)wanted[channel];
		if (apart < -1 || apart > 1) {
			printf("pixel %d,%d is %u %u %u %u, wanted %u %u %u %u\n", x, y, got[0], got[1], got[2], got[3], red, green, blue, alpha);
			return 0;
		}
	}

	/* Succeeded: near. */
	return 1;
}

/* Whether the corners and the middle of a square of what is bound to read are a colour. */
static int
area_is(
	GLsizei side,
	unsigned red,
	unsigned green,
	unsigned blue,
	unsigned alpha)
{
	int passed;

	/* Each of the five places. */
	passed = pixel_is(0, 0, red, green, blue, alpha);
	if (passed)
		passed = pixel_is(side - 1, 0, red, green, blue, alpha);
	if (passed)
		passed = pixel_is(0, side - 1, red, green, blue, alpha);
	if (passed)
		passed = pixel_is(side - 1, side - 1, red, green, blue, alpha);
	if (passed)
		passed = pixel_is(side / 2, side / 2, red, green, blue, alpha);

	/* Succeeded: whether all were. */
	return passed;
}

/* A renderbuffer bound, with storage of a format and size. */
static struct webgl_object *
renderbuffer_make(
	struct webgl_context *context,
	GLenum format,
	GLsizei width,
	GLsizei height)
{
	struct webgl_object *renderbuffer;

	renderbuffer = keep(webgl_create_renderbuffer(context));
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, format, width, height);

	/* Succeeded: the renderbuffer. */
	return renderbuffer;
}

/* A texture bound to TEXTURE_2D with a level 0 of zeros. */
static struct webgl_object *
texture_make(
	struct webgl_context *context,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type)
{
	struct webgl_object *texture;
	struct webgl_bytes none;

	texture = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	memset(&none, 0, sizeof(none));
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, (GLint)format, width, height, 0, format, type, &none);

	/* Succeeded: the texture. */
	return texture;
}

/* A framebuffer, bound. */
static struct webgl_object *
framebuffer_make(
	struct webgl_context *context)
{
	struct webgl_object *framebuffer;

	framebuffer = keep(webgl_create_framebuffer(context));
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);

	/* Succeeded: the framebuffer. */
	return framebuffer;
}

/* Puts a renderbuffer (or NULL) at a point of the framebuffer in use. */
static void
give_renderbuffer(
	struct webgl_context *context,
	GLenum point,
	struct webgl_object *renderbuffer)
{
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, point, GL_RENDERBUFFER, renderbuffer);
}

/* Puts level 0 of a 2D texture (or NULL) at the colour point. */
static void
give_texture(
	struct webgl_context *context,
	struct webgl_object *texture)
{
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
}

/* What checkFramebufferStatus says of what is in use. */
static GLenum
status_of(
	struct webgl_context *context)
{
	GLenum status;

	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);

	/* Succeeded: the answer. */
	return status;
}

/* One number of getRenderbufferParameter, -1 for none. */
static GLint
renderbuffer_answer(
	struct webgl_context *context,
	GLenum parameter)
{
	struct webgl_value value;

	webgl_get_renderbuffer_parameter(context, GL_RENDERBUFFER, parameter, &value);
	if (value.kind == WEBGL_VALUE_INT)
		return value.as.integers[0];
	if (value.kind == WEBGL_VALUE_UINT)
		return (GLint)value.as.unsigneds[0];

	/* Succeeded: nothing. */
	return -1;
}

/* One number of getParameter, -1 for none. */
static GLint
bits_of(
	struct webgl_context *context,
	GLenum name)
{
	struct webgl_value value;

	webgl_get_parameter(context, name, &value);
	if (value.kind != WEBGL_VALUE_INT)
		return -1;

	/* Succeeded: the number. */
	return value.as.integers[0];
}

/* The answer of getFramebufferAttachmentParameter. */
static struct webgl_value
attachment_answer(
	struct webgl_context *context,
	GLenum point,
	GLenum parameter)
{
	struct webgl_value value;

	webgl_get_framebuffer_attachment_parameter(context, GL_FRAMEBUFFER, point, parameter, &value);

	/* Succeeded: the answer. */
	return value;
}

/* The answers, the limits and the zero sizes of renderbuffers. */
static void
test_renderbuffers(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *renderbuffer;
	const struct format *format;
	char name[160];
	GLint largest;
	GLint wanted;
	unsigned index;
	unsigned part;
	uint64_t bytes;
	int bound;
	int error;
	int right;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	largest = context->limits.renderbuffer_size;

	/* A renderbuffer is one only once bound. */
	renderbuffer = keep(webgl_create_renderbuffer(context));
	bound = webgl_is_renderbuffer(context, renderbuffer);
	check(renderbuffer != NULL && !bound, "a new renderbuffer is not one yet");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 4, 4);
	expect(context, GL_INVALID_OPERATION, "storage with no renderbuffer bound");
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	bound = webgl_is_renderbuffer(context, renderbuffer);
	check(bound, "a bound renderbuffer is one");

	/* Before storage: no size, no bits, RGBA4. */
	check(renderbuffer_answer(context, GL_RENDERBUFFER_WIDTH) == 0 &&
	      renderbuffer_answer(context, GL_RENDERBUFFER_HEIGHT) == 0 &&
	      renderbuffer_answer(context, GL_RENDERBUFFER_INTERNAL_FORMAT) == (GLint)GL_RGBA4 &&
	      renderbuffer_answer(context, GL_RENDERBUFFER_RED_SIZE) == 0 &&
	      renderbuffer_answer(context, GL_RENDERBUFFER_STENCIL_SIZE) == 0,
	      "a renderbuffer without storage");

	/* The six formats: their answers and bytes. */
	for (index = 0U; index < sizeof(formats) / sizeof(formats[0]); index++) {
		format = &formats[index];
		webgl_renderbuffer_storage(context, GL_RENDERBUFFER, format->format, 256, 192);
		snprintf(name, sizeof(name), "storage of %s", format->name);
		expect(context, GL_NO_ERROR, name);
		right = 1;
		for (part = 0U; part < 6U; part++) {
			wanted = renderbuffer_answer(context, GL_RENDERBUFFER_RED_SIZE + part);
			if (wanted != format->bits[part])
				right = 0;
		}
		snprintf(name, sizeof(name), "the answers of %s", format->name);
		check(right &&
		      renderbuffer_answer(context, GL_RENDERBUFFER_WIDTH) == 256 &&
		      renderbuffer_answer(context, GL_RENDERBUFFER_HEIGHT) == 192 &&
		      renderbuffer_answer(context, GL_RENDERBUFFER_INTERNAL_FORMAT) == (GLint)format->format, name);
		bytes = webgl_object_bytes(renderbuffer);
		snprintf(name, sizeof(name), "the bytes of %s", format->name);
		check(bytes == (uint64_t)256 * 192 * format->bytes, name);
	}

	/* The largest side and one past it, a negative one, a format WebGL 1 has not. */
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, largest, 1);
	expect(context, GL_NO_ERROR, "the largest width");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, largest + 1, 1);
	expect(context, GL_INVALID_VALUE, "a width past the largest");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 1, largest + 1);
	expect(context, GL_INVALID_VALUE, "a height past the largest");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, -1, 1);
	expect(context, GL_INVALID_VALUE, "a negative width");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, RGBA8_NAME, 4, 4);
	expect(context, GL_INVALID_ENUM, "RGBA8 is no format of WebGL 1");
	webgl_renderbuffer_storage(context, GL_FRAMEBUFFER, GL_RGBA4, 4, 4);
	expect(context, GL_INVALID_ENUM, "storage of another target");
	check(renderbuffer_answer(context, GL_RENDERBUFFER_WIDTH) == largest, "a refused storage keeps the old one");

	/* Storage of nothing. */
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 0, 0);
	expect(context, GL_NO_ERROR, "storage of 0 by 0");
	bytes = webgl_object_bytes(renderbuffer);
	check(renderbuffer_answer(context, GL_RENDERBUFFER_WIDTH) == 0 && bytes == 0U, "0 by 0 keeps nothing");

	/* The answers refused. */
	renderbuffer_answer(context, GL_RENDERBUFFER_WIDTH + 100U);
	expect(context, GL_INVALID_ENUM, "a pname a renderbuffer has not");
	webgl_bind_renderbuffer(context, GL_FRAMEBUFFER, renderbuffer);
	expect(context, GL_INVALID_ENUM, "bindRenderbuffer of another target");
	webgl_delete_renderbuffer(context, renderbuffer);
	bytes = webgl_object_bytes(renderbuffer);
	bound = webgl_is_renderbuffer(context, renderbuffer);
	check(context->bindings.renderbuffer == NULL && !bound && bytes == 0U, "delete unbinds and frees");
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	expect(context, GL_INVALID_OPERATION, "a deleted renderbuffer is not bound again");

	page_close(&page);
}

/* New storage holds colour 0, depth 1 and stencil 0, whatever the memory held before. */
static void
test_first_contents(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *colour;
	struct webgl_object *other;
	struct webgl_object *framebuffer;
	char name[160];
	unsigned index;
	unsigned round;
	unsigned alpha;
	GLenum format;
	GLenum point;
	GLbitfield painted;
	int error;
	int right;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	program_make(context);
	webgl_viewport(context, 0, 0, LARGE, LARGE);

	/* Each format, painted and deleted and made again, many times. */
	for (index = 0U; index < sizeof(formats) / sizeof(formats[0]); index++) {
		format = formats[index].format;
		right = 1;
		for (round = 0U; round < 16U; round++) {
			/* A colour renderbuffer, or a colour one and the one under test. */
			point = 0U;
			if (format == GL_DEPTH_COMPONENT16)
				point = GL_DEPTH_ATTACHMENT;
			if (format == GL_STENCIL_INDEX8)
				point = GL_STENCIL_ATTACHMENT;
			if (format == GL_DEPTH_STENCIL)
				point = GL_DEPTH_STENCIL_ATTACHMENT;
			framebuffer = framebuffer_make(context);
			colour = renderbuffer_make(context, point == 0U ? format : GL_RGBA4, LARGE, LARGE);
			give_renderbuffer(context, GL_COLOR_ATTACHMENT0, colour);
			other = NULL;
			if (point != 0U) {
				other = renderbuffer_make(context, format, LARGE, LARGE);
				give_renderbuffer(context, point, other);
			}

			/* The first contents, before anything was drawn. */
			alpha = 0U;
			if (point == 0U && format == GL_RGB565)
				alpha = 255U;
			if (right)
				right = area_is(LARGE, 0U, 0U, 0U, alpha);
			webgl_disable(context, GL_DEPTH_TEST);
			webgl_disable(context, GL_STENCIL_TEST);
			if (point != 0U) {
				webgl_enable(context, GL_DEPTH_TEST);
				webgl_depth_func(context, GL_LESS);
				webgl_enable(context, GL_STENCIL_TEST);
				webgl_stencil_func(context, GL_EQUAL, 0, 0xffU);
				paint(context, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f);
				if (right)
					right = area_is(LARGE, 0U, 0U, 255U, 255U);
			}

			/* Red, depth 0 and stencil 255 over everything, then all of it goes. */
			painted = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
			webgl_clear_color(context, 1.0f, 0.0f, 0.0f, 1.0f);
			webgl_clear_depth(context, 0.0f);
			webgl_clear_stencil(context, 255);
			webgl_clear(context, painted);
			if (right)
				right = area_is(LARGE, 255U, 0U, 0U, 255U);
			webgl_delete_framebuffer(context, framebuffer);
			webgl_delete_renderbuffer(context, colour);
			if (other != NULL)
				webgl_delete_renderbuffer(context, other);
			forget(framebuffer);
			forget(colour);
			if (other != NULL)
				forget(other);
		}
		snprintf(name, sizeof(name), "new %s starts at colour 0, depth 1 and stencil 0", formats[index].name);
		check(right, name);
		snprintf(name, sizeof(name), "%s drew with no error", formats[index].name);
		expect(context, GL_NO_ERROR, name);
	}

	page_close(&page);
}

/* The rows of the table of completeness, and each place's formats. */
static void
test_completeness(
	struct gpu_share *share)
{
	static const GLenum points[3] = { GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT, GL_DEPTH_STENCIL_ATTACHMENT };
	static const GLenum fitting[3] = { GL_DEPTH_COMPONENT16, GL_STENCIL_INDEX8, GL_DEPTH_STENCIL };
	static const GLsizei sizes[3][2] = { { 0, 2 }, { 2, 0 }, { 0, 0 } };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *colour;
	struct webgl_object *depth;
	struct webgl_object *texture;
	struct webgl_object *cube;
	struct webgl_bytes none;
	char name[160];
	unsigned point;
	unsigned format;
	unsigned size;
	unsigned face;
	GLenum wanted;
	GLenum got;
	int error;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	memset(&none, 0, sizeof(none));

	/* The drawing buffer, nothing, a colour. */
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "the drawing buffer is complete");
	(void)framebuffer_make(context);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT, "nothing attached is missing an attachment");
	colour = renderbuffer_make(context, GL_RGBA4, 4, 4);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, colour);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "one colour renderbuffer is complete");

	/* Each depth place takes its own format alone. */
	depth = renderbuffer_make(context, GL_DEPTH_COMPONENT16, 4, 4);
	for (point = 0U; point < 3U; point++) {
		give_renderbuffer(context, points[point], depth);
		for (format = 0U; format < 6U; format++) {
			webgl_bind_renderbuffer(context, GL_RENDERBUFFER, depth);
			webgl_renderbuffer_storage(context, GL_RENDERBUFFER, formats[format].format, 4, 4);
			wanted = GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
			if (formats[format].format == fitting[point])
				wanted = GL_FRAMEBUFFER_COMPLETE;
			got = status_of(context);
			snprintf(name, sizeof(name), "%s at place %u", formats[format].name, point);
			check(got == wanted, name);
		}

		/* A size of nothing on one side or both. */
		for (size = 0U; size < 3U; size++) {
			webgl_renderbuffer_storage(context, GL_RENDERBUFFER, fitting[point], sizes[size][0], sizes[size][1]);
			got = status_of(context);
			snprintf(name, sizeof(name), "%d by %d at place %u is an incomplete attachment", sizes[size][0], sizes[size][1], point);
			check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, name);
		}
		give_renderbuffer(context, points[point], NULL);
	}

	/* Colour formats at the colour place. */
	for (format = 0U; format < 6U; format++) {
		webgl_bind_renderbuffer(context, GL_RENDERBUFFER, colour);
		webgl_renderbuffer_storage(context, GL_RENDERBUFFER, formats[format].format, 4, 4);
		wanted = GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
		if (format < 3U)
			wanted = GL_FRAMEBUFFER_COMPLETE;
		got = status_of(context);
		snprintf(name, sizeof(name), "%s at the colour place", formats[format].name);
		check(got == wanted, name);
	}
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 4, 4);

	/* Unlike sizes, and a storage made again while attached. */
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, depth);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 8, 4);
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, depth);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS, "unlike sizes are incomplete dimensions");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 4, 4);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "the same sizes again are complete");
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, NULL);

	/* A renderbuffer with no storage. */
	depth = keep(webgl_create_renderbuffer(context));
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, depth);
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, depth);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "a renderbuffer without storage is an incomplete attachment");
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, NULL);

	/* Textures of RGB and RGBA of every type, and not ALPHA, LUMINANCE or a level not made. */
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, texture);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "an RGBA texture");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGB, 4, 4, 0, GL_RGB, GL_UNSIGNED_BYTE, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "an RGB texture");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGB, 4, 4, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "a 565 texture");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "a 4444 texture");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_ALPHA, 4, 4, 0, GL_ALPHA, GL_UNSIGNED_BYTE, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "an ALPHA texture");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_LUMINANCE, 4, 4, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "a LUMINANCE texture");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "a texture of no width");
	texture = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	give_texture(context, texture);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "a texture without a level");

	/* A face of a cube map needs every face. */
	cube = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	for (face = 0U; face < 5U; face++)
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X, cube, 0);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "a cube map with a face missing");
	webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE, "a whole cube map's face");
	expect(context, GL_NO_ERROR, "the completeness checks left no error");

	/* Depth with no colour is for OpenGL ES to say; it is not an error. */
	give_texture(context, NULL);
	depth = renderbuffer_make(context, GL_DEPTH_COMPONENT16, 4, 4);
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, depth);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_COMPLETE || got == GL_FRAMEBUFFER_UNSUPPORTED, "depth alone");

	page_close(&page);
}

/* Two of the depth places at once are refused, and the one left after one goes works again. */
static void
test_conflicts(
	struct gpu_share *share)
{
	static const GLenum points[3] = { GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT, GL_DEPTH_STENCIL_ATTACHMENT };
	static const GLenum kinds[3] = { GL_DEPTH_COMPONENT16, GL_STENCIL_INDEX8, GL_DEPTH_STENCIL };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *colour;
	struct webgl_object *first;
	struct webgl_object *second;
	char name[160];
	unsigned one;
	unsigned two;
	unsigned way;
	GLenum got;
	int error;
	int right;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	program_make(context);
	(void)framebuffer_make(context);
	colour = renderbuffer_make(context, GL_RGBA4, LARGE, LARGE);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, colour);

	/* Each pair of places, the second one taken away by delete or by NULL. */
	for (one = 0U; one < 3U; one++) {
		for (two = 0U; two < 3U; two++) {
			if (one == two)
				continue;
			for (way = 0U; way < 2U; way++) {
				first = renderbuffer_make(context, kinds[one], LARGE, LARGE);
				give_renderbuffer(context, points[one], first);
				second = renderbuffer_make(context, kinds[two], LARGE, LARGE);
				give_renderbuffer(context, points[two], second);
				got = status_of(context);
				snprintf(name, sizeof(name), "places %u and %u together are unsupported (%u)", one, two, way);
				check(got == GL_FRAMEBUFFER_UNSUPPORTED, name);
				if (way == 0U)
					webgl_delete_renderbuffer(context, second);
				else
					give_renderbuffer(context, points[two], NULL);
				got = status_of(context);
				snprintf(name, sizeof(name), "place %u alone is complete again (%u, %u)", one, two, way);
				check(got == GL_FRAMEBUFFER_COMPLETE, name);

				/* The first one is in OpenGL ES again: its test works. */
				webgl_disable(context, GL_DEPTH_TEST);
				webgl_disable(context, GL_STENCIL_TEST);
				webgl_clear_color(context, 0.0f, 0.0f, 0.0f, 0.0f);
				webgl_clear_depth(context, 1.0f);
				webgl_clear_stencil(context, 0);
				webgl_clear(context, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
				if (kinds[one] != GL_STENCIL_INDEX8) {
					webgl_enable(context, GL_DEPTH_TEST);
					webgl_depth_func(context, GL_LESS);
				}
				if (kinds[one] != GL_DEPTH_COMPONENT16) {
					webgl_enable(context, GL_STENCIL_TEST);
					webgl_stencil_func(context, GL_EQUAL, 0, 0xffU);
					webgl_stencil_op(context, GL_KEEP, GL_KEEP, GL_INCR);
				}
				paint(context, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
				paint(context, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
				right = area_is(LARGE, 0U, 255U, 0U, 255U);
				snprintf(name, sizeof(name), "place %u's buffer is used again (%u, %u)", one, two, way);
				check(right, name);
				webgl_disable(context, GL_DEPTH_TEST);
				webgl_disable(context, GL_STENCIL_TEST);
				give_renderbuffer(context, points[one], NULL);
				forget(first);
				forget(second);
			}
		}
	}
	expect(context, GL_NO_ERROR, "the conflicts left no error");

	page_close(&page);
}

/* A clear and a draw into what is not complete do nothing but record the error. */
static void
test_incomplete_draws(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *colour;
	int error;
	int right;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	program_make(context);

	/* Blue in the drawing buffer. */
	webgl_clear_color(context, 0.0f, 0.0f, 1.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	(void)framebuffer_make(context);
	webgl_clear_color(context, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	expect(context, GL_INVALID_FRAMEBUFFER_OPERATION, "clear with nothing attached");
	paint(context, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_INVALID_FRAMEBUFFER_OPERATION, "draw with nothing attached");

	/* A renderbuffer of no pixels, and one of the wrong format. */
	colour = renderbuffer_make(context, GL_RGBA4, 0, 0);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, colour);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	expect(context, GL_INVALID_FRAMEBUFFER_OPERATION, "clear of an incomplete attachment");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 4, 4);
	paint(context, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_INVALID_FRAMEBUFFER_OPERATION, "draw into an incomplete attachment");

	/* The drawing buffer is as it was. */
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	right = pixel_is(0, 0, 0U, 0U, 255U, 255U);
	if (right)
		right = pixel_is((GLint)SIDE - 1, (GLint)SIDE - 1, 0U, 0U, 255U, 255U);
	check(right, "the drawing buffer is not written");

	page_close(&page);
}

/* The refusals of the calls, as framebuffer-test and object-attachment pages ask them. */
static void
test_checks(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *texture;
	struct webgl_object *cube;
	struct webgl_object *renderbuffer;
	struct webgl_object *unbound;
	struct webgl_value value;
	GLenum got;
	int is;
	int error;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	renderbuffer = renderbuffer_make(context, GL_RGBA4, 4, 4);

	/* The drawing buffer takes nothing and answers nothing. */
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
	expect(context, GL_INVALID_OPERATION, "an attachment of the drawing buffer is not asked");
	give_texture(context, texture);
	expect(context, GL_INVALID_OPERATION, "no texture on the drawing buffer");
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, NULL);
	expect(context, GL_INVALID_OPERATION, "nothing taken from the drawing buffer");
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
	expect(context, GL_INVALID_OPERATION, "no renderbuffer on the drawing buffer");

	/* A framebuffer is one once bound. */
	framebuffer = keep(webgl_create_framebuffer(context));
	is = webgl_is_framebuffer(context, framebuffer);
	check(framebuffer != NULL && !is, "a new framebuffer is not one yet");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	is = webgl_is_framebuffer(context, framebuffer);
	check(is, "a bound framebuffer is one");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
	check(value.kind == WEBGL_VALUE_UINT && value.as.unsigneds[0] == GL_NONE, "nothing attached is NONE");
	(void)attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
	expect(context, GL_INVALID_ENUM, "nothing has no name");
	(void)attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL);
	expect(context, GL_INVALID_ENUM, "nothing has no level");

	/* WebGL 2's names are refused. */
	(void)webgl_check_framebuffer_status(context, READ_FRAMEBUFFER_NAME);
	expect(context, GL_INVALID_ENUM, "checkFramebufferStatus of READ_FRAMEBUFFER");
	got = webgl_check_framebuffer_status(context, READ_FRAMEBUFFER_NAME);
	check(got == 0U, "and it answers 0");
	(void)webgl_get_error(context);
	webgl_bind_framebuffer(context, READ_FRAMEBUFFER_NAME, framebuffer);
	expect(context, GL_INVALID_ENUM, "bindFramebuffer of READ_FRAMEBUFFER");
	webgl_framebuffer_texture_2d(context, READ_FRAMEBUFFER_NAME, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	expect(context, GL_INVALID_ENUM, "framebufferTexture2D of READ_FRAMEBUFFER");
	webgl_framebuffer_renderbuffer(context, READ_FRAMEBUFFER_NAME, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	expect(context, GL_INVALID_ENUM, "framebufferRenderbuffer of READ_FRAMEBUFFER");
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + 1U, GL_TEXTURE_2D, texture, 0);
	expect(context, GL_INVALID_ENUM, "COLOR_ATTACHMENT1 for a texture");
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0 + 1U, renderbuffer);
	expect(context, GL_INVALID_ENUM, "COLOR_ATTACHMENT1 for a renderbuffer");

	/* The level and the textarget. */
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 1);
	expect(context, GL_INVALID_VALUE, "level 1");
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP, texture, 0);
	expect(context, GL_INVALID_ENUM, "textarget that is no image");
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X, texture, 0);
	expect(context, GL_INVALID_OPERATION, "a face for a 2D texture");
	cube = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	give_texture(context, cube);
	expect(context, GL_INVALID_OPERATION, "TEXTURE_2D for a cube map");
	unbound = keep(webgl_create_texture(context));
	give_texture(context, unbound);
	expect(context, GL_INVALID_OPERATION, "a texture never bound");
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP, NULL, 7);
	expect(context, GL_NO_ERROR, "NULL does not look at textarget and level");

	/* A renderbuffer never bound, and the other target of the call. */
	unbound = keep(webgl_create_renderbuffer(context));
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, unbound);
	expect(context, GL_INVALID_OPERATION, "a renderbuffer never bound");
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, unbound);
	expect(context, GL_INVALID_OPERATION, "a renderbuffer never bound at depth");
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER, renderbuffer);
	expect(context, GL_INVALID_ENUM, "a renderbuffertarget that is not RENDERBUFFER");

	/* Attached and emptied. */
	give_texture(context, texture);
	give_texture(context, NULL);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, NULL);
	expect(context, GL_NO_ERROR, "attach and detach");
	(void)attachment_answer(context, GL_COLOR_ATTACHMENT0, COLOR_ENCODING_NAME);
	expect(context, GL_INVALID_ENUM, "COLOR_ENCODING is not asked");

	/* A deleted framebuffer goes back to the drawing buffer. */
	webgl_delete_framebuffer(context, framebuffer);
	is = webgl_is_framebuffer(context, framebuffer);
	check(context->bindings.framebuffer == NULL && !is, "a deleted framebuffer is not bound");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	expect(context, GL_INVALID_OPERATION, "a deleted framebuffer is not bound again");
	webgl_delete_framebuffer(context, framebuffer);
	expect(context, GL_NO_ERROR, "deleting it again says nothing");

	page_close(&page);
}

/* What a deleted texture or renderbuffer keeps in the framebuffers not in use. */
static void
test_lifetime(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *first;
	struct webgl_object *second;
	struct webgl_object *texture;
	struct webgl_object *renderbuffer;
	struct webgl_value value;
	GLuint name;
	GLenum got;
	uint64_t bytes;
	int error;
	int right;
	int is;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;

	/* A texture in a framebuffer not in use: the picture stays. */
	first = framebuffer_make(context);
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, texture);
	webgl_clear_color(context, 0.0f, 1.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	name = texture->name;
	webgl_delete_texture(context, texture);
	bytes = webgl_object_bytes(texture);
	is = webgl_is_texture(context, texture);
	check(!is && texture->name == name && bytes == WEBGL_IMAGE_LEAST, "a deleted texture attached keeps its name and bytes");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, first);
	got = status_of(context);
	right = area_is(4, 0U, 255U, 0U, 255U);
	check(got == GL_FRAMEBUFFER_COMPLETE && right, "its picture stays in the framebuffer");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
	check(value.kind == WEBGL_VALUE_OBJECT && value.as.object == texture, "the framebuffer still names it");
	webgl_clear_color(context, 0.0f, 0.0f, 1.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = area_is(4, 0U, 0U, 255U, 255U);
	check(right, "and it can be drawn into");
	expect(context, GL_NO_ERROR, "no error so far");
	webgl_delete_framebuffer(context, first);
	bytes = webgl_object_bytes(texture);
	check(texture->name == 0U && bytes == 0U, "the framebuffer's delete lets the texture go");
	(void)webgl_context_begin(context);
	right = glIsTexture(name) == GL_FALSE;
	check(right, "and OpenGL ES's texture is deleted");

	/* A renderbuffer, taken from the framebuffer in use when deleted there. */
	first = framebuffer_make(context);
	second = framebuffer_make(context);
	renderbuffer = renderbuffer_make(context, GL_RGBA4, 4, 4);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, first);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
	webgl_clear_color(context, 0.0f, 1.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	name = renderbuffer->name;
	webgl_delete_renderbuffer(context, renderbuffer);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT, "the framebuffer in use lets a deleted renderbuffer go");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
	check(value.as.unsigneds[0] == GL_NONE, "its type is NONE");
	bytes = webgl_object_bytes(renderbuffer);
	check(bytes == WEBGL_IMAGE_LEAST, "the other framebuffer keeps its bytes");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, second);
	got = status_of(context);
	right = area_is(4, 0U, 255U, 0U, 255U);
	check(got == GL_FRAMEBUFFER_COMPLETE && right, "the other framebuffer keeps the picture");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
	check(value.as.object == renderbuffer, "the other framebuffer names it");
	webgl_delete_framebuffer(context, second);
	bytes = webgl_object_bytes(renderbuffer);
	(void)webgl_context_begin(context);
	right = glIsRenderbuffer(name) == GL_FALSE;
	check(bytes == 0U && right, "the last framebuffer lets the renderbuffer go");

	/* Deleted while in the framebuffer in use alone: gone at once. */
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, first);
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, texture);
	webgl_delete_texture(context, texture);
	got = status_of(context);
	bytes = webgl_object_bytes(texture);
	check(got == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT && bytes == 0U && texture->name == 0U, "a texture deleted out of the framebuffer in use");
	expect(context, GL_NO_ERROR, "the lifetimes left no error");

	page_close(&page);
}

/* The wrapper gone before the framebuffer, a framebuffer gone by itself, and the context gone first. */
static void
test_lifetime_orders(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *renderbuffer;
	struct webgl_object *texture;
	struct webgl_object *held_framebuffer;
	struct webgl_object *held_renderbuffer;
	unsigned index;
	GLuint name;
	int error;
	int right;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;

	/* A deleted renderbuffer whose wrapper went: the framebuffer alone holds it. */
	framebuffer = framebuffer_make(context);
	renderbuffer = renderbuffer_make(context, GL_RGBA4, 4, 4);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
	webgl_clear_color(context, 0.0f, 1.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	webgl_delete_renderbuffer(context, renderbuffer);
	name = renderbuffer->name;
	forget(renderbuffer);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	right = area_is(4, 0U, 255U, 0U, 255U);
	check(right, "the framebuffer keeps the picture without the wrapper");

	/* The framebuffer's wrapper goes while unbound: what it held goes too. */
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	forget(framebuffer);
	(void)webgl_context_begin(context);
	right = glIsRenderbuffer(name) == GL_FALSE;
	check(right, "a collected framebuffer lets its renderbuffer's name go");

	/* A framebuffer with a texture not deleted: the texture stays one. */
	framebuffer = framebuffer_make(context);
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, texture);
	webgl_delete_framebuffer(context, framebuffer);
	right = webgl_is_texture(context, texture);
	check(right, "a texture outlives the framebuffer it was in");

	/* The context ends while the framebuffer holds things and the wrappers live. */
	held_framebuffer = webgl_create_framebuffer(context);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, held_framebuffer);
	held_renderbuffer = webgl_create_renderbuffer(context);
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, held_renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 4, 4);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, held_renderbuffer);
	webgl_delete_renderbuffer(context, held_renderbuffer);
	for (index = 0U; index < made_count; index++)
		webgl_object_drop(made[index]);
	made_count = 0U;
	webgl_context_destroy(page.context);
	check(webgl_object_bytes(held_renderbuffer) == 0U, "a context that ended keeps nothing");
	webgl_object_drop(held_framebuffer);
	webgl_object_drop(held_renderbuffer);
	webgl_session_close(page.session);
}

/* The page's framebuffer has the page's tests and alpha, the drawing buffer the rules of its attributes. */
static void
test_state(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *colour;
	struct webgl_object *depth;
	int error;
	int right;

	error = page_open(share, &page, 0, 0, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	program_make(context);
	framebuffer = framebuffer_make(context);
	colour = renderbuffer_make(context, GL_RGBA4, LARGE, LARGE);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, colour);
	depth = renderbuffer_make(context, GL_DEPTH_COMPONENT16, LARGE, LARGE);
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, depth);
	webgl_enable(context, GL_DEPTH_TEST);
	webgl_depth_func(context, GL_LESS);

	/* In the framebuffer the depth test works and alpha is written. */
	webgl_clear_color(context, 0.0f, 0.0f, 0.0f, 0.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	right = area_is(LARGE, 0U, 0U, 0U, 0U);
	check(right, "the page's clear writes its alpha in its framebuffer");
	paint(context, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f);
	paint(context, 1.0f, 0.0f, 0.0f, 1.0f, 0.5f);
	right = area_is(LARGE, 0U, 255U, 0U, 0U);
	check(right, "the depth test and the alpha are the page's in its framebuffer");

	/* Back in the drawing buffer (no depth, no alpha) the old rules hold again. */
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = pixel_is(0, 0, 0U, 0U, 0U, 255U);
	check(right, "the drawing buffer's clear keeps alpha 1");
	paint(context, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f);
	paint(context, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f);
	right = pixel_is(0, 0, 255U, 0U, 0U, 255U);
	check(right, "the drawing buffer has no depth test and writes no alpha");

	/* And the framebuffer's again. */
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	webgl_clear(context, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	paint(context, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
	paint(context, 1.0f, 0.0f, 0.0f, 1.0f, 0.5f);
	right = area_is(LARGE, 0U, 0U, 255U, 0U);
	check(right, "the framebuffer's rules again");
	expect(context, GL_NO_ERROR, "the states left no error");

	page_close(&page);
}

/* A present, a resize and the clear a present leaves keep the page's framebuffer bound. */
static void
test_present(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *renderbuffer;
	struct paint_shared_image *image;
	struct webgl_value value;
	int error;
	int right;
	unsigned preserve;

	for (preserve = 0U; preserve < 2U; preserve++) {
		error = page_open(share, &page, 1, 1, 1, (int)preserve);
		if (error != 0)
			return;
		context = page.context;

		/* Something in the drawing buffer, then the page's framebuffer, green. */
		webgl_clear_color(context, 0.0f, 0.0f, 1.0f, 1.0f);
		webgl_clear(context, GL_COLOR_BUFFER_BIT);
		framebuffer = framebuffer_make(context);
		renderbuffer = renderbuffer_make(context, GL_RGBA4, 4, 4);
		give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
		webgl_clear_color(context, 0.0f, 1.0f, 0.0f, 1.0f);
		webgl_clear(context, GL_COLOR_BUFFER_BIT);

		/* The picture is of the drawing buffer. */
		image = NULL;
		error = webgl_context_present(context, &image);
		check(error == 0, "a present with the page's framebuffer bound");
		if (error == 0)
			paint_shared_image_drop(image);
		webgl_get_parameter(context, GL_FRAMEBUFFER_BINDING, &value);
		check(value.as.object == framebuffer, "the present keeps the binding");
		(void)webgl_context_begin(context);
		right = area_is(4, 0U, 255U, 0U, 255U);
		check(right, "and the picture of the framebuffer");

		/* A resize. */
		error = webgl_context_resize(context, 16U, 16U);
		check(error == 0, "a resize");
		(void)webgl_context_begin(context);
		right = area_is(4, 0U, 255U, 0U, 255U);
		check(right && context->bindings.framebuffer == framebuffer, "the resize keeps the binding");
		webgl_get_parameter(context, GL_RENDERBUFFER_BINDING, &value);
		check(value.as.object == renderbuffer, "and the renderbuffer's");
		expect(context, GL_NO_ERROR, "no error after them");

		/* Draws into the framebuffer make no picture. */
		image = NULL;
		error = webgl_context_present(context, &image);
		check(error == EALREADY, "the framebuffer's draws make no picture");

		page_close(&page);
	}
}

/* The bits of what is drawn to, and the answers of the attachments. */
static void
test_queries(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *renderbuffer;
	struct webgl_object *texture;
	struct webgl_object *cube;
	struct webgl_value value;
	struct webgl_bytes none;
	const struct format *format;
	GLenum point;
	char name[160];
	unsigned index;
	unsigned part;
	unsigned face;
	int error;
	int right;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	memset(&none, 0, sizeof(none));

	/* The drawing buffer's. */
	check(bits_of(context, GL_RED_BITS) == 8 && bits_of(context, GL_ALPHA_BITS) == 8 &&
	      bits_of(context, GL_DEPTH_BITS) == 24 && bits_of(context, GL_STENCIL_BITS) == 8, "the drawing buffer's bits");

	/* Nothing attached: nothing of any part, no samples. */
	framebuffer = framebuffer_make(context);
	check(bits_of(context, GL_RED_BITS) == 0 && bits_of(context, GL_DEPTH_BITS) == 0 &&
	      bits_of(context, GL_STENCIL_BITS) == 0 && bits_of(context, GL_SAMPLES) == 0 &&
	      bits_of(context, GL_SAMPLE_BUFFERS) == 0, "an empty framebuffer has no bits");

	/* Each format in its place. */
	for (index = 0U; index < sizeof(formats) / sizeof(formats[0]); index++) {
		format = &formats[index];
		point = GL_COLOR_ATTACHMENT0;
		if (format->format == GL_DEPTH_COMPONENT16)
			point = GL_DEPTH_ATTACHMENT;
		if (format->format == GL_STENCIL_INDEX8)
			point = GL_STENCIL_ATTACHMENT;
		if (format->format == GL_DEPTH_STENCIL)
			point = GL_DEPTH_STENCIL_ATTACHMENT;
		renderbuffer = renderbuffer_make(context, format->format, 4, 4);
		give_renderbuffer(context, point, renderbuffer);
		right = 1;
		for (part = 0U; part < 6U; part++) {
			if (bits_of(context, GL_RED_BITS + part) != format->bits[part])
				right = 0;
		}
		snprintf(name, sizeof(name), "the framebuffer's bits with %s", format->name);
		check(right, name);
		value = attachment_answer(context, point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
		snprintf(name, sizeof(name), "%s attached is a RENDERBUFFER", format->name);
		check(value.as.unsigneds[0] == GL_RENDERBUFFER, name);
		(void)attachment_answer(context, point, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL);
		snprintf(name, sizeof(name), "%s has no level", format->name);
		expect(context, GL_INVALID_ENUM, name);
		give_renderbuffer(context, point, NULL);
	}

	/* A texture's bits are its type's. */
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, texture);
	check(bits_of(context, GL_RED_BITS) == 8 && bits_of(context, GL_ALPHA_BITS) == 8, "RGBA bytes are 8 bits");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGB, 4, 4, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, &none);
	check(bits_of(context, GL_GREEN_BITS) == 6 && bits_of(context, GL_ALPHA_BITS) == 0, "565 bits");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, &none);
	check(bits_of(context, GL_BLUE_BITS) == 5 && bits_of(context, GL_ALPHA_BITS) == 1, "5551 bits");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
	check(value.as.unsigneds[0] == GL_TEXTURE, "a texture attached is a TEXTURE");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME);
	check(value.as.object == texture, "its name is the texture");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL);
	check(value.kind == WEBGL_VALUE_INT && value.as.integers[0] == 0, "its level is 0");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE);
	check(value.as.unsigneds[0] == 0U, "a 2D texture's face is 0");

	/* A face of a cube map is told. */
	cube = keep(webgl_create_texture(context));
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	for (face = 0U; face < 6U; face++)
		webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, cube, 0);
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE);
	check(value.as.unsigneds[0] == GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, "a cube map's face");
	webgl_get_parameter(context, GL_FRAMEBUFFER_BINDING, &value);
	check(value.as.object == framebuffer, "the framebuffer is what is bound");
	expect(context, GL_NO_ERROR, "the queries left no error");

	page_close(&page);
}

/* A lost context does nothing, and checkFramebufferStatus says UNSUPPORTED. */
static void
test_lost(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *renderbuffer;
	struct webgl_object *made_renderbuffer;
	struct webgl_object *made_framebuffer;
	struct webgl_value value;
	GLenum got;
	int is;
	int error;

	error = page_open(share, &page, 1, 1, 1, 1);
	if (error != 0)
		return;
	context = page.context;
	framebuffer = framebuffer_make(context);
	renderbuffer = renderbuffer_make(context, GL_RGBA4, 4, 4);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);

	/* The device goes. */
	webgl_session_lose(context->session);
	got = status_of(context);
	check(got == GL_FRAMEBUFFER_UNSUPPORTED, "a lost context's framebuffer is unsupported");
	is = webgl_is_framebuffer(context, framebuffer);
	check(!is, "a lost context has no framebuffers");
	webgl_get_framebuffer_attachment_parameter(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &value);
	check(value.kind == WEBGL_VALUE_NULL, "and answers nothing");
	webgl_delete_framebuffer(context, framebuffer);
	webgl_delete_renderbuffer(context, renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 4, 4);
	made_renderbuffer = webgl_create_renderbuffer(context);
	made_framebuffer = webgl_create_framebuffer(context);
	check(made_renderbuffer != NULL && made_framebuffer != NULL, "a lost context makes objects");
	is = 1;
	if (made_renderbuffer != NULL && made_framebuffer != NULL)
		is = webgl_is_renderbuffer(context, made_renderbuffer) || webgl_is_framebuffer(context, made_framebuffer);
	check(!is, "which are no objects of the context");
	webgl_object_drop(made_renderbuffer);
	webgl_object_drop(made_framebuffer);

	page_close(&page);
}

/* Floats and half floats as targets: what each extension brings, what is complete, the component type and the values. */
static void
test_float_targets(
	struct gpu_share *share)
{
	static const GLenum others[3] = { GL_RGB, GL_ALPHA, GL_LUMINANCE };
	static const GLenum types[2] = { GL_FLOAT, GL_HALF_FLOAT_OES };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *renderbuffer;
	struct webgl_object *texture;
	struct webgl_object *depth;
	struct webgl_value value;
	GLenum status;
	unsigned index;
	unsigned kind;
	uint64_t held;
	int offered;
	int right;
	int is;
	int error;

	error = page_open(share, &page, 1, 0, 0, 1);
	if (error != 0)
		return;
	context = page.context;

	/* Lavapipe draws into floats and halves and blends into them. */
	offered = webgl_extension_offered(context, WEBGL_EXT_COLOR_FLOAT) &&
		webgl_extension_offered(context, WEBGL_EXT_COLOR_HALF_FLOAT) &&
		webgl_extension_offered(context, WEBGL_EXT_FLOAT_BLEND);
	check(offered, "the context has the three float target extensions");
	check(!context->color_float && !context->color_half_float && !context->float_blend, "none of them on unasked");

	/* Before they are on, the formats and the question are none. */
	renderbuffer = renderbuffer_make(context, GL_RGBA4, 4, 4);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA32F, 4, 4);
	expect(context, GL_INVALID_ENUM, "RGBA32F before its extension");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA16F, 4, 4);
	expect(context, GL_INVALID_ENUM, "RGBA16F before its extension");
	(void)framebuffer_make(context);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, renderbuffer);
	is = component_of(context);
	check(is == -1, "no component type before an extension");
	expect(context, GL_INVALID_ENUM, "which is an invalid enum");

	/* Half float textures bring drawing into halves alone. */
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	check(context->color_half_float && !context->color_float, "OES_texture_half_float brings half targets");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA32F, 4, 4);
	expect(context, GL_INVALID_ENUM, "RGBA32F still waits");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGB16F, 4, 4);
	expect(context, GL_INVALID_ENUM, "RGB16F is never a renderbuffer");
	held = webgl_memory_held();
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA16F, 64, 64);
	expect(context, GL_NO_ERROR, "a RGBA16F renderbuffer");
	check(webgl_memory_held() - held == (64U * 64U * 8U) - WEBGL_IMAGE_LEAST, "counted at 8 bytes a pixel");
	is = renderbuffer_answer(context, GL_RENDERBUFFER_RED_SIZE) == 16 && renderbuffer_answer(context, GL_RENDERBUFFER_ALPHA_SIZE) == 16;
	check(is, "with 16 bits a part");
	status = status_of(context);
	check(status == GL_FRAMEBUFFER_COMPLETE, "drawn into");
	is = component_of(context);
	check(is == GL_FLOAT, "of the FLOAT component type");
	check(bits_of(context, GL_GREEN_BITS) == 16, "of 16 bits");

	/* Float textures bring drawing into floats, and blending into them. */
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	check(context->color_float && context->float_blend, "OES_texture_float brings float targets and blending");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGB32F, 4, 4);
	expect(context, GL_INVALID_ENUM, "RGB32F is never a renderbuffer");
	held = webgl_memory_held();
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA32F, 64, 64);
	expect(context, GL_NO_ERROR, "a RGBA32F renderbuffer");
	check(webgl_memory_held() - held == 64U * 64U * 8U, "counted at 16 bytes a pixel");
	check(renderbuffer_answer(context, GL_RENDERBUFFER_GREEN_SIZE) == 32, "with 32 bits a part");
	check(renderbuffer_answer(context, GL_RENDERBUFFER_INTERNAL_FORMAT) == GL_RGBA32F, "and its format");
	status = status_of(context);
	check(status == GL_FRAMEBUFFER_COMPLETE, "drawn into too");
	is = component_of(context);
	check(is == GL_FLOAT && bits_of(context, GL_BLUE_BITS) == 32, "FLOAT of 32 bits");
	expect(context, GL_NO_ERROR, "the questions record nothing");

	/* A clear keeps values past 0..1, and they read back as floats. */
	webgl_clear_color(context, 2.0f, -1.0f, 0.5f, 3.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = float_is(context, 2.0f, -1.0f, 0.5f, 3.0f);
	check(right, "a float target keeps the clear colour as given");
	expect(context, GL_NO_ERROR, "and it reads without an error");
	check(read_type_of(context) == GL_FLOAT, "the implementation's read type is FLOAT");
	webgl_get_parameter(context, GL_IMPLEMENTATION_COLOR_READ_FORMAT, &value);
	check(value.as.unsigneds[0] == GL_RGBA, "of RGBA");

	/* An incomplete one has neither a read format nor a read type. */
	depth = renderbuffer_make(context, GL_DEPTH_COMPONENT16, 2, 2);
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, depth);
	webgl_get_parameter(context, GL_IMPLEMENTATION_COLOR_READ_FORMAT, &value);
	check(value.kind == WEBGL_VALUE_NULL, "an incomplete float framebuffer has no read format");
	expect(context, GL_INVALID_OPERATION, "which is an invalid operation");
	webgl_get_parameter(context, GL_IMPLEMENTATION_COLOR_READ_TYPE, &value);
	check(value.kind == WEBGL_VALUE_NULL, "and no read type");
	expect(context, GL_INVALID_OPERATION, "an invalid operation too");
	give_renderbuffer(context, GL_DEPTH_ATTACHMENT, NULL);

	/* Fixed colours answer UNSIGNED_NORMALIZED; depth and stencil have no one type; nothing attached has none. */
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGB565, 8, 8);
	is = component_of(context);
	check(is == GL_UNSIGNED_NORMALIZED, "RGB565 is UNSIGNED_NORMALIZED");
	check(read_type_of(context) == GL_UNSIGNED_BYTE, "read as bytes");
	webgl_framebuffer_renderbuffer(context, GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, renderbuffer);
	value = attachment_answer(context, GL_DEPTH_STENCIL_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE);
	check(value.count == 0U, "DEPTH_STENCIL has no component type");
	expect(context, GL_INVALID_OPERATION, "which is an invalid operation");
	give_renderbuffer(context, GL_DEPTH_STENCIL_ATTACHMENT, NULL);
	give_renderbuffer(context, GL_COLOR_ATTACHMENT0, NULL);
	is = component_of(context);
	expect(context, GL_INVALID_ENUM, "nothing attached has no component type");

	/* RGBA textures of floats and halves are drawn into, other formats are not. */
	for (kind = 0U; kind < 2U; kind++) {
		texture = texture_make(context, 4, 4, GL_RGBA, types[kind]);
		give_texture(context, texture);
		status = status_of(context);
		check(status == GL_FRAMEBUFFER_COMPLETE, "an RGBA texture of floats or halves is drawn into");
		is = component_of(context);
		check(is == GL_FLOAT, "of the FLOAT component type");
		for (index = 0U; index < 3U; index++) {
			texture = texture_make(context, 4, 4, others[index], types[kind]);
			give_texture(context, texture);
			status = status_of(context);
			check(status == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "RGB, ALPHA and LUMINANCE floats are not");
		}
	}
	texture = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, texture);
	is = component_of(context);
	check(is == GL_UNSIGNED_NORMALIZED, "a byte texture is UNSIGNED_NORMALIZED");
	expect(context, GL_NO_ERROR, "the textures record nothing");
	page_close(&page);
}

/* Blending into 32-bit floats needs EXT_float_blend; halves and bytes take it without. */
static void
test_float_blend(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *texture;
	struct webgl_object *half;
	int right;
	int error;

	error = page_open(share, &page, 1, 0, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	program_make(context);

	/* A float target blends with the extension: 1 and 2 added. */
	texture = texture_make(context, 4, 4, GL_RGBA, GL_FLOAT);
	framebuffer = framebuffer_make(context);
	give_texture(context, texture);
	webgl_clear_color(context, 1.0f, 1.0f, 1.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	webgl_enable(context, GL_BLEND);
	webgl_blend_func(context, GL_ONE, GL_ONE);
	paint(context, 2.0f, 2.0f, 2.0f, 2.0f, 0.0f);
	right = float_is(context, 3.0f, 3.0f, 3.0f, 3.0f);
	check(right, "a float target blends values past 1");
	expect(context, GL_NO_ERROR, "without an error");

	/* Without it, a draw that blends is refused, whatever it writes. */
	context->float_blend = 0;
	paint(context, 2.0f, 2.0f, 2.0f, 2.0f, 0.0f);
	expect(context, GL_INVALID_OPERATION, "blending into floats without the extension");
	webgl_color_mask(context, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	paint(context, 2.0f, 2.0f, 2.0f, 2.0f, 0.0f);
	expect(context, GL_INVALID_OPERATION, "also with the colour masked");
	webgl_color_mask(context, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	right = float_is(context, 3.0f, 3.0f, 3.0f, 3.0f);
	check(right, "the refused draws left the target");
	webgl_disable(context, GL_BLEND);
	paint(context, 0.5f, 0.5f, 0.5f, 0.5f, 0.0f);
	expect(context, GL_NO_ERROR, "without blending floats are drawn");

	/* Halves and bytes blend without it. */
	webgl_enable(context, GL_BLEND);
	half = texture_make(context, 4, 4, GL_RGBA, GL_HALF_FLOAT_OES);
	give_texture(context, half);
	paint(context, 0.5f, 0.5f, 0.5f, 0.5f, 0.0f);
	expect(context, GL_NO_ERROR, "halves blend without the extension");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	paint(context, 0.5f, 0.5f, 0.5f, 0.5f, 0.0f);
	expect(context, GL_NO_ERROR, "and the drawing buffer");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	page_close(&page);
}

/* The component type of the colour point, -1 for none. */
static GLint
component_of(
	struct webgl_context *context)
{
	struct webgl_value value;

	value = attachment_answer(context, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE);
	if (value.kind != WEBGL_VALUE_UINT || value.count != 1U)
		return -1;

	/* Succeeded: the type. */
	return (GLint)value.as.unsigneds[0];
}

/* The implementation's read type, -1 for none. */
static GLint
read_type_of(
	struct webgl_context *context)
{
	struct webgl_value value;

	webgl_get_parameter(context, GL_IMPLEMENTATION_COLOR_READ_TYPE, &value);
	if (value.kind != WEBGL_VALUE_UINT)
		return -1;

	/* Succeeded: the type. */
	return (GLint)value.as.unsigneds[0];
}

/* Whether the first pixel of what is bound to read, taken as floats, is a colour. */
static int
float_is(
	struct webgl_context *context,
	float red,
	float green,
	float blue,
	float alpha)
{
	float got[4];

	/* The one pixel, as floats. */
	memset(got, 0, sizeof(got));
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, got, sizeof(got), GL_FLOAT);
	if (got[0] != red || got[1] != green || got[2] != blue || got[3] != alpha) {
		printf("floats %g %g %g %g\n", got[0], got[1], got[2], got[3]);
		return 0;
	}

	/* Succeeded: it is. */
	return 1;
}

/* Which place a depth texture completes, what its bits are, and what deleting one does (WEBGL_depth_texture). */
static void
test_depth_textures(
	struct gpu_share *share)
{
	static const struct {
		const char *name;
		GLenum format;
		GLenum type;
		GLenum point;
		GLint depth;
		GLint stencil;
	} kinds[3] = {
		{ "DEPTH_COMPONENT shorts", GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, GL_DEPTH_ATTACHMENT, 16, 0 },
		{ "DEPTH_COMPONENT integers", GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, GL_DEPTH_ATTACHMENT, 24, 0 },
		{ "DEPTH_STENCIL", GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, GL_DEPTH_STENCIL_ATTACHMENT, 24, 8 }
	};
	static const GLenum points[4] = { GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT, GL_DEPTH_STENCIL_ATTACHMENT };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_object *colour;
	struct webgl_object *framebuffer;
	struct webgl_value value;
	char name[160];
	GLenum status;
	unsigned kind;
	unsigned point;
	int error;

	error = page_open(share, &page, 1, 0, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_DEPTH_TEXTURE);
	framebuffer = framebuffer_make(context);

	for (kind = 0U; kind < 3U; kind++) {
		texture = texture_make(context, 4, 4, kinds[kind].format, kinds[kind].type);
		for (point = 0U; point < 4U; point++) {
			webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, points[point], GL_TEXTURE_2D, texture, 0);
			snprintf(name, sizeof(name), "%s at point %u records nothing", kinds[kind].name, point);
			expect(context, GL_NO_ERROR, name);
			status = status_of(context);
			snprintf(name, sizeof(name), "%s at point %u", kinds[kind].name, point);
			if (points[point] == kinds[kind].point)
				check(status == GL_FRAMEBUFFER_COMPLETE, name);
			else
				check(status == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, name);
			if (points[point] != kinds[kind].point) {
				webgl_clear(context, GL_DEPTH_BUFFER_BIT);
				snprintf(name, sizeof(name), "%s at point %u takes no clear", kinds[kind].name, point);
				expect(context, GL_INVALID_FRAMEBUFFER_OPERATION, name);
			}
			webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, points[point], GL_TEXTURE_2D, NULL, 0);
		}

		/* In its place: its bits, and it is a texture there. */
		webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, kinds[kind].point, GL_TEXTURE_2D, texture, 0);
		snprintf(name, sizeof(name), "%s bits %d and %d", kinds[kind].name, kinds[kind].depth, kinds[kind].stencil);
		check(bits_of(context, GL_DEPTH_BITS) == kinds[kind].depth &&
		      bits_of(context, GL_STENCIL_BITS) == kinds[kind].stencil &&
		      bits_of(context, GL_RED_BITS) == 0, name);
		value = attachment_answer(context, kinds[kind].point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
		snprintf(name, sizeof(name), "%s is a TEXTURE there", kinds[kind].name);
		check(value.as.unsigneds[0] == GL_TEXTURE, name);

		/* With a colour of the same size too, and the delete empties its place. */
		colour = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
		give_texture(context, colour);
		status = status_of(context);
		snprintf(name, sizeof(name), "%s with a colour is complete", kinds[kind].name);
		check(status == GL_FRAMEBUFFER_COMPLETE, name);
		webgl_delete_texture(context, texture);
		value = attachment_answer(context, kinds[kind].point, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
		snprintf(name, sizeof(name), "a deleted %s leaves its place", kinds[kind].name);
		check(value.as.unsigneds[0] == GL_NONE && bits_of(context, GL_DEPTH_BITS) == 0, name);
		give_texture(context, NULL);
		snprintf(name, sizeof(name), "%s: the framebuffer records nothing", kinds[kind].name);
		expect(context, GL_NO_ERROR, name);
	}
	check(framebuffer != NULL, "the framebuffer was made");
	page_close(&page);
}

/* Links the triangle's vertex shader with a fragment shader, uses it and takes the places of its uniforms. */
static void
program_use(
	struct webgl_context *context,
	const char *source)
{
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_value value;

	/* The places of the last program go first. */
	if (colour_place != NULL)
		webgl_uniform_location_free(colour_place);
	if (depth_place != NULL)
		webgl_uniform_location_free(depth_place);

	/* The program, with the extension the context has on. */
	vertex = keep(webgl_create_shader(context, GL_VERTEX_SHADER));
	webgl_shader_source(context, vertex, quad_vertex, strlen(quad_vertex));
	webgl_compile_shader(context, vertex);
	fragment = keep(webgl_create_shader(context, GL_FRAGMENT_SHADER));
	webgl_shader_source(context, fragment, source, strlen(source));
	webgl_compile_shader(context, fragment);
	program = keep(webgl_create_program(context));
	webgl_attach_shader(context, program, vertex);
	webgl_attach_shader(context, program, fragment);
	webgl_bind_attrib_location(context, program, 0U, "position");
	webgl_link_program(context, program);
	webgl_get_program_parameter(context, program, GL_LINK_STATUS, &value);
	check(value.as.integers[0] == 1, "a program of draw buffers links");
	webgl_use_program(context, program);
	colour_place = webgl_get_uniform_location(context, program, "colour");
	depth_place = webgl_get_uniform_location(context, program, "depth");
}

/* Whether a texture's first pixel is a colour (with alpha 1), read through a framebuffer of its own; the framebuffer in use stays. */
static int
texture_is(
	struct webgl_context *context,
	struct webgl_object *texture,
	unsigned red,
	unsigned green,
	unsigned blue)
{
	struct webgl_object *held;
	struct webgl_object *reader;
	int right;

	held = context->bindings.framebuffer;
	reader = framebuffer_make(context);
	give_texture(context, texture);
	right = pixel_is(0, 0, red, green, blue, 255U);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, held);
	webgl_delete_framebuffer(context, reader);

	/* Succeeded: what was read. */
	return right;
}

/* drawBuffersWEBGL with a list of two. */
static void
draw_buffers_two(
	struct webgl_context *context,
	GLenum first,
	GLenum second)
{
	GLenum list[2];

	list[0] = first;
	list[1] = second;
	webgl_draw_buffers(context, "drawBuffersWEBGL", list, 2);
}

/* What getParameter gives of a draw buffer. */
static GLint
draw_buffer_of(
	struct webgl_context *context,
	unsigned index)
{
	struct webgl_value value;

	webgl_get_parameter(context, GL_DRAW_BUFFER0 + index, &value);

	/* Succeeded: the answer. */
	return (GLint)value.as.unsigneds[0];
}

/* WEBGL_draw_buffers on framebuffers of the page's: places, completeness, clears, draws and reads. */
static void
test_draw_buffers(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *first;
	struct webgl_object *second;
	struct webgl_object *wide;
	struct webgl_object *floats;
	struct webgl_value value;
	GLenum list[16];
	GLint most;
	unsigned char bytes[4];
	unsigned index;
	int offered;
	int right;
	int error;

	error = page_open(share, &page, 1, 0, 0, 1);
	if (error != 0)
		return;
	context = page.context;
	program_make(context);
	offered = webgl_extension_offered(context, WEBGL_EXT_DRAW_BUFFERS);
	check(offered, "lavapipe offers draw buffers");
	if (!offered) {
		page_close(&page);
		return;
	}

	/* Before the extension there are neither the points nor the names. */
	framebuffer = framebuffer_make(context);
	first = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + 1U, GL_TEXTURE_2D, first, 0);
	expect(context, GL_INVALID_ENUM, "no second colour point before the extension");
	webgl_get_parameter(context, GL_MAX_DRAW_BUFFERS, &value);
	expect(context, GL_INVALID_ENUM, "no count of draw buffers before the extension");
	webgl_get_parameter(context, GL_DRAW_BUFFER0, &value);
	expect(context, GL_INVALID_ENUM, "no draw buffer name before the extension");

	/* With it: at least four of each. */
	webgl_extension_enable(context, WEBGL_EXT_DRAW_BUFFERS);
	webgl_get_parameter(context, GL_MAX_DRAW_BUFFERS, &value);
	most = value.as.integers[0];
	check(most >= 4 && most <= 8, "four to eight draw buffers");
	webgl_get_parameter(context, GL_MAX_COLOR_ATTACHMENTS, &value);
	check(value.as.integers[0] == most, "as many colour attachments");
	webgl_get_parameter(context, GL_DRAW_BUFFER0 + (GLenum)most, &value);
	expect(context, GL_INVALID_ENUM, "no name past the last draw buffer");

	/* A new framebuffer writes its first colour alone, and draw buffer i takes its own colour or none. */
	check(draw_buffer_of(context, 0U) == GL_COLOR_ATTACHMENT0, "draw buffer 0 starts on its colour");
	check(draw_buffer_of(context, 1U) == GL_NONE, "draw buffer 1 starts off");
	list[0] = GL_BACK;
	webgl_draw_buffers(context, "drawBuffersWEBGL", list, 1);
	expect(context, GL_INVALID_OPERATION, "BACK is not a framebuffer's");
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0 + 1U, GL_COLOR_ATTACHMENT0);
	expect(context, GL_INVALID_OPERATION, "colours out of order");
	for (index = 0U; index < 16U; index++)
		list[index] = GL_NONE;
	webgl_draw_buffers(context, "drawBuffersWEBGL", list, most + 1);
	expect(context, GL_INVALID_VALUE, "more draw buffers than there are");
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1U);
	expect(context, GL_NO_ERROR, "both colours chosen");
	check(draw_buffer_of(context, 1U) == GL_COLOR_ATTACHMENT0 + 1, "draw buffer 1 reads back");

	/* Two colours attached: complete, and each is asked about. */
	second = texture_make(context, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	give_texture(context, first);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + 1U, GL_TEXTURE_2D, second, 0);
	expect(context, GL_NO_ERROR, "a second colour attaches");
	check(status_of(context) == GL_FRAMEBUFFER_COMPLETE, "two colours are complete");
	value = attachment_answer(context, GL_COLOR_ATTACHMENT0 + 1U, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE);
	check(value.as.unsigneds[0] == GL_TEXTURE, "the second colour is a texture");

	/* A clear reaches every colour chosen, through the colour mask. */
	webgl_clear_color(context, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = texture_is(context, first, 255U, 0U, 0U);
	check(right, "the clear reached colour 0");
	right = texture_is(context, second, 255U, 0U, 0U);
	check(right, "the clear reached colour 1");
	draw_buffers_two(context, GL_NONE, GL_COLOR_ATTACHMENT0 + 1U);
	webgl_clear_color(context, 0.0f, 0.0f, 1.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = texture_is(context, first, 255U, 0U, 0U);
	check(right, "NONE kept colour 0 from the clear");
	right = texture_is(context, second, 0U, 0U, 255U);
	check(right, "colour 1 was cleared alone");

	/* A draw writes each output into its colour, and NONE nothing. */
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1U);
	program_use(context, two_fragment);
	paint(context, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_NO_ERROR, "a draw of two outputs");
	right = texture_is(context, first, 0U, 255U, 0U);
	check(right, "output 0 in colour 0");
	right = texture_is(context, second, 255U, 0U, 0U);
	check(right, "output 1 in colour 1");
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0, GL_NONE);
	paint(context, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f);
	right = texture_is(context, first, 0U, 0U, 255U);
	check(right, "colour 0 is drawn with colour 1 off");
	right = texture_is(context, second, 255U, 0U, 0U);
	check(right, "NONE kept colour 1 from the draw");

	/* A colour written that the shader has no output for is refused, unless every channel is masked. */
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1U);
	program_use(context, quad_fragment);
	paint(context, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_INVALID_OPERATION, "gl_FragColor without the extension writes colour 0 alone");
	webgl_color_mask(context, GL_FALSE, GL_TRUE, GL_FALSE, GL_FALSE);
	paint(context, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_INVALID_OPERATION, "a channel masked changes nothing");
	webgl_color_mask(context, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	paint(context, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_NO_ERROR, "every channel masked draws nothing and no error");
	webgl_color_mask(context, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	right = texture_is(context, first, 0U, 0U, 255U);
	check(right, "the refused draws wrote nothing");
	draw_buffers_two(context, GL_NONE, GL_NONE);
	paint(context, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_NO_ERROR, "no colour chosen asks no output");

	/* The broadcast writes gl_FragColor into every colour. */
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1U);
	program_use(context, broadcast_fragment);
	paint(context, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f);
	expect(context, GL_NO_ERROR, "the broadcast");
	right = texture_is(context, first, 255U, 255U, 0U);
	check(right, "the broadcast reached colour 0");
	right = texture_is(context, second, 255U, 255U, 0U);
	check(right, "the broadcast reached colour 1");

	/* A texture drawn into at any colour is not sampled. */
	program_use(context, sampling_fragment);
	webgl_bind_texture(context, GL_TEXTURE_2D, second);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	paint(context, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
	expect(context, GL_INVALID_OPERATION, "colour 1's texture is not sampled");
	webgl_bind_texture(context, GL_TEXTURE_2D, NULL);

	/* The reads take colour 0, and without it there is nothing to read. */
	program_use(context, two_fragment);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, NULL, 0);
	check(status_of(context) == GL_FRAMEBUFFER_COMPLETE, "colour 1 alone is complete");
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes, sizeof(bytes), GL_UNSIGNED_BYTE);
	expect(context, GL_INVALID_OPERATION, "nothing to read without colour 0");
	webgl_bind_texture(context, GL_TEXTURE_2D, first);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 1, 1, 0);
	expect(context, GL_INVALID_OPERATION, "nothing to copy without colour 0");
	webgl_bind_texture(context, GL_TEXTURE_2D, NULL);
	paint(context, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f);
	expect(context, GL_NO_ERROR, "a draw with colour 1 alone attached");
	right = texture_is(context, second, 0U, 255U, 0U);
	check(right, "output 1 in the only colour");

	/* One image in two colours, and colours of two sizes. */
	give_texture(context, second);
	check(status_of(context) == GL_FRAMEBUFFER_UNSUPPORTED, "one image in two colours is unsupported");
	give_texture(context, first);
	wide = texture_make(context, 8, 4, GL_RGBA, GL_UNSIGNED_BYTE);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + 1U, GL_TEXTURE_2D, wide, 0);
	check(status_of(context) == GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS, "colours of two sizes");

	/* A float colour written blends only with EXT_float_blend. */
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	context->float_blend = 0;
	floats = texture_make(context, 4, 4, GL_RGBA, GL_FLOAT);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + 1U, GL_TEXTURE_2D, floats, 0);
	webgl_enable(context, GL_BLEND);
	paint(context, 0.5f, 0.5f, 0.5f, 0.5f, 0.0f);
	expect(context, GL_INVALID_OPERATION, "a float colour written does not blend");
	draw_buffers_two(context, GL_COLOR_ATTACHMENT0, GL_NONE);
	paint(context, 0.5f, 0.5f, 0.5f, 0.5f, 0.0f);
	expect(context, GL_NO_ERROR, "a float colour not written blends nothing");
	webgl_disable(context, GL_BLEND);

	/* Deleting the framebuffer leaves the drawing buffer's BACK. */
	webgl_delete_framebuffer(context, framebuffer);
	check(draw_buffer_of(context, 0U) == GL_BACK, "the drawing buffer's BACK after the delete");
	page_close(&page);
}

/* drawBuffersWEBGL of the drawing buffer: BACK or NONE, which the layer's own clears do not obey. */
static void
test_draw_buffers_back(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct paint_shared_image *image;
	GLenum list[2];
	int right;
	int error;

	error = page_open(share, &page, 1, 0, 0, 0);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_DRAW_BUFFERS);
	check(draw_buffer_of(context, 0U) == GL_BACK, "the drawing buffer writes BACK");
	check(draw_buffer_of(context, 1U) == GL_NONE, "and no second one");

	/* The drawing buffer takes one, BACK or NONE. */
	webgl_draw_buffers(context, "drawBuffersWEBGL", NULL, 0);
	expect(context, GL_INVALID_OPERATION, "an empty list");
	draw_buffers_two(context, GL_NONE, GL_NONE);
	expect(context, GL_INVALID_OPERATION, "two of the drawing buffer's");
	list[0] = GL_COLOR_ATTACHMENT0;
	webgl_draw_buffers(context, "drawBuffersWEBGL", list, 1);
	expect(context, GL_INVALID_OPERATION, "a colour attachment is not the drawing buffer's");

	/* NONE keeps a clear off. */
	webgl_clear_color(context, 1.0f, 1.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	list[0] = GL_NONE;
	webgl_draw_buffers(context, "drawBuffersWEBGL", list, 1);
	expect(context, GL_NO_ERROR, "NONE of the drawing buffer");
	check(draw_buffer_of(context, 0U) == GL_NONE, "NONE reads back");
	webgl_clear_color(context, 1.0f, 0.0f, 1.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = pixel_is(0, 0, 255U, 255U, 0U, 255U);
	check(right, "NONE kept the drawing buffer");

	/* The picture given to the page is cleared after, NONE or not. */
	error = webgl_context_present(context, &image);
	check(error == 0, "a picture");
	if (error == 0)
		paint_shared_image_drop(image);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = pixel_is(0, 0, 0U, 0U, 0U, 0U);
	check(right, "the presented buffer was cleared with NONE set");

	/* A new size is cleared and keeps the page's NONE. */
	error = webgl_context_resize(context, SIDE * 2U, SIDE);
	check(error == 0, "a resize");
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = pixel_is(0, 0, 0U, 0U, 0U, 0U);
	check(right, "the new buffer keeps NONE");
	list[0] = GL_BACK;
	webgl_draw_buffers(context, "drawBuffersWEBGL", list, 1);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	right = pixel_is(0, 0, 255U, 0U, 255U, 255U);
	check(right, "BACK writes again");
	expect(context, GL_NO_ERROR, "no error at the end");
	page_close(&page);
}
