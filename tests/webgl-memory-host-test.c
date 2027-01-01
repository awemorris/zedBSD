/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the GPU memory of WebGL's layer
 * (userland/desktop/libbrowser/webgl/memory.c), with zedBSD's EGL and OpenGL
 * ES over the host's Vulkan (lavapipe).  The process is given a ceiling of
 * 64 MiB (BROWSER_WEBGL_MEMORY) and the calls past it are checked to be
 * refused with the previous contents kept, and every way an object, a drawing
 * buffer or a context goes is checked to give back exactly what it took.  The
 * counts are worked out here from the sizes: a texture counts four bytes a
 * texel, eight for a level under 64 KiB, a buffer twice its bytes, a renderbuffer of RGBA4 four bytes a pixel
 * and a drawing buffer four bytes a pixel for its picture and each of its
 * three images, its depth and (antialiased) its four samples.  Built and run
 * by webgl-memory-host-test.sh.
 */

#include "webgl/internal.h"

#include "gpu/share.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of a canvas. */
#define SIDE			64U

/* A MiB. */
#define MIB			((uint64_t)1024U * 1024U)

/* What a level of a square of 2896 counts: nearly 32 MiB. */
#define HALF_LEVEL		((uint64_t)2896U * 2896U * 4U)

/* What a 64 by 64 buffer with depth and no antialiasing counts: the picture and three images and the depth. */
#define PLAIN_BUFFER		((uint64_t)SIDE * SIDE * 4U * 5U)

/* The checks that failed. */
static unsigned failures;

static void check(int passed, const char *name);
static void expect(struct webgl_context *context, GLenum wanted, const char *name);
static int page_open(struct gpu_share *share, int antialias, struct webgl_session **session, struct webgl_context **context);
static void page_close(struct webgl_session *session, struct webgl_context *context);
static struct webgl_object *texture_make(struct webgl_context *context, GLsizei side, const void *pixels);
static void upload(struct webgl_context *context, GLsizei side, const void *pixels);
static int attached_colour(struct webgl_context *context, struct webgl_object *texture, const unsigned char *wanted);
static void test_drawbuffer(struct gpu_share *share);
static void test_textures(struct gpu_share *share);
static void test_float_textures(struct gpu_share *share);
static void test_level_bound(struct gpu_share *share);
static void test_buffers(struct gpu_share *share);
static void test_renderbuffers(struct gpu_share *share);
static void test_mipmap(struct gpu_share *share);
static void test_vertex_arrays(struct gpu_share *share);
static void test_objects_gone(struct gpu_share *share);
static void test_contexts_gone(struct gpu_share *share);
static void test_defer(struct gpu_share *share);
static void test_depth_textures(struct gpu_share *share);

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

	/* The tests' ceiling, set before anything is counted. */
	error = setenv("BROWSER_WEBGL_MEMORY", "64", 1);
	if (error != 0) {
		printf("setenv failed\n");
		return 1;
	}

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
	test_drawbuffer(share);
	test_textures(share);
	test_float_textures(share);
	test_level_bound(share);
	test_buffers(share);
	test_renderbuffers(share);
	test_mipmap(share);
	test_objects_gone(share);
	test_vertex_arrays(share);
	test_contexts_gone(share);
	test_defer(share);
	test_depth_textures(share);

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
	printf("FAIL: %s (held %llu)\n", name, (unsigned long long)webgl_memory_held());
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

/* A session and a context of WebGL 1 with depth, begun.  0 or an errno value. */
static int
page_open(
	struct gpu_share *share,
	int antialias,
	struct webgl_session **session,
	struct webgl_context **context)
{
	struct webgl_attributes wanted;
	int error;

	/* A buffer with alpha and depth. */
	memset(&wanted, 0, sizeof(wanted));
	wanted.alpha = 1;
	wanted.depth = 1;
	wanted.antialias = antialias;
	wanted.premultiplied_alpha = 1;
	wanted.preserve_drawing_buffer = 1;

	/* The session and the context in it. */
	error = webgl_session_open(share, share, "https://a.example", session);
	if (error != 0) {
		check(0, "a session");
		return error;
	}
	error = webgl_context_create(*session, 1U, &wanted, SIDE, SIDE, context);
	if (error == 0)
		error = webgl_context_begin(*context);
	if (error != 0) {
		check(0, "a context");
		webgl_session_close(*session);
		return error;
	}

