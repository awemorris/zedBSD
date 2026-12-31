/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a pbuffer whose swaps and glFlush are not waited for
 * (EGL_UNWAITED_SWAP_ZEDBSD), over the host's Vulkan (lavapipe): the
 * pictures of frames left to run, textures and buffers made and deleted
 * while they run, empty swaps, two contexts on one surface, flushes in
 * the middle of a frame, fences asked without waiting, the loss of the
 * device, and a pbuffer without the attribute, whose swaps wait as ever.
 *
 * The program's own Vulkan functions stand before the library's: they
 * count the submissions, waits and live objects, can report a fence as
 * still running or the device as lost, and refuse submissions, so that
 * what a running submission may still read is checked without timing.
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
#include <unistd.h>

/* The side of the pbuffer, and of a frame's target texture. */
#define SIDE	8

/* The frames the plateau of live objects is measured over. */
#define PLATEAU_FRAMES	300

/* A context with a program that draws a texture over a clip-space rectangle. */
struct picture {
	EGLContext context;
	GLuint program;
	GLint rectangle;
	GLuint framebuffer;
};

/* The surfaces and contexts of the open display, which close_display destroys. */
static EGLSurface made_surfaces[4];
static EGLContext made_contexts[4];
static unsigned made_surface_count;
static unsigned made_context_count;

/* The cases that failed. */
static int failures;

/* What the program's Vulkan functions are told to do: refuse submissions, report every fence running, report the device lost. */
static int refuse;
static int force_running;
static int force_lost;

/* The submissions, waits and queue idles made, the fence of the last submission and the one last waited for. */
static unsigned submissions;
static unsigned idles;
static VkFence submitted_fence;
static VkFence waited_fence;

/* The images, buffers and device memories alive, the last image made, and the watched image with whether it was destroyed. */
static int images_alive;
static int buffers_alive;
static int memories_alive;
static VkImage last_image;
static VkImage watched_image;
static int watched_destroyed;

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static EGLDisplay open_display(EGLConfig *config);
static EGLSurface make_surface(EGLDisplay display, EGLConfig config, EGLint unwaited);
static void open_picture(EGLDisplay display, EGLConfig config, EGLSurface surface, struct picture *picture);
static void use_picture(EGLDisplay display, EGLSurface surface, const struct picture *picture);
static void close_display(EGLDisplay display);
static GLuint shader(GLenum type, const char *source);
static GLuint color_texture(unsigned char red, unsigned char green, unsigned char blue);
static GLuint target_texture(const struct picture *picture);
static void draw_texture(const struct picture *picture, GLuint texture, float left, float width);
static void draw_colored(const struct picture *picture, GLuint target, unsigned seed, float left, float width);
static int target_has(const struct picture *picture, GLuint target, int x, unsigned seed);
static GLenum poll_until_signalled(GLsync sync);
static void test_attribute(void);
static void test_frames(void);
static void test_flushes(void);
static void test_contexts(void);
static void test_plateau(void);
static void test_empty_swaps(int flushed);
static void test_poll(void);
static void test_waited(void);
static void test_lost_submit(int flushed);
static void test_lost_fence(void);
static void test_overdue(int empty_swap);

/*
 * Runs each case on a display of its own and reports those that did not
 * hold.
 */
int
main(
	void)
{
	/* What a surface is made with. */
	test_attribute();

	/* Pictures of frames left running. */
	test_frames();
	test_flushes();
	test_contexts();

	/* What a running submission reads is kept, and no more than that. */
	test_plateau();
	test_empty_swaps(1);
	test_empty_swaps(0);

	/* Fences, a surface that waits, and the loss of the device. */
	test_poll();
	test_waited();
	test_lost_submit(0);
	test_lost_submit(1);
	test_lost_fence();
	test_overdue(0);
	test_overdue(1);

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/* Counts a submission and remembers its fence; refuses as many as asked. */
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

	/* A refused one is as a queue out of memory would refuse it. */
	if (refuse > 0) {
		refuse--;
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* Succeeded: counted and passed on. */
	submissions++;
	submitted_fence = fence;
	result = next(queue, count, submits, fence);
	return result;
}

/* Remembers the fence waited for. */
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

	/* Succeeded: remembered and passed on. */
	waited_fence = fences[0];
	result = next(device, count, fences, all, timeout);
	return result;
}

