/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the textures of WebGL's layer
 * (userland/desktop/libbrowser/webgl/), with zedBSD's EGL and OpenGL ES over
 * the host's Vulkan (lavapipe).  Pictures are uploaded, drawn over a quad
 * whose pixels stand one for one for the texels, and read back with
 * glReadPixels; what each pixel should hold is worked out here from the rules
 * of WebGL 1 and of OpenGL ES's formats, and of the extensions of float and
 * half float textures and of depth textures.  A Vulkan instance of its own
 * stands for the page's renderer, to make the maker of shared images.  Built
 * and run by webgl-texture-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "paint/shared-image.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of a canvas. */
#define SIDE			8U

/* The sides of the pictures the content checks upload. */
#define WIDE			2
#define HIGH			3

/* The most bytes a picture of the content checks takes, rows aligned to eight. */
#define PICTURE_BYTES		(8U * HIGH)

/* The values GLSL ES has no name for here. */
#define TEXTURE_MIN_LOD		0x813AU
#define WRONG_CLAMP		0x2900
#define BIG_SIZE		0x7fffffff

/* One canvas under test. */
struct page {
	struct webgl_session *session;
	struct webgl_context *context;
};

/* One format and type the content checks go through. */
struct combination {
	const char *name;
	GLenum format;
	GLenum type;
	int texel;
};

/* The eight pairs of format and type of WebGL 1. */
static const struct combination combinations[] = {
	{ "ALPHA bytes", GL_ALPHA, GL_UNSIGNED_BYTE, 1 },
	{ "LUMINANCE bytes", GL_LUMINANCE, GL_UNSIGNED_BYTE, 1 },
	{ "LUMINANCE_ALPHA bytes", GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 2 },
	{ "RGB bytes", GL_RGB, GL_UNSIGNED_BYTE, 3 },
	{ "RGBA bytes", GL_RGBA, GL_UNSIGNED_BYTE, 4 },
	{ "RGB 565", GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2 },
	{ "RGBA 4444", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 2 },
	{ "RGBA 5551", GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 2 }
};

/* The half floats of the values the float cases use. */
#define HALF_0_25	0x3400U
#define HALF_0_5	0x3800U
#define HALF_0_75	0x3A00U
#define HALF_1		0x3C00U
#define HALF_2		0x4000U

/* The checks that failed. */
static unsigned failures;

/* The objects the case made, whose holds end with its page as a garbage-collected wrapper's would. */
static struct webgl_object *made[256];
static unsigned made_count;

/* A position that fills the canvas, and the place in the texture of each pixel. */
static const char *const quad_vertex =
	"attribute vec2 position;\n"
	"varying vec2 place;\n"
	"void main() { place = position * 0.5 + 0.5; gl_Position = vec4(position, 0.0, 1.0); }\n";
/* The same, the texture's values scaled, so that those past 1 show. */
static const char *const scaled_fragment =
	"precision highp float;\n"
	"varying vec2 place;\n"
	"uniform sampler2D picture;\n"
	"uniform float scale;\n"
	"void main() { gl_FragColor = texture2D(picture, place) * scale; }\n";
static const char *const quad_fragment =
	"precision mediump float;\n"
	"varying vec2 place;\n"
	"uniform sampler2D picture;\n"
	"void main() { gl_FragColor = texture2D(picture, place); }\n";