	/* Succeeded: it is current. */
	return 0;
}

/* Ends a context and its session. */
static void
page_close(
	struct webgl_session *session,
	struct webgl_context *context)
{
	webgl_context_destroy(context);
	webgl_session_close(session);
}

/* A texture of a square level 0, bound to the 2D target and sampled at its nearest texel. */
static struct webgl_object *
texture_make(
	struct webgl_context *context,
	GLsizei side,
	const void *pixels)
{
	struct webgl_object *texture;

	texture = webgl_create_texture(context);
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	webgl_tex_parameter(context, "texParameteri", GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	upload(context, side, pixels);

	/* Succeeded: the texture. */
	return texture;
}

/* Gives level 0 of the texture bound a square of RGBA bytes, or the page's null. */
static void
upload(
	struct webgl_context *context,
	GLsizei side,
	const void *pixels)
{
	struct webgl_bytes bytes;

	memset(&bytes, 0, sizeof(bytes));
	if (pixels != NULL) {
		bytes.data = pixels;
		bytes.count = (size_t)side * (size_t)side * 4U;
		bytes.element = GL_UNSIGNED_BYTE;
	}
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, side, side, 0, GL_RGBA, GL_UNSIGNED_BYTE, &bytes);
}

/* Whether the first texel of a texture, read through a framebuffer, is a colour. */
static int
attached_colour(
	struct webgl_context *context,
	struct webgl_object *texture,
	const unsigned char *wanted)
{
	struct webgl_object *framebuffer;
	unsigned char got[4];
	int same;

	/* The texture as a framebuffer's colour, and its first texel. */
	framebuffer = webgl_create_framebuffer(context);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	memset(got, 0, sizeof(got));
	webgl_read_pixels(context, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got, sizeof(got), GL_UNSIGNED_BYTE);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	webgl_delete_framebuffer(context, framebuffer);
	webgl_object_drop(framebuffer);
	same = memcmp(got, wanted, sizeof(got));

	/* Succeeded: whether it is. */
	return same == 0;
}

/* The drawing buffer counts its planes; a size past the ceiling is refused and the old one stays. */
static void
test_drawbuffer(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_context *huge;
	struct webgl_attributes wanted;
	uint32_t width;
	uint32_t height;
	uint64_t held;
	int error;

	/* Without antialiasing. */
	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	held = webgl_memory_held();
	check(held == PLAIN_BUFFER, "a plain 64 by 64 buffer counts its picture, images and depth");
	check(webgl_context_bytes(context) == PLAIN_BUFFER, "the context tells the same");

	/* A size whose picture alone is 64 MiB is refused and the buffer stays. */
	error = webgl_context_resize(context, 4096U, 4096U);
	check(error == ENOMEM, "a resize past the ceiling is refused");
	webgl_context_size(context, &width, &height);
	check(width == SIDE && height == SIDE, "the refused resize keeps the size");
	check(webgl_memory_held() == PLAIN_BUFFER, "the refused resize counts nothing");
	(void)webgl_context_begin(context);
	expect(context, GL_NO_ERROR, "the refused resize records no error");

	/* A larger size that fits replaces the count. */
	error = webgl_context_resize(context, 128U, 128U);
	check(error == 0, "a resize within the ceiling");
	check(webgl_memory_held() == PLAIN_BUFFER * 4U, "the new buffer's count replaces the old");

	/* A new context whose buffer would not fit fails with ENOMEM. */
	memset(&wanted, 0, sizeof(wanted));
	wanted.depth = 1;
	wanted.antialias = 1;
	held = webgl_memory_held();
	error = webgl_context_create(session, 1U, &wanted, 2048U, 2048U, &huge);
	check(error == ENOMEM && huge == NULL, "a context with a buffer past the ceiling is refused");
	check(webgl_memory_held() == held, "the refused context counts nothing");
	page_close(session, context);
	check(webgl_memory_held() == 0U, "a closed context holds nothing");

	/* With antialiasing: the picture and images, the depth and the colour of four samples. */
	error = page_open(share, 1, &session, &context);
	if (error != 0)
		return;
	webgl_context_attributes(context, &wanted);
	if (wanted.antialias)
		check(webgl_memory_held() == (uint64_t)SIDE * SIDE * 4U * 12U, "an antialiased buffer counts its samples");
	page_close(session, context);
	check(webgl_memory_held() == 0U, "a closed antialiased context holds nothing");
}

