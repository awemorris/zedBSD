/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what a failed submission does to a display of libEGL.  A
 * submission refused for want of memory is made once more, and nothing is
 * lost; one refused twice loses the device, and every later swap says so.
 * The frame's own submission, the one a readback makes and the one of a
 * texture's upload are each refused (the program's own vkQueueSubmit
 * refuses them, and passes every other one on), over the host's Vulkan
 * (lavapipe).
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the pbuffer. */
#define SIDE	16

/* The cases that failed. */
static int failures;

/* How many of the next submissions are refused; it is 0 once they were. */
static int refuse;

static void check(const char *name, int condition);
static void open_context(EGLDisplay *display, EGLSurface *surface);
static void close_context(EGLDisplay display, EGLSurface surface);
static void swap_fails(const char *name, EGLDisplay display, EGLSurface surface);
static int reads_green(void);
static void test_again(void);
static void test_frame(void);
static void test_readback(void);
static void test_upload(void);

/*
 * Runs each way a submission can fail, one display after another, and
 * reports the cases that did not hold.
 */
int
main(
	void)
{
	/* A submission refused once, then the three submissions of a context refused twice. */
	test_again();
	test_frame();
	test_readback();
	test_upload();

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/*
 * Refuses as many submissions as asked and passes every other one on to the
 * Vulkan library; the program's definition is the one the library's call finds.
 */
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
		*(void **)&next = dlsym(RTLD_NEXT, "vkQueueSubmit");

	/* A refused one is as a queue out of memory would refuse it. */
	if (refuse > 0) {
		refuse--;
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* Succeeded: the library's own answer. */
	result = next(queue, count, submits, fence);
	return result;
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

/* Makes a surfaceless display with a pbuffer and an OpenGL ES 3 context, current. */
static void
open_context(
	EGLDisplay *display,
	EGLSurface *surface)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_ALPHA_SIZE, 8, EGL_NONE
	};
	static const EGLint surface_attributes[] = { EGL_WIDTH, SIDE, EGL_HEIGHT, SIDE, EGL_NONE };
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLContext context;
	EGLConfig config;
	EGLBoolean made;
	EGLint count;

	/* The display and a config. */
	*display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(*display, NULL, NULL);
	count = 0;
	if (made == EGL_TRUE)
		made = eglChooseConfig(*display, config_attributes, &config, 1, &count);
	if (made != EGL_TRUE || count != 1) {
		printf("no display or config: FAIL\n");
		exit(1);
	}

	/* The pbuffer and the context, current. */
	*surface = eglCreatePbufferSurface(*display, config, surface_attributes);
	context = eglCreateContext(*display, config, EGL_NO_CONTEXT, context_attributes);
	made = eglMakeCurrent(*display, *surface, *surface, context);
	if (made != EGL_TRUE) {
		printf("no context: FAIL\n");
		exit(1);
	}
}

/* Destroys the context, its pbuffer and the display's device, so that the next one is made anew. */
static void
close_context(
	EGLDisplay display,
	EGLSurface surface)
{
	EGLContext context;

	/* Released from the thread, then destroyed. */
	context = eglGetCurrentContext();
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(display, context);
	(void)eglDestroySurface(display, surface);
	(void)eglTerminate(display);
}

/* Swaps twice and checks that each swap fails with EGL_CONTEXT_LOST. */
static void
swap_fails(
	const char *name,
	EGLDisplay display,
	EGLSurface surface)
{
	char line[128];
	EGLBoolean swapped;
	EGLint error;
	unsigned time;

	/* A lost device is not forgotten after one swap. */
	for (time = 1U; time <= 2U; time++) {
		glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		swapped = eglSwapBuffers(display, surface);
		error = eglGetError();
		(void)snprintf(line, sizeof(line), "%s: swap %u says the context is lost", name, time);
		check(line, swapped == EGL_FALSE && error == EGL_CONTEXT_LOST);
	}
}

/* Clears to green and reads one pixel back. */
static int
reads_green(
	void)
{
	unsigned char pixel[4] = { 0U, 0U, 0U, 0U };

	glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	if (pixel[0] != 0U || pixel[1] != 255U || pixel[2] != 0U)
		return 0;

	/* Succeeded: the pixel is green. */
	return 1;
}

/* A frame's, a readback's and an upload's submission refused once each: each is made again, and the next frame draws. */
static void
test_again(
	void)
{
	static const unsigned char texels[16] = { 0U, 255U, 0U, 255U, 0U, 255U, 0U, 255U, 0U, 255U, 0U, 255U, 0U, 255U, 0U, 255U };
	unsigned char pixel[4] = { 0U, 0U, 0U, 0U };
	EGLDisplay display;
	EGLSurface surface;
	EGLBoolean swapped;
	GLuint texture;
	GLuint framebuffer;
	GLenum error;
	int green;

	open_context(&display, &surface);

	/* The frame's submission. */
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	refuse = 1;
	swapped = eglSwapBuffers(display, surface);
	check("again: the swap succeeds", swapped == EGL_TRUE && refuse == 0);
	green = reads_green();
	check("again: the next frame draws", green);

	/* The readback's. */
	glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	refuse = 1;
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	check("again: the readback reads", refuse == 0 && pixel[2] == 255U);

	/* The upload's: what it wrote is read back through a framebuffer. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	refuse = 1;
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	check("again: the upload is there", refuse == 0 && pixel[1] == 255U);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	swapped = eglSwapBuffers(display, surface);
	error = glGetError();
	check("again: the context goes on", swapped == EGL_TRUE && error == GL_NO_ERROR);

	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	close_context(display, surface);
}

/* A frame's own submission refused: the swap that made it and every later one say the context is lost. */
static void
test_frame(
	void)
{
	EGLDisplay display;
	EGLSurface surface;
	EGLBoolean swapped;

	open_context(&display, &surface);

	/* A frame that is submitted. */
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	swapped = eglSwapBuffers(display, surface);
	check("frame: the first swap succeeds", swapped == EGL_TRUE);

	/* The next one is refused, and again. */
	glClear(GL_COLOR_BUFFER_BIT);
	refuse = 2;
	swap_fails("frame", display, surface);
	check("frame: a submission was refused", refuse == 0);

	close_context(display, surface);
}

/* The submission a readback makes refused: nothing is read, and the swaps say the context is lost. */
static void
test_readback(
	void)
{
	EGLDisplay display;
	EGLSurface surface;
	unsigned char pixel[4] = { 7U, 7U, 7U, 7U };

	open_context(&display, &surface);

	/* A readback of what was just cleared submits the recording. */
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	refuse = 2;
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	check("readback: a submission was refused", refuse == 0);
	swap_fails("readback", display, surface);

	close_context(display, surface);
}

/* The submission of a texture's upload refused: the swaps say the context is lost. */
static void
test_upload(
	void)
{
	static const unsigned char texels[16] = { 255U, 0U, 0U, 255U, 0U, 255U, 0U, 255U, 0U, 0U, 255U, 255U, 255U, 255U, 255U, 255U };
	EGLDisplay display;
	EGLSurface surface;
	GLuint texture;
	GLuint framebuffer;

	open_context(&display, &surface);

	/* The bytes reach the device when a framebuffer takes the texture. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	refuse = 2;
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	check("upload: a submission was refused", refuse == 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0U);
	swap_fails("upload", display, surface);

	glDeleteFramebuffers(1, &framebuffer);
	glDeleteTextures(1, &texture);
	close_context(display, surface);
}