/* A triangle over the whole canvas. */
static const float triangle[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

static void check(int passed, const char *name);
static struct webgl_object *keep(struct webgl_object *object);
static int page_open(struct gpu_share *share, struct page *page);
static void page_close(struct page *page);
static void expect(struct webgl_context *context, GLenum wanted, const char *name);
static struct webgl_object *texture_make(struct webgl_context *context, GLenum target);
static struct webgl_bytes bytes_of(const void *data, size_t count, GLenum element);
static struct webgl_bytes bytes_none(void);
static void upload(struct webgl_context *context, GLenum target, GLint level, GLsizei width, GLsizei height, GLenum format, GLenum type, const struct webgl_bytes *bytes);
static void nearest(struct webgl_context *context, GLenum target);
static struct webgl_object *quad_make(struct webgl_context *context);
static void quad_draw(struct webgl_context *context, GLsizei width, GLsizei height, unsigned char *pixels);
static int pixels_near(const unsigned char *got, const unsigned char *wanted, unsigned count, int far);
static void solid(unsigned char *pixels, unsigned count, unsigned char red, unsigned char green, unsigned char blue, unsigned char alpha);
static unsigned source_channel(int x, int y, unsigned channel);
static unsigned alpha_value(int x, int y);
static void picture_fill(const struct combination *combination, int alignment, unsigned char *data, size_t *count);
static void picture_expect(const struct combination *combination, int flip, int premultiply, unsigned char *wanted);
static unsigned scaled(unsigned colour, unsigned alpha, unsigned largest);
static void test_kinds(struct gpu_share *share);
static void test_parameters(struct gpu_share *share);
static void test_anisotropy(struct gpu_share *share);
static void test_checks_image(struct gpu_share *share);
static void test_checks_sub(struct gpu_share *share);
static void test_contents(struct gpu_share *share);
static void test_null(struct gpu_share *share);
static void test_sub(struct gpu_share *share);
static void test_mipmap(struct gpu_share *share);
static void test_bytes(struct gpu_share *share);
static void test_present(struct gpu_share *share);
static struct webgl_object *scaled_make(struct webgl_context *context, float scale);
static void float_draw(struct webgl_context *context, GLsizei height, unsigned char *got);
static void test_float_checks(struct gpu_share *share);
static void test_float_values(struct gpu_share *share);
static void test_float_unpack(struct gpu_share *share);
static void test_pictures(struct gpu_share *share);
static void test_float_linear(struct gpu_share *share);
static void test_depth_checks(struct gpu_share *share);
static void test_depth_values(struct gpu_share *share);
static void depth_clear(struct webgl_context *context);
static void depth_expect(struct webgl_context *context, const char *name);
static GLint filter_of_gles(GLenum parameter);
static GLint filter_of_page(struct webgl_context *context, GLenum parameter);
static void test_lost(struct gpu_share *share);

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
	test_kinds(share);
	test_parameters(share);
	test_anisotropy(share);
	test_checks_image(share);
	test_checks_sub(share);
	test_contents(share);
	test_null(share);
	test_sub(share);
	test_mipmap(share);
	test_bytes(share);
	test_present(share);
	test_float_checks(share);
	test_float_values(share);
	test_float_unpack(share);
	test_pictures(share);
	test_float_linear(share);
	test_depth_checks(share);
	test_depth_values(share);
	test_lost(share);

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

/* A session and a context of WebGL 1, begun.  0 or an errno value. */
static int
page_open(
	struct gpu_share *share,
	struct page *page)
{
	struct webgl_attributes wanted;
	int error;

	/* A buffer that keeps its picture, with alpha. */
	memset(page, 0, sizeof(*page));
	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = 1;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = 1;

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

/* A texture bound to a target of the active unit. */
static struct webgl_object *
texture_make(
	struct webgl_context *context,
	GLenum target)
{
	struct webgl_object *texture;

	texture = keep(webgl_create_texture(context));
	webgl_bind_texture(context, target, texture);

	/* Succeeded: the texture. */
	return texture;
}

/* A view of the page's bytes. */
static struct webgl_bytes
bytes_of(
	const void *data,
	size_t count,
	GLenum element)
{
	struct webgl_bytes bytes;

	bytes.data = data;
	bytes.count = count;
	bytes.element = element;

	/* Succeeded: the view. */
	return bytes;
}

/* The page's null. */
static struct webgl_bytes
bytes_none(
	void)
{
	struct webgl_bytes bytes;

	bytes = bytes_of(NULL, 0U, 0U);

	/* Succeeded: no view. */
	return bytes;
}

/* texImage2D with the internal format equal to the format and no border. */
static void
upload(
	struct webgl_context *context,
	GLenum target,
	GLint level,
	GLsizei width,
	GLsizei height,
	GLenum format,
	GLenum type,
	const struct webgl_bytes *bytes)
{
	webgl_tex_image_2d(context, target, level, (GLint)format, width, height, 0, format, type, bytes);
}

/* Samples the texture bound to a target at its nearest texel, without mipmaps or wrapping. */
static void
nearest(
	struct webgl_context *context,
	GLenum target)
{
	webgl_tex_parameter(context, "texParameteri", target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	webgl_tex_parameter(context, "texParameteri", target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	webgl_tex_parameter(context, "texParameteri", target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

/* The program that shows a texture over the canvas, in use with its triangle; NULL when it did not link. */
static struct webgl_object *
quad_make(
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

	/* The triangle. */
	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, triangle, sizeof(triangle), GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(context, 0U);

	/* Succeeded: the program. */
	return program;
}

/* Draws the quad over a rectangle of the canvas and reads its pixels back, row 0 the bottom one. */
static void
quad_draw(
	struct webgl_context *context,
	GLsizei width,
	GLsizei height,
	unsigned char *pixels)
{
	/* Red first, so that a draw that drew nothing shows. */
	webgl_viewport(context, 0, 0, width, height);
	webgl_clear_color(context, 1.0f, 0.0f, 0.0f, 1.0f);
	webgl_clear(context, GL_COLOR_BUFFER_BIT);
	webgl_draw_arrays(context, GL_TRIANGLES, 0, 3);
	memset(pixels, 0x7f, (size_t)width * (size_t)height * 4U);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

/* Whether pixels are each within a step of those wanted; the first that is not is told. */
static int
pixels_near(
	const unsigned char *got,
	const unsigned char *wanted,
	unsigned count,
	int far)
{
	unsigned index;
	int apart;

	/* Each channel of each pixel. */
	for (index = 0U; index < count * 4U; index++) {
		apart = (int)got[index] - (int)wanted[index];
		if (apart < -far || apart > far) {
			printf("pixel %u channel %u is %u, wanted %u\n", index / 4U, index % 4U, got[index], wanted[index]);
			return 0;
		}
	}

	/* Succeeded: all near. */
	return 1;
}

/* Fills pixels with one colour. */
static void
solid(
	unsigned char *pixels,
	unsigned count,
	unsigned char red,
	unsigned char green,
	unsigned char blue,
	unsigned char alpha)
{
	unsigned index;

	/* Each pixel. */
	for (index = 0U; index < count; index++) {
		pixels[index * 4U + 0U] = red;
		pixels[index * 4U + 1U] = green;
		pixels[index * 4U + 2U] = blue;
		pixels[index * 4U + 3U] = alpha;
	}
}

/* A colour channel (0 to 2) of a texel of the pictures, of 8 bits. */
static unsigned
source_channel(
	int x,
	int y,
	unsigned channel)
{
	/* Succeeded: values that differ between texels and between channels. */
	return (unsigned)(x * 97 + y * 41 + (int)channel * 71 + 29) % 256U;
}

/* The alpha of a texel of the pictures, of 8 bits: none, half, full and between. */
static unsigned
alpha_value(
	int x,
	int y)
{
	static const unsigned alphas[HIGH][WIDE] = { { 255U, 128U }, { 0U, 200U }, { 64U, 255U } };

	/* Succeeded: the alpha of the place. */
	return alphas[y][x];
}

/* The bytes a page would give for a picture, its rows aligned, and how many there are. */
static void
picture_fill(
	const struct combination *combination,
	int alignment,
	unsigned char *data,
	size_t *count)
{
	unsigned char *texel;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned alpha;
	uint16_t packed;
	size_t row;
	size_t stride;
	int x;
	int y;

	/* The rows, each rounded up to the alignment except the last. */
	row = (size_t)(WIDE * combination->texel);
	stride = (row + (size_t)alignment - 1U) / (size_t)alignment * (size_t)alignment;
	memset(data, 0xee, PICTURE_BYTES);
	*count = stride * (size_t)(HIGH - 1) + row;

	/* Each texel in the layout of its type. */
	for (y = 0; y < HIGH; y++) {
		for (x = 0; x < WIDE; x++) {
			texel = data + (size_t)y * stride + (size_t)x * (size_t)combination->texel;
			red = source_channel(x, y, 0U);
			green = source_channel(x, y, 1U);
			blue = source_channel(x, y, 2U);
			alpha = alpha_value(x, y);
			packed = 0U;
			switch (combination->type) {
			case GL_UNSIGNED_SHORT_5_6_5:
				packed = (uint16_t)(((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3));
				break;
			case GL_UNSIGNED_SHORT_4_4_4_4:
				packed = (uint16_t)(((red >> 4) << 12) | ((green >> 4) << 8) | ((blue >> 4) << 4) | (alpha >> 4));
				break;
			case GL_UNSIGNED_SHORT_5_5_5_1:
				packed = (uint16_t)(((red >> 3) << 11) | ((green >> 3) << 6) | ((blue >> 3) << 1) | (alpha >> 7));
				break;
			default:
				break;
			}

			/* A packed texel is the page's short, one of bytes is its channels in order. */
			if (combination->type != GL_UNSIGNED_BYTE) {
				memcpy(texel, &packed, sizeof(packed));
				continue;
			}
			switch (combination->format) {
			case GL_ALPHA:
				texel[0] = (unsigned char)alpha;
				break;
			case GL_LUMINANCE:
				texel[0] = (unsigned char)red;
				break;
			case GL_LUMINANCE_ALPHA:
				texel[0] = (unsigned char)red;
				texel[1] = (unsigned char)alpha;
				break;
			case GL_RGB:
				texel[0] = (unsigned char)red;
				texel[1] = (unsigned char)green;
				texel[2] = (unsigned char)blue;
				break;
			default:
				texel[0] = (unsigned char)red;
				texel[1] = (unsigned char)green;
				texel[2] = (unsigned char)blue;
				texel[3] = (unsigned char)alpha;
				break;
			}
		}
	}
}

/*
 * What sampling a picture gives: the rows turned over when flip is set, the
 * colour multiplied by alpha when premultiply is set and the format has both,
 * a luminance read as red, green and blue, and an absent alpha read as 1.
 */
static void
picture_expect(
	const struct combination *combination,
	int flip,
	int premultiply,
	unsigned char *wanted)
{
	unsigned char *pixel;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned alpha;
	int x;
	int y;
	int row;

	/* Each pixel stands for the texel of the same place. */
	for (y = 0; y < HIGH; y++) {
		row = y;
		if (flip)
			row = HIGH - 1 - y;
		for (x = 0; x < WIDE; x++) {
			pixel = wanted + (size_t)(y * WIDE + x) * 4U;
			red = source_channel(x, row, 0U);
			green = source_channel(x, row, 1U);
			blue = source_channel(x, row, 2U);
			alpha = alpha_value(x, row);
			switch (combination->type) {
			case GL_UNSIGNED_SHORT_5_6_5:
				red = (red >> 3) * 255U / 31U;
				green = (green >> 2) * 255U / 63U;
				blue = (blue >> 3) * 255U / 31U;
				alpha = 255U;
				break;
			case GL_UNSIGNED_SHORT_4_4_4_4:
				red >>= 4;
				green >>= 4;
				blue >>= 4;
				alpha >>= 4;
				if (premultiply) {
					red = scaled(red, alpha, 15U);
					green = scaled(green, alpha, 15U);
					blue = scaled(blue, alpha, 15U);
				}
				red *= 17U;
				green *= 17U;
				blue *= 17U;
				alpha *= 17U;
				break;
			case GL_UNSIGNED_SHORT_5_5_5_1:
				red >>= 3;
				green >>= 3;
				blue >>= 3;
				alpha >>= 7;
				if (premultiply && alpha == 0U) {
					red = 0U;
					green = 0U;
					blue = 0U;
				}
				red = red * 255U / 31U;
				green = green * 255U / 31U;
				blue = blue * 255U / 31U;
				alpha *= 255U;
				break;
			default:
				if (combination->format == GL_ALPHA) {
					red = 0U;
					green = 0U;
					blue = 0U;
					break;
				}
				if (combination->format == GL_LUMINANCE || combination->format == GL_LUMINANCE_ALPHA) {
					green = red;
					blue = red;
				}
				if (combination->format == GL_LUMINANCE || combination->format == GL_RGB) {
					alpha = 255U;
				} else if (premultiply) {
					red = scaled(red, alpha, 255U);
					green = scaled(green, alpha, 255U);
					blue = scaled(blue, alpha, 255U);
				}
				break;
			}
			pixel[0] = (unsigned char)red;
			pixel[1] = (unsigned char)green;
			pixel[2] = (unsigned char)blue;
			pixel[3] = (unsigned char)alpha;
		}
	}
}

/* A colour multiplied by an alpha of the same range, to the nearest. */
static unsigned
scaled(
	unsigned colour,
	unsigned alpha,
	unsigned largest)
{
	/* Succeeded: the rounded product. */
	return (colour * alpha + largest / 2U) / largest;
}

/* Creation, binding, targets, deletion and the units. */
static void
test_kinds(
	struct gpu_share *share)
{
	struct page page;
	struct page other;
	struct webgl_object *texture;
	struct webgl_object *cube;
	struct webgl_object *foreign;
	struct webgl_context *context;
	struct webgl_value value;
	GLint units;
	GLint bound;
	int is;
	int error;
	unsigned unit;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;

	/* A new texture is not one until it is bound. */
	texture = keep(webgl_create_texture(context));
	is = webgl_is_texture(context, texture);
	check(texture != NULL && !is, "a new texture is not a texture yet");
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	is = webgl_is_texture(context, texture);
	check(is, "a bound texture is a texture");
	webgl_get_parameter(context, GL_TEXTURE_BINDING_2D, &value);
	check(value.as.object == texture, "the binding is told");
	expect(context, GL_NO_ERROR, "creating and binding records nothing");

	/* It keeps the target, and there are two of them. */
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, texture);
	expect(context, GL_INVALID_OPERATION, "a 2D texture cannot be a cube map");
	webgl_bind_texture(context, GL_TEXTURE_3D, texture);
	expect(context, GL_INVALID_ENUM, "there is no 3D target");

	/* A texture of another context is refused. */
	error = page_open(share, &other);
	if (error != 0)
		return;
	foreign = keep(webgl_create_texture(other.context));
	webgl_bind_texture(context, GL_TEXTURE_2D, foreign);
	expect(context, GL_INVALID_OPERATION, "a texture of another context cannot be bound");
	webgl_delete_texture(context, foreign);
	expect(context, GL_INVALID_OPERATION, "nor deleted");

	/* The units: from TEXTURE0 to the count, and nothing outside. */
	units = context->limits.combined_units;
	webgl_active_texture(context, GL_TEXTURE0 + (GLenum)units);
	expect(context, GL_INVALID_ENUM, "a unit past the last is refused");
	webgl_active_texture(context, GL_TEXTURE0 - 1U);
	expect(context, GL_INVALID_ENUM, "a unit before the first is refused");
	webgl_active_texture(context, GL_TEXTURE0 + (GLenum)units - 1U);
	expect(context, GL_NO_ERROR, "the last unit is taken");

	/* One texture on three units and a cube map on a fourth; deleted, every unit answers none. */
	cube = keep(webgl_create_texture(context));
	for (unit = 0U; unit < 3U; unit++) {
		webgl_active_texture(context, GL_TEXTURE0 + unit);
		webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	}
	webgl_active_texture(context, GL_TEXTURE3);
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	webgl_delete_texture(context, texture);
	webgl_delete_texture(context, cube);
	bound = 0;
	for (unit = 0U; unit < 4U; unit++) {
		webgl_active_texture(context, GL_TEXTURE0 + unit);
		webgl_get_parameter(context, GL_TEXTURE_BINDING_2D, &value);
		if (value.kind == WEBGL_VALUE_OBJECT && value.as.object != NULL)
			bound = 1;
		webgl_get_parameter(context, GL_TEXTURE_BINDING_CUBE_MAP, &value);
		if (value.kind == WEBGL_VALUE_OBJECT && value.as.object != NULL)
			bound = 1;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &units);
		if (units != 0)
			bound = 1;
	}
	check(!bound, "a deleted texture is on no unit, here or in OpenGL ES");
	expect(context, GL_NO_ERROR, "deleting records nothing");

	/* A deleted one is gone, and deleting it again does nothing. */
	is = webgl_is_texture(context, texture);
	check(!is, "a deleted texture is not a texture");
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	expect(context, GL_INVALID_OPERATION, "a deleted texture cannot be bound");
	webgl_delete_texture(context, texture);
	webgl_delete_texture(context, NULL);
	expect(context, GL_NO_ERROR, "deleting again, or nothing, records nothing");

	page_close(&other);
	page_close(&page);
}

/* The four parameters: their defaults, every value, and what is refused. */
static void
test_parameters(
	struct gpu_share *share)
{
	static const GLenum names[4] = { GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T };
	static const GLint defaults[4] = { GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT, GL_REPEAT };
	static const GLint minimums[6] = { GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR };
	static const GLint magnifications[2] = { GL_NEAREST, GL_LINEAR };
	static const GLint wraps[3] = { GL_REPEAT, GL_CLAMP_TO_EDGE, GL_MIRRORED_REPEAT };
	static const GLenum targets[2] = { GL_TEXTURE_2D, GL_TEXTURE_CUBE_MAP };
	const GLint *values;
	struct page page;
	struct webgl_context *context;
	struct webgl_value value;
	GLint kept;
	unsigned count;
	unsigned target;
	unsigned name;
	unsigned index;
	int same;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;

	/* Without a texture there is nothing to set or ask. */
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	expect(context, GL_INVALID_OPERATION, "texParameteri without a texture");
	webgl_get_tex_parameter(context, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &value);
	check(value.kind == WEBGL_VALUE_NULL, "getTexParameter without a texture gives nothing");
	expect(context, GL_INVALID_OPERATION, "getTexParameter without a texture");

	/* Each target's texture: defaults, then every value of every parameter. */
	for (target = 0U; target < 2U; target++) {
		texture_make(context, targets[target]);
		same = 1;
		for (name = 0U; name < 4U; name++) {
			webgl_get_tex_parameter(context, targets[target], names[name], &value);
			if (value.kind != WEBGL_VALUE_UINT || value.as.unsigneds[0] != (uint32_t)defaults[name])
				same = 0;
		}
		check(same, "the four defaults");
		same = 1;
		for (name = 0U; name < 4U; name++) {
			values = wraps;
			count = 3U;
			if (name == 0U) {
				values = minimums;
				count = 6U;
			} else if (name == 1U) {
				values = magnifications;
				count = 2U;
			}
			for (index = 0U; index < count; index++) {
				webgl_tex_parameter(context, "texParameteri", targets[target], names[name], values[index]);
				webgl_get_tex_parameter(context, targets[target], names[name], &value);
				glGetTexParameteriv(targets[target], names[name], &kept);
				if (value.as.unsigneds[0] != (uint32_t)values[index] || kept != values[index])
					same = 0;
			}
		}
		check(same, "every value of every parameter comes back, and reaches OpenGL ES");
		expect(context, GL_NO_ERROR, "the good values record nothing");

		/* What WebGL 1 does not have. */
		webgl_tex_parameter(context, "texParameteri", targets[target], TEXTURE_MIN_LOD, 0);
		expect(context, GL_INVALID_ENUM, "a pname of no parameter is refused");
		webgl_get_tex_parameter(context, targets[target], TEXTURE_MIN_LOD, &value);
		check(value.kind == WEBGL_VALUE_NULL, "and gives nothing");
		expect(context, GL_INVALID_ENUM, "and is refused when asked");
		webgl_tex_parameter(context, "texParameteri", targets[target], GL_TEXTURE_WRAP_T, WRONG_CLAMP);
		expect(context, GL_INVALID_ENUM, "a wrap of GL_CLAMP is refused");
		webgl_tex_parameter(context, "texParameterf", targets[target], GL_TEXTURE_MAG_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		expect(context, GL_INVALID_ENUM, "a mipmap filter cannot magnify");
		webgl_tex_parameter(context, "texParameteri", targets[target], GL_TEXTURE_MIN_FILTER, GL_REPEAT);
		expect(context, GL_INVALID_ENUM, "a wrap is no filter");
		webgl_get_tex_parameter(context, targets[target], GL_TEXTURE_WRAP_T, &value);
		check(value.as.unsigneds[0] == GL_MIRRORED_REPEAT, "a refused value changes nothing");
	}

	/* The targets of the parameters are the two, not a face or another. */
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_CUBE_MAP_POSITIVE_X, GL_TEXTURE_WRAP_S, GL_REPEAT);
	expect(context, GL_INVALID_ENUM, "a face is no target of a parameter");
	webgl_get_tex_parameter(context, 0x0DE0U, GL_TEXTURE_WRAP_S, &value);
	expect(context, GL_INVALID_ENUM, "nor is a 1D target");

	page_close(&page);
}

/* EXT_texture_filter_anisotropic's parameter: no name before the extension, a float kept by OpenGL ES after. */
static void
test_anisotropy(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	GLfloat number;
	GLfloat kept;
	int offered;
	int answered;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;

	/* Lavapipe filters anisotropically, so WebGL 1 has the extension. */
	offered = webgl_extension_offered(context, WEBGL_EXT_ANISOTROPIC);
	check(offered == 1, "the context has EXT_texture_filter_anisotropic");

	/* Before the page asks for it the name is no parameter. */
	texture_make(context, GL_TEXTURE_2D);
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_2D, 1.0f);
	expect(context, GL_INVALID_ENUM, "the anisotropy is not set before the extension");
	number = -1.0f;
	answered = webgl_get_tex_parameter_anisotropy(context, GL_TEXTURE_2D, &number);
	check(!answered, "nor asked");
	expect(context, GL_INVALID_ENUM, "and the question is refused");

	/* After it: 1 at first, a fraction kept, more than the device's most kept as given. */
	webgl_extension_enable(context, WEBGL_EXT_ANISOTROPIC);
	number = 0.0f;
	answered = webgl_get_tex_parameter_anisotropy(context, GL_TEXTURE_2D, &number);
	check(answered && number == 1.0f, "a new texture's anisotropy is 1");
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_2D, 1.5f);
	answered = webgl_get_tex_parameter_anisotropy(context, GL_TEXTURE_2D, &number);
	check(answered && number == 1.5f, "1.5 comes back as 1.5");
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_2D, 64.0f);
	kept = 0.0f;
	glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &kept);
	check(kept == 64.0f, "64 reaches OpenGL ES as given");
	expect(context, GL_NO_ERROR, "the good values record nothing");

	/* Less than one, and not a number, is refused and changes nothing. */
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_2D, 0.5f);
	expect(context, GL_INVALID_VALUE, "an anisotropy below 1 is refused");
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_2D, NAN);
	expect(context, GL_INVALID_VALUE, "so is a NaN");
	answered = webgl_get_tex_parameter_anisotropy(context, GL_TEXTURE_2D, &number);
	check(answered && number == 64.0f, "the value is the one before");

	/* The targets and the texture are checked as for any parameter. */
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_CUBE_MAP, 2.0f);
	expect(context, GL_INVALID_OPERATION, "no texture is bound to the cube map");
	webgl_tex_parameter_anisotropy(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 2.0f);
	expect(context, GL_INVALID_ENUM, "a face is no target of the anisotropy");

	page_close(&page);
}