/* Reports a fence as the test asked: the device lost, still running, or as it is. */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetFenceStatus(
	VkDevice device,
	VkFence fence)
{
	static PFN_vkGetFenceStatus next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkGetFenceStatus");

	/* What the test asked. */
	if (force_lost)
		return VK_ERROR_DEVICE_LOST;
	if (force_running)
		return VK_NOT_READY;

	/* Succeeded: the fence's own status. */
	result = next(device, fence);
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

	/* Succeeded or not: a made one is counted. */
	result = next(device, info, allocator, image);
	if (result == VK_SUCCESS) {
		images_alive++;
		last_image = *image;
	}
	return result;
}

/* Counts an image destroyed, and tells when the watched one was. */
VKAPI_ATTR void VKAPI_CALL
vkDestroyImage(
	VkDevice device,
	VkImage image,
	const VkAllocationCallbacks *allocator)
{
	static PFN_vkDestroyImage next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkDestroyImage");

	/* The count, and the watched one. */
	if (image != VK_NULL_HANDLE) {
		images_alive--;
		if (image == watched_image)
			watched_destroyed = 1;
	}
	next(device, image, allocator);
}

/* Counts a buffer made. */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateBuffer(
	VkDevice device,
	const VkBufferCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkBuffer *buffer)
{
	static PFN_vkCreateBuffer next;
	VkResult result;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCreateBuffer");

	/* A made one is counted. */
	result = next(device, info, allocator, buffer);
	if (result == VK_SUCCESS)
		buffers_alive++;
	return result;
}

/* Counts a buffer destroyed. */
VKAPI_ATTR void VKAPI_CALL
vkDestroyBuffer(
	VkDevice device,
	VkBuffer buffer,
	const VkAllocationCallbacks *allocator)
{
	static PFN_vkDestroyBuffer next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkDestroyBuffer");

	/* The count. */
	if (buffer != VK_NULL_HANDLE)
		buffers_alive--;
	next(device, buffer, allocator);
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
static EGLDisplay
open_display(
	EGLConfig *config)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_ALPHA_SIZE, 8, EGL_NONE
	};
	EGLDisplay display;
	EGLBoolean made;
	EGLint count;

	/* The display and a config. */
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(display, NULL, NULL);
	count = 0;
	if (made == EGL_TRUE)
		made = eglChooseConfig(display, config_attributes, config, 1, &count);
	if (made != EGL_TRUE || count != 1) {
		printf("no display or config: FAIL\n");
		exit(1);
	}

	/* Succeeded: the display. */
	return display;
}

/* Makes a pbuffer with the unwaited attribute's value, or without the attribute (-1). */
static EGLSurface
make_surface(
	EGLDisplay display,
	EGLConfig config,
	EGLint unwaited)
{
	EGLint attributes[7];
	EGLSurface surface;

	/* The size, and the attribute when asked. */
	attributes[0] = EGL_WIDTH;
	attributes[1] = SIDE;
	attributes[2] = EGL_HEIGHT;
	attributes[3] = SIDE;
	attributes[4] = EGL_NONE;
	if (unwaited != -1) {
		attributes[4] = EGL_UNWAITED_SWAP_ZEDBSD;
		attributes[5] = unwaited;
		attributes[6] = EGL_NONE;
	}
	surface = eglCreatePbufferSurface(display, config, attributes);
	if (surface != EGL_NO_SURFACE) {
		made_surfaces[made_surface_count] = surface;
		made_surface_count++;
	}

	/* Succeeded: what EGL answered. */
	return surface;
}

