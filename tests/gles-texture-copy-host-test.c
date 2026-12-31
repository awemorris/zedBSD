/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the copies a texture is given on the device without waiting
 * for it, over the host's Vulkan (lavapipe): glCopyTexSubImage2D and
 * glCopyTexImage2D from a framebuffer object's texture or renderbuffer,
 * rectangles partly outside it, levels of one texture, cube faces, the
 * order of draws around a copy, the cases the CPU still copies, and the
 * mipmaps glGenerateMipmap blits on the device (of 2D, cube, array, 3D
 * and odd-sized textures, and what follows them).
 *
 * The program's own Vulkan functions stand before the library's: they
 * count the waits and images made, so that what waited and what was made
 * again is checked without timing.
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the pbuffer and of the textures. */
#define SIDE		8

/* The display, its config, and the surfaces and contexts it has made. */
static EGLDisplay display;
static EGLConfig config;
static EGLSurface made_surfaces[4];
static EGLContext made_contexts[4];
static unsigned made_surface_count;
static unsigned made_context_count;

/* The cases that failed. */
static int failures;

/* The submissions, waits and queue idles made, the fence of the last submission and whether it was waited for. */
static unsigned submissions;
static unsigned waits;
static unsigned newest_waits;
static unsigned idles;
static VkFence submitted_fence;

/* The images made and the device memories alive. */
static unsigned images_made;
static int memories_alive;

/* The program that reads a texture's texels, its uniform and two framebuffer objects. */
static GLuint flat;
static GLint flat_step;
static GLuint framebuffer;
static GLuint other_framebuffer;

/* The waits of the newest submission and queue idles before a call checked not to wait. */
static unsigned waits_before;

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_display(void);
static void close_display(void);
static void open_case(void);
static GLuint shader(GLenum type, const char *source);
static void texel(unsigned char *out, int x, int y, unsigned seed);
static GLuint texture_2d(int width, int height, unsigned seed);
static void update_2d(GLuint texture, int x, int y, int width, int height, unsigned seed);
static GLuint painted(int width, int height, unsigned seed);
static void paint(GLenum target, GLuint texture, int level, int width, int height, unsigned seed);
static void read_from(GLenum target, GLuint texture, int level);
static void draw_texture(GLuint texture);
static int pixel_is(int x, int y, unsigned char red, unsigned char green, unsigned char blue);
static int area_has(int left, int bottom, int width, int height, unsigned seed);
static int area_from(int left, int bottom, int width, int height, int from_x, int from_y, unsigned seed);
static int pixel_near(int x, int y, int red, int green, int blue);
static int halved(unsigned seed);
static void read_layer(GLuint texture, int level, int layer);
static void watch(void);
static int waited(void);
static void test_copy_sub(void);
static void test_copy_image(void);
static void test_outside(void);
static void test_levels(void);
static void test_cube(void);
static void test_order(void);
static void test_renderbuffer(void);
static void test_cpu(void);
static void test_mipmaps(void);
static void test_mipmap_shapes(void);

/*
 * Runs each case on a display of its own and reports those that did not
 * hold.
 */
int
main(
	void)
{
	/* The copies on the device. */
	test_copy_sub();
	test_copy_image();
	test_outside();
	test_levels();
	test_cube();
	test_order();
	test_renderbuffer();

	/* The copies the CPU still makes. */
	test_cpu();

	/* The mipmaps blitted on the device. */
	test_mipmaps();
	test_mipmap_shapes();

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/* Counts a submission and remembers its fence. */
VKAPI_ATTR VkResult VKAPI_CALL
vkQueueSubmit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	static PFN_vkQueueSubmit next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkQueueSubmit");

	/* Succeeded: counted and passed on. */
	submissions++;
	submitted_fence = fence;
	result = next(queue, count, submits, fence);
	return result;
}

/* Counts a wait, and one for the newest submission apart. */
VKAPI_ATTR VkResult VKAPI_CALL
vkWaitForFences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 all,
	uint64_t timeout)
{
	static PFN_vkWaitForFences next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkWaitForFences");

	/* Succeeded: counted and passed on. */
	waits++;
	if (fences[0] == submitted_fence)
		newest_waits++;
	result = next(device, count, fences, all, timeout);
	return result;
}