/* What texImage2D refuses, and what it takes at the limits. */
static void
test_checks_image(
	struct gpu_share *share)
{
	static unsigned char data[64];
	static uint16_t shorts[32];
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes bytes;
	struct webgl_bytes none;
	GLint largest;
	GLint cube_largest;
	GLint levels;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	none = bytes_none();
	bytes = bytes_of(data, sizeof(data), GL_UNSIGNED_BYTE);
	largest = context->limits.texture_size;
	cube_largest = context->limits.cube_map_size;
	levels = webgl_texture_level_count(context, GL_TEXTURE_2D);

	/* The target, then the binding. */
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_OPERATION, "texImage2D without a texture");
	texture_make(context, GL_TEXTURE_2D);
	upload(context, GL_TEXTURE_CUBE_MAP, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_ENUM, "the cube map target is no image");
	upload(context, 0x8064U, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_ENUM, "a proxy target is no image");

	/* The format, the type and the internal format. */
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RED, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_ENUM, "RED is no format");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a sized internal format is refused");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_BYTE, &none);
	expect(context, GL_INVALID_ENUM, "BYTE is no type");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &none);
	expect(context, GL_INVALID_ENUM, "nor is FLOAT");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_OPERATION, "the format is the internal format");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_SHORT_5_6_5, &none);
	expect(context, GL_INVALID_OPERATION, "565 has no alpha");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGB, GL_UNSIGNED_SHORT_4_4_4_4, &none);
	expect(context, GL_INVALID_OPERATION, "4444 has alpha");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_LUMINANCE, GL_UNSIGNED_SHORT_5_5_5_1, &none);
	expect(context, GL_INVALID_OPERATION, "5551 is for RGBA");

	/* The level. */
	upload(context, GL_TEXTURE_2D, -1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a level below 0");
	upload(context, GL_TEXTURE_2D, levels, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a level past the last");
	upload(context, GL_TEXTURE_2D, levels - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "the last level");

	/* The size. */
	upload(context, GL_TEXTURE_2D, 0, largest, 1, GL_ALPHA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "a side at the limit");
	upload(context, GL_TEXTURE_2D, 0, largest + 1, 1, GL_ALPHA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a width past the limit");
	upload(context, GL_TEXTURE_2D, 0, 1, largest + 1, GL_ALPHA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a height past the limit");
	upload(context, GL_TEXTURE_2D, 1, largest / 2 + 1, 1, GL_ALPHA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "level 1 is half");
	upload(context, GL_TEXTURE_2D, 0, BIG_SIZE, BIG_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "the largest sizes of GLsizei");
	upload(context, GL_TEXTURE_2D, 0, -1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a negative width");
	upload(context, GL_TEXTURE_2D, 0, 1, -1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a negative height");
	upload(context, GL_TEXTURE_2D, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "an empty level");

	/* Sides of levels above 0 are powers of two, or nothing; level 0 may be any. */
	upload(context, GL_TEXTURE_2D, 0, 3, 5, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "level 0 may be any size");
	upload(context, GL_TEXTURE_2D, 1, 3, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "level 1 may not have a side of 3");
	upload(context, GL_TEXTURE_2D, 1, 2, 3, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "nor a height of 3");
	upload(context, GL_TEXTURE_2D, 1, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "an empty level above 0");

	/* The border. */
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a border is refused");

	/* The view: the type's element and enough bytes, rows aligned to 4. */
	bytes = bytes_of(data, 15U, GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "a view one byte short");
	bytes = bytes_of(data, 16U, GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_NO_ERROR, "a view just long enough");
	bytes = bytes_of(data, 13U, GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "the rows before the last are aligned");
	bytes = bytes_of(data, 14U, GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_NO_ERROR, "the last row is not");
	webgl_pixel_storei(context, GL_UNPACK_ALIGNMENT, 1);
	bytes = bytes_of(data, 12U, GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_NO_ERROR, "with alignment 1 the rows are tight");
	webgl_pixel_storei(context, GL_UNPACK_ALIGNMENT, 4);
	bytes = bytes_of(shorts, sizeof(shorts), GL_UNSIGNED_SHORT);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "shorts are not bytes");
	bytes = bytes_of(data, sizeof(data), GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, &bytes);
	expect(context, GL_INVALID_OPERATION, "bytes are not shorts");
	bytes = bytes_of(data, sizeof(data), GL_FLOAT);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "floats are not bytes");

	/* A cube map's faces. */
	texture_make(context, GL_TEXTURE_CUBE_MAP);
	upload(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, 2, 3, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a face is square");
	upload(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, cube_largest + 1, cube_largest + 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "a face past the limit");
	upload(context, GL_TEXTURE_CUBE_MAP_POSITIVE_Y, 0, 3, 3, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "a face of any side at level 0");

	/* No compressed format is offered. */
	webgl_compressed_refuse(context, "compressedTexImage2D", GL_TEXTURE_2D);
	expect(context, GL_INVALID_ENUM, "compressedTexImage2D has no format");
	webgl_compressed_refuse(context, "compressedTexSubImage2D", GL_TEXTURE_CUBE_MAP_POSITIVE_X);
	expect(context, GL_INVALID_ENUM, "nor has compressedTexSubImage2D");

	page_close(&page);
}

/* What texSubImage2D refuses. */
static void
test_checks_sub(
	struct gpu_share *share)
{
	static unsigned char data[64];
	static uint16_t shorts[32];
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes bytes;
	struct webgl_bytes wide;
	struct webgl_bytes none;
	GLint levels;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	none = bytes_none();
	bytes = bytes_of(data, sizeof(data), GL_UNSIGNED_BYTE);
	wide = bytes_of(shorts, sizeof(shorts), GL_UNSIGNED_SHORT);
	levels = webgl_texture_level_count(context, GL_TEXTURE_2D);

	/* The target, the binding and the level that is there. */
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "texSubImage2D without a texture");
	texture_make(context, GL_TEXTURE_2D);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_CUBE_MAP, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_ENUM, "the cube map target is no image");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "a level that has no image");
	upload(context, GL_TEXTURE_2D, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "a level to write into");

	/* The level, the place and the size. */
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, -1, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a level below 0");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, levels, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a level past the last");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, -1, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a negative x");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, -1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a negative y");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, -1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a negative width");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 3, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "past the right edge");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 3, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "past the top edge");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, BIG_SIZE, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a place that would wrap a sum of 32 bits");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 1, 1, BIG_SIZE, BIG_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_VALUE, "a size that would wrap a sum of 32 bits");

	/* The format and type of the level. */
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RED, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_ENUM, "RED is no format");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "not the level's format");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, &wide);
	expect(context, GL_INVALID_OPERATION, "not the level's type");

	/* The view. */
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "null pixels");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_VALUE, "null pixels of an empty rectangle");
	bytes = bytes_of(data, 3U, GL_UNSIGNED_BYTE);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_INVALID_OPERATION, "a view one byte short");
	bytes = bytes_of(data, 0U, GL_UNSIGNED_BYTE);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 4, 4, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	expect(context, GL_NO_ERROR, "an empty rectangle writes nothing");

	page_close(&page);
}

