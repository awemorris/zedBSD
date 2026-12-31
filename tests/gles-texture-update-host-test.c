/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a texture's updates that do not wait for the GPU and do not
 * make the image again, over the host's Vulkan (lavapipe): sub-images and
 * same-size images copied into the standing image, draws before and after
 * an update in one frame (sampled, drawn into by a framebuffer object,
 * with glFlush, with mipmaps), large updates, cube maps, arrays, 3D, depth
 * and odd sizes, levels drawn into, and the updates' order across two
 * surfaces and two contexts, a destroyed surface among them.  The levels
 * let go on the CPU once their image has them are changed, copied into,
 * mipmapped, specified again and read back: with a draw surface and
 * without one, without memory and on a lost device.
 *
 * The program's own Vulkan functions stand before the library's: they
 * count the submissions, waits, images made, images read back and memories
 * alive, so that what waited, what was made again and what came back to the
 * CPU is checked without timing; they also refuse memory or lose the device
 * when a case asks them to.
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

/* The side of each pbuffer. */
#define SIDE		8

/* The side of the texture too large for the frame's stream (over 4 MiB). */
#define LARGE		1100

/* The frames measured when two surfaces take turns. */
#define TURNS		20

/* The sides of textures whose level 0 the library lets go on the CPU: 64 KiB or more. */
#define KEPT_SIDE	128
#define CHAIN_SIDE	256

/* The side of a texture whose read back needs memory of its own. */
#define HUGE_SIDE	2048

/* The step between the texels read across a texture of KEPT_SIDE. */
#define KEPT_STEP	17

/* A context with the programs that read the textures. */
struct drawer {
	EGLContext context;
	GLuint flat;
	GLuint cube;
	GLuint array;
	GLuint volume;
	GLuint depth;
	GLint cube_face;
	GLint cube_texel;
	GLint array_layer;
	GLint volume_layer;
	GLint flat_step;
	GLuint framebuffer;
};

/* The display, its config, and the surfaces and contexts it has made. */
static EGLDisplay display;
static EGLConfig config;
static EGLSurface made_surfaces[8];
static EGLContext made_contexts[8];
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

/* The copies of an image to a buffer recorded (a read back), and whether memory is refused or the device is to be lost. */
static unsigned readbacks;
static int refuse_memory;
static int lose_device;

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_display(void);
static void close_display(void);
static EGLSurface make_surface(int unwaited);
static void destroy_surface(EGLSurface surface);
static void open_drawer(EGLSurface surface, struct drawer *drawer);
static void use_drawer(EGLSurface surface, const struct drawer *drawer);
static GLuint shader(GLenum type, const char *source);
static GLuint program(const char *fragment);
static void texel(unsigned char *out, int x, int y, unsigned seed);
static GLuint texture_2d(int width, int height, unsigned seed);
static void update_2d(GLuint texture, int x, int y, int width, int height, unsigned seed);
static void draw_columns(const struct drawer *drawer, GLuint texture, int left, int width);
static int pixel_is(int x, int y, unsigned char red, unsigned char green, unsigned char blue);
static int column_has(int x, unsigned seed);
static int area_has(int left, int bottom, int width, int height, unsigned seed);
static void test_same_image(void);
static void test_no_wait(void);
static void test_in_frame(void);
static void test_many(void);
static void test_flush(void);
static void test_drawn(void);
static void test_attached(void);
static void test_mipmap(void);
static void test_large(void);
static void test_shapes(void);
static void test_small_formats(void);
static void test_leave_copies(void);
static void test_leave_prelude(void);
static void test_foreign(void);
static void test_drawn_elsewhere(void);
static void test_shared_surface(void);
static void test_left_behind(void);
static void test_destroy(int drawn);
static void test_turns_waited(void);
static unsigned turns_unwaited(int alternate);
static void test_turns_unwaited(void);
static void draw_step(const struct drawer *drawer, GLuint texture, int step);
static int step_has(int step, unsigned seed);
static int level_has(const struct drawer *drawer, GLuint texture, int level, int x, int y, unsigned seed);
static void specify(GLenum target, int level, int side, GLenum internal, GLenum format, unsigned seed);
static void test_let_go(void);
static void test_let_go_copies(void);
static void test_let_go_chain(void);
static void test_let_go_surfaceless(void);
static void test_let_go_without_memory(void);
static void test_let_go_lost(void);

/*
 * Runs each case on a display of its own and reports those that did not
 * hold.
 */