/* Makes a context current on a surface, with its program and framebuffer. */
static void
open_picture(
	EGLDisplay display,
	EGLConfig config,
	EGLSurface surface,
	struct picture *picture)
{
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	static const char vertex[] =
		"#version 300 es\n"
		"uniform vec4 rectangle;\n"
		"out vec2 place;\n"
		"void main() {\n"
		"	place = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
		"	gl_Position = vec4(rectangle.xy + place * rectangle.zw, 0.0, 1.0);\n"
		"}\n";
	static const char fragment[] =
		"#version 300 es\n"
		"precision highp float;\n"
		"uniform sampler2D picture;\n"
		"in vec2 place;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = texture(picture, place);\n"
		"}\n";
	EGLBoolean made;
	GLuint vertex_shader;
	GLuint fragment_shader;
	GLint linked;

	/* The context, current. */
	picture->context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	made_contexts[made_context_count] = picture->context;
	made_context_count++;
	made = eglMakeCurrent(display, surface, surface, picture->context);
	if (made != EGL_TRUE) {
		printf("no context: FAIL\n");
		exit(1);
	}

	/* The program that draws a texture over a rectangle. */
	vertex_shader = shader(GL_VERTEX_SHADER, vertex);
	fragment_shader = shader(GL_FRAGMENT_SHADER, fragment);
	picture->program = glCreateProgram();
	glAttachShader(picture->program, vertex_shader);
	glAttachShader(picture->program, fragment_shader);
	glLinkProgram(picture->program);
	linked = 0;
	glGetProgramiv(picture->program, GL_LINK_STATUS, &linked);
	if (linked == 0) {
		printf("no program: FAIL\n");
		exit(1);
	}
	picture->rectangle = glGetUniformLocation(picture->program, "rectangle");
	glGenFramebuffers(1, &picture->framebuffer);
}

/* Makes a context current again on a surface. */
static void
use_picture(
	EGLDisplay display,
	EGLSurface surface,
	const struct picture *picture)
{
	EGLBoolean made;

	/* Current on this thread. */
	made = eglMakeCurrent(display, surface, surface, picture->context);
	if (made != EGL_TRUE) {
		printf("no current context: FAIL\n");
		exit(1);
	}
}

/* Releases the current context, destroys what was made and terminates the display, which makes its device anew the next time. */
static void
close_display(
	EGLDisplay display)
{
	unsigned index;

	/* The forced answers end first, so that what is torn down waits normally. */
	force_running = 0;
	force_lost = 0;
	refuse = 0;
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

	/* The contexts, then the surfaces, then the display. */
	for (index = 0U; index < made_context_count; index++)
		(void)eglDestroyContext(display, made_contexts[index]);
	for (index = 0U; index < made_surface_count; index++)
		(void)eglDestroySurface(display, made_surfaces[index]);
	made_context_count = 0U;
	made_surface_count = 0U;
	(void)eglTerminate(display);
}

/* Compiles a shader. */
static GLuint
shader(
	GLenum type,
	const char *source)
{
	GLuint made;
	GLint compiled;

	/* The shader. */
	made = glCreateShader(type);
	glShaderSource(made, 1, &source, NULL);
	glCompileShader(made);
	compiled = 0;
	glGetShaderiv(made, GL_COMPILE_STATUS, &compiled);
	if (compiled == 0) {
		printf("no shader: FAIL\n");
		exit(1);
	}

	/* Succeeded: it. */
	return made;
}

/* Makes a 1x1 texture of one color. */
static GLuint
color_texture(
	unsigned char red,
	unsigned char green,
	unsigned char blue)
{
	unsigned char texel[4];
	GLuint texture;

	/* The one texel. */
	texel[0] = red;
	texel[1] = green;
	texel[2] = blue;
	texel[3] = 255U;
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	/* Succeeded: it. */
	return texture;
}

/* Makes a cleared target texture and leaves the framebuffer drawing into it. */
static GLuint
target_texture(
	const struct picture *picture)
{
	GLuint texture;

	/* The empty texture, in the framebuffer, cleared to black. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, SIDE, SIDE);
	glBindFramebuffer(GL_FRAMEBUFFER, picture->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glViewport(0, 0, SIDE, SIDE);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	/* Succeeded: it. */
	return texture;
}