/* Every format and type, at every alignment, turned over or not and multiplied or not. */
static void
test_contents(
	struct gpu_share *share)
{
	static const int alignments[4] = { 1, 2, 4, 8 };
	unsigned char data[PICTURE_BYTES];
	unsigned char got[WIDE * HIGH * 4];
	unsigned char wanted[WIDE * HIGH * 4];
	char name[96];
	const struct combination *combination;
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes bytes;
	size_t count;
	GLenum element;
	unsigned index;
	unsigned align;
	int flip;
	int premultiply;
	int far;
	int held;
	int near;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	quad_make(context);
	texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);

	/* Each pair of format and type. */
	for (index = 0U; index < sizeof(combinations) / sizeof(combinations[0]); index++) {
		combination = &combinations[index];
		element = GL_UNSIGNED_BYTE;
		far = 1;
		if (combination->type != GL_UNSIGNED_BYTE) {
			element = GL_UNSIGNED_SHORT;
			far = 9;
		}
		held = 1;
		for (align = 0U; align < 4U; align++) {
			for (flip = 0; flip < 2; flip++) {
				for (premultiply = 0; premultiply < 2; premultiply++) {
					webgl_pixel_storei(context, GL_UNPACK_ALIGNMENT, alignments[align]);
					webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, flip);
					webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, premultiply);
					picture_fill(combination, alignments[align], data, &count);
					bytes = bytes_of(data, count, element);
					upload(context, GL_TEXTURE_2D, 0, WIDE, HIGH, combination->format, combination->type, &bytes);
					quad_draw(context, WIDE, HIGH, got);
					picture_expect(combination, flip, premultiply, wanted);
					near = pixels_near(got, wanted, (unsigned)(WIDE * HIGH), far);
					if (!near) {
						printf("alignment %d flip %d premultiply %d\n", alignments[align], flip, premultiply);
						held = 0;
					}
				}
			}
		}
		snprintf(name, sizeof(name), "the pictures of %s", combination->name);
		check(held, name);
	}
	expect(context, GL_NO_ERROR, "the pictures record nothing");

	page_close(&page);
}

/* A level given nothing is zeros: transparent black, or opaque black where the format has no alpha. */
static void
test_null(
	struct gpu_share *share)
{
	unsigned char got[WIDE * HIGH * 4];
	unsigned char wanted[WIDE * HIGH * 4];
	char name[96];
	const struct combination *combination;
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes none;
	unsigned char alpha;
	unsigned index;
	int flip;
	int near;
	int held;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	quad_make(context);
	texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);
	none = bytes_none();

	/* Each pair, with and without the rows turned over. */
	for (index = 0U; index < sizeof(combinations) / sizeof(combinations[0]); index++) {
		combination = &combinations[index];
		alpha = 0U;
		if (combination->format == GL_RGB || combination->format == GL_LUMINANCE)
			alpha = 255U;
		solid(wanted, (unsigned)(WIDE * HIGH), 0U, 0U, 0U, alpha);
		held = 1;
		for (flip = 0; flip < 2; flip++) {
			webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, flip);
			upload(context, GL_TEXTURE_2D, 0, WIDE, HIGH, combination->format, combination->type, &none);
			quad_draw(context, WIDE, HIGH, got);
			near = pixels_near(got, wanted, (unsigned)(WIDE * HIGH), 1);
			if (!near)
				held = 0;
		}
		snprintf(name, sizeof(name), "a level of %s given nothing is black", combination->name);
		check(held, name);
	}
	expect(context, GL_NO_ERROR, "giving nothing records nothing");

	page_close(&page);
}

/* A part of a level replaced, and what a failed upload leaves. */
static void
test_sub(
	struct gpu_share *share)
{
	unsigned char red[4 * 4 * 4];
	unsigned char part[2 * 2 * 4];
	unsigned char got[4 * 4 * 4];
	unsigned char wanted[4 * 4 * 4];
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes whole;
	struct webgl_bytes rectangle;
	struct webgl_bytes brief;
	int near;
	int error;
	int x;
	int y;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	quad_make(context);
	texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);

	/* A red level with a rectangle of green and blue rows written into it. */
	solid(red, 16U, 255U, 0U, 0U, 255U);
	solid(part, 2U, 0U, 255U, 0U, 255U);
	solid(part + 8U, 2U, 0U, 0U, 255U, 255U);
	whole = bytes_of(red, sizeof(red), GL_UNSIGNED_BYTE);
	rectangle = bytes_of(part, sizeof(part), GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &whole);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 1, 1, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &rectangle);
	memcpy(wanted, red, sizeof(wanted));
	for (x = 1; x < 3; x++) {
		solid(wanted + (size_t)(1 * 4 + x) * 4U, 1U, 0U, 255U, 0U, 255U);
		solid(wanted + (size_t)(2 * 4 + x) * 4U, 1U, 0U, 0U, 255U, 255U);
	}
	quad_draw(context, 4, 4, got);
	near = pixels_near(got, wanted, 16U, 1);
	check(near, "a rectangle of a level is replaced");

	/* Uploads that are refused leave what was there. */
	brief = bytes_of(part, 3U, GL_UNSIGNED_BYTE);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &brief);
	expect(context, GL_INVALID_OPERATION, "a short rectangle is refused");
	upload(context, GL_TEXTURE_2D, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &brief);
	expect(context, GL_INVALID_OPERATION, "a short level is refused");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, &rectangle);
	expect(context, GL_INVALID_OPERATION, "another format is refused");
	quad_draw(context, 4, 4, got);
	near = pixels_near(got, wanted, 16U, 1);
	check(near, "the refused uploads changed nothing");

	/* With the rows turned over, the rectangle's rows are turned over in it, and rows are aligned to 8. */
	webgl_pixel_storei(context, GL_UNPACK_ALIGNMENT, 8);
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 1);
	upload(context, GL_TEXTURE_2D, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &whole);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 1, 1, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &rectangle);
	for (x = 1; x < 3; x++) {
		solid(wanted + (size_t)(1 * 4 + x) * 4U, 1U, 0U, 0U, 255U, 255U);
		solid(wanted + (size_t)(2 * 4 + x) * 4U, 1U, 0U, 255U, 0U, 255U);
	}
	quad_draw(context, 4, 4, got);
	near = pixels_near(got, wanted, 16U, 1);
	check(near, "the rows of a rectangle turn over within it");

	/* With the colour multiplied by alpha, the rectangle's is too. */
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 0);
	webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 1);
	solid(part, 4U, 200U, 100U, 50U, 128U);
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &rectangle);
	for (y = 0; y < 2; y++)
		solid(wanted + (size_t)(y * 4) * 4U, 2U, 100U, 50U, 25U, 128U);
	quad_draw(context, 4, 4, got);
	near = pixels_near(got, wanted, 16U, 1);
	check(near, "the colour of a rectangle is multiplied by its alpha");
	expect(context, GL_NO_ERROR, "the good uploads record nothing");

	page_close(&page);
}