/* Counts the queue idles. */
VKAPI_ATTR VkResult VKAPI_CALL
vkQueueWaitIdle(
	VkQueue queue)
{
	static PFN_vkQueueWaitIdle next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkQueueWaitIdle");

	/* Succeeded: counted and passed on. */
	idles++;
	result = next(queue);
	return result;
}

/* Counts an image made. */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateImage(
	VkDevice device,
	const VkImageCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkImage *image)
{
	static PFN_vkCreateImage next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCreateImage");

	/* A made one is counted. */
	result = next(device, info, allocator, image);
	if (result == VK_SUCCESS)
		images_made++;
	return result;
}

/* Counts a memory allocated. */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDeviceMemory *memory)
{
	static PFN_vkAllocateMemory next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkAllocateMemory");

	/* A made one is counted. */
	result = next(device, info, allocator, memory);
	if (result == VK_SUCCESS)
		memories_alive++;
	return result;
}

/* Counts a memory freed. */
VKAPI_ATTR void VKAPI_CALL
vkFreeMemory(
	VkDevice device,
	VkDeviceMemory memory,
	const VkAllocationCallbacks *allocator)
{
	static PFN_vkFreeMemory next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkFreeMemory");

	/* The count. */
	if (memory != VK_NULL_HANDLE)
		memories_alive--;
	next(device, memory, allocator);
}

/* Prints a case's line and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* One line, with the word the run's script looks for. */
	if (condition) {
		printf("%s: ok\n", name);
		return;
	}
	printf("%s: FAIL\n", name);
	failures++;
}

/* Finds the Vulkan library's own function of a name. */
static void *
vulkan_next(
	const char *name)
{
	void *found;

	/* The next definition after the program's. */
	found = dlsym(RTLD_NEXT, name);
	if (found == NULL) {
		printf("no %s: FAIL\n", name);
		exit(1);
	}

	/* Succeeded: it. */
	return found;
}

/* Makes and initializes the surfaceless display, and finds its config. */
static void
open_display(
	void)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_ALPHA_SIZE, 8, EGL_NONE
	};
	EGLBoolean made;
	EGLint count;

	/* The display and a config. */
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(display, NULL, NULL);
	count = 0;
	if (made == EGL_TRUE)
		made = eglChooseConfig(display, config_attributes, &config, 1, &count);
	if (made != EGL_TRUE || count != 1) {
		printf("no display or config: FAIL\n");
		exit(1);
	}
}

/* Destroys what the display made and terminates it. */
static void
close_display(
	void)
{
	unsigned index;

	/* Nothing current. */
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

	/* Each context and surface left. */
	for (index = 0U; index < made_context_count; index++)
		(void)eglDestroyContext(display, made_contexts[index]);
	for (index = 0U; index < made_surface_count; index++) {
		if (made_surfaces[index] != EGL_NO_SURFACE)
			(void)eglDestroySurface(display, made_surfaces[index]);
	}
	made_context_count = 0U;
	made_surface_count = 0U;
	(void)eglTerminate(display);
}

/* Compiles one shader. */
static GLuint
shader(
	GLenum type,
	const char *source)
{
	GLuint made;
	GLint compiled;
	char log[512];

	/* Compiled from the one string. */
	made = glCreateShader(type);
	glShaderSource(made, 1, &source, NULL);
	glCompileShader(made);
	compiled = 0;
	glGetShaderiv(made, GL_COMPILE_STATUS, &compiled);
	if (compiled == 0) {
		glGetShaderInfoLog(made, sizeof(log), NULL, log);
		printf("no shader (%s): FAIL\n", log);
		exit(1);
	}

	/* Succeeded: the shader. */
	return made;
}

/* The texel of a picture of a seed at a place. */
static void
texel(
	unsigned char *out,
	int x,
	int y,
	unsigned seed)
{
	/* Where it is, and the seed. */
	out[0] = (unsigned char)((x * 30) & 0xff);
	out[1] = (unsigned char)((y * 30) & 0xff);
	out[2] = (unsigned char)seed;
	out[3] = 255U;
}

/* Makes a nearest RGBA8 texture of a picture, left bound on unit 0. */
static GLuint
texture_2d(
	int width,
	int height,
	unsigned seed)
{
	unsigned char *texels;
	GLuint made;
	int x;
	int y;

	/* The picture. */
	texels = malloc((size_t)width * (size_t)height * 4U);
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++)
			texel(texels + ((size_t)y * (size_t)width + (size_t)x) * 4U, x, y, seed);
	}

	/* The texture. */
	glGenTextures(1, &made);
	glBindTexture(GL_TEXTURE_2D, made);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	free(texels);

	/* Succeeded: the texture. */
	return made;
}