/* Draws a texture over the part of the framebuffer's target from left, width wide (both in clip units). */
static void
draw_texture(
	const struct picture *picture,
	GLuint texture,
	float left,
	float width)
{
	/* The rectangle and the texture. */
	glUseProgram(picture->program);
	glBindTexture(GL_TEXTURE_2D, texture);
	glUniform4f(picture->rectangle, left, -1.0f, width, 2.0f);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/*
 * Draws into a target's part a color that names a seed, from a texture and
 * a vertex buffer made for this draw and deleted right after it.
 */
static void
draw_colored(
	const struct picture *picture,
	GLuint target,
	unsigned seed,
	float left,
	float width)
{
	float junk[64];
	GLuint texture;
	GLuint buffer;

	/* The target in the framebuffer. */
	glBindFramebuffer(GL_FRAMEBUFFER, picture->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
	glViewport(0, 0, SIDE, SIDE);

	/* A buffer and a texture of this draw alone. */
	memset(junk, 0, sizeof(junk));
	glGenBuffers(1, &buffer);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(junk), junk, GL_STATIC_DRAW);
	texture = color_texture((unsigned char)(seed * 7U), (unsigned char)(seed * 3U), (unsigned char)(255U - seed));
	draw_texture(picture, texture, left, width);

	/* Deleted while the draw may still be in flight. */
	glDeleteTextures(1, &texture);
	glDeleteBuffers(1, &buffer);
}

/* Reads a pixel of a target at column x and tells whether it has a seed's color. */
static int
target_has(
	const struct picture *picture,
	GLuint target,
	int x,
	unsigned seed)
{
	unsigned char pixel[4] = { 0U, 0U, 0U, 0U };

	/* The target read back. */
	glBindFramebuffer(GL_FRAMEBUFFER, picture->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
	glReadPixels(x, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	if (pixel[0] != (unsigned char)(seed * 7U))
		return 0;
	if (pixel[1] != (unsigned char)(seed * 3U))
		return 0;
	if (pixel[2] != (unsigned char)(255U - seed))
		return 0;

	/* Succeeded: the seed's color. */
	return 1;
}

/* Asks a fence without waiting until it is signalled, for at most ten seconds; returns the last answer. */
static GLenum
poll_until_signalled(
	GLsync sync)
{
	GLenum answer;
	unsigned time;

	/* Asked every millisecond. */
	answer = GL_TIMEOUT_EXPIRED;
	for (time = 0U; time < 10000U; time++) {
		answer = glClientWaitSync(sync, 0, 0);
		if (answer != GL_TIMEOUT_EXPIRED)
			break;
		(void)usleep(1000);
	}

	/* Succeeded: the last answer. */
	return answer;
}

/* The attribute's values, what a query of the surface says, and the extension's name. */
static void
test_attribute(
	void)
{
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	const char *extensions;
	const char *found;
	EGLint value;
	EGLint error;
	EGLint given[3] = { EGL_TRUE, EGL_FALSE, -1 };
	EGLint wanted[3] = { EGL_TRUE, EGL_FALSE, EGL_FALSE };
	unsigned index;
	EGLBoolean queried;

	display = open_display(&config);

	/* The extension is named. */
	extensions = eglQueryString(display, EGL_EXTENSIONS);
	found = strstr(extensions, "EGL_ZEDBSD_unwaited_swap");
	check("attribute: the extension is named", found != NULL);

	/* EGL_TRUE, EGL_FALSE and nothing are taken, and read back. */
	for (index = 0U; index < 3U; index++) {
		surface = make_surface(display, config, given[index]);
		value = 77;
		queried = eglQuerySurface(display, surface, EGL_UNWAITED_SWAP_ZEDBSD, &value);
		check("attribute: the surface says what it is", queried == EGL_TRUE && value == wanted[index]);
		(void)eglDestroySurface(display, surface);
		made_surface_count--;
	}

	/* Another value is refused. */
	surface = make_surface(display, config, 2);
	error = eglGetError();
	check("attribute: another value is refused", surface == EGL_NO_SURFACE && error == EGL_BAD_ATTRIBUTE);

	close_display(display);
}

/*
 * A hundred frames left running, each drawn from objects made for it
 * alone and deleted at once, with empty swaps between some: every
 * picture is read at the end.
 */
static void
test_frames(
	void)
{
	static GLuint targets[100];
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	unsigned index;
	unsigned empties;
	unsigned before;
	int waits_behind;
	int all;
	int good;
	GLenum error;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);

	/* Each frame into a target of its own. */
	all = 1;
	waits_behind = 1;
	empties = 0U;
	for (index = 0U; index < 100U; index++) {
		targets[index] = target_texture(&picture);
		draw_colored(&picture, targets[index], index, -1.0f, 2.0f);
		before = submissions;
		waited_fence = VK_NULL_HANDLE;
		swapped = eglSwapBuffers(display, surface);
		if (swapped != EGL_TRUE)
			all = 0;

		/* The swap submits once and does not wait for that submission. */
		if (submissions == before || waited_fence == submitted_fence)
			waits_behind = 0;

		/* Now and then an empty swap, which submits nothing. */
		if (index % 7U == 3U) {
			before = submissions;
			swapped = eglSwapBuffers(display, surface);
			if (swapped != EGL_TRUE || submissions != before)
				all = 0;
			empties++;
		}
	}
	check("frames: every swap succeeds, empty ones submit nothing", all && empties != 0U);
	check("frames: a swap does not wait for its own submission", waits_behind);

	/* Every picture, read at the end. */
	good = 1;
	for (index = 0U; index < 100U; index++) {
		if (!target_has(&picture, targets[index], 1, index))
			good = 0;
	}
	check("frames: each picture is the one drawn", good);
	error = glGetError();
	check("frames: no GL error", error == GL_NO_ERROR);

	close_display(display);
}

/* One frame flushed ten times in its middle, each draw's objects deleted after its flush. */
static void
test_flushes(
	void)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	GLuint target;
	unsigned index;
	unsigned before;
	int good;
	GLenum error;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);

	/* Ten columns, each drawn and flushed. */
	before = submissions;
	for (index = 0U; index < 8U; index++) {
		draw_colored(&picture, target, index + 1U, -1.0f + (float)index * 0.25f, 0.25f);
		glFlush();
	}
	draw_colored(&picture, target, 9U, -1.0f, 0.25f);
	glFlush();
	draw_colored(&picture, target, 10U, -0.75f, 0.25f);
	glFlush();
	check("flushes: each flush submits", submissions - before >= 10U);
	swapped = eglSwapBuffers(display, surface);
	check("flushes: the swap succeeds", swapped == EGL_TRUE);

	/* Each column is its draw's color. */
	good = 1;
	for (index = 2U; index < 8U; index++) {
		if (!target_has(&picture, target, (int)index, index + 1U))
			good = 0;
	}
	if (!target_has(&picture, target, 0, 9U))
		good = 0;
	if (!target_has(&picture, target, 1, 10U))
		good = 0;
	check("flushes: each part is its draw", good);
	error = glGetError();
	check("flushes: no GL error", error == GL_NO_ERROR);

	close_display(display);
}