/* generateMipmap: what it takes, what it refuses and what it makes. */
static void
test_mipmap(
	struct gpu_share *share)
{
	static unsigned char data[4 * 4 * 4];
	unsigned char got[4];
	unsigned char wanted[4];
	struct page page;
	struct webgl_context *context;
	struct webgl_object *texture;
	const struct webgl_texture *made_texture;
	const struct webgl_texture_level *level;
	struct webgl_bytes bytes;
	struct webgl_bytes none;
	unsigned face;
	int near;
	int error;
	int x;
	int y;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	quad_make(context);
	none = bytes_none();

	/* The target and the binding. */
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_INVALID_OPERATION, "generateMipmap without a texture");
	webgl_generate_mipmap(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X);
	expect(context, GL_INVALID_ENUM, "a face is no target of generateMipmap");
	texture = texture_make(context, GL_TEXTURE_2D);
	made_texture = (const struct webgl_texture *)texture;

	/* A level 0 that will do. */
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_INVALID_OPERATION, "no level 0");
	upload(context, GL_TEXTURE_2D, 0, 3, 5, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_INVALID_OPERATION, "sides that are not powers of two");
	upload(context, GL_TEXTURE_2D, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_INVALID_OPERATION, "a size of nothing");

	/* Red on the left and blue on the right: the last level is their mean. */
	for (y = 0; y < 4; y++) {
		for (x = 0; x < 4; x++) {
			if (x < 2)
				solid(data + (size_t)(y * 4 + x) * 4U, 1U, 255U, 0U, 0U, 255U);
			else
				solid(data + (size_t)(y * 4 + x) * 4U, 1U, 0U, 0U, 255U, 255U);
		}
	}
	bytes = bytes_of(data, sizeof(data), GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_NO_ERROR, "a 4x4 texture makes its mipmaps");
	level = webgl_texture_level_find(made_texture, GL_TEXTURE_2D, 1);
	check(level != NULL && level->width == 2 && level->height == 2, "level 1 is in the table");
	level = webgl_texture_level_find(made_texture, GL_TEXTURE_2D, 2);
	check(level != NULL && level->width == 1 && level->height == 1 && level->format == GL_RGBA, "level 2 is in the table");
	level = webgl_texture_level_find(made_texture, GL_TEXTURE_2D, 3);
	check(level == NULL, "there is no level 3");
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	quad_draw(context, 1, 1, got);
	solid(wanted, 1U, 128U, 0U, 128U, 255U);
	near = pixels_near(got, wanted, 1U, 2);
	check(near, "the smallest level is the mean");

	/* Every face of a cube map, alike. */
	texture = texture_make(context, GL_TEXTURE_CUBE_MAP);
	made_texture = (const struct webgl_texture *)texture;
	for (face = 0U; face < 5U; face++)
		upload(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_generate_mipmap(context, GL_TEXTURE_CUBE_MAP);
	expect(context, GL_INVALID_OPERATION, "five faces are not enough");
	upload(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_generate_mipmap(context, GL_TEXTURE_CUBE_MAP);
	expect(context, GL_INVALID_OPERATION, "a face of another size");
	upload(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, &none);
	webgl_generate_mipmap(context, GL_TEXTURE_CUBE_MAP);
	expect(context, GL_INVALID_OPERATION, "a face of another format");
	upload(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_generate_mipmap(context, GL_TEXTURE_CUBE_MAP);
	expect(context, GL_NO_ERROR, "six faces that are alike");
	level = webgl_texture_level_find(made_texture, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 1);
	check(level != NULL && level->width == 1, "every face has its levels");

	page_close(&page);
}

/* What an object keeps outside the page's heap. */
static void
test_bytes(
	struct gpu_share *share)
{
	static unsigned char data[64 * 64 * 4];
	struct page page;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_object *buffer;
	struct webgl_bytes bytes;
	struct webgl_bytes none;
	uint64_t count;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	none = bytes_none();
	bytes = bytes_of(data, sizeof(data), GL_UNSIGNED_BYTE);

	/* Eight bytes a texel of every level made. */
	texture = texture_make(context, GL_TEXTURE_2D);
	count = webgl_object_bytes(texture);
	check(count == 0U, "a new texture keeps nothing");
	upload(context, GL_TEXTURE_2D, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	count = webgl_object_bytes(texture);
	check(count == 32768U, "a 64x64 level keeps 32 KiB");
	upload(context, GL_TEXTURE_2D, 1, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	count = webgl_object_bytes(texture);
	check(count == 40960U, "a level of 32x32 adds 8 KiB");
	upload(context, GL_TEXTURE_2D, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	count = webgl_object_bytes(texture);
	check(count == 16384U, "a level made smaller counts its new size");
	upload(context, GL_TEXTURE_2D, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	count = webgl_object_bytes(texture);
	check(count == 43688U, "a chain of 64x64 keeps every level");
	webgl_delete_texture(context, texture);
	count = webgl_object_bytes(texture);
	check(count == 0U, "a deleted texture keeps nothing");

	/* A buffer keeps its size until it is deleted. */
	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, 100, GL_STATIC_DRAW);
	count = webgl_object_bytes(buffer);
	check(count == 100U, "a buffer keeps its size");
	webgl_delete_buffer(context, buffer);
	count = webgl_object_bytes(buffer);
	check(count == 0U, "a deleted buffer keeps nothing");
	expect(context, GL_NO_ERROR, "the counts record nothing");

	page_close(&page);
}

/* The page's texture stays where it was after the layer draws for a picture and resizes. */
static void
test_present(
	struct gpu_share *share)
{
	static unsigned char first[2 * 3 * 4];
	static unsigned char second[2 * 3 * 4];
	unsigned char got[2 * 3 * 4];
	struct page page;
	struct webgl_context *context;
	struct webgl_object *program;
	struct webgl_object *zero;
	struct webgl_object *one;
	struct webgl_uniform_location *picture;
	struct paint_shared_image *image;
	struct webgl_bytes bytes;
	GLint unit;
	GLint bound;
	GLint active;
	GLint unit_value;
	int step;
	int near;
	int held;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	program = quad_make(context);
	picture = webgl_get_uniform_location(context, program, "picture");
	check(picture != NULL, "the sampler has a place");

	/* Green on unit 0 and blue on unit 1, the second unit left active. */
	solid(first, 6U, 0U, 255U, 0U, 255U);
	solid(second, 6U, 0U, 0U, 255U, 255U);
	zero = texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);
	bytes = bytes_of(first, sizeof(first), GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 3, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	webgl_active_texture(context, GL_TEXTURE1);
	one = texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);
	bytes = bytes_of(second, sizeof(second), GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 2, 3, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);

	/* Drawn before, after a picture was taken and after the buffer was resized. */
	held = 1;
	for (step = 0; step < 3; step++) {
		if (step == 1) {
			webgl_clear(context, GL_COLOR_BUFFER_BIT);
			error = webgl_context_present(context, &image);
			check(error == 0, "a picture is taken");
			if (error == 0)
				paint_shared_image_drop(image);
		} else if (step == 2) {
			error = webgl_context_resize(context, 16U, 16U);
			check(error == 0, "the drawing buffer is resized");
		}
		for (unit = 0; unit < 2; unit++) {
			unit_value = unit;
			webgl_uniform_integers(context, "uniform1i", picture, 1U, 1, &unit_value, 1U);
			quad_draw(context, 2, 3, got);
			near = 0;
			if (unit == 0)
				near = pixels_near(got, first, 6U, 1);
			else
				near = pixels_near(got, second, 6U, 1);
			if (!near)
				held = 0;
		}

		/* OpenGL ES has the page's textures and unit still. */
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
		glActiveTexture(GL_TEXTURE0);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		glActiveTexture((GLenum)active);
		if (active != GL_TEXTURE1 || bound != (GLint)zero->name)
			held = 0;
	}
	check(held, "the page's textures are drawn the same before and after");
	check(one != NULL, "the second texture is there");
	expect(context, GL_NO_ERROR, "the pictures record nothing");

	webgl_uniform_location_free(picture);
	page_close(&page);
}

/* A lost context does nothing and records nothing. */
static void
test_lost(
	struct gpu_share *share)
{
	struct page page;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_object *none;
	struct webgl_value value;
	struct webgl_bytes bytes;
	GLenum lost;
	int is;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	texture = texture_make(context, GL_TEXTURE_2D);
	bytes = bytes_none();
	webgl_session_lose(context->session);

	/* Every call is silent. */
	none = webgl_create_texture(context);
	check(none != NULL && none->name == 0U, "a lost context makes a texture of no GL name");
	check(none != NULL && webgl_is_texture(context, none) == 0, "which is no texture");
	webgl_object_drop(none);
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	webgl_compressed_refuse(context, "compressedTexImage2D", GL_TEXTURE_2D);
	webgl_get_tex_parameter(context, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &value);
	is = webgl_is_texture(context, texture);
	check(value.kind == WEBGL_VALUE_NULL && !is, "and answers nothing");
	lost = webgl_get_error(context);
	check(lost == WEBGL_CONTEXT_LOST_WEBGL, "the loss is told");
	expect(context, GL_NO_ERROR, "and nothing else");

	page_close(&page);
}

/* The program that shows a texture's values times a scale, in use with the triangle. */
static struct webgl_object *
scaled_make(
	struct webgl_context *context,
	float scale)
{
	struct webgl_object *vertex;
	struct webgl_object *fragment;
	struct webgl_object *program;
	struct webgl_object *buffer;
	struct webgl_uniform_location *location;
	struct webgl_value value;

	/* The shaders and the program. */
	vertex = keep(webgl_create_shader(context, GL_VERTEX_SHADER));
	webgl_shader_source(context, vertex, quad_vertex, strlen(quad_vertex));
	webgl_compile_shader(context, vertex);
	fragment = keep(webgl_create_shader(context, GL_FRAGMENT_SHADER));
	webgl_shader_source(context, fragment, scaled_fragment, strlen(scaled_fragment));
	webgl_compile_shader(context, fragment);
	program = keep(webgl_create_program(context));
	webgl_attach_shader(context, program, vertex);
	webgl_attach_shader(context, program, fragment);
	webgl_bind_attrib_location(context, program, 0U, "position");
	webgl_link_program(context, program);
	webgl_get_program_parameter(context, program, GL_LINK_STATUS, &value);
	check(value.as.integers[0] == 1, "the scaled program links");
	webgl_use_program(context, program);
	location = webgl_get_uniform_location(context, program, "scale");
	check(location != NULL, "the scale has a location");
	webgl_uniform_floats(context, "uniform1f", location, 1U, 1, &scale, 1U);
	webgl_uniform_location_free(location);

	/* The triangle. */
	buffer = keep(webgl_create_buffer(context));
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data(context, GL_ARRAY_BUFFER, triangle, sizeof(triangle), GL_STATIC_DRAW);
	webgl_vertex_attrib_pointer(context, 0U, 2, GL_FLOAT, GL_FALSE, 0, 0);
	webgl_enable_vertex_attrib_array(context, 0U);

	/* Succeeded: the program. */
	return program;
}

/* Draws the quad over one column of the canvas, a pixel a texel row, and gives the bottom pixel. */
static void
float_draw(
	struct webgl_context *context,
	GLsizei height,
	unsigned char *got)
{
	unsigned char column[2U * 4U];

	quad_draw(context, 1, height, column);
	memcpy(got, column, 4U);
}

/* What texImage2D and texSubImage2D refuse of floats and half floats, before and after the extensions. */
static void
test_float_checks(
	struct gpu_share *share)
{
	static const float floats[16] = { 0.5f, 0.5f, 0.5f, 0.5f };
	static const uint16_t halves[16] = { HALF_0_5, HALF_0_5, HALF_0_5, HALF_0_5 };
	static const unsigned char bytes4[16] = { 128U };
	struct page page;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *texture;
	struct webgl_bytes float_view;
	struct webgl_bytes half_view;
	struct webgl_bytes byte_view;
	struct webgl_bytes none;
	unsigned char got[4];
	unsigned char wanted[4];
	GLenum status;
	int offered;
	int near;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	float_view = bytes_of(floats, sizeof(floats), GL_FLOAT);
	half_view = bytes_of(halves, sizeof(halves), GL_UNSIGNED_SHORT);
	byte_view = bytes_of(bytes4, sizeof(bytes4), GL_UNSIGNED_BYTE);
	none = bytes_none();

	/* Lavapipe's OpenGL ES has all four, so WebGL 1 offers them. */
	offered = webgl_extension_offered(context, WEBGL_EXT_FLOAT) &&
		webgl_extension_offered(context, WEBGL_EXT_FLOAT_LINEAR) &&
		webgl_extension_offered(context, WEBGL_EXT_HALF_FLOAT) &&
		webgl_extension_offered(context, WEBGL_EXT_HALF_FLOAT_LINEAR);
	check(offered, "the context has the four float texture extensions");

	/* Before the page asks, the types are none. */
	texture = texture_make(context, GL_TEXTURE_2D);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &float_view);
	expect(context, GL_INVALID_ENUM, "FLOAT before OES_texture_float");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_HALF_FLOAT_OES, &half_view);
	expect(context, GL_INVALID_ENUM, "HALF_FLOAT_OES before OES_texture_half_float");

	/* One extension turns on its own type alone. */
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_HALF_FLOAT_OES, &half_view);
	expect(context, GL_INVALID_ENUM, "OES_texture_float takes no halves");
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);

	/* The view holds the type, and enough of it. */
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &half_view);
	expect(context, GL_INVALID_OPERATION, "a Uint16Array for FLOAT");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_HALF_FLOAT_OES, &float_view);
	expect(context, GL_INVALID_OPERATION, "a Float32Array for HALF_FLOAT_OES");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &byte_view);
	expect(context, GL_INVALID_OPERATION, "a Uint8Array for FLOAT");
	float_view.count = 63U;
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &float_view);
	expect(context, GL_INVALID_OPERATION, "a float view too short");
	half_view.count = 31U;
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_HALF_FLOAT_OES, &half_view);
	expect(context, GL_INVALID_OPERATION, "a half view too short");
	float_view.count = sizeof(floats);
	half_view.count = sizeof(halves);

	/* A sub-image of the level's own type alone. */
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &float_view);
	expect(context, GL_NO_ERROR, "a float level");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_HALF_FLOAT_OES, &half_view);
	expect(context, GL_INVALID_OPERATION, "a half sub-image of a float level");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &byte_view);
	expect(context, GL_INVALID_OPERATION, "a byte sub-image of a float level");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, &float_view);
	expect(context, GL_NO_ERROR, "a float sub-image of a float level");

	/* The page's null gives zeros; a format without alpha reads 1. */
	quad_make(context);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &none);
	nearest(context, GL_TEXTURE_2D);
	float_draw(context, 1, got);
	solid(wanted, 1U, 0U, 0U, 0U, 0U);
	near = pixels_near(got, wanted, 1U, 0);
	check(near, "a float RGBA level of nothing is zeros");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGB, GL_FLOAT, &none);
	float_draw(context, 1, got);
	solid(wanted, 1U, 0U, 0U, 0U, 255U);
	near = pixels_near(got, wanted, 1U, 0);
	check(near, "a float RGB level of nothing reads alpha 1");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_LUMINANCE, GL_HALF_FLOAT_OES, &none);
	float_draw(context, 1, got);
	near = pixels_near(got, wanted, 1U, 0);
	check(near, "a half luminance level of nothing reads alpha 1");
	expect(context, GL_NO_ERROR, "the levels of nothing record nothing");

	/* RGBA floats and halves are drawn into, which their texture extensions bring; other formats are not. */
	framebuffer = keep(webgl_create_framebuffer(context));
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_FLOAT, &none);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
	check(status == GL_FRAMEBUFFER_COMPLETE, "a float texture is drawn into");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_HALF_FLOAT_OES, &none);
	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
	check(status == GL_FRAMEBUFFER_COMPLETE, "and a half float one");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGB, GL_FLOAT, &none);
	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
	check(status == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "a float RGB one is not");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_LUMINANCE, GL_HALF_FLOAT_OES, &none);
	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
	check(status == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "nor a half float luminance one");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
	check(status == GL_FRAMEBUFFER_COMPLETE, "a byte one is");
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	expect(context, GL_NO_ERROR, "the statuses record nothing");

	page_close(&page);
}