/* A texture past the ceiling is refused, the old level kept; a delete makes room. */
static void
test_textures(
	struct gpu_share *share)
{
	static const unsigned char red[4] = { 255U, 0U, 0U, 255U };
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *first;
	struct webgl_object *second;
	struct webgl_object *third;
	struct webgl_object *cube;
	struct webgl_object *large;
	struct webgl_object *small;
	struct webgl_bytes none;
	unsigned char *pixels;
	uint64_t held;
	size_t texel;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	pixels = malloc(1024U * 1024U * 4U);
	if (pixels == NULL) {
		check(0, "pixels");
		page_close(session, context);
		return;
	}
	for (texel = 0U; texel < 1024U * 1024U; texel++)
		memcpy(pixels + texel * 4U, red, 4U);

	/* 1024 by 1024 counts 4 MiB. */
	first = texture_make(context, 1024, pixels);
	check(webgl_memory_held() == PLAIN_BUFFER + 4U * MIB, "a 1024 texture counts 4 MiB");
	expect(context, GL_NO_ERROR, "the first upload records nothing");

	/* 4096 by 4096 would be 64 MiB: refused, and the old level is read back. */
	held = webgl_memory_held();
	upload(context, 4096, NULL);
	expect(context, GL_OUT_OF_MEMORY, "a level past the ceiling is OUT_OF_MEMORY");
	check(webgl_memory_held() == held, "the refused level counts nothing");
	check(attached_colour(context, first, red), "the refused level leaves the old picture");

	/* A second texture of 2896 (nearly 32 MiB) fits, a third of 2896 does not. */
	second = texture_make(context, 2896, NULL);
	expect(context, GL_NO_ERROR, "a second texture of nearly 32 MiB fits");
	upload(context, 2896, NULL);
	expect(context, GL_NO_ERROR, "giving it again counts it once");
	check(webgl_memory_held() == PLAIN_BUFFER + 4U * MIB + HALF_LEVEL, "the two textures count their levels");
	third = texture_make(context, 2896, NULL);
	expect(context, GL_OUT_OF_MEMORY, "a third past the ceiling is refused");

	/* copyTexImage2D is refused the same way. */
	webgl_bind_texture(context, GL_TEXTURE_2D, first);
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 2896, 2896, 0);
	expect(context, GL_OUT_OF_MEMORY, "a copy past the ceiling is OUT_OF_MEMORY");
	check(attached_colour(context, first, red), "the refused copy leaves the old picture");

	/* A level made smaller gives back. */
	webgl_bind_texture(context, GL_TEXTURE_2D, second);
	upload(context, 1024, NULL);
	check(webgl_memory_held() == PLAIN_BUFFER + 8U * MIB, "a smaller level gives back");

	/* A delete gives back the rest, and the next upload passes. */
	webgl_delete_texture(context, second);
	check(webgl_memory_held() == PLAIN_BUFFER + 4U * MIB, "a deleted texture gives back");
	webgl_bind_texture(context, GL_TEXTURE_2D, first);
	upload(context, 2048, NULL);
	expect(context, GL_NO_ERROR, "with room again the upload passes");

	/* The faces of a cube map count one by one. */
	cube = webgl_create_texture(context);
	webgl_bind_texture(context, GL_TEXTURE_CUBE_MAP, cube);
	memset(&none, 0, sizeof(none));
	held = webgl_memory_held();
	webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	webgl_tex_image_2d(context, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, &none);
	check(webgl_memory_held() == held + MIB / 2U, "two faces of 256 count 512 KiB");

	/* A level of 64 KiB counts its image; a smaller one its copy too. */
	held = webgl_memory_held();
	large = texture_make(context, 128, NULL);
	check(webgl_memory_held() == held + 64U * 1024U, "a 128 level counts 64 KiB");
	held = webgl_memory_held();
	small = texture_make(context, 64, NULL);
	check(webgl_memory_held() == held + 32U * 1024U, "a 64 level counts 32 KiB");

	/* One of a texel counts the least of an image, and an empty one nothing. */
	held = webgl_memory_held();
	webgl_bind_texture(context, GL_TEXTURE_2D, small);
	upload(context, 1, NULL);
	check(webgl_memory_held() == held - 32U * 1024U + WEBGL_IMAGE_LEAST, "a 1 by 1 texture counts the least of an image");
	upload(context, 0, NULL);
	check(webgl_memory_held() == held - 32U * 1024U, "an empty texture counts nothing");

	free(pixels);
	webgl_object_drop(first);
	webgl_object_drop(second);
	webgl_object_drop(third);
	webgl_object_drop(cube);
	webgl_object_drop(large);
	webgl_object_drop(small);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "textures go with their context");
}