/* Two contexts that record into one surface in turn, one of them sometimes not swapping its own frame. */
static void
test_contexts(
	void)
{
	static GLuint first_targets[40];
	static GLuint second_targets[40];
	struct picture first;
	struct picture second;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	unsigned index;
	int all;
	int good;
	GLenum error;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &first);
	open_picture(display, config, surface, &second);

	/* The first context draws, then the second, which swaps both. */
	all = 1;
	for (index = 0U; index < 40U; index++) {
		use_picture(display, surface, &first);
		first_targets[index] = target_texture(&first);
		draw_colored(&first, first_targets[index], index, -1.0f, 2.0f);
		if (index % 3U == 0U) {
			swapped = eglSwapBuffers(display, surface);
			if (swapped != EGL_TRUE)
				all = 0;
		}
		if (index % 5U == 0U)
			glFlush();
		use_picture(display, surface, &second);
		second_targets[index] = target_texture(&second);
		draw_colored(&second, second_targets[index], index + 100U, -1.0f, 2.0f);
		swapped = eglSwapBuffers(display, surface);
		if (swapped != EGL_TRUE)
			all = 0;
	}
	check("contexts: every swap succeeds", all);

	/* Each context's pictures. */
	good = 1;
	use_picture(display, surface, &first);
	for (index = 0U; index < 40U; index++) {
		if (!target_has(&first, first_targets[index], 1, index))
			good = 0;
	}
	error = glGetError();
	use_picture(display, surface, &second);
	for (index = 0U; index < 40U; index++) {
		if (!target_has(&second, second_targets[index], 1, index + 100U))
			good = 0;
	}
	check("contexts: each picture is the one drawn", good);
	check("contexts: no GL error", error == GL_NO_ERROR);

	close_display(display);
}