/* Each format with floats and half floats reads as its channels say, values past 1 kept. */
static void
test_float_values(
	struct gpu_share *share)
{
	static const float floats[5][4] = {
		{ 2.0f, 1.0f, 0.5f, 0.75f },
		{ 2.0f, 1.0f, 0.5f, 0.0f },
		{ 2.0f, 0.75f, 0.0f, 0.0f },
		{ 2.0f, 0.0f, 0.0f, 0.0f },
		{ 2.0f, 0.0f, 0.0f, 0.0f }
	};
	static const uint16_t halves[5][4] = {
		{ HALF_2, HALF_1, HALF_0_5, HALF_0_75 },
		{ HALF_2, HALF_1, HALF_0_5, 0U },
		{ HALF_2, HALF_0_75, 0U, 0U },
		{ HALF_2, 0U, 0U, 0U },
		{ HALF_2, 0U, 0U, 0U }
	};
	static const GLenum formats[5] = { GL_RGBA, GL_RGB, GL_LUMINANCE_ALPHA, GL_LUMINANCE, GL_ALPHA };

	/* A quarter of each value: 2 is 0.5, the alpha of 1 is 0.25. */
	static const unsigned char expected[5][4] = {
		{ 128U, 64U, 32U, 48U },
		{ 128U, 64U, 32U, 64U },
		{ 128U, 128U, 128U, 48U },
		{ 128U, 128U, 128U, 64U },
		{ 0U, 0U, 0U, 128U }
	};
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes view;
	unsigned char got[4];
	char name[64];
	unsigned index;
	int near;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	scaled_make(context, 0.25f);
	texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);

	/* Each format with floats, then with halves. */
	for (index = 0U; index < 5U; index++) {
		view = bytes_of(floats[index], sizeof(floats[index]), GL_FLOAT);
		upload(context, GL_TEXTURE_2D, 0, 1, 1, formats[index], GL_FLOAT, &view);
		float_draw(context, 1, got);
		near = pixels_near(got, expected[index], 1U, 1);
		snprintf(name, sizeof(name), "floats of format 0x%x", formats[index]);
		check(near, name);
		view = bytes_of(halves[index], sizeof(halves[index]), GL_UNSIGNED_SHORT);
		upload(context, GL_TEXTURE_2D, 0, 1, 1, formats[index], GL_HALF_FLOAT_OES, &view);
		float_draw(context, 1, got);
		near = pixels_near(got, expected[index], 1U, 1);
		snprintf(name, sizeof(name), "halves of format 0x%x", formats[index]);
		check(near, name);
	}
	expect(context, GL_NO_ERROR, "the formats record nothing");

	page_close(&page);
}

/* The unpack parameters on floats and halves, and pictures as floats. */
static void
test_float_unpack(
	struct gpu_share *share)
{
	/* Two rows of one texel: (1, 0.5, 0.25, 0.5) below, (0.5, 0.25, 1, 1) above. */
	static const float floats[8] = { 1.0f, 0.5f, 0.25f, 0.5f, 0.5f, 0.25f, 1.0f, 1.0f };
	static const uint16_t halves[8] = { HALF_1, HALF_0_5, HALF_0_25, HALF_0_5, HALF_0_5, HALF_0_25, HALF_1, HALF_1 };