/* Replaces a rectangle of a texture with a seed's picture. */
static void
update_2d(
	GLuint texture,
	int x,
	int y,
	int width,
	int height,
	unsigned seed)
{
	unsigned char *texels;
	int column;
	int row;

	/* The rectangle's picture, placed as the whole one's. */
	texels = malloc((size_t)width * (size_t)height * 4U);
	for (row = 0; row < height; row++) {
		for (column = 0; column < width; column++)
			texel(texels + ((size_t)row * (size_t)width + (size_t)column) * 4U, x + column, y + row, seed);
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	free(texels);
}

/* Reports whether a pixel of the read framebuffer has a colour. */
static int
pixel_is(
	int x,
	int y,
	unsigned char red,
	unsigned char green,
	unsigned char blue)
{
	unsigned char read[4];

	/* The one pixel. */
	memset(read, 0, sizeof(read));
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, read);
	if (read[0] != red || read[1] != green || read[2] != blue) {
		printf("  at %d,%d: %u %u %u, not %u %u %u\n", x, y, read[0], read[1], read[2], red, green, blue);
		return 0;
	}

	/* It has. */
	return 1;
}

/* Reports whether an area of the read framebuffer holds a seed's picture. */
static int
area_has(
	int left,
	int bottom,
	int width,
	int height,
	unsigned seed)
{
	unsigned char expected[4];
	int matches;
	int x;
	int y;

	/* Each pixel against the picture at its place. */
	for (y = bottom; y < bottom + height; y++) {
		for (x = left; x < left + width; x++) {
			texel(expected, x, y, seed);
			matches = pixel_is(x, y, expected[0], expected[1], expected[2]);
			if (!matches)
				return 0;
		}
	}

	/* All of it. */
	return 1;
}