/*
 * Hundreds of frames drawn, flushed and swapped while every fence says it
 * still runs: the live objects reach a ceiling, so what the frames held
 * is freed as they go.
 */
static void
test_plateau(
	void)
{
	static const float corners[8] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	GLuint target;
	unsigned index;
	int images;
	int buffers;
	int memories;
	int all;
	GLenum error;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	force_running = 1;

	/* Each frame makes, draws from and deletes a texture and a buffer, and streams a vertex array. */
	all = 1;
	images = 0;
	buffers = 0;
	memories = 0;
	for (index = 0U; index < PLATEAU_FRAMES; index++) {
		draw_colored(&picture, target, index, -1.0f, 2.0f);
		glEnableVertexAttribArray(0);
		glBindBuffer(GL_ARRAY_BUFFER, 0U);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glDisableVertexAttribArray(0);
		glFlush();
		if (index % 2U == 0U) {
			draw_colored(&picture, target, index, -1.0f, 1.0f);
			glFlush();
		}
		swapped = eglSwapBuffers(display, surface);
		if (swapped != EGL_TRUE)
			all = 0;

		/* The counts after a warm-up. */
		if (index == PLATEAU_FRAMES / 3) {
			images = images_alive;
			buffers = buffers_alive;
			memories = memories_alive;
		}
	}
	printf("plateau: images %d -> %d, buffers %d -> %d, memories %d -> %d\n",
	       images, images_alive, buffers, buffers_alive, memories, memories_alive);
	check("plateau: every swap succeeds", all);
	check("plateau: the live images, buffers and memory stop growing",
	      images_alive <= images + 4 && buffers_alive <= buffers + 4 && memories_alive <= memories + 4);
	error = glGetError();
	check("plateau: no GL error", error == GL_NO_ERROR);

	close_display(display);
}

/*
 * A texture that a running submission draws from is deleted, and two empty
 * swaps follow while the fences say it still runs: it is kept, and freed
 * once later frames are swapped.  With flushed the submission is a
 * glFlush's, else a swap's.
 */
static void
test_empty_swaps(
	int flushed)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean first;
	EGLBoolean second;
	GLuint target;
	GLuint texture;
	GLenum error;
	unsigned index;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	(void)eglSwapBuffers(display, surface);

	/* A draw from a texture whose image is watched, then deleted. */
	glBindFramebuffer(GL_FRAMEBUFFER, picture.framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
	texture = color_texture(200U, 100U, 50U);
	draw_texture(&picture, texture, -1.0f, 2.0f);
	watched_image = last_image;
	watched_destroyed = 0;
	force_running = 1;
	if (flushed)
		glFlush();
	glDeleteTextures(1, &texture);
	if (!flushed)
		(void)eglSwapBuffers(display, surface);

	/* Two empty swaps while it runs. */
	first = eglSwapBuffers(display, surface);
	second = eglSwapBuffers(display, surface);
	check("empty swaps: they succeed", first == EGL_TRUE && second == EGL_TRUE);
	check("empty swaps: what runs keeps its texture", !watched_destroyed);

	/* Later frames let it go. */
	force_running = 0;
	for (index = 0U; index < 4U; index++) {
		glClear(GL_COLOR_BUFFER_BIT);
		(void)eglSwapBuffers(display, surface);
	}
	check("empty swaps: the texture is freed later", watched_destroyed);
	error = glGetError();
	check("empty swaps: no GL error", error == GL_NO_ERROR);
	watched_image = VK_NULL_HANDLE;

	close_display(display);
}