	/* A pixel of alpha 128, red 255 and green 64. */
	static const uint32_t pixel = 0x80FF4000U;
	static const unsigned char flipped[4] = { 128U, 64U, 255U, 255U };
	static const unsigned char multiplied[4] = { 128U, 64U, 32U, 128U };
	static const unsigned char plain[4] = { 255U, 64U, 0U, 128U };
	static const unsigned char scaled_pixel[4] = { 128U, 32U, 0U, 128U };
	struct webgl_picture picture;
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes view;
	unsigned char got[4];
	int near;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	quad_make(context);
	texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);

	/* Turned over, the upper row is the first read at the bottom. */
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 1);
	view = bytes_of(floats, sizeof(floats), GL_FLOAT);
	upload(context, GL_TEXTURE_2D, 0, 1, 2, GL_RGBA, GL_FLOAT, &view);
	float_draw(context, 2, got);
	near = pixels_near(got, flipped, 1U, 1);
	check(near, "floats turned over");
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 0);

	/* Multiplied by alpha, floats and halves. */
	webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 1);
	upload(context, GL_TEXTURE_2D, 0, 1, 2, GL_RGBA, GL_FLOAT, &view);
	float_draw(context, 2, got);
	near = pixels_near(got, multiplied, 1U, 1);
	check(near, "floats multiplied by alpha");
	view = bytes_of(halves, sizeof(halves), GL_UNSIGNED_SHORT);
	upload(context, GL_TEXTURE_2D, 0, 1, 2, GL_RGBA, GL_HALF_FLOAT_OES, &view);
	float_draw(context, 2, got);
	near = pixels_near(got, multiplied, 1U, 1);
	check(near, "halves multiplied by alpha");
	webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 0);

	/* A picture as floats, then as halves multiplied by its alpha, and a sub-image of it. */
	memset(&picture, 0, sizeof(picture));
	picture.pixels = &pixel;
	picture.width = 1;
	picture.height = 1;
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGBA, GL_RGBA, GL_FLOAT, &picture);
	float_draw(context, 1, got);
	near = pixels_near(got, plain, 1U, 1);
	check(near, "a picture as floats");
	webgl_pixel_storei(context, WEBGL_UNPACK_PREMULTIPLY_ALPHA, 1);
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGBA, GL_RGBA, GL_HALF_FLOAT_OES, &picture);
	float_draw(context, 1, got);
	near = pixels_near(got, scaled_pixel, 1U, 1);
	check(near, "a picture as halves multiplied");
	webgl_tex_sub_image_picture(context, GL_TEXTURE_2D, 0, 0, 0, GL_RGBA, GL_HALF_FLOAT_OES, &picture);
	float_draw(context, 1, got);
	near = pixels_near(got, scaled_pixel, 1U, 1);
	check(near, "a sub-image of a picture as halves");
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, GL_LUMINANCE_ALPHA, GL_FLOAT, &picture);
	float_draw(context, 1, got);
	near = got[0] >= 127U && got[0] <= 129U && got[1] == got[0] && got[2] == got[0] && got[3] >= 127U && got[3] <= 129U;
	check(near, "a picture as float luminance and alpha");
	expect(context, GL_NO_ERROR, "the unpacking records nothing");

	page_close(&page);
}

/* Pictures of rows the page's alignment would pad, and ones that no level can be made of. */
static void
test_pictures(
	struct gpu_share *share)
{
	/* A red row, then a green one; and the same the other way round with the padding of an alignment of 4. */
	static const uint32_t pixels[2] = { 0xFFFF0000U, 0xFF00FF00U };
	static const unsigned char padded[8] = { 0U, 255U, 0U, 9U, 255U, 0U, 0U, 9U };
	static const unsigned char red_green[8] = { 255U, 0U, 0U, 255U, 0U, 255U, 0U, 255U };
	static const unsigned char green_red[8] = { 0U, 255U, 0U, 255U, 255U, 0U, 0U, 255U };
	struct webgl_picture picture;
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes view;
	unsigned char got[8];
	int near;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	quad_make(context);
	texture_make(context, GL_TEXTURE_2D);
	nearest(context, GL_TEXTURE_2D);

	/* A picture of RGB, one pixel wide, then the page's bytes, whose rows are still aligned. */
	memset(&picture, 0, sizeof(picture));
	picture.pixels = pixels;
	picture.width = 1;
	picture.height = 2;
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, &picture);
	quad_draw(context, 1, 2, got);
	near = pixels_near(got, red_green, 2U, 1);
	check(near, "a picture of RGB");
	view = bytes_of(padded, sizeof(padded), GL_UNSIGNED_BYTE);
	upload(context, GL_TEXTURE_2D, 0, 1, 2, GL_RGB, GL_UNSIGNED_BYTE, &view);
	quad_draw(context, 1, 2, got);
	near = pixels_near(got, green_red, 2U, 1);
	check(near, "bytes of RGB after it");
	webgl_tex_sub_image_picture(context, GL_TEXTURE_2D, 0, 0, 0, GL_RGB, GL_UNSIGNED_BYTE, &picture);
	quad_draw(context, 1, 2, got);
	near = pixels_near(got, red_green, 2U, 1);
	check(near, "a picture of RGB over the level");

	/* A settled picture is not turned over, another is. */
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 1);
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, &picture);
	quad_draw(context, 1, 2, got);
	near = pixels_near(got, green_red, 2U, 1);
	check(near, "a picture turned over");
	picture.settled = 1;
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, &picture);
	quad_draw(context, 1, 2, got);
	near = pixels_near(got, red_green, 2U, 1);
	check(near, "a settled picture stays as it is");
	webgl_pixel_storei(context, WEBGL_UNPACK_FLIP_Y, 0);
	expect(context, GL_NO_ERROR, "the pictures record nothing");

	/* One past the largest size is refused for its size, and a wrong call for what is wrong, whatever the size. */
	picture.pixels = NULL;
	picture.width = 1 << 24;
	picture.height = 1 << 24;
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGBA, GL_RGBA, GL_FLOAT, &picture);
	expect(context, GL_INVALID_VALUE, "a picture past the largest");
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGB, GL_RGBA, GL_FLOAT, &picture);
	expect(context, GL_INVALID_VALUE, "a picture past the largest of another format");
	webgl_tex_image_picture(context, GL_ARRAY_BUFFER, 0, GL_RGBA, GL_RGBA, GL_FLOAT, &picture);
	expect(context, GL_INVALID_ENUM, "a picture into no image target");
	webgl_tex_sub_image_picture(context, GL_TEXTURE_2D, 0, 0, 0, GL_RGB, GL_UNSIGNED_BYTE, &picture);
	expect(context, GL_INVALID_VALUE, "a picture past the end of the level");
	webgl_tex_sub_image_picture(context, GL_TEXTURE_2D, 1, 0, 0, GL_RGB, GL_UNSIGNED_BYTE, &picture);
	expect(context, GL_INVALID_OPERATION, "a picture over a level that is not there");

	/* A picture of nothing makes an empty level. */
	picture.width = 0;
	picture.height = 0;
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, &picture);
	expect(context, GL_NO_ERROR, "a picture of no size");

	page_close(&page);
}

/* Linear filters and mipmaps of floats and halves only with their extensions. */
static void
test_float_linear(
	struct gpu_share *share)
{
	/* Two texels of 0 and 1: their mean is a half. */
	static const float floats[8] = { 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	static const uint16_t halves[8] = { 0U, 0U, 0U, HALF_1, HALF_1, HALF_1, HALF_1, HALF_1 };
	static const unsigned char black[4] = { 0U, 0U, 0U, 255U };
	static const unsigned char white[4] = { 255U, 255U, 255U, 255U };
	static const unsigned char mean[4] = { 128U, 128U, 128U, 255U };
	struct page page;
	struct webgl_context *context;
	struct webgl_bytes view;
	unsigned char got[4];
	unsigned type;
	GLenum gl_type;
	int near;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	quad_make(context);
	texture_make(context, GL_TEXTURE_2D);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	/* Floats, then halves, a 2x1 texture drawn onto one pixel whose centre is between the two. */
	for (type = 0U; type < 2U; type++) {
		gl_type = GL_FLOAT;
		view = bytes_of(floats, sizeof(floats), GL_FLOAT);
		if (type != 0U) {
			gl_type = GL_HALF_FLOAT_OES;
			view = bytes_of(halves, sizeof(halves), GL_UNSIGNED_SHORT);
		}
		upload(context, GL_TEXTURE_2D, 0, 2, 1, GL_RGBA, gl_type, &view);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		float_draw(context, 1, got);
		near = pixels_near(got, black, 1U, 0);
		check(near, type != 0U ? "a linear half texture without its extension is black" : "a linear float texture without its extension is black");
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		view = bytes_of(floats + 4, sizeof(floats) / 2U, GL_FLOAT);
		if (type != 0U)
			view = bytes_of(halves + 4, sizeof(halves) / 2U, GL_UNSIGNED_SHORT);
		upload(context, GL_TEXTURE_2D, 1, 1, 1, GL_RGBA, gl_type, &view);
		float_draw(context, 1, got);
		near = pixels_near(got, white, 1U, 0);
		check(near, "nearest mipmaps are no linear filter");

		/* Mipmaps only with the extension; then the filter and the chain work. */
		webgl_generate_mipmap(context, GL_TEXTURE_2D);
		expect(context, GL_INVALID_OPERATION, "no mipmaps without the linear extension");
		if (type == 0U)
			webgl_extension_enable(context, WEBGL_EXT_FLOAT_LINEAR);
		else
			webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT_LINEAR);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		float_draw(context, 1, got);
		near = pixels_near(got, mean, 1U, 2);
		check(near, type != 0U ? "linear halves with the extension" : "linear floats with the extension");
		webgl_generate_mipmap(context, GL_TEXTURE_2D);
		expect(context, GL_NO_ERROR, "mipmaps with the extension");
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		float_draw(context, 1, got);
		near = pixels_near(got, mean, 1U, 2);
		check(near, "the last level is the mean");
	}
	expect(context, GL_NO_ERROR, "the filters record nothing");

	page_close(&page);
}

/* What texImage2D and the other calls refuse of a depth texture (WEBGL_depth_texture). */
static void
test_depth_checks(
	struct gpu_share *share)
{
	static const uint16_t shorts[4] = { 0U };
	static const uint32_t words[4] = { 0U };
	static const uint32_t colours[4] = { 0xff0000ffU, 0xff0000ffU, 0xff0000ffU, 0xff0000ffU };
	struct page page;
	struct webgl_context *context;
	struct webgl_picture picture;
	struct webgl_bytes short_view;
	struct webgl_bytes word_view;
	struct webgl_bytes none;
	const struct webgl_texture *made_texture;
	struct webgl_object *texture;
	struct webgl_object *cube;
	unsigned face;
	int offered;
	int depth;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	short_view = bytes_of(shorts, sizeof(shorts), GL_UNSIGNED_SHORT);
	word_view = bytes_of(words, sizeof(words), 0U);
	none = bytes_none();
	memset(&picture, 0, sizeof(picture));
	picture.pixels = colours;
	picture.width = 2;
	picture.height = 2;