/* Opens a display, a surface and a context with the program and framebuffer objects. */
static void
open_case(
	void)
{
	static const EGLint surface_attributes[] = { EGL_WIDTH, SIDE, EGL_HEIGHT, SIDE, EGL_NONE };
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	static const char vertex[] =
		"#version 300 es\n"
		"void main() {\n"
		"	vec2 place = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
		"	gl_Position = vec4(place * 2.0 - 1.0, 0.0, 1.0);\n"
		"}\n";
	static const char fragment[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"precision highp int;\n"
		"uniform sampler2D picture;\n"
		"uniform int step;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = texelFetch(picture, ivec2(gl_FragCoord.xy) * step, 0);\n"
		"}\n";
	EGLSurface surface;
	EGLBoolean made;
	GLuint vertex_shader;
	GLuint fragment_shader;
	GLint linked;

	/* The surface and context, current. */
	open_display();
	surface = eglCreatePbufferSurface(display, config, surface_attributes);
	made_surfaces[made_surface_count] = surface;
	made_surface_count++;
	made_contexts[made_context_count] = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	made = eglMakeCurrent(display, surface, surface, made_contexts[made_context_count]);
	made_context_count++;
	if (made != EGL_TRUE) {
		printf("no context: FAIL\n");
		exit(1);
	}

	/* The program and the framebuffer objects. */
	vertex_shader = shader(GL_VERTEX_SHADER, vertex);
	fragment_shader = shader(GL_FRAGMENT_SHADER, fragment);
	flat = glCreateProgram();
	glAttachShader(flat, vertex_shader);
	glAttachShader(flat, fragment_shader);
	glLinkProgram(flat);
	linked = 0;
	glGetProgramiv(flat, GL_LINK_STATUS, &linked);
	if (linked == 0) {
		printf("no program: FAIL\n");
		exit(1);
	}
	flat_step = glGetUniformLocation(flat, "step");
	glGenFramebuffers(1, &framebuffer);
	glGenFramebuffers(1, &other_framebuffer);
	glViewport(0, 0, SIDE, SIDE);
}

/* Draws a picture into a level of a texture through a framebuffer object, leaving the default one bound. */
static void
paint(
	GLenum target,
	GLuint texture,
	int level,
	int width,
	int height,
	unsigned seed)
{
	GLuint picture;

	/* The picture read texel for texel. */
	picture = texture_2d(width, height, seed);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texture, level);
	glViewport(0, 0, width, height);
	glUseProgram(flat);
	glUniform1i(flat_step, 1);
	glBindTexture(GL_TEXTURE_2D, picture);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glViewport(0, 0, SIDE, SIDE);
	glDeleteTextures(1, &picture);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* Makes a texture a framebuffer object drew a picture into. */
static GLuint
painted(
	int width,
	int height,
	unsigned seed)
{
	GLuint made;

	/* A level of its own, then the picture drawn. */
	made = texture_2d(width, height, 100U);
	paint(GL_TEXTURE_2D, made, 0, width, height, seed);

	/* Succeeded: the texture. */
	return made;
}

/* Binds the other framebuffer object to a level of a texture as what is read. */
static void
read_from(
	GLenum target,
	GLuint texture,
	int level)
{
	/* Read and drawn alike. */
	glBindFramebuffer(GL_FRAMEBUFFER, other_framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texture, level);
}

/* Draws a texture's level 0 onto the default framebuffer, which is left bound. */
static void
draw_texture(
	GLuint texture)
{
	/* The whole viewport. */
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glUseProgram(flat);
	glUniform1i(flat_step, 1);
	glBindTexture(GL_TEXTURE_2D, texture);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* Reports whether an area of the read framebuffer holds a seed's picture from another place. */
static int
area_from(
	int left,
	int bottom,
	int width,
	int height,
	int from_x,
	int from_y,
	unsigned seed)
{
	unsigned char expected[4];
	int matches;
	int x;
	int y;

	/* Each pixel against the picture at the place it came from. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			texel(expected, from_x + x, from_y + y, seed);
			matches = pixel_is(left + x, bottom + y, expected[0], expected[1], expected[2]);
			if (!matches)
				return 0;
		}
	}

	/* All of it. */
	return 1;
}

/* Remembers the waits before a call. */
static void
watch(
	void)
{
	/* Those of the newest submission, and the idles. */
	waits_before = newest_waits + idles;
}

/* Reports whether the call since watch waited for the device. */
static int
waited(
	void)
{
	/* Any more. */
	if (newest_waits + idles != waits_before)
		return 1;

	/* Succeeded: none. */
	return 0;
}

/* glCopyTexSubImage2D from a drawn texture: on the device, in place. */
static void
test_copy_sub(
	void)
{
	GLuint source;
	GLuint texture;
	unsigned images;
	unsigned round;
	int matches;

	/* A texture drawn with once, so its image stands. */
	open_case();
	source = painted(SIDE, SIDE, 3U);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_texture(texture);
	images = images_made;

	/* Copies of parts, none waited for. */
	for (round = 0U; round < 3U; round++) {
		read_from(GL_TEXTURE_2D, source, 0);
		glBindTexture(GL_TEXTURE_2D, texture);
		watch();
		glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 1, 2, 3, 1, 4, 5);
		matches = waited();
		check("copy sub: nothing waited for", !matches);
	}
	draw_texture(texture);
	check("copy sub: the rectangle", area_from(1, 2, 4, 5, 3, 1, 3U));
	check("copy sub: the rest stays", area_has(0, 0, SIDE, 2, 1U) && area_has(6, 0, 2, SIDE, 1U) && area_has(0, 7, SIDE, 1, 1U));
	check("copy sub: the image kept", images_made == images);
	check("copy sub: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* glCopyTexImage2D at the same size keeps the image; another size makes one. */
static void
test_copy_image(
	void)
{
	GLuint source;
	GLuint texture;
	unsigned images;
	int matches;

	/* The same size. */
	open_case();
	source = painted(SIDE, SIDE, 3U);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_texture(texture);
	images = images_made;
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	watch();
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, SIDE, SIDE, 0);
	matches = waited();
	check("copy image: the same size not waited for", !matches);
	check("copy image: the image kept", images_made == images);
	draw_texture(texture);
	check("copy image: the pixels", area_has(0, 0, SIDE, SIDE, 3U));

	/* Another size, then the same again. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 4, 4, 0);
	read_from(GL_TEXTURE_2D, texture, 0);
	check("copy image: another size", area_from(0, 0, 4, 4, 2, 1, 3U));
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	watch();
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 4, 4, 0);
	matches = waited();
	check("copy image: the new size not waited for again", !matches);
	read_from(GL_TEXTURE_2D, texture, 0);
	check("copy image: the pixels after", area_from(0, 0, 4, 4, 1, 1, 3U));

	/* A fresh texture with no level yet. */
	glGenTextures(1, &texture);
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, SIDE, SIDE, 0);
	read_from(GL_TEXTURE_2D, texture, 0);
	check("copy image: a fresh texture", area_has(0, 0, SIDE, SIDE, 3U));
	check("copy image: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Rectangles partly outside the framebuffer, and origins below it. */
static void
test_outside(
	void)
{
	GLuint source;
	GLuint texture;

	/* A part below and left of the framebuffer: those texels stay. */
	open_case();
	source = painted(SIDE, SIDE, 3U);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_texture(texture);
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, -2, -3, SIDE, SIDE);
	draw_texture(texture);
	check("outside: the part inside", area_from(2, 3, 6, 5, 0, 0, 3U));
	check("outside: the part outside stays", area_has(0, 0, 2, SIDE, 1U) && area_has(0, 0, SIDE, 3, 1U));

	/* A part past the right and the top. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 5, 6, SIDE, SIDE);
	draw_texture(texture);
	check("outside: past the far edges", area_from(0, 0, 3, 2, 5, 6, 3U));
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIDE, SIDE, 2, 2);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, -100000, 0, 2, 2);
	draw_texture(texture);
	check("outside: far away changes nothing", area_from(0, 0, 3, 2, 5, 6, 3U));

	/* A new level partly outside has zeros there. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, -2, 0, SIDE, SIDE, 0);
	read_from(GL_TEXTURE_2D, texture, 0);
	check("outside: a new level's zeros", pixel_is(0, 0, 0U, 0U, 0U) && pixel_is(1, 7, 0U, 0U, 0U));
	check("outside: a new level's pixels", area_from(2, 0, 6, SIDE, 0, 0, 3U));
	check("outside: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Copies between levels of one texture, and into the level read. */
static void
test_levels(
	void)
{
	GLuint texture;
	int matches;

	/* A drawn level 0 and a level 1 of its own, both in the image. */
	open_case();
	texture = texture_2d(SIDE, SIDE, 1U);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, SIDE / 2, SIDE / 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	paint(GL_TEXTURE_2D, texture, 0, SIDE, SIDE, 3U);
	glBindTexture(GL_TEXTURE_2D, texture);
	read_from(GL_TEXTURE_2D, texture, 0);
	watch();
	glCopyTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 1, 2, SIDE / 2, SIDE / 2);
	matches = waited();
	check("levels: another level not waited for", !matches);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("levels: the other level", area_from(0, 0, SIDE / 2, SIDE / 2, 1, 2, 3U));

	/* Into the level read: the CPU copies it. */
	read_from(GL_TEXTURE_2D, texture, 0);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, 2, 2);
	check("levels: the level read, changed", area_from(0, 0, 2, 2, 4, 4, 3U));
	check("levels: the level read, the rest", area_from(2, 2, 6, 6, 2, 2, 3U));
	check("levels: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A cube map's face. */
static void
test_cube(
	void)
{
	GLuint source;
	GLuint cube;
	unsigned face;
	int matches;

	/* Every face, then one copied into. */
	open_case();
	source = painted(SIDE, SIDE, 3U);
	glGenTextures(1, &cube);
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	for (face = 0U; face < 6U; face++)
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	read_from(GL_TEXTURE_CUBE_MAP_POSITIVE_Y, cube, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	watch();
	glCopyTexSubImage2D(GL_TEXTURE_CUBE_MAP_NEGATIVE_X, 0, 0, 0, 0, 0, SIDE, SIDE);
	matches = waited();
	check("cube: not waited for", !matches);
	read_from(GL_TEXTURE_CUBE_MAP_NEGATIVE_X, cube, 0);
	check("cube: the face", area_has(0, 0, SIDE, SIDE, 3U));
	read_from(GL_TEXTURE_CUBE_MAP_POSITIVE_Y, cube, 0);
	check("cube: another face stays", pixel_is(3, 3, 255U, 0U, 0U));
	check("cube: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Draws, a copy and draws in one frame keep their order. */
static void
test_order(
	void)
{
	GLuint source;
	GLuint texture;

	/* The source red, copied, then green; the copy holds red. */
	open_case();
	source = texture_2d(SIDE, SIDE, 1U);
	texture = texture_2d(SIDE, SIDE, 2U);
	draw_texture(texture);
	read_from(GL_TEXTURE_2D, source, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SIDE, SIDE);
	glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_texture(texture);
	check("order: the copy of the first clear", pixel_is(2, 2, 255U, 0U, 0U) && pixel_is(7, 7, 255U, 0U, 0U));

	/* A change of part of the copy follows it. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SIDE, SIDE);
	update_2d(texture, 4, 4, 4, 4, 9U);
	draw_texture(texture);
	check("order: the change after the copy", area_has(4, 4, 4, 4, 9U));
	check("order: the copy elsewhere", pixel_is(1, 1, 0U, 255U, 0U));
	check("order: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A renderbuffer read, deleted right after. */
static void
test_renderbuffer(
	void)
{
	GLuint renderbuffer;
	GLuint texture;
	int matches;

	/* A cleared renderbuffer. */
	open_case();
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_texture(texture);
	glGenRenderbuffers(1, &renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, SIDE, SIDE);
	glBindFramebuffer(GL_FRAMEBUFFER, other_framebuffer);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindTexture(GL_TEXTURE_2D, texture);
	watch();
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 4, 4);
	matches = waited();
	check("renderbuffer: not waited for", !matches);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDeleteRenderbuffers(1, &renderbuffer);
	draw_texture(texture);
	check("renderbuffer: the copy", pixel_is(1, 1, 0U, 0U, 255U));
	check("renderbuffer: the rest", area_has(4, 4, 4, 4, 1U));
	check("renderbuffer: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Copies the CPU makes: from the surface, into another format, a luminance level. */
static void
test_cpu(
	void)
{
	GLuint source;
	GLuint texture;
	GLuint rgb;
	GLuint luminance;

	/* From the surface, whose rows run the other way. */
	open_case();
	source = painted(SIDE, SIDE, 3U);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_texture(source);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SIDE, SIDE);
	draw_texture(texture);
	check("cpu: from the surface", area_has(0, 0, SIDE, SIDE, 3U));

	/* Into a level without alpha. */
	read_from(GL_TEXTURE_2D, source, 0);
	glGenTextures(1, &rgb);
	glBindTexture(GL_TEXTURE_2D, rgb);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 0, 0, SIDE, SIDE, 0);
	draw_texture(rgb);
	check("cpu: into RGB", area_has(0, 0, SIDE, SIDE, 3U));

	/* Into a luminance level (red read into every channel). */
	read_from(GL_TEXTURE_2D, source, 0);
	glGenTextures(1, &luminance);
	glBindTexture(GL_TEXTURE_2D, luminance);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 0, 0, SIDE, SIDE, 0);
	draw_texture(luminance);
	check("cpu: into luminance", pixel_is(3, 0, 90U, 90U, 90U));

	/* A level the device copied into, then changed by the CPU: read back first. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, 4, 4);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 6, 6, 0, 0, 2, 2);
	draw_texture(texture);
	check("cpu: after a device copy, the copy stays", area_from(0, 0, 4, 4, 1, 1, 3U));
	check("cpu: after a device copy, the change", pixel_is(6, 6, 255U, 0U, 0U) && pixel_is(7, 7, 255U, 0U, 0U));
	check("cpu: after a device copy, the rest", area_from(4, 0, 4, 4, 4, 0, 3U));

	/* Mipmaps of a level the device copied into. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SIDE, SIDE);
	glGenerateMipmap(GL_TEXTURE_2D);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("cpu: mipmaps of a device copy", pixel_is(0, 0, 15U, 15U, 3U) && pixel_is(3, 2, 195U, 135U, 3U));
	check("cpu: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Reports whether a pixel of the read framebuffer has a colour within two steps. */
static int
pixel_near(
	int x,
	int y,
	int red,
	int green,
	int blue)
{
	unsigned char read[4];

	/* The one pixel. */
	memset(read, 0, sizeof(read));
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, read);
	if (abs((int)read[0] - red) > 2 || abs((int)read[1] - green) > 2 || abs((int)read[2] - blue) > 2) {
		printf("  at %d,%d: %u %u %u, not %d %d %d\n", x, y, read[0], read[1], read[2], red, green, blue);
		return 0;
	}

	/* It has. */
	return 1;
}

/* Reports whether the read framebuffer holds level 1 of a seed's picture, each texel the mean of four. */
static int
halved(
	unsigned seed)
{
	int matches;
	int x;
	int y;

	/* Each texel: the picture's x * 30 and y * 30 averaged over two of each. */
	for (y = 0; y < SIDE / 2; y++) {
		for (x = 0; x < SIDE / 2; x++) {
			matches = pixel_near(x, y, 60 * x + 15, 60 * y + 15, (int)seed);
			if (!matches)
				return 0;
		}
	}

	/* All of it. */
	return 1;
}

/* Binds the other framebuffer object to a layer (or slice) of a level as what is read. */
static void
read_layer(
	GLuint texture,
	int level,
	int layer)
{
	/* Read and drawn alike. */
	glBindFramebuffer(GL_FRAMEBUFFER, other_framebuffer);
	glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, level, layer);
}

/* Mipmaps of a drawn level and of a level the CPU gave, then changes of the levels made. */
static void
test_mipmaps(
	void)
{
	static unsigned char texels[SIDE * SIDE * 4];
	static unsigned char green[16];
	GLuint texture;
	GLuint source;
	unsigned images;
	int matches;
	int index;
	int x;
	int y;

	/* A drawn level 0 alone: the image is made again with the levels, from the one before. */
	open_case();
	source = painted(SIDE, SIDE, 9U);
	texture = painted(SIDE, SIDE, 3U);
	images = images_made;
	glBindTexture(GL_TEXTURE_2D, texture);
	watch();
	glGenerateMipmap(GL_TEXTURE_2D);
	matches = waited();
	check("mipmaps: a drawn level not waited for", !matches);
	check("mipmaps: one image with the levels", images_made == images + 1U);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("mipmaps: level 1", halved(3U));
	read_from(GL_TEXTURE_2D, texture, 3);
	check("mipmaps: level 3", pixel_near(0, 0, 105, 105, 3));
	read_from(GL_TEXTURE_2D, texture, 0);
	check("mipmaps: level 0 kept", area_has(0, 0, SIDE, SIDE, 3U));

	/* Drawn again, made again in the standing image. */
	paint(GL_TEXTURE_2D, texture, 0, SIDE, SIDE, 4U);
	images = images_made;
	glBindTexture(GL_TEXTURE_2D, texture);
	watch();
	glGenerateMipmap(GL_TEXTURE_2D);
	matches = waited();
	check("mipmaps: again not waited for", !matches);
	check("mipmaps: the image kept", images_made == images);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("mipmaps: level 1 again", halved(4U));

	/* A level 0 given by the CPU at the same size. */
	for (y = 0; y < SIDE; y++) {
		for (x = 0; x < SIDE; x++)
			texel(texels + (y * SIDE + x) * 4, x, y, 5U);
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	images = images_made;
	watch();
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	glGenerateMipmap(GL_TEXTURE_2D);
	matches = waited();
	check("mipmaps: of new texels not waited for", !matches);
	check("mipmaps: of new texels in the image", images_made == images);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("mipmaps: of new texels", halved(5U));

	/* A part of a made level changed by the CPU: the rest stays. */
	for (index = 0; index < 4; index++) {
		green[index * 4] = 0U;
		green[index * 4 + 1] = 255U;
		green[index * 4 + 2] = 0U;
		green[index * 4 + 3] = 255U;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexSubImage2D(GL_TEXTURE_2D, 1, 2, 2, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, green);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("mipmaps: a part of a level changed", pixel_is(2, 2, 0U, 255U, 0U) && pixel_is(3, 3, 0U, 255U, 0U));
	check("mipmaps: the rest of it", pixel_near(0, 0, 15, 15, 5) && pixel_near(3, 0, 195, 15, 5) && pixel_near(1, 3, 75, 195, 5));

	/* A part of a made level copied into on the device, and read back by a CPU copy over another part. */
	read_from(GL_TEXTURE_2D, source, 0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 4, 4, 2, 2);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 1, 2, 0, 0, 0, 2, 2);
	read_from(GL_TEXTURE_2D, texture, 1);
	check("mipmaps: a device copy into a level", area_from(0, 0, 2, 2, 4, 4, 9U));
	check("mipmaps: a CPU copy beside it", pixel_is(2, 0, 255U, 0U, 0U) && pixel_is(3, 1, 255U, 0U, 0U));
	check("mipmaps: the rest after", pixel_near(0, 3, 15, 195, 5));

	/* Made again after those, and another level given at a new size reads the others back. */
	glBindTexture(GL_TEXTURE_2D, texture);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	read_from(GL_TEXTURE_2D, texture, 0);
	check("mipmaps: level 0 after a level of another size", area_has(0, 0, SIDE, SIDE, 5U));
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, SIDE / 2, SIDE / 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	read_from(GL_TEXTURE_2D, texture, 2);
	check("mipmaps: level 2 after them", pixel_near(0, 0, 45, 45, 5) && pixel_near(1, 1, 165, 165, 5));
	check("mipmaps: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Mipmaps of an odd size, a cube map, a 2D array and a 3D texture. */
static void
test_mipmap_shapes(
	void)
{
	static unsigned char texels[SIDE * SIDE * 4];
	GLuint odd;
	GLuint cube;
	GLuint array;
	GLuint volume;
	unsigned face;
	int matches;
	int index;

	/* 5 by 3 of one colour: every level that colour. */
	open_case();
	for (index = 0; index < SIDE * SIDE; index++) {
		texels[index * 4] = 40U;
		texels[index * 4 + 1] = 80U;
		texels[index * 4 + 2] = 120U;
		texels[index * 4 + 3] = 255U;
	}
	glGenTextures(1, &odd);
	glBindTexture(GL_TEXTURE_2D, odd);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 5, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	draw_texture(odd);
	glBindTexture(GL_TEXTURE_2D, odd);
	glGenerateMipmap(GL_TEXTURE_2D);
	read_from(GL_TEXTURE_2D, odd, 1);
	check("shapes: an odd size's level 1", pixel_near(0, 0, 40, 80, 120) && pixel_near(1, 0, 40, 80, 120));
	read_from(GL_TEXTURE_2D, odd, 2);
	check("shapes: an odd size's level 2", pixel_near(0, 0, 40, 80, 120));

	/* A cube map, each face its colour. */
	glGenTextures(1, &cube);
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	for (face = 0U; face < 6U; face++) {
		for (index = 0; index < SIDE * SIDE; index++)
			texels[index * 4] = (unsigned char)(40U * face);
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	}
	read_from(GL_TEXTURE_CUBE_MAP_POSITIVE_X, cube, 0);
	check("shapes: the cube's image made", pixel_is(0, 0, 0U, 80U, 120U));
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	watch();
	glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
	matches = waited();
	check("shapes: the cube not waited for", !matches);
	for (face = 0U; face < 6U; face++) {
		read_from(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, cube, 1);
		check("shapes: a face's level 1", pixel_near(2, 2, 40 * (int)face, 80, 120));
	}

	/* A 2D array of two layers, each its colour. */
	for (index = 0; index < SIDE * SIDE; index++) {
		texels[index * 4] = 200U;
		texels[index * 4 + 1] = 0U;
		texels[index * 4 + 2] = 0U;
		if (index >= SIDE * SIDE / 2) {
			texels[index * 4] = 0U;
			texels[index * 4 + 1] = 200U;
		}
	}
	glGenTextures(1, &array);
	glBindTexture(GL_TEXTURE_2D_ARRAY, array);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, SIDE, SIDE / 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	read_layer(array, 0, 0);
	check("shapes: the array's image made", pixel_is(0, 0, 200U, 0U, 0U));
	glBindTexture(GL_TEXTURE_2D_ARRAY, array);
	glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
	read_layer(array, 1, 0);
	check("shapes: layer 0's level 1", pixel_near(1, 1, 200, 0, 0));
	read_layer(array, 1, 1);
	check("shapes: layer 1's level 1", pixel_near(1, 1, 0, 200, 0));

	/* A 3D texture of two slices, which level 1 averages. */
	glGenTextures(1, &volume);
	glBindTexture(GL_TEXTURE_3D, volume);
	glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, SIDE, SIDE / 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	read_layer(volume, 0, 0);
	check("shapes: the volume's image made", pixel_is(0, 0, 200U, 0U, 0U));
	glBindTexture(GL_TEXTURE_3D, volume);
	glGenerateMipmap(GL_TEXTURE_3D);
	read_layer(volume, 1, 0);
	check("shapes: the slices averaged", pixel_near(1, 1, 100, 100, 0));
	check("shapes: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}