/* What a fence says without waiting, and that a wait with time still waits. */
static void
test_poll(
	void)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	GLuint target;
	GLsync sync;
	GLenum answer;
	GLenum error;
	GLint status;
	unsigned before;
	unsigned idle;
	unsigned time;
	int stayed;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	(void)eglSwapBuffers(display, surface);

	/* A fence of commands not submitted stays unsignalled, and asking submits nothing. */
	draw_colored(&picture, target, 1U, -1.0f, 2.0f);
	sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	before = submissions;
	stayed = 1;
	for (time = 0U; time < 20U; time++) {
		answer = glClientWaitSync(sync, 0, 0);
		if (answer != GL_TIMEOUT_EXPIRED)
			stayed = 0;
	}
	status = 0;
	glGetSynciv(sync, GL_SYNC_STATUS, 1, NULL, &status);
	check("poll: before a submission the fence waits", stayed && status == GL_UNSIGNALED);
	check("poll: asking submits nothing", submissions == before);

	/* A flush submits it, and then it signals. */
	glFlush();
	check("poll: the flush submits", submissions == before + 1U);
	answer = poll_until_signalled(sync);
	check("poll: the flushed commands signal", answer == GL_ALREADY_SIGNALED || answer == GL_CONDITION_SATISFIED);
	glDeleteSync(sync);

	/* A swap leaves it running: unsignalled while its fence says so, signalled after. */
	draw_colored(&picture, target, 2U, -1.0f, 2.0f);
	sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	force_running = 1;
	(void)eglSwapBuffers(display, surface);
	answer = glClientWaitSync(sync, 0, 0);
	check("poll: a swapped frame still running is not signalled", answer == GL_TIMEOUT_EXPIRED);
	force_running = 0;
	answer = poll_until_signalled(sync);
	check("poll: it signals once done", answer == GL_ALREADY_SIGNALED || answer == GL_CONDITION_SATISFIED);
	glDeleteSync(sync);

	/* A fence made after the swap, with nothing recorded, is covered by the swap's submission: a wait waits for it. */
	draw_colored(&picture, target, 3U, -1.0f, 2.0f);
	(void)eglSwapBuffers(display, surface);
	force_running = 1;
	sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	answer = glClientWaitSync(sync, 0, 0);
	check("poll: a fence after a swap waits for that swap", answer == GL_TIMEOUT_EXPIRED);
	idle = idles;
	answer = glClientWaitSync(sync, 0, 1000000000ULL);
	check("poll: a wait with time waits", answer == GL_CONDITION_SATISFIED && idles > idle);
	force_running = 0;
	glDeleteSync(sync);

	/* glFinish after a swap waits for what runs. */
	draw_colored(&picture, target, 4U, -1.0f, 2.0f);
	(void)eglSwapBuffers(display, surface);
	idle = idles;
	glFinish();
	check("poll: glFinish waits", idles > idle);
	check("poll: the picture is there", target_has(&picture, target, 1, 4U));
	error = glGetError();
	check("poll: no GL error", error == GL_NO_ERROR);

	close_display(display);
}

/* A pbuffer without the attribute waits in its swap, as before. */
static void
test_waited(
	void)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	GLuint target;
	GLsync sync;
	GLenum answer;
	GLenum error;
	unsigned before;

	display = open_display(&config);
	surface = make_surface(display, config, -1);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	(void)eglSwapBuffers(display, surface);

	/* The swap waits for its submission, and the fence before it is signalled at once. */
	draw_colored(&picture, target, 5U, -1.0f, 2.0f);
	sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	before = submissions;
	(void)eglSwapBuffers(display, surface);
	check("waited: the swap submits and waits for it", submissions == before + 1U && waited_fence == submitted_fence);
	force_running = 1;
	answer = glClientWaitSync(sync, 0, 0);
	check("waited: the fence is signalled right after the swap", answer == GL_ALREADY_SIGNALED);
	force_running = 0;
	glDeleteSync(sync);

	/* A flush does not submit without a memory object. */
	draw_colored(&picture, target, 6U, -1.0f, 2.0f);
	before = submissions;
	glFlush();
	check("waited: glFlush submits nothing", submissions == before);
	check("waited: the picture is there", target_has(&picture, target, 1, 6U));
	error = glGetError();
	check("waited: no GL error", error == GL_NO_ERROR);

	close_display(display);
}