/* A texel of floats counts sixteen bytes and one of half floats eight, chains and copies of small levels too. */
static void
test_float_textures(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_bytes none;
	uint64_t held;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_HALF_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_FLOAT_LINEAR);
	memset(&none, 0, sizeof(none));
	texture = webgl_create_texture(context);
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);

	/* 512 by 512: 4 MiB of floats, 2 MiB of halves, given in place of each other. */
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA, GL_FLOAT, &none);
	check(webgl_memory_held() == PLAIN_BUFFER + 4U * MIB, "a 512 float level counts 4 MiB");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGB, 512, 512, 0, GL_RGB, GL_HALF_FLOAT_OES, &none);
	check(webgl_memory_held() == PLAIN_BUFFER + 2U * MIB, "a 512 half level counts 2 MiB, four channels whatever the format");

	/* A float chain from 4 by 4: 16, 4 and 1 texels of 16 bytes, each small level kept twice. */
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_LUMINANCE, 4, 4, 0, GL_LUMINANCE, GL_FLOAT, &none);
	held = webgl_memory_held();
	check(held == PLAIN_BUFFER + WEBGL_IMAGE_LEAST, "a small float texture counts the least of an image");
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	check(webgl_memory_held() == PLAIN_BUFFER + WEBGL_IMAGE_LEAST, "its chain below the least counts no more");

	/* From 32 by 32 the texels, of each level twice, are past the least. */
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_LUMINANCE, 32, 32, 0, GL_LUMINANCE, GL_FLOAT, &none);
	check(webgl_memory_held() == PLAIN_BUFFER + (1024U + 4U + 1U) * 16U * 2U, "a small float level counts twice");
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	check(webgl_memory_held() == PLAIN_BUFFER + (1024U + 256U + 64U + 16U + 4U + 1U) * 16U * 2U, "a float chain counts its levels");
	expect(context, GL_NO_ERROR, "the float levels record nothing");

	webgl_object_drop(texture);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "float textures go with their context");
}

/* A level larger than OpenGL ES keeps is refused for good, from the page's bytes and from a copy alike. */
static void
test_level_bound(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *framebuffer;
	struct webgl_object *source;
	struct webgl_object *texture;
	struct webgl_bytes none;
	uint64_t held;
	GLint largest;
	int refused;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	webgl_extension_enable(context, WEBGL_EXT_FLOAT);
	memset(&none, 0, sizeof(none));

	/* A framebuffer of floats to copy from, and a texture to copy into. */
	source = webgl_create_texture(context);
	webgl_bind_texture(context, GL_TEXTURE_2D, source);
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, &none);
	framebuffer = webgl_create_framebuffer(context);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
	texture = webgl_create_texture(context);
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);
	expect(context, GL_NO_ERROR, "a framebuffer of floats");

	/* The largest size of floats, where it is more than a level may take; no memory freed would make it fit. */
	largest = context->limits.texture_size;
	held = webgl_memory_held();
	(void)webgl_context_short(context);
	if ((uint64_t)largest * (uint64_t)largest * 16U > WEBGL_MOST_LEVEL_BYTES) {
		webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, largest, largest, 0, GL_RGBA, GL_FLOAT, &none);
		expect(context, GL_OUT_OF_MEMORY, "a level of floats too large");
		refused = webgl_context_short(context);
		check(!refused, "it is not for want of room");
		webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, largest, largest, 0);
		expect(context, GL_OUT_OF_MEMORY, "a copy of floats too large");
		refused = webgl_context_short(context);
		check(!refused, "nor is that");
	}
	check(webgl_memory_held() == held, "the refused levels count nothing");

	/* One that fits is made. */
	webgl_copy_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 1, 1, 0);
	expect(context, GL_NO_ERROR, "a copy of floats that fits");

	webgl_object_drop(texture);
	webgl_object_drop(framebuffer);
	webgl_object_drop(source);
	page_close(session, context);
}