int
main(
	void)
{
	/* The image kept, and nothing waited for. */
	test_same_image();
	test_no_wait();

	/* Draws before and after an update in one frame. */
	test_in_frame();
	test_many();
	test_flush();

	/* Textures drawn into, attached and mipmapped. */
	test_drawn();
	test_attached();
	test_mipmap();

	/* Sizes, shapes and formats. */
	test_large();
	test_shapes();
	test_small_formats();

	/* Across surfaces and contexts. */
	test_leave_copies();
	test_leave_prelude();
	test_foreign();
	test_drawn_elsewhere();
	test_shared_surface();
	test_left_behind();
	test_destroy(0);
	test_destroy(1);
	test_turns_waited();
	test_turns_unwaited();

	/* Levels let go on the CPU. */
	test_let_go();
	test_let_go_copies();
	test_let_go_chain();
	test_let_go_surfaceless();
	test_let_go_without_memory();
	test_let_go_lost();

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

	/* A device to be lost takes nothing. */
	if (lose_device)
		return VK_ERROR_DEVICE_LOST;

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

	/* Refused when a case asks. */
	if (refuse_memory)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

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

/* Counts an image copied into a buffer. */
VKAPI_ATTR void VKAPI_CALL
vkCmdCopyImageToBuffer(
	VkCommandBuffer command,
	VkImage image,
	VkImageLayout layout,
	VkBuffer buffer,
	uint32_t count,
	const VkBufferImageCopy *regions)
{
	static PFN_vkCmdCopyImageToBuffer next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCmdCopyImageToBuffer");

	/* The count. */
	readbacks++;
	next(command, image, layout, buffer, count, regions);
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

/* Makes a pbuffer, unwaited or not. */
static EGLSurface
make_surface(
	int unwaited)
{
	EGLint attributes[7];
	EGLSurface surface;

	/* The size, and the attribute when asked. */
	attributes[0] = EGL_WIDTH;
	attributes[1] = SIDE;
	attributes[2] = EGL_HEIGHT;
	attributes[3] = SIDE;
	attributes[4] = EGL_NONE;
	if (unwaited) {
		attributes[4] = EGL_UNWAITED_SWAP_ZEDBSD;
		attributes[5] = EGL_TRUE;
		attributes[6] = EGL_NONE;
	}
	surface = eglCreatePbufferSurface(display, config, attributes);
	if (surface == EGL_NO_SURFACE) {
		printf("no surface: FAIL\n");
		exit(1);
	}
	made_surfaces[made_surface_count] = surface;
	made_surface_count++;

	/* Succeeded: the surface. */
	return surface;
}

/* Destroys a surface and forgets it. */
static void
destroy_surface(
	EGLSurface surface)
{
	EGLBoolean destroyed;
	unsigned index;

	/* Destroyed. */
	destroyed = eglDestroySurface(display, surface);
	check("a surface left is destroyed", destroyed == EGL_TRUE);

	/* Not destroyed again at the end. */
	for (index = 0U; index < made_surface_count; index++) {
		if (made_surfaces[index] == surface)
			made_surfaces[index] = EGL_NO_SURFACE;
	}
}

/* Makes a context current on a surface, with its programs and framebuffer. */
static void
open_drawer(
	EGLSurface surface,
	struct drawer *drawer)
{
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	static const char flat[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"precision highp int;\n"
		"uniform sampler2D picture;\n"
		"uniform int step;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = texelFetch(picture, ivec2(gl_FragCoord.xy) * step, 0);\n"
		"}\n";
	static const char cube[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"precision highp int;\n"
		"uniform samplerCube picture;\n"
		"uniform int face;\n"
		"uniform ivec2 texel;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	vec2 at = (vec2(texel) + 0.5) / 4.0 * 2.0 - 1.0;\n"
		"	vec3 direction = vec3(1.0, -at.y, -at.x);\n"
		"	if (face == 3)\n"
		"		direction = vec3(at.x, -1.0, -at.y);\n"
		"	color = textureLod(picture, direction, 0.0);\n"
		"}\n";
	static const char array[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"precision highp int;\n"
		"uniform highp sampler2DArray picture;\n"
		"uniform int layer;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = texelFetch(picture, ivec3(gl_FragCoord.xy, layer), 0);\n"
		"}\n";
	static const char volume[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"precision highp int;\n"
		"uniform highp sampler3D picture;\n"
		"uniform int layer;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = texelFetch(picture, ivec3(gl_FragCoord.xy, layer), 0);\n"
		"}\n";
	static const char depth[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform highp sampler2D picture;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = vec4(texelFetch(picture, ivec2(gl_FragCoord.xy), 0).r, 0.0, 0.0, 1.0);\n"
		"}\n";
	EGLBoolean made;

	/* The context, current. */
	drawer->context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	made_contexts[made_context_count] = drawer->context;
	made_context_count++;
	made = eglMakeCurrent(display, surface, surface, drawer->context);
	if (made != EGL_TRUE) {
		printf("no context: FAIL\n");
		exit(1);
	}

	/* The programs and their uniforms. */
	drawer->flat = program(flat);
	drawer->cube = program(cube);
	drawer->array = program(array);
	drawer->volume = program(volume);
	drawer->depth = program(depth);
	drawer->flat_step = glGetUniformLocation(drawer->flat, "step");
	drawer->cube_face = glGetUniformLocation(drawer->cube, "face");
	drawer->cube_texel = glGetUniformLocation(drawer->cube, "texel");
	drawer->array_layer = glGetUniformLocation(drawer->array, "layer");
	drawer->volume_layer = glGetUniformLocation(drawer->volume, "layer");
	glGenFramebuffers(1, &drawer->framebuffer);
}

/* Makes a context current again on a surface. */
static void
use_drawer(
	EGLSurface surface,
	const struct drawer *drawer)
{
	EGLBoolean made;

	/* Current again. */
	made = eglMakeCurrent(display, surface, surface, drawer->context);
	if (made != EGL_TRUE) {
		printf("no current: FAIL\n");
		exit(1);
	}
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

/* Links a program of a full-viewport triangle and a fragment shader. */
static GLuint
program(
	const char *fragment)
{
	static const char vertex[] =
		"#version 300 es\n"
		"void main() {\n"
		"	vec2 place = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
		"	gl_Position = vec4(place * 2.0 - 1.0, 0.0, 1.0);\n"
		"}\n";
	GLuint vertex_shader;
	GLuint fragment_shader;
	GLuint made;
	GLint linked;

	/* The two shaders. */
	vertex_shader = shader(GL_VERTEX_SHADER, vertex);
	fragment_shader = shader(GL_FRAGMENT_SHADER, fragment);

	/* Linked. */
	made = glCreateProgram();
	glAttachShader(made, vertex_shader);
	glAttachShader(made, fragment_shader);
	glLinkProgram(made);
	linked = 0;
	glGetProgramiv(made, GL_LINK_STATUS, &linked);
	if (linked == 0) {
		printf("no program: FAIL\n");
		exit(1);
	}

	/* Succeeded: the program. */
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

/* Draws a texture's texels into the columns of a viewport of SIDE. */
static void
draw_columns(
	const struct drawer *drawer,
	GLuint texture,
	int left,
	int width)
{
	/* The columns alone. */
	glViewport(0, 0, SIDE, SIDE);
	glUseProgram(drawer->flat);
	glUniform1i(drawer->flat_step, 1);
	glBindTexture(GL_TEXTURE_2D, texture);
	glEnable(GL_SCISSOR_TEST);
	glScissor(left, 0, width, SIDE);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisable(GL_SCISSOR_TEST);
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

/* Reports whether a column holds a seed's picture. */
static int
column_has(
	int x,
	unsigned seed)
{
	int matches;

	/* The column's pixels. */
	matches = area_has(x, 0, 1, SIDE, seed);
	return matches;
}

/* An update of the same shape keeps the image; a new size makes one. */
static void
test_same_image(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	unsigned char *texels;
	unsigned made;
	int left;
	int inside;
	int column;
	int row;

	/* A texture drawn once, so its image stands. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, SIDE);
	(void)eglSwapBuffers(display, surface);

	/* A rectangle replaced: no new image, and the rest stays. */
	made = images_made;
	update_2d(texture, 2, 3, 4, 3, 2U);
	draw_columns(&drawer, texture, 0, SIDE);
	inside = area_has(2, 3, 4, 3, 2U);
	left = area_has(0, 0, 2, SIDE, 1U);
	check("a sub-image: the rectangle changed", inside);
	check("a sub-image: the rest stays", left);
	check("a sub-image: no new image", images_made == made);

	/* The whole level again at its size: copied in place too. */
	texels = malloc(SIDE * SIDE * 4U);
	for (row = 0; row < SIDE; row++) {
		for (column = 0; column < SIDE; column++)
			texel(texels + (row * SIDE + column) * 4, column, row, 3U);
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	draw_columns(&drawer, texture, 0, SIDE);
	inside = area_has(0, 0, SIDE, SIDE, 3U);
	check("the same size again: drawn", inside);
	check("the same size again: no new image", images_made == made);

	/* Another size makes the image again. */
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE / 2, SIDE / 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	free(texels);
	draw_columns(&drawer, texture, 0, SIDE / 2);
	check("another size: a new image", images_made > made);
	check("same image: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* An update and the draw after it make no submission and no wait. */
static void
test_no_wait(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	unsigned submitted;
	unsigned waited;
	unsigned idled;

	/* A texture drawn once. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, SIDE);
	(void)eglSwapBuffers(display, surface);

	/* Updates and draws, sub and whole, in one frame. */
	draw_columns(&drawer, texture, 0, 2);
	submitted = submissions;
	waited = waits;
	idled = idles;
	update_2d(texture, 0, 0, 3, 3, 2U);
	draw_columns(&drawer, texture, 2, 2);
	update_2d(texture, 0, 0, SIDE, SIDE, 4U);
	draw_columns(&drawer, texture, 4, 4);
	check("an update: no submission", submissions == submitted);
	check("an update: no wait", waits == waited && idles == idled);
	check("an update: the last draw has it", column_has(7, 4U));
	close_display();
}

/* Draws before and after an update in one frame see the old and new texels. */
static void
test_in_frame(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;

	/* Left drawn, updated, right drawn, on a frame with the image in use. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, 2);
	update_2d(texture, 0, 0, SIDE, SIDE, 2U);
	draw_columns(&drawer, texture, 2, 2);
	update_2d(texture, 4, 0, 2, SIDE, 3U);
	draw_columns(&drawer, texture, 4, 2);

	/* Each column as it was drawn. */
	check("in one frame: the first draw has the old texels", column_has(1, 1U));
	check("in one frame: the second has the new", column_has(3, 2U));
	check("in one frame: the third has the newest", column_has(5, 3U));
	check("in one frame: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Many small updates in one frame, some with draws between, all land. */
static void
test_many(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	int x;
	int y;
	int right;
	int left;

	/* A texel at a time, the right half's drawn between them. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, SIDE);
	(void)eglSwapBuffers(display, surface);
	for (y = 0; y < SIDE; y++) {
		for (x = 0; x < SIDE; x++) {
			update_2d(texture, x, y, 1, 1, 5U);
			if (x == 4)
				draw_columns(&drawer, texture, 4, 4);
		}
	}
	draw_columns(&drawer, texture, 0, 4);
	left = area_has(0, 0, 4, SIDE, 5U);
	check("many updates: drawn after all of them", left);
	draw_columns(&drawer, texture, 4, 4);
	right = area_has(4, 0, 4, SIDE, 5U);
	check("many updates: the right half too", right);
	close_display();
}

/* An update across a glFlush of an unwaited surface. */
static void
test_flush(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;

	/* Draw, flush, update, draw; then draw, update, flush, draw. */
	open_display();
	surface = make_surface(1);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, 2);
	glFlush();
	update_2d(texture, 0, 0, SIDE, SIDE, 2U);
	draw_columns(&drawer, texture, 2, 2);
	update_2d(texture, 0, 0, SIDE, SIDE, 3U);
	glFlush();
	draw_columns(&drawer, texture, 4, 2);
	check("a flush: before it", column_has(1, 1U));
	check("a flush: after an update following it", column_has(3, 2U));
	check("a flush: an update before it", column_has(5, 3U));
	close_display();
}

/* A level drawn into keeps what was drawn around the texels an update changes. */
static void
test_drawn(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	unsigned char green[16];
	unsigned char blue[16];
	int index;
	int corner;
	int other;
	int middle;

	/* A texture painted red by a framebuffer object. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	/* Two corners changed with no draw between: what lies between stays drawn. */
	for (index = 0; index < 4; index++) {
		green[index * 4] = 0U;
		green[index * 4 + 1] = 255U;
		green[index * 4 + 2] = 0U;
		green[index * 4 + 3] = 255U;
		blue[index * 4] = 0U;
		blue[index * 4 + 1] = 0U;
		blue[index * 4 + 2] = 255U;
		blue[index * 4 + 3] = 255U;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, green);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 6, 6, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, blue);
	draw_columns(&drawer, texture, 0, SIDE);
	corner = pixel_is(1, 1, 0U, 255U, 0U);
	other = pixel_is(7, 7, 0U, 0U, 255U);
	middle = pixel_is(3, 3, 255U, 0U, 0U) && pixel_is(1, 6, 255U, 0U, 0U) && pixel_is(6, 1, 255U, 0U, 0U);
	check("drawn: the first corner changed", corner);
	check("drawn: the second corner changed", other);
	check("drawn: the drawn texels around them stay", middle);

	/* The framebuffer object reads the change too, and draws into it again. */
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	check("drawn: read through the framebuffer object", pixel_is(0, 0, 0U, 255U, 0U) && pixel_is(3, 3, 255U, 0U, 0U));
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	/* The whole level again replaces what was drawn. */
	update_2d(texture, 0, 0, SIDE, SIDE, 7U);
	draw_columns(&drawer, texture, 0, SIDE);
	check("drawn: the whole level replaced", area_has(0, 0, SIDE, SIDE, 7U));
	check("drawn: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Updates of a texture while a framebuffer object draws into it keep GL's order. */
static void
test_attached(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	unsigned char green[64];
	int index;
	int blue;
	int rest;
	int inner;

	/* Sampled, then drawn into, then sampled again. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, 4);
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* A change while the framebuffer object's pass is open, then a clear over part of it. */
	for (index = 0; index < 16; index++) {
		green[index * 4] = 0U;
		green[index * 4 + 1] = 255U;
		green[index * 4 + 2] = 0U;
		green[index * 4 + 3] = 255U;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, green);
	glEnable(GL_SCISSOR_TEST);
	glScissor(6, 6, 2, 2);
	glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	draw_columns(&drawer, texture, 4, 4);

	/* The first draw before all of it, the last after. */
	check("attached: the draw before the clears", column_has(1, 1U));
	inner = pixel_is(5, 5, 0U, 255U, 0U);
	blue = pixel_is(7, 7, 0U, 0U, 255U);
	rest = pixel_is(5, 1, 255U, 0U, 0U);
	check("attached: the change over the first clear", inner);
	check("attached: the clear over the change", blue);
	check("attached: the first clear elsewhere", rest);
	close_display();
}

/* Mipmaps made after an update of a drawn level hold it. */
static void
test_mipmap(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	unsigned char green[256];
	int index;

	/* A texture painted red, its left half updated green, then its mipmaps made. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	for (index = 0; index < 64; index++) {
		green[index * 4] = 0U;
		green[index * 4 + 1] = 255U;
		green[index * 4 + 2] = 0U;
		green[index * 4 + 3] = 255U;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, green);
	glGenerateMipmap(GL_TEXTURE_2D);
	draw_columns(&drawer, texture, 0, SIDE);
	check("mipmaps: the update", pixel_is(1, 1, 0U, 255U, 0U));
	check("mipmaps: the drawn half", pixel_is(6, 6, 255U, 0U, 0U));
	check("mipmaps: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* An update too large for the stream, and no more memory kept frame after frame. */
static void
test_large(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	unsigned char expected[4];
	int alive;
	int frame;
	int matches;
	int x;
	int y;

	/* Frames of a whole update of over 4 MiB. */
	open_display();
	surface = make_surface(1);
	open_drawer(surface, &drawer);
	texture = texture_2d(LARGE, LARGE, 1U);
	alive = 0;
	for (frame = 0; frame < 12; frame++) {
		update_2d(texture, 0, 0, LARGE, LARGE, (unsigned)frame + 10U);
		glViewport(0, 0, SIDE, SIDE);
		glUseProgram(drawer.flat);
		glUniform1i(drawer.flat_step, 137);
		glBindTexture(GL_TEXTURE_2D, texture);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		(void)eglSwapBuffers(display, surface);
		if (frame == 5)
			alive = memories_alive;
	}
	check("large: the memory alive stops growing", memories_alive <= alive);

	/* The last picture, drawn once more and read. */
	glDrawArrays(GL_TRIANGLES, 0, 3);
	matches = 1;
	for (y = 0; y < SIDE; y += 3) {
		for (x = 0; x < SIDE; x += 3) {
			texel(expected, x * 137, y * 137, 21U);
			if (!pixel_is(x, y, expected[0], expected[1], expected[2]))
				matches = 0;
		}
	}
	check("large: the texels", matches);
	close_display();
}

/* Updates of a cube map's face, a 2D array's layer and a 3D texture's slices. */
static void
test_shapes(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint cube;
	GLuint array;
	GLuint volume;
	unsigned char texels[4 * 4 * 4 * 4];
	unsigned char change[4 * 4 * 4 * 4];
	unsigned made;
	int index;
	int face;
	int changed;
	int kept;

	/* Each shape filled with one colour. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	for (index = 0; index < 4 * 4 * 4; index++) {
		texels[index * 4] = 100U;
		texels[index * 4 + 1] = 100U;
		texels[index * 4 + 2] = 100U;
		texels[index * 4 + 3] = 255U;
		change[index * 4] = 200U;
		change[index * 4 + 1] = 40U;
		change[index * 4 + 2] = 20U;
		change[index * 4 + 3] = 255U;
	}
	glGenTextures(1, &cube);
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	for (face = 0; face < 6; face++)
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	glGenTextures(1, &array);
	glBindTexture(GL_TEXTURE_2D_ARRAY, array);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 4, 4, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	glGenTextures(1, &volume);
	glBindTexture(GL_TEXTURE_3D, volume);
	glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);

	/* Drawn once, so that the images stand. */
	glViewport(0, 0, 4, 4);
	glUseProgram(drawer.cube);
	glUniform1i(drawer.cube_face, 0);
	glUniform2i(drawer.cube_texel, 0, 0);
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glUseProgram(drawer.array);
	glBindTexture(GL_TEXTURE_2D_ARRAY, array);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glUseProgram(drawer.volume);
	glBindTexture(GL_TEXTURE_3D, volume);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	made = images_made;

	/* A texel of a cube face, and another face whole. */
	glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
	glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, 1, 2, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, change);
	glTexSubImage2D(GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, change);
	glUseProgram(drawer.cube);
	glUniform2i(drawer.cube_texel, 2, 2);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	changed = pixel_is(1, 1, 200U, 40U, 20U);
	glUniform2i(drawer.cube_texel, 0, 0);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	kept = pixel_is(1, 1, 100U, 100U, 100U);
	glUniform1i(drawer.cube_face, 3);
	glUniform2i(drawer.cube_texel, 3, 1);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("a cube face's box", changed && kept);
	check("a cube face whole", pixel_is(2, 2, 200U, 40U, 20U));

	/* A box of one layer of an array. */
	glBindTexture(GL_TEXTURE_2D_ARRAY, array);
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 1, 1, 1, 2, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, change);
	glUseProgram(drawer.array);
	glUniform1i(drawer.array_layer, 1);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	changed = pixel_is(2, 2, 200U, 40U, 20U) && pixel_is(0, 0, 100U, 100U, 100U);
	glUniform1i(drawer.array_layer, 2);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	kept = pixel_is(2, 2, 100U, 100U, 100U);
	check("an array's layer", changed && kept);

	/* A box of two slices of a 3D texture. */
	glBindTexture(GL_TEXTURE_3D, volume);
	glTexSubImage3D(GL_TEXTURE_3D, 0, 2, 0, 1, 2, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, change);
	glUseProgram(drawer.volume);
	glUniform1i(drawer.volume_layer, 2);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	changed = pixel_is(3, 1, 200U, 40U, 20U) && pixel_is(1, 1, 100U, 100U, 100U);
	glUniform1i(drawer.volume_layer, 3);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	kept = pixel_is(3, 1, 100U, 100U, 100U);
	check("a 3D texture's slices", changed && kept);
	check("shapes: no new image", images_made == made);
	check("shapes: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Updates of a depth texture and of a one-byte texture of an odd size. */
static void
test_small_formats(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint depth;
	GLuint red;
	float depths[SIDE * SIDE];
	unsigned char bytes[7 * 5];
	unsigned char patch[9];
	unsigned made;
	int index;

	/* A depth texture drawn, then partly changed. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	for (index = 0; index < SIDE * SIDE; index++)
		depths[index] = 0.0f;
	glGenTextures(1, &depth);
	glBindTexture(GL_TEXTURE_2D, depth);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, SIDE, SIDE, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
	glViewport(0, 0, SIDE, SIDE);
	glUseProgram(drawer.depth);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	made = images_made;
	for (index = 0; index < 9; index++)
		depths[index] = 1.0f;
	glTexSubImage2D(GL_TEXTURE_2D, 0, 3, 3, 3, 3, GL_DEPTH_COMPONENT, GL_FLOAT, depths);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("a depth box", pixel_is(4, 4, 255U, 0U, 0U) && pixel_is(1, 1, 0U, 0U, 0U));

	/* A one-byte texture of 7 by 5, a box of it. */
	memset(bytes, 50, sizeof(bytes));
	memset(patch, 250, sizeof(patch));
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glGenTextures(1, &red);
	glBindTexture(GL_TEXTURE_2D, red);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 7, 5, 0, GL_RED, GL_UNSIGNED_BYTE, bytes);
	glViewport(0, 0, 7, 5);
	glUseProgram(drawer.flat);
	glUniform1i(drawer.flat_step, 1);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	made = images_made;
	glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 3, 3, GL_RED, GL_UNSIGNED_BYTE, patch);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 5, 2, 1, 3, GL_RED, GL_UNSIGNED_BYTE, patch);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("an odd one-byte box", pixel_is(2, 2, 250U, 0U, 0U) && pixel_is(0, 0, 50U, 0U, 0U) && pixel_is(5, 4, 250U, 0U, 0U));
	check("small formats: no new image", images_made == made);
	check("small formats: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A surface holding copies is left, and the next one draws after them. */
static void
test_leave_copies(void)
{
	struct drawer drawer;
	EGLSurface first;
	EGLSurface second;
	GLuint texture;
	int before;
	int after;

	/* Drawn, changed (the copy in the frame) and drawn on the first; then drawn on the second. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_drawer(first, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, 2);
	update_2d(texture, 0, 0, SIDE, SIDE, 2U);
	draw_columns(&drawer, texture, 2, 2);
	use_drawer(second, &drawer);
	draw_columns(&drawer, texture, 0, SIDE);
	check("copies left: the next surface has them", column_has(3, 2U));

	/* The first surface still shows each draw as it was. */
	use_drawer(first, &drawer);
	before = column_has(1, 1U);
	after = column_has(3, 2U);
	check("copies left: the first surface's draws", before && after);
	close_display();
}

/* A surface holding copies in its prelude is left, and the next one draws after them. */
static void
test_leave_prelude(void)
{
	struct drawer drawer;
	EGLSurface first;
	EGLSurface second;
	GLuint texture;
	GLuint other;

	/* Another texture drawn on the first, then this one changed (in the prelude) and drawn there. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_drawer(first, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	other = texture_2d(SIDE, SIDE, 9U);
	draw_columns(&drawer, texture, 0, SIDE);
	(void)eglSwapBuffers(display, first);
	draw_columns(&drawer, other, 0, SIDE);
	update_2d(texture, 0, 0, SIDE, SIDE, 2U);
	draw_columns(&drawer, texture, 0, 2);
	use_drawer(second, &drawer);
	draw_columns(&drawer, texture, 0, SIDE);
	check("a prelude left: the next surface has it", column_has(5, 2U));
	use_drawer(first, &drawer);
	check("a prelude left: the first surface's draws", column_has(1, 2U) && column_has(5, 9U));
	close_display();
}

/* A texture used on a surface not submitted, changed while another is current. */
static void
test_foreign(
	void)
{
	struct drawer drawer;
	EGLSurface first;
	EGLSurface second;
	GLuint texture;

	/* Drawn on the first, which is left without copies; changed on the second. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_drawer(first, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, 2);
	use_drawer(second, &drawer);
	update_2d(texture, 4, 0, 4, SIDE, 2U);

	/* The first draws again: its earlier draw keeps the old texels. */
	use_drawer(first, &drawer);
	draw_columns(&drawer, texture, 4, 4);
	check("another surface's use: the first draw keeps the old texels", column_has(1, 1U));
	check("another surface's use: a later draw there has the change", column_has(5, 2U));

	/* The second draws the change too. */
	use_drawer(second, &drawer);
	draw_columns(&drawer, texture, 0, SIDE);
	check("another surface's use: the second has the change", column_has(5, 2U));
	check("another surface's use: the second has the rest", column_has(1, 1U));
	check("another surface's use: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A drawn texture changed on another surface than the one that drew it. */
static void
test_drawn_elsewhere(
	void)
{
	struct drawer drawer;
	EGLSurface first;
	EGLSurface second;
	GLuint texture;

	/* Drawn into and drawn with on the first, swapped; changed and drawn on the second. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_drawer(first, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	draw_columns(&drawer, texture, 0, 2);
	(void)eglSwapBuffers(display, first);
	use_drawer(second, &drawer);
	update_2d(texture, 4, 0, 4, SIDE, 2U);
	draw_columns(&drawer, texture, 0, SIDE);
	check("drawn on another surface: the change", column_has(5, 2U));
	check("drawn on another surface: the drawn texels stay", pixel_is(1, 1, 255U, 0U, 0U));
	close_display();
}

/* Two contexts take turns on one surface while the first one's change waits. */
static void
test_shared_surface(void)
{
	struct drawer first;
	struct drawer second;
	EGLSurface surface;
	GLuint texture;
	GLuint other;

	/* The first changes its texture after drawing with it; the second draws; the first again. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &first);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&first, texture, 0, 2);
	update_2d(texture, 0, 0, SIDE, SIDE, 2U);
	open_drawer(surface, &second);
	other = texture_2d(SIDE, SIDE, 3U);
	draw_columns(&second, other, 2, 2);
	update_2d(other, 0, 0, SIDE, SIDE, 4U);
	draw_columns(&second, other, 4, 2);
	use_drawer(surface, &first);
	draw_columns(&first, texture, 6, 2);
	check("two contexts: the first's draw before", column_has(1, 1U));
	check("two contexts: the second's draws", column_has(3, 3U) && column_has(5, 4U));
	check("two contexts: the first's change", column_has(7, 2U));
	close_display();
}

/* A surface left without its recording, then one left with copies: the first's recording still runs. */
static void
test_left_behind(
	void)
{
	struct drawer drawer;
	EGLSurface first;
	EGLSurface second;
	GLuint texture;
	GLuint other;

	/* Drawn on the first and deleted there, so what it threw away waits for that recording. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_drawer(first, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	other = texture_2d(SIDE, SIDE, 2U);
	draw_columns(&drawer, other, 0, SIDE);
	(void)eglSwapBuffers(display, first);
	draw_columns(&drawer, texture, 0, 2);
	glDeleteTextures(1, &texture);

	/* The second changes a texture and draws it, and is left with that copy. */
	use_drawer(second, &drawer);
	update_2d(other, 0, 0, SIDE, SIDE, 3U);
	draw_columns(&drawer, other, 0, SIDE);
	use_drawer(first, &drawer);
	check("left behind: the first's draw with the deleted texture", column_has(1, 1U));
	draw_columns(&drawer, other, 4, 4);
	check("left behind: the second's change is there", column_has(5, 3U));
	check("left behind: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A surface left with copies (or only changes) is destroyed, and nothing is lost. */
static void
test_destroy(
	int drawn)
{
	struct drawer drawer;
	EGLSurface first;
	EGLSurface second;
	GLuint texture;

	/* Changed on the first (drawn with it there too, when asked), then left and destroyed. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_drawer(first, &drawer);
	texture = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&drawer, texture, 0, SIDE);
	(void)eglSwapBuffers(display, first);
	if (drawn)
		draw_columns(&drawer, texture, 0, SIDE);
	update_2d(texture, 0, 0, SIDE, SIDE, 2U);
	if (drawn)
		draw_columns(&drawer, texture, 0, 2);
	use_drawer(second, &drawer);
	destroy_surface(first);
	draw_columns(&drawer, texture, 0, SIDE);
	check("a surface destroyed: the change stays", column_has(3, 2U));
	close_display();
}

/* Two waited surfaces take turns without swaps: nothing is submitted or waited for by the switches. */
static void
test_turns_waited(void)
{
	struct drawer first;
	struct drawer second;
	EGLSurface one;
	EGLSurface two;
	GLuint textures[2];
	unsigned submitted;
	unsigned waited;
	int turn;

	/* Each with a context of its own, as two canvases have. */
	open_display();
	one = make_surface(0);
	two = make_surface(0);
	open_drawer(one, &first);
	textures[0] = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&first, textures[0], 0, SIDE);
	(void)eglSwapBuffers(display, one);
	open_drawer(two, &second);
	textures[1] = texture_2d(SIDE, SIDE, 2U);
	draw_columns(&second, textures[1], 0, SIDE);
	(void)eglSwapBuffers(display, two);

	/* Turns without a swap or an update. */
	submitted = submissions;
	waited = waits + idles;
	for (turn = 0; turn < TURNS; turn++) {
		use_drawer(one, &first);
		draw_columns(&first, textures[0], 0, SIDE);
		use_drawer(two, &second);
		draw_columns(&second, textures[1], 0, SIDE);
	}
	printf("waited turns: %u submissions, %u waits\n", submissions - submitted, waits + idles - waited);
	check("waited turns: no submission by the switches", submissions == submitted);
	check("waited turns: no wait by the switches", waits + idles == waited);
	check("waited turns: the pictures", column_has(3, 2U));
	use_drawer(one, &first);
	check("waited turns: the first's", column_has(3, 1U));
	close_display();
}

/* Frames of two unwaited surfaces, each drawn and swapped in turn (alternate 0) or both drawn then both swapped: the waits of a frame. */
static unsigned
turns_unwaited(
	int alternate)
{
	struct drawer first;
	struct drawer second;
	EGLSurface one;
	EGLSurface two;
	GLuint textures[2];
	unsigned waited;
	unsigned newest;
	unsigned idled;
	int frame;

	/* Each with a context of its own, as two canvases have. */
	open_display();
	one = make_surface(1);
	two = make_surface(1);
	open_drawer(one, &first);
	textures[0] = texture_2d(SIDE, SIDE, 1U);
	draw_columns(&first, textures[0], 0, SIDE);
	(void)eglSwapBuffers(display, one);
	open_drawer(two, &second);
	textures[1] = texture_2d(SIDE, SIDE, 2U);
	draw_columns(&second, textures[1], 0, SIDE);
	(void)eglSwapBuffers(display, two);

	/* The frames. */
	waited = waits;
	newest = newest_waits;
	idled = idles;
	for (frame = 0; frame < TURNS; frame++) {
		use_drawer(one, &first);
		draw_columns(&first, textures[0], 0, SIDE);
		if (!alternate)
			(void)eglSwapBuffers(display, one);
		use_drawer(two, &second);
		draw_columns(&second, textures[1], 0, SIDE);
		if (!alternate)
			(void)eglSwapBuffers(display, two);
		if (alternate) {
			use_drawer(one, &first);
			(void)eglSwapBuffers(display, one);
			use_drawer(two, &second);
			(void)eglSwapBuffers(display, two);
		}
	}
	waited = waits - waited;
	printf("unwaited turns (alternate %d): %u waits, %u of the newest submission, %u idles\n",
	       alternate, waited, newest_waits - newest, idles - idled);
	if (newest_waits != newest || idles != idled)
		waited = ~0U;

	/* The pictures, after them. */
	check("unwaited turns: the second's picture", column_has(3, 2U));
	use_drawer(one, &first);
	check("unwaited turns: the first's picture", column_has(3, 1U));
	close_display();
	return waited;
}

/* Switching between two unwaited surfaces waits no more than their frames do. */
static void
test_turns_unwaited(void)
{
	unsigned plain;
	unsigned turned;

	/* The same frames, without and with switches in the middle. */
	plain = turns_unwaited(0);
	turned = turns_unwaited(1);
	check("unwaited turns: no wait for the newest submission or idle", plain != ~0U && turned != ~0U);
	check("unwaited turns: no more waits a frame than without the turns", turned <= plain);
}

/* Draws the texels of a texture of unit 0 at a step apart into the whole viewport of SIDE. */
static void
draw_step(
	const struct drawer *drawer,
	GLuint texture,
	int step)
{
	/* The texture, read at the step. */
	glViewport(0, 0, SIDE, SIDE);
	glUseProgram(drawer->flat);
	glUniform1i(drawer->flat_step, step);
	glBindTexture(GL_TEXTURE_2D, texture);
	glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* Reports whether the viewport holds a seed's picture read at a step. */
static int
step_has(
	int step,
	unsigned seed)
{
	unsigned char expected[4];
	int matches;
	int x;
	int y;

	/* Each pixel against the picture at the texel it read. */
	for (y = 0; y < SIDE; y++) {
		for (x = 0; x < SIDE; x++) {
			texel(expected, x * step, y * step, seed);
			matches = pixel_is(x, y, expected[0], expected[1], expected[2]);
			if (!matches)
				return 0;
		}
	}

	/* All of it. */
	return 1;
}

/* Reports whether a texel of a level of a texture, read from its image through a framebuffer object, is a seed's picture's. */
static int
level_has(
	const struct drawer *drawer,
	GLuint texture,
	int level,
	int x,
	int y,
	unsigned seed)
{
	unsigned char expected[4];
	int matches;

	/* The level attached and read. */
	glBindFramebuffer(GL_FRAMEBUFFER, drawer->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, level);
	texel(expected, x, y, seed);
	matches = pixel_is(x, y, expected[0], expected[1], expected[2]);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	/* Succeeded: whether it is. */
	return matches;
}

/* Specifies a level of a side of the bound texture of a target with a seed's picture (RGBA texels). */
static void
specify(
	GLenum target,
	int level,
	int side,
	GLenum internal,
	GLenum format,
	unsigned seed)
{
	unsigned char *texels;
	int x;
	int y;

	/* The picture. */
	texels = malloc((size_t)side * (size_t)side * 4U);
	for (y = 0; y < side; y++) {
		for (x = 0; x < side; x++)
			texel(texels + ((size_t)y * (size_t)side + (size_t)x) * 4U, x, y, seed);
	}

	/* The level. */
	glTexImage2D(target, level, (GLint)internal, side, side, 0, format, GL_UNSIGNED_BYTE, texels);
	free(texels);
}

/* Updates of levels let go on the CPU go straight into the image, with no read back, new image or submission. */
static void
test_let_go(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	GLuint legacy;
	GLuint alpha;
	unsigned char *texels;
	unsigned made;
	unsigned submitted;
	unsigned back;
	int frame;
	int matches;
	int index;

	/* A texture drawn, so that its image stands and its level is let go. */
	open_display();
	surface = make_surface(1);
	open_drawer(surface, &drawer);
	texture = texture_2d(KEPT_SIDE, KEPT_SIDE, 1U);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go: the first upload", step_has(KEPT_STEP, 1U));

	/* Frames of a sub-image and a draw. */
	made = images_made;
	back = readbacks;
	submitted = submissions;
	for (frame = 0; frame < 4; frame++) {
		update_2d(texture, KEPT_STEP, KEPT_STEP, 3 * KEPT_STEP + 1, 3 * KEPT_STEP + 1, (unsigned)frame + 2U);
		draw_step(&drawer, texture, KEPT_STEP);
	}
	check("let go sub-images: no read back", readbacks == back);
	check("let go sub-images: no new image", images_made == made);
	check("let go sub-images: no submission", submissions == submitted);
	matches = pixel_is(2, 2, (2 * KEPT_STEP * 30) & 0xff, (2 * KEPT_STEP * 30) & 0xff, 5U);
	check("let go sub-images: the change", matches);
	matches = pixel_is(6, 6, (6 * KEPT_STEP * 30) & 0xff, (6 * KEPT_STEP * 30) & 0xff, 1U);
	check("let go sub-images: the rest stays", matches);

	/* The whole level again at its size. */
	back = readbacks;
	glBindTexture(GL_TEXTURE_2D, texture);
	specify(GL_TEXTURE_2D, 0, KEPT_SIDE, GL_RGBA8, GL_RGBA, 9U);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, specified again: no read back", readbacks == back);
	check("let go, specified again: no new image", images_made == made);
	check("let go, specified again: the picture", step_has(KEPT_STEP, 9U));

	/* Rows of a longer length in the client's memory. */
	texels = calloc((size_t)KEPT_SIDE * 2U * 4U, 4U);
	for (index = 0; index < KEPT_SIDE * 2 * 4; index++) {
		texels[index * 4] = 11U;
		texels[index * 4 + 1] = 22U;
		texels[index * 4 + 2] = 33U;
		texels[index * 4 + 3] = 255U;
	}
	glBindTexture(GL_TEXTURE_2D, texture);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, KEPT_SIDE * 2);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, KEPT_STEP + 1, 3, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	free(texels);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, a row length: the change", pixel_is(1, 0, 11U, 22U, 33U));
	check("let go, a row length: the rest stays", pixel_is(1, 1, (KEPT_STEP * 30) & 0xff, (KEPT_STEP * 30) & 0xff, 9U));

	/* OpenGL ES 2's unsized forms, converted straight into the copy. */
	glGenTextures(1, &legacy);
	glBindTexture(GL_TEXTURE_2D, legacy);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	specify(GL_TEXTURE_2D, 0, KEPT_SIDE, GL_RGBA, GL_RGBA, 1U);
	draw_step(&drawer, legacy, 1);
	texels = malloc((size_t)KEPT_SIDE * KEPT_SIDE * 4U);
	for (index = 0; index < KEPT_SIDE * KEPT_SIDE; index++) {
		texels[index * 4] = 1U;
		texels[index * 4 + 1] = 2U;
		texels[index * 4 + 2] = 3U;
		texels[index * 4 + 3] = 255U;
	}
	back = readbacks;
	glBindTexture(GL_TEXTURE_2D, legacy);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	draw_step(&drawer, legacy, 1);
	check("let go, unsized: no read back", readbacks == back);
	check("let go, unsized: the change", pixel_is(3, 3, 1U, 2U, 3U));
	check("let go, unsized: the rest stays", pixel_is(4, 4, 120U, 120U, 1U));

	/* An alpha texture's sub-image keeps its colour black. */
	glGenTextures(1, &alpha);
	glBindTexture(GL_TEXTURE_2D, alpha);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, KEPT_SIDE, KEPT_SIDE, 0, GL_ALPHA, GL_UNSIGNED_BYTE, texels);
	draw_step(&drawer, alpha, 1);
	glBindTexture(GL_TEXTURE_2D, alpha);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_ALPHA, GL_UNSIGNED_BYTE, texels);
	free(texels);
	draw_step(&drawer, alpha, 1);
	check("let go, alpha: black", pixel_is(2, 2, 0U, 0U, 0U));

	/* The values the parameters have already leave the level where it is. */
	glBindTexture(GL_TEXTURE_2D, legacy);
	made = images_made;
	back = readbacks;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
	draw_step(&drawer, legacy, 1);
	check("let go, the same parameters: no read back", readbacks == back);
	check("let go, the same parameters: no new image", images_made == made);

	/* The level was let go: a swizzle brings it back. */
	glBindTexture(GL_TEXTURE_2D, legacy);
	back = readbacks;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
	check("let go: the level is on the device alone", readbacks > back);
	draw_step(&drawer, legacy, 1);
	check("let go, read back: the picture", pixel_is(3, 3, 1U, 2U, 3U) && pixel_is(4, 4, 120U, 120U, 1U));
	check("let go: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* Copies into levels let go on the CPU, on the device and through the CPU, and a swizzle that reads them back. */
static void
test_let_go_copies(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	GLuint source;
	GLuint luminance;
	unsigned back;

	/* The textures, drawn once. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(KEPT_SIDE, KEPT_SIDE, 1U);
	draw_step(&drawer, texture, KEPT_STEP);
	source = texture_2d(KEPT_SIDE, KEPT_SIDE, 7U);
	draw_step(&drawer, source, KEPT_STEP);

	/* A rectangle of the framebuffer copied on the device. */
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
	back = readbacks;
	glBindTexture(GL_TEXTURE_2D, texture);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 2 * KEPT_STEP + 1, 2 * KEPT_STEP + 1);
	check("let go, copied on the device: no read back", readbacks == back);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, copied on the device: the copy", pixel_is(2, 2, (2 * KEPT_STEP * 30) & 0xff, (2 * KEPT_STEP * 30) & 0xff, 7U));
	check("let go, copied on the device: the rest", pixel_is(5, 5, (5 * KEPT_STEP * 30) & 0xff, (5 * KEPT_STEP * 30) & 0xff, 1U));

	/* A copy the CPU makes, into a luminance level: it comes back first. */
	glGenTextures(1, &luminance);
	glBindTexture(GL_TEXTURE_2D, luminance);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, KEPT_SIDE, KEPT_SIDE, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, NULL);
	draw_step(&drawer, luminance, KEPT_STEP);
	glBindFramebuffer(GL_FRAMEBUFFER, drawer.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
	back = readbacks;
	glBindTexture(GL_TEXTURE_2D, luminance);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, KEPT_STEP, 0, KEPT_STEP + 1, KEPT_STEP + 1);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	check("let go, copied on the CPU: the framebuffer and the level read back", readbacks >= back + 2U);
	draw_step(&drawer, luminance, KEPT_STEP);
	check("let go, copied on the CPU: the copy", pixel_is(1, 1, (2 * KEPT_STEP * 30) & 0xff, (2 * KEPT_STEP * 30) & 0xff, (2 * KEPT_STEP * 30) & 0xff));
	check("let go, copied on the CPU: the rest", pixel_is(5, 5, 0U, 0U, 0U));

	/* A swizzle reads the level back, and the picture stays. */
	glBindTexture(GL_TEXTURE_2D, texture);
	back = readbacks;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
	check("let go, a swizzle: read back", readbacks > back);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, a swizzle: the picture", pixel_is(5, 5, 1U, (5 * KEPT_STEP * 30) & 0xff, 1U));
	check("let go copies: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A chain of levels let go on the CPU: the base level changed, mipmaps made, a level changed, and the format changed. */
static void
test_let_go_chain(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	GLuint mipmapped;
	int level;
	int side;

	/* A whole chain, each level its own picture, drawn so that the large levels go. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	side = CHAIN_SIDE;
	for (level = 0; side > 0; level++) {
		specify(GL_TEXTURE_2D, level, side, GL_RGBA8, GL_RGBA, (unsigned)level + 1U);
		side /= 2;
	}
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go chain: the base level", step_has(KEPT_STEP, 1U));

	/* The base level moved down and back: the levels left out come back. */
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
	draw_step(&drawer, texture, KEPT_STEP / 2);
	check("let go chain, base level 1: the picture", step_has(KEPT_STEP / 2, 2U));
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go chain, base level 0 again: the picture", step_has(KEPT_STEP, 1U));

	/* A sub-image of a lower level. */
	update_2d(texture, 0, 0, 2, 2, 1U);
	glBindTexture(GL_TEXTURE_2D, texture);
	specify(GL_TEXTURE_2D, 1, CHAIN_SIDE / 2, GL_RGBA8, GL_RGBA, 12U);
	check("let go chain: a level specified again", level_has(&drawer, texture, 1, 5, 6, 12U));
	check("let go chain: the others stay", level_has(&drawer, texture, 0, 100, 100, 1U) && level_has(&drawer, texture, 2, 5, 6, 3U));

	/* The base level specified again smaller: the levels let go come back before the chain is made again. */
	glBindTexture(GL_TEXTURE_2D, texture);
	specify(GL_TEXTURE_2D, 0, CHAIN_SIDE / 2, GL_RGBA8, GL_RGBA, 13U);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
	draw_step(&drawer, texture, KEPT_STEP / 2);
	check("let go chain, a smaller base: level 1 stays", step_has(KEPT_STEP / 2, 12U));

	/* Another format of the base level. */
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	specify(GL_TEXTURE_2D, 0, CHAIN_SIDE, GL_RGBA, GL_RGBA, 14U);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go chain, another format: the picture", step_has(KEPT_STEP, 14U));
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
	draw_step(&drawer, texture, KEPT_STEP / 2);
	check("let go chain, another format: level 1 stays", step_has(KEPT_STEP / 2, 12U));

	/* Mipmaps of a base level let go, then a change of one of them. */
	mipmapped = texture_2d(CHAIN_SIDE, CHAIN_SIDE, 3U);
	draw_step(&drawer, mipmapped, KEPT_STEP);
	glBindTexture(GL_TEXTURE_2D, mipmapped);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	check("let go, mipmaps: the base level stays", level_has(&drawer, mipmapped, 0, 100, 100, 3U));
	glBindTexture(GL_TEXTURE_2D, mipmapped);
	specify(GL_TEXTURE_2D, 1, CHAIN_SIDE / 2, GL_RGBA8, GL_RGBA, 4U);
	check("let go, mipmaps: a level specified", level_has(&drawer, mipmapped, 1, 50, 60, 4U));
	check("let go chain: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A context without a draw surface reads the let go levels back in an upload of its own. */
static void
test_let_go_surfaceless(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	EGLBoolean made;
	unsigned back;

	/* A texture drawn, then changed with no surface current. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(KEPT_SIDE, KEPT_SIDE, 1U);
	draw_step(&drawer, texture, KEPT_STEP);
	made = eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, drawer.context);
	check("let go, surfaceless: current", made == EGL_TRUE);
	back = readbacks;
	update_2d(texture, 0, 0, KEPT_STEP + 1, KEPT_STEP + 1, 2U);
	check("let go, surfaceless: read back", readbacks > back);

	/* The surface again, and the picture with the change. */
	use_drawer(surface, &drawer);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, surfaceless: the change", pixel_is(1, 1, (KEPT_STEP * 30) & 0xff, (KEPT_STEP * 30) & 0xff, 2U));
	check("let go, surfaceless: the rest stays", pixel_is(5, 5, (5 * KEPT_STEP * 30) & 0xff, (5 * KEPT_STEP * 30) & 0xff, 1U));
	check("let go, surfaceless: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A read back without memory fails with GL_OUT_OF_MEMORY and loses nothing. */
static void
test_let_go_without_memory(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	GLenum error;

	/* A texture too large for the memory kept, drawn. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(HUGE_SIDE, HUGE_SIDE, 1U);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, no memory: drawn", step_has(KEPT_STEP, 1U));

	/* A swizzle reads it back, without memory. */
	glBindTexture(GL_TEXTURE_2D, texture);
	refuse_memory = 1;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
	refuse_memory = 0;
	error = glGetError();
	check("let go, no memory: GL_OUT_OF_MEMORY", error == GL_OUT_OF_MEMORY);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, no memory: the picture stays", step_has(KEPT_STEP, 1U));

	/* With memory it goes through. */
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, memory again: the swizzle", pixel_is(5, 5, 1U, (5 * KEPT_STEP * 30) & 0xff, 1U));
	check("let go, memory again: no GL error", glGetError() == GL_NO_ERROR);
	close_display();
}

/* A read back on a lost device does nothing, and nothing crashes. */
static void
test_let_go_lost(void)
{
	struct drawer drawer;
	EGLSurface surface;
	GLuint texture;
	GLenum error;

	/* A texture drawn, then a device lost at the read back's submission. */
	open_display();
	surface = make_surface(0);
	open_drawer(surface, &drawer);
	texture = texture_2d(KEPT_SIDE, KEPT_SIDE, 1U);
	draw_step(&drawer, texture, KEPT_STEP);
	glBindTexture(GL_TEXTURE_2D, texture);
	lose_device = 1;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
	error = glGetError();
	check("let go, lost: no GL_OUT_OF_MEMORY", error != GL_OUT_OF_MEMORY);
	update_2d(texture, 0, 0, 4, 4, 2U);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 4, 4);
	draw_step(&drawer, texture, KEPT_STEP);
	check("let go, lost: still running", 1);
	lose_device = 0;
	close_display();
}