	/* Before the page asks, the formats and types are none. */
	offered = webgl_extension_offered(context, WEBGL_EXT_DEPTH_TEXTURE);
	check(offered, "the context has the depth texture extension");
	texture = texture_make(context, GL_TEXTURE_2D);
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_INVALID_ENUM, "DEPTH_COMPONENT before the extension");
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &none);
	expect(context, GL_INVALID_ENUM, "DEPTH_COMPONENT of integers before it");
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_RGBA, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_INVALID_ENUM, "UNSIGNED_SHORT before it");
	webgl_extension_enable(context, WEBGL_EXT_DEPTH_TEXTURE);

	/* Level 0 of a 2D texture alone, with no pixels. */
	upload(context, GL_TEXTURE_2D, 1, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_INVALID_OPERATION, "a depth level above 0");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &short_view);
	expect(context, GL_INVALID_OPERATION, "a depth level with pixels");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, &word_view);
	expect(context, GL_INVALID_OPERATION, "a depth and stencil level with pixels");
	cube = texture_make(context, GL_TEXTURE_CUBE_MAP);
	for (face = 0U; face < 6U; face++) {
		upload(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &none);
		expect(context, GL_INVALID_OPERATION, "a depth face of a cube map");
	}
	check(cube != NULL, "the cube map is bound");
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);

	/* Each format with its own types alone, and the depth types with no colour. */
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_INVALID_OPERATION, "depth of bytes");
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT_24_8, &none);
	expect(context, GL_INVALID_OPERATION, "depth of the packed integers");
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_DEPTH_STENCIL, GL_UNSIGNED_INT, &none);
	expect(context, GL_INVALID_OPERATION, "depth and stencil of plain integers");
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_RGBA, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_INVALID_OPERATION, "a colour of depth shorts");
	upload(context, GL_TEXTURE_2D, 0, 1, 1, GL_RGB, GL_UNSIGNED_INT_24_8, &none);
	expect(context, GL_INVALID_OPERATION, "a colour of depth and stencil");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_INVALID_OPERATION, "a colour internal format of depth");

	/* A level made, which nothing writes again. */
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_NO_ERROR, "a depth level");
	made_texture = (const struct webgl_texture *)texture;
	depth = webgl_texture_depth(made_texture);
	check(depth, "the texture is one of depth");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &short_view);
	expect(context, GL_INVALID_OPERATION, "texSubImage2D of depth");
	webgl_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &short_view);
	expect(context, GL_INVALID_OPERATION, "texSubImage2D of a colour into depth");
	webgl_copy_tex_sub_image_2d(context, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 1, 1);
	expect(context, GL_INVALID_OPERATION, "copyTexSubImage2D into depth");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 0, 0, 1, 1, 0);
	expect(context, GL_INVALID_ENUM, "copyTexImage2D of depth");
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_INVALID_OPERATION, "generateMipmap of depth");

	/* A picture is no source of a depth level, and neither is one of no size. */
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &picture);
	expect(context, GL_INVALID_OPERATION, "a picture into a depth level");
	webgl_tex_image_picture(context, GL_TEXTURE_2D, 0, GL_DEPTH_STENCIL, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, &picture);
	expect(context, GL_INVALID_OPERATION, "a picture into a depth and stencil level");
	webgl_tex_sub_image_picture(context, GL_TEXTURE_2D, 0, 0, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &picture);
	expect(context, GL_INVALID_OPERATION, "a picture over a depth level");
	webgl_tex_image_sizeless(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT);
	expect(context, GL_INVALID_OPERATION, "a source of no size into a depth level");
	webgl_tex_sub_image_sizeless(context, GL_TEXTURE_2D, 0);
	expect(context, GL_INVALID_OPERATION, "a source of no size over a depth level");
	check(made_texture->levels[0][0].width == 2 && made_texture->levels[0][0].format == GL_DEPTH_COMPONENT, "the level stays as it was");

	/* The page's filters are answered; OpenGL ES is given nearest ones while the texture is one of depth. */
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	check(filter_of_page(context, GL_TEXTURE_MIN_FILTER) == GL_LINEAR && filter_of_page(context, GL_TEXTURE_MAG_FILTER) == GL_LINEAR, "the page reads its own filters");
	check(filter_of_gles(GL_TEXTURE_MIN_FILTER) == GL_NEAREST && filter_of_gles(GL_TEXTURE_MAG_FILTER) == GL_NEAREST, "OpenGL ES has nearest ones");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	expect(context, GL_NO_ERROR, "a colour level in its place");
	check(filter_of_gles(GL_TEXTURE_MIN_FILTER) == GL_LINEAR && filter_of_gles(GL_TEXTURE_MAG_FILTER) == GL_LINEAR, "a colour texture has the page's again");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, &none);
	check(filter_of_gles(GL_TEXTURE_MAG_FILTER) == GL_NEAREST, "nearest again for depth and stencil");
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 2, 2, 0);
	expect(context, GL_NO_ERROR, "a copy of colour into its place");
	check(filter_of_gles(GL_TEXTURE_MAG_FILTER) == GL_LINEAR, "the copy gives the page's filters back");
	upload(context, GL_TEXTURE_2D, 0, 2, 2, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &none);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
	check(filter_of_gles(GL_TEXTURE_MIN_FILTER) == GL_NEAREST, "a mipmap filter of depth too");
	check(filter_of_page(context, GL_TEXTURE_MIN_FILTER) == GL_NEAREST_MIPMAP_LINEAR, "which the page still reads");
	expect(context, GL_NO_ERROR, "the filters record nothing");

	page_close(&page);
}

/* A depth texture drawn into and sampled: its first contents are 0, its values come back whatever the filter. */
static void
test_depth_values(
	struct gpu_share *share)
{
	static const struct {
		const char *name;
		GLenum format;
		GLenum type;
		GLenum point;
	} kinds[3] = {
		{ "DEPTH_COMPONENT shorts", GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, GL_DEPTH_ATTACHMENT },
		{ "DEPTH_COMPONENT integers", GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, GL_DEPTH_ATTACHMENT },
		{ "DEPTH_STENCIL", GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, GL_DEPTH_STENCIL_ATTACHMENT }
	};
	struct page page;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_object *framebuffer;
	struct webgl_bytes none;
	unsigned char pixels[SIDE * SIDE * 4U];
	char name[160];
	unsigned kind;
	unsigned index;
	GLenum status;
	int zero;
	int error;

	error = page_open(share, &page);
	if (error != 0)
		return;
	context = page.context;
	none = bytes_none();
	webgl_extension_enable(context, WEBGL_EXT_DEPTH_TEXTURE);
	quad_make(context);

	for (kind = 0U; kind < 3U; kind++) {
		texture = texture_make(context, GL_TEXTURE_2D);
		upload(context, GL_TEXTURE_2D, 0, 2, 2, kinds[kind].format, kinds[kind].type, &none);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

		/* A level of nothing is depth 0. */
		quad_draw(context, SIDE, SIDE, pixels);
		zero = 1;
		for (index = 0U; index < SIDE * SIDE; index++) {
			if (pixels[index * 4U] != 0U)
				zero = 0;
		}
		snprintf(name, sizeof(name), "%s: a level of nothing reads 0", kinds[kind].name);
		check(zero, name);

		/* Its four texels cleared to four depths, with a framebuffer of depth alone. */
		framebuffer = keep(webgl_create_framebuffer(context));
		webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
		webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, kinds[kind].point, GL_TEXTURE_2D, texture, 0);
		status = webgl_check_framebuffer_status(context, GL_FRAMEBUFFER);
		snprintf(name, sizeof(name), "%s: a framebuffer of depth alone is complete", kinds[kind].name);
		check(status == GL_FRAMEBUFFER_COMPLETE, name);
		depth_clear(context);
		webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
		snprintf(name, sizeof(name), "%s: sampled linearly, the nearest texel's depth", kinds[kind].name);
		depth_expect(context, name);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		snprintf(name, sizeof(name), "%s: sampled nearest", kinds[kind].name);
		depth_expect(context, name);

		/* A mipmap filter on a texture of level 0 alone reads black, as any texture's does. */
		webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
		quad_draw(context, SIDE, SIDE, pixels);
		zero = 1;
		for (index = 0U; index < SIDE * SIDE; index++) {
			if (pixels[index * 4U] != 0U || pixels[index * 4U + 3U] != 255U)
				zero = 0;
		}
		snprintf(name, sizeof(name), "%s: a mipmap filter reads black", kinds[kind].name);
		check(zero, name);
		snprintf(name, sizeof(name), "%s: nothing recorded", kinds[kind].name);
		expect(context, GL_NO_ERROR, name);
	}
	page_close(&page);
}

/* Clears the four texels of the 2 by 2 depth texture in use: 0.2 and 0.6 in the lower row, 0.4 and 0.8 above. */
static void
depth_clear(
	struct webgl_context *context)
{
	static const float depths[4] = { 0.2f, 0.6f, 0.4f, 0.8f };
	unsigned index;

	/* Each texel alone, by the scissor. */
	webgl_enable(context, GL_SCISSOR_TEST);
	for (index = 0U; index < 4U; index++) {
		webgl_scissor(context, (GLint)(index % 2U), (GLint)(index / 2U), 1, 1);
		webgl_clear_depth(context, depths[index]);
		webgl_clear(context, GL_DEPTH_BUFFER_BIT);
	}
	webgl_disable(context, GL_SCISSOR_TEST);
	webgl_clear_depth(context, 1.0f);
}

/* Draws the depth texture over the canvas: each quarter's red is its texel's depth, as a part of 255. */
static void
depth_expect(
	struct webgl_context *context,
	const char *name)
{
	static const int wanted[4] = { 51, 153, 102, 204 };
	unsigned char pixels[SIDE * SIDE * 4U];
	unsigned x;
	unsigned y;
	unsigned quarter;
	int apart;
	int right;

	quad_draw(context, SIDE, SIDE, pixels);
	right = 1;
	for (y = 0U; y < SIDE; y++) {
		for (x = 0U; x < SIDE; x++) {
			quarter = (y / (SIDE / 2U)) * 2U + x / (SIDE / 2U);
			apart = (int)pixels[(y * SIDE + x) * 4U] - wanted[quarter];
			if (apart < -1 || apart > 1) {
				printf("pixel %u,%u is %u, wanted %d\n", x, y, pixels[(y * SIDE + x) * 4U], wanted[quarter]);
				right = 0;
			}
		}
	}
	check(right, name);
}

/* A filter of the texture bound to TEXTURE_2D as OpenGL ES has it. */
static GLint
filter_of_gles(
	GLenum parameter)
{
	GLint value;

	value = 0;
	glGetTexParameteriv(GL_TEXTURE_2D, parameter, &value);

	/* Succeeded: the filter. */
	return value;
}

/* A filter of the texture bound to TEXTURE_2D as the page reads it. */
static GLint
filter_of_page(
	struct webgl_context *context,
	GLenum parameter)
{
	struct webgl_value value;

	webgl_get_tex_parameter(context, GL_TEXTURE_2D, parameter, &value);

	/* Succeeded: the enum. */
	return (GLint)value.as.unsigneds[0];
}