/* A buffer past the ceiling keeps the old store; indices count their copy. */
static void
test_buffers(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *vertices;
	struct webgl_object *indices;
	struct webgl_value value;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;

	/* A buffer of 1 MiB counts 2 MiB (the store and a copy). */
	vertices = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, vertices);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)MIB, GL_STATIC_DRAW);
	check(webgl_memory_held() == PLAIN_BUFFER + 2U * MIB, "a buffer counts twice its bytes");
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)(MIB / 2U), GL_STATIC_DRAW);
	check(webgl_memory_held() == PLAIN_BUFFER + 1U * MIB, "a smaller store gives back");
	indices = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ELEMENT_ARRAY_BUFFER, indices);
	webgl_buffer_data_size(context, GL_ELEMENT_ARRAY_BUFFER, (int64_t)MIB, GL_STATIC_DRAW);
	check(webgl_memory_held() == PLAIN_BUFFER + 3U * MIB, "indices count the same");

	/* 40 MiB would be 80 MiB: refused, and the old store stays. */
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)(40U * MIB), GL_STATIC_DRAW);
	expect(context, GL_OUT_OF_MEMORY, "a store past the ceiling is OUT_OF_MEMORY");
	webgl_get_buffer_parameter(context, GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &value);
	check(value.as.integers[0] == (int32_t)(MIB / 2U), "the refused store keeps the old one");
	check(webgl_memory_held() == PLAIN_BUFFER + 3U * MIB, "the refused store counts nothing");

	/* A delete gives back. */
	webgl_delete_buffer(context, vertices);
	webgl_delete_buffer(context, indices);
	check(webgl_memory_held() == PLAIN_BUFFER, "deleted buffers give back");

	webgl_object_drop(vertices);
	webgl_object_drop(indices);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "buffers go with their context");
}

/* A renderbuffer past the ceiling is refused with the old storage kept. */
static void
test_renderbuffers(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *renderbuffer;
	struct webgl_value value;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	renderbuffer = webgl_create_renderbuffer(context);
	webgl_bind_renderbuffer(context, GL_RENDERBUFFER, renderbuffer);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 512, 512);
	check(webgl_memory_held() == PLAIN_BUFFER + 1U * MIB, "a 512 renderbuffer counts 1 MiB");

	/* 4096 by 4096 would be 64 MiB. */
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 4096, 4096);
	expect(context, GL_OUT_OF_MEMORY, "a storage past the ceiling is OUT_OF_MEMORY");
	webgl_get_renderbuffer_parameter(context, GL_RENDERBUFFER, GL_RENDERBUFFER_WIDTH, &value);
	check(value.as.integers[0] == 512, "the refused storage keeps the old one");
	check(webgl_memory_held() == PLAIN_BUFFER + 1U * MIB, "the refused storage counts nothing");

	/* Halves take 8 bytes a pixel and floats 16. */
	webgl_extension_enable(context, WEBGL_EXT_COLOR_HALF_FLOAT);
	webgl_extension_enable(context, WEBGL_EXT_COLOR_FLOAT);
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA16F, 512, 512);
	check(webgl_memory_held() == PLAIN_BUFFER + 2U * MIB, "a 512 RGBA16F renderbuffer counts 2 MiB");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA32F, 512, 512);
	check(webgl_memory_held() == PLAIN_BUFFER + 4U * MIB, "a 512 RGBA32F renderbuffer counts 4 MiB");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 512, 512);
	check(webgl_memory_held() == PLAIN_BUFFER + 1U * MIB, "and a smaller storage gives back");
	expect(context, GL_NO_ERROR, "the float storages record nothing");

	/* A small storage counts the least of an image, and an empty one nothing. */
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 1, 1);
	check(webgl_memory_held() == PLAIN_BUFFER + WEBGL_IMAGE_LEAST, "a 1 by 1 renderbuffer counts the least of an image");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 0, 0);
	check(webgl_memory_held() == PLAIN_BUFFER, "an empty renderbuffer counts nothing");
	webgl_renderbuffer_storage(context, GL_RENDERBUFFER, GL_RGBA4, 512, 512);

	/* A delete gives back. */
	webgl_delete_renderbuffer(context, renderbuffer);
	check(webgl_memory_held() == PLAIN_BUFFER, "a deleted renderbuffer gives back");
	webgl_object_drop(renderbuffer);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "renderbuffers go with their context");
}