/* A submission refused twice loses the device: the swaps and the reset status say so.  With flushed it is a glFlush's. */
static void
test_lost_submit(
	int flushed)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	GLuint target;
	GLenum reset;
	EGLint error;
	unsigned time;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	(void)eglSwapBuffers(display, surface);
	reset = glGetGraphicsResetStatusEXT();
	check("lost submit: no reset before", reset == GL_NO_ERROR);

	/* The submission refused, and again. */
	draw_colored(&picture, target, 1U, -1.0f, 2.0f);
	refuse = 2;
	if (flushed) {
		glFlush();
		check("lost submit: the flush's submission was refused", refuse == 0);
	}

	/* Every later swap says the context is lost. */
	for (time = 0U; time < 2U; time++) {
		swapped = eglSwapBuffers(display, surface);
		error = eglGetError();
		check("lost submit: the swap says the context is lost", swapped == EGL_FALSE && error == EGL_CONTEXT_LOST);
	}
	reset = glGetGraphicsResetStatusEXT();
	check("lost submit: the reset status says so", reset == GL_UNKNOWN_CONTEXT_RESET_EXT);

	close_display(display);
}

/* A fence that reports the device lost ends the poll, and the next swap says so. */
static void
test_lost_fence(
	void)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	GLuint target;
	GLsync sync;
	GLenum answer;
	GLenum reset;
	EGLint error;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	(void)eglSwapBuffers(display, surface);

	/* The submission's fence reports the device lost when asked. */
	draw_colored(&picture, target, 1U, -1.0f, 2.0f);
	sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	(void)eglSwapBuffers(display, surface);
	force_lost = 1;
	answer = glClientWaitSync(sync, 0, 0);
	force_lost = 0;
	check("lost fence: the poll ends", answer == GL_ALREADY_SIGNALED);
	reset = glGetGraphicsResetStatusEXT();
	check("lost fence: the reset status says so", reset == GL_UNKNOWN_CONTEXT_RESET_EXT);
	swapped = eglSwapBuffers(display, surface);
	error = eglGetError();
	check("lost fence: the swap says the context is lost", swapped == EGL_FALSE && error == EGL_CONTEXT_LOST);

	close_display(display);
}

/* A submission that never ends loses the device after ten seconds, found by a poll or by an empty swap. */
static void
test_overdue(
	int empty_swap)
{
	struct picture picture;
	EGLDisplay display;
	EGLConfig config;
	EGLSurface surface;
	EGLBoolean swapped;
	GLuint target;
	GLsync sync;
	GLenum answer;
	GLenum reset;
	EGLint error;

	display = open_display(&config);
	surface = make_surface(display, config, EGL_TRUE);
	open_picture(display, config, surface, &picture);
	target = target_texture(&picture);
	(void)eglSwapBuffers(display, surface);

	/* A frame left running whose fence never signals. */
	draw_colored(&picture, target, 1U, -1.0f, 2.0f);
	sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	force_running = 1;
	(void)eglSwapBuffers(display, surface);
	answer = glClientWaitSync(sync, 0, 0);
	check("overdue: not lost at once", answer == GL_TIMEOUT_EXPIRED);
	(void)sleep(11);

	/* Found by the poll, or by the swap with nothing drawn. */
	if (!empty_swap) {
		answer = glClientWaitSync(sync, 0, 0);
		check("overdue: the poll ends", answer == GL_ALREADY_SIGNALED);
		reset = glGetGraphicsResetStatusEXT();
		check("overdue: the reset status says so", reset == GL_UNKNOWN_CONTEXT_RESET_EXT);
	}
	swapped = eglSwapBuffers(display, surface);
	error = eglGetError();
	check("overdue: the swap says the context is lost", swapped == EGL_FALSE && error == EGL_CONTEXT_LOST);

	close_display(display);
}