/* generateMipmap counts the chain and is refused when it does not fit. */
static void
test_mipmap(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *small;
	struct webgl_object *large;
	struct webgl_object *buffer;
	uint64_t held;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;

	/* A chain below 64 by 64, eight bytes a texel. */
	small = texture_make(context, 64, NULL);
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	check(webgl_memory_held() == PLAIN_BUFFER + (4096U + 1024U + 256U + 64U + 16U + 4U + 1U) * 8U, "a chain counts its levels");
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	check(webgl_memory_held() == PLAIN_BUFFER + (4096U + 1024U + 256U + 64U + 16U + 4U + 1U) * 8U, "a chain made again counts once");

	/* With 2048 (16 MiB) and a buffer of 22 MiB (44 MiB), a chain below it (5.4 MiB) does not fit. */
	large = texture_make(context, 2048, NULL);
	buffer = webgl_create_buffer(context);
	webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
	webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)(22U * MIB), GL_STATIC_DRAW);
	expect(context, GL_NO_ERROR, "the texture and buffer fit");
	held = webgl_memory_held();
	webgl_generate_mipmap(context, GL_TEXTURE_2D);
	expect(context, GL_OUT_OF_MEMORY, "a chain past the ceiling is OUT_OF_MEMORY");
	check(webgl_memory_held() == held, "the refused chain counts nothing");

	webgl_object_drop(small);
	webgl_object_drop(large);
	webgl_object_drop(buffer);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "chains go with their context");
}

/* The other ways an object goes give back what it took: the collector's drop and a delete while a framebuffer keeps it. */
static void
test_objects_gone(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_object *framebuffer;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;

	/* A texture the page lets go of without deleting: given back once the context is used again. */
	texture = texture_make(context, 256, NULL);
	webgl_bind_texture(context, GL_TEXTURE_2D, NULL);
	webgl_object_drop(texture);
	(void)webgl_context_begin(context);
	check(webgl_memory_held() == PLAIN_BUFFER, "a collected texture gives back at the next use");

	/* One deleted while another framebuffer has it keeps its memory until the framebuffer goes. */
	texture = texture_make(context, 256, NULL);
	framebuffer = webgl_create_framebuffer(context);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, framebuffer);
	webgl_framebuffer_texture_2d(context, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);
	webgl_delete_texture(context, texture);
	check(webgl_memory_held() == PLAIN_BUFFER + MIB / 4U, "an attached deleted texture is still counted");
	webgl_delete_framebuffer(context, framebuffer);
	webgl_object_drop(framebuffer);
	webgl_object_drop(texture);
	(void)webgl_context_begin(context);
	check(webgl_memory_held() == PLAIN_BUFFER, "with the framebuffer gone it is given back");

	/* A texture dropped with no further use goes with the context. */
	texture = texture_make(context, 256, NULL);
	webgl_bind_texture(context, GL_TEXTURE_2D, NULL);
	webgl_object_drop(texture);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "a name still waiting goes with the context");
}

/* A deleted buffer a vertex array keeps counts until the array lets it go, whether the page deletes the array or only drops it. */
static void
test_vertex_arrays(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *array;
	struct webgl_object *buffer;
	unsigned pass;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	webgl_extension_enable(context, WEBGL_EXT_VERTEX_ARRAY);

	/* Once with a delete of the array, once with the page only letting go of it. */
	for (pass = 0U; pass < 2U; pass++) {
		array = webgl_create_vertex_array(context);
		webgl_bind_vertex_array(context, array);
		buffer = webgl_create_buffer(context);
		webgl_bind_buffer(context, GL_ARRAY_BUFFER, buffer);
		webgl_buffer_data_size(context, GL_ARRAY_BUFFER, (int64_t)MIB, GL_STATIC_DRAW);
		webgl_vertex_attrib_pointer(context, 0U, 4, GL_FLOAT, GL_FALSE, 0, 0);
		webgl_bind_buffer(context, GL_ARRAY_BUFFER, NULL);
		webgl_bind_vertex_array(context, NULL);
		expect(context, GL_NO_ERROR, "a buffer is attached to a vertex array");

		webgl_delete_buffer(context, buffer);
		webgl_object_drop(buffer);
		(void)webgl_context_begin(context);
		check(webgl_memory_held() == PLAIN_BUFFER + 2U * MIB, "a deleted buffer a vertex array keeps still counts");

		if (pass == 0U)
			webgl_delete_vertex_array(context, array);
		webgl_object_drop(array);
		(void)webgl_context_begin(context);
		check(webgl_memory_held() == PLAIN_BUFFER, "the array lets it go and it counts no more");
	}

	page_close(session, context);
	check(webgl_memory_held() == 0U, "nothing of the vertex arrays is left");
}

/* A context lost by the page or by its device gives back everything once. */
static void
test_contexts_gone(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_session *other_session;
	struct webgl_context *other;
	struct webgl_object *texture;
	struct webgl_object *lost;
	int error;

	/* Two contexts share the process's count. */
	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	error = page_open(share, 0, &other_session, &other);
	if (error != 0)
		return;
	check(webgl_memory_held() == PLAIN_BUFFER * 2U, "two contexts count together");
	(void)webgl_context_begin(context);
	texture = texture_make(context, 1024, NULL);

	/* The page loses one: its buffer and objects go, the other's stay. */
	webgl_context_lose(context);
	check(webgl_memory_held() == PLAIN_BUFFER, "a lost context holds nothing");
	webgl_context_lose(context);
	check(webgl_memory_held() == PLAIN_BUFFER, "losing again gives nothing more");
	webgl_object_drop(texture);
	webgl_context_destroy(context);
	check(webgl_memory_held() == PLAIN_BUFFER, "destroying the lost one gives nothing more");
	webgl_session_close(session);

	/* A lost device: the context is destroyed without calls of OpenGL ES. */
	(void)webgl_context_begin(other);
	lost = texture_make(other, 512, NULL);
	webgl_session_lose(other_session);
	webgl_object_drop(lost);
	webgl_context_destroy(other);
	webgl_session_close(other_session);
	check(webgl_memory_held() == 0U, "a lost device's context gives everything back");
}

/* A deferred refusal records nothing and is told by the mark, once. */
static void
test_defer(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *texture;
	int error;
	int refused;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	texture = texture_make(context, 4, NULL);
	refused = webgl_context_short(context);
	check(!refused, "no mark without a refusal");

	/* Deferred: no error, the mark once. */
	webgl_context_defer_short(context, 1);
	upload(context, 4096, NULL);
	webgl_context_defer_short(context, 0);
	expect(context, GL_NO_ERROR, "a deferred refusal records nothing");
	refused = webgl_context_short(context);
	check(refused, "the deferred refusal leaves the mark");
	refused = webgl_context_short(context);
	check(!refused, "the mark is read once");

	/* Not deferred: the error and the mark. */
	upload(context, 4096, NULL);
	expect(context, GL_OUT_OF_MEMORY, "a refusal records OUT_OF_MEMORY");
	refused = webgl_context_short(context);
	check(refused, "and leaves the mark");

	webgl_object_drop(texture);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "nothing is left");
}

/* A depth level counts two bytes a texel of shorts and eight of the others, a small one twice. */
static void
test_depth_textures(
	struct gpu_share *share)
{
	struct webgl_session *session;
	struct webgl_context *context;
	struct webgl_object *texture;
	struct webgl_bytes none;
	int error;

	error = page_open(share, 0, &session, &context);
	if (error != 0)
		return;
	webgl_extension_enable(context, WEBGL_EXT_DEPTH_TEXTURE);
	memset(&none, 0, sizeof(none));
	texture = webgl_create_texture(context);
	webgl_bind_texture(context, GL_TEXTURE_2D, texture);

	/* 1024 by 1024 of each type: the image and the copy OpenGL ES keeps of every level of depths. */
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 1024, 1024, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &none);
	expect(context, GL_NO_ERROR, "a depth level of shorts");
	check(webgl_memory_held() == PLAIN_BUFFER + 4U * MIB, "a 1024 depth texture of shorts counts 4 MiB");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 1024, 1024, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &none);
	check(webgl_memory_held() == PLAIN_BUFFER + 8U * MIB, "of integers 8 MiB");
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_DEPTH_STENCIL, 1024, 1024, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, &none);
	check(webgl_memory_held() == PLAIN_BUFFER + 16U * MIB, "with stencil 16 MiB");

	/* A small one. */
	webgl_tex_image_2d(context, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, 4, 4, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, &none);
	check(webgl_memory_held() == PLAIN_BUFFER + WEBGL_IMAGE_LEAST, "a small depth texture counts the least of an image");
	expect(context, GL_NO_ERROR, "the depth levels record nothing");

	webgl_object_drop(texture);
	page_close(session, context);
	check(webgl_memory_held() == 0U, "depth textures go with their context");
}
