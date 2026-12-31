/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of one context that goes back and forth between two pbuffers
 * without swapping, over the host's Vulkan (lavapipe): what the surface
 * left recorded (its descriptor sets, uniforms, textures deleted since and
 * a framebuffer object's texture) still stands when the frame ends on the
 * other surface by a readback, a glFinish or a swap, and when the other
 * surface is read while the first one is drawn to.  The context goes from
 * one to the other at once, released in between, or with another context
 * current in between; and a surface left is destroyed, or the context that
 * recorded into it is.
 *
 * The program's own vkQueueSubmit and vkWaitForFences stand before the
 * library's and count, so that a context that keeps to one surface is seen
 * not to wait when it is released in the middle of a frame.
 */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of each pbuffer and texture. */
#define SIDE	8

/* How often the surfaces take turns. */
#define TURNS	20

/* How the frame on the second surface ends. */
#define END_READ	0
#define END_FINISH	1
#define END_SWAP	2

/* What comes between the two surfaces: nothing, a release, or another context on a surface of its own. */
#define BETWEEN_NOTHING	0
#define BETWEEN_RELEASE	1
#define BETWEEN_OTHER	2

/* The display and its config. */
static EGLDisplay display;
static EGLConfig config;

/* The context, the program it draws with and the program's tint. */
static EGLContext context;
static GLint tint;

/* What use_surface puts between, and the other context with its surface (made for BETWEEN_OTHER). */
static int between;
static EGLContext other_context;
static EGLSurface other_surface;

/* The cases that failed. */
static int failures;

/* The submissions and the waits made. */
static unsigned submissions;
static unsigned waits;

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_display(void);
static void close_display(EGLSurface first, EGLSurface second);
static EGLSurface make_surface(int unwaited);
static void use_surface(EGLSurface surface);
static void open_context(EGLSurface surface);
static GLuint shader(GLenum type, const char *source);
static GLuint texture_of(unsigned char red);
static void draw_columns(GLuint texture, unsigned char green, int left, int width);
static int pixel_is(int x, unsigned char red, unsigned char green);
static void test_turn(const char *name, int end, int unwaited);
static void test_between(void);
static void test_surface_destroyed(void);
static void test_context_destroyed(int current);
static void test_drawn_into(void);
static void test_many_turns(void);
static void test_read_apart(void);
static void test_released(void);

/*
 * Runs each case on a display of its own and reports those that did not
 * hold.
 */
int
main(
	void)
{
	/* The frame on the second surface ended in each way. */
	test_turn("a readback", END_READ, 0);
	test_turn("a glFinish", END_FINISH, 0);
	test_turn("a swap", END_SWAP, 0);
	test_turn("an unwaited second surface", END_READ, 1);

	/* The surfaces changed with something between, and what is left destroyed. */
	test_between();
	test_surface_destroyed();
	test_context_destroyed(0);
	test_context_destroyed(1);

	/* A framebuffer object's texture, and many turns. */
	test_drawn_into();
	test_many_turns();

	/* A surface read that is not the one drawn to. */
	test_read_apart();

	/* A context of one surface. */
	test_released();

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/* Counts a submission. */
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
	result = next(queue, count, submits, fence);
	return result;
}

/* Counts a wait. */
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
	result = next(device, count, fences, all, timeout);
	return result;
}

/* Prints a case's line and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* One line; it is out before a later case can end the program. */
	if (condition) {
		printf("%s: ok\n", name);
	} else {
		printf("%s: FAIL\n", name);
		failures++;
	}
	fflush(stdout);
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

/* Destroys the context and the surfaces, and terminates the display. */
static void
close_display(
	EGLSurface first,
	EGLSurface second)
{
	/* Nothing current, then each of them. */
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(display, context);
	(void)eglDestroySurface(display, first);
	if (second != EGL_NO_SURFACE)
		(void)eglDestroySurface(display, second);
	if (between == BETWEEN_OTHER) {
		(void)eglDestroyContext(display, other_context);
		(void)eglDestroySurface(display, other_surface);
	}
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

	/* Made. */
	surface = eglCreatePbufferSurface(display, config, attributes);
	if (surface == EGL_NO_SURFACE) {
		printf("no surface: FAIL\n");
		exit(1);
	}

	/* Succeeded: the surface. */
	return surface;
}

/* Makes the context current on a surface. */
static void
use_surface(
	EGLSurface surface)
{
	EGLBoolean made;

	/* A release, or the other context, first. */
	if (between == BETWEEN_RELEASE)
		(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	if (between == BETWEEN_OTHER) {
		(void)eglMakeCurrent(display, other_surface, other_surface, other_context);
		glClear(GL_COLOR_BUFFER_BIT);
	}

	/* Drawn to and read from. */
	made = eglMakeCurrent(display, surface, surface, context);
	if (made != EGL_TRUE) {
		printf("no current: FAIL\n");
		exit(1);
	}
}

/* Makes the context, current on a surface, with its program. */
static void
open_context(
	EGLSurface surface)
{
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
		"uniform sampler2D picture;\n"
		"uniform float tint;\n"
		"out vec4 color;\n"
		"void main() {\n"
		"	color = vec4(texelFetch(picture, ivec2(gl_FragCoord.xy), 0).r, tint, 0.0, 1.0);\n"
		"}\n";
	GLuint program;
	GLuint part;
	GLint linked;

	/* The other context and its surface, when they come between. */
	if (between == BETWEEN_OTHER) {
		other_surface = make_surface(0);
		other_context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	}

	/* The context, current. */
	context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	use_surface(surface);

	/* The program of the two shaders. */
	program = glCreateProgram();
	part = shader(GL_VERTEX_SHADER, vertex);
	glAttachShader(program, part);
	part = shader(GL_FRAGMENT_SHADER, fragment);
	glAttachShader(program, part);
	glLinkProgram(program);
	linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (linked == 0) {
		printf("no program: FAIL\n");
		exit(1);
	}

	/* In use, with its tint. */
	glUseProgram(program);
	tint = glGetUniformLocation(program, "tint");
	glViewport(0, 0, SIDE, SIDE);
}

/* Compiles one shader. */
static GLuint
shader(
	GLenum type,
	const char *source)
{
	GLuint made;
	GLint compiled;

	/* Compiled from the one string. */
	made = glCreateShader(type);
	glShaderSource(made, 1, &source, NULL);
	glCompileShader(made);
	compiled = 0;
	glGetShaderiv(made, GL_COMPILE_STATUS, &compiled);
	if (compiled == 0) {
		printf("no shader: FAIL\n");
		exit(1);
	}

	/* Succeeded: the shader. */
	return made;
}

/* Makes a nearest texture of one red. */
static GLuint
texture_of(
	unsigned char red)
{
	unsigned char texels[SIDE * SIDE * 4];
	GLuint made;
	int index;

	/* The picture. */
	memset(texels, 0, sizeof(texels));
	for (index = 0; index < SIDE * SIDE; index++)
		texels[index * 4] = red;

	/* The texture. */
	glGenTextures(1, &made);
	glBindTexture(GL_TEXTURE_2D, made);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);

	/* Succeeded: the texture. */
	return made;
}

/* Draws a texture's red with a green into some columns. */
static void
draw_columns(
	GLuint texture,
	unsigned char green,
	int left,
	int width)
{
	/* The columns alone. */
	glUniform1f(tint, (float)green / 255.0f);
	glBindTexture(GL_TEXTURE_2D, texture);
	glEnable(GL_SCISSOR_TEST);
	glScissor(left, 0, width, SIDE);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisable(GL_SCISSOR_TEST);
}

/* Reports whether a column of the read framebuffer has a colour. */
static int
pixel_is(
	int x,
	unsigned char red,
	unsigned char green)
{
	unsigned char read[4];

	/* One pixel of it. */
	memset(read, 0, sizeof(read));
	glReadPixels(x, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, read);
	if (read[0] != red || read[1] != green) {
		printf("  at %d: %u %u, not %u %u\n", x, read[0], read[1], red, green);
		return 0;
	}

	/* It has. */
	return 1;
}

/* Draws on the first surface, ends a frame on the second, and goes back to the first. */
static void
test_turn(
	const char *name,
	int end,
	int unwaited)
{
	EGLSurface first;
	EGLSurface second;
	GLuint kept;
	GLuint gone;
	int turn;
	int held;

	/* The textures drawn once, so that their images stand and the first's frame holds no copies. */
	open_display();
	first = make_surface(0);
	second = make_surface(unwaited);
	open_context(first);
	kept = texture_of(10U);
	gone = texture_of(20U);
	draw_columns(kept, 1U, 0, 4);
	draw_columns(gone, 1U, 4, 4);
	(void)eglSwapBuffers(display, first);

	/* Two draws on the first; what the second one reads is deleted. */
	draw_columns(kept, 100U, 0, 4);
	draw_columns(gone, 110U, 4, 4);
	glDeleteTextures(1, &gone);

	/* Frames on the second, which take what a frame done gives back. */
	use_surface(second);
	held = 1;
	for (turn = 0; turn < 4; turn++) {
		draw_columns(kept, (unsigned char)(200 + turn), 0, SIDE);
		if (end == END_FINISH)
			glFinish();
		if (end == END_SWAP)
			(void)eglSwapBuffers(display, second);
		if (end == END_READ && !pixel_is(2, 10U, (unsigned char)(200 + turn)))
			held = 0;
	}

	/* The first still has its draws, and goes on after them. */
	use_surface(first);
	draw_columns(kept, 120U, 6, 2);
	if (!pixel_is(1, 10U, 100U) || !pixel_is(5, 20U, 110U) || !pixel_is(7, 10U, 120U))
		held = 0;
	check(name, held);
	check("  no GL error", glGetError() == GL_NO_ERROR);
	close_display(first, second);
}

/* The turns with a release, then with another context, between the surfaces. */
static void
test_between(
	void)
{
	/* Released in between. */
	between = BETWEEN_RELEASE;
	test_turn("a release between, a readback", END_READ, 0);
	test_turn("a release between, a swap", END_SWAP, 0);
	test_turn("a release between, an unwaited second surface", END_SWAP, 1);
	test_many_turns();

	/* Another context, which records into its own surface. */
	between = BETWEEN_OTHER;
	test_turn("another context between, a readback", END_READ, 0);
	test_turn("another context between, a swap", END_SWAP, 0);
	between = BETWEEN_NOTHING;
}

/* The surface left with a recording is destroyed before the context goes on. */
static void
test_surface_destroyed(
	void)
{
	EGLSurface first;
	EGLSurface second;
	GLuint texture;
	int turn;
	int held;

	/* The texture's image stands. */
	open_display();
	second = make_surface(0);
	open_context(second);
	texture = texture_of(40U);
	draw_columns(texture, 1U, 0, SIDE);
	(void)eglSwapBuffers(display, second);

	/* Each round leaves a surface with a draw by a release and destroys it. */
	held = 1;
	for (turn = 0; turn < 4; turn++) {
		first = make_surface(0);
		use_surface(first);
		draw_columns(texture, 7U, 0, SIDE);
		(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		(void)eglDestroySurface(display, first);

		/* The context goes on with the other one. */
		use_surface(second);
		draw_columns(texture, (unsigned char)(50 + turn), 0, SIDE);
		if (!pixel_is(3, 40U, (unsigned char)(50 + turn)))
			held = 0;
	}
	check("a surface left is destroyed", held);

	/* The context of a surface destroyed is destroyed after it. */
	first = make_surface(0);
	use_surface(first);
	draw_columns(texture, 7U, 0, SIDE);
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroySurface(display, first);
	close_display(second, EGL_NO_SURFACE);
	check("a context whose surface was destroyed is destroyed", 1);
}

/* A context is destroyed with its draws recorded in a surface another context goes on with (current there already, when asked). */
static void
test_context_destroyed(
	int current)
{
	EGLSurface surface;
	EGLContext gone;
	GLuint texture;
	int held;

	/* The first context's draws. */
	open_display();
	surface = make_surface(0);
	open_context(surface);
	gone = context;
	texture = texture_of(60U);
	draw_columns(texture, 1U, 0, SIDE);
	(void)eglSwapBuffers(display, surface);
	draw_columns(texture, 61U, 0, SIDE);

	/* The context goes while the second one draws into the same frame, or before that one is current. */
	if (current) {
		open_context(surface);
		texture = texture_of(70U);
		draw_columns(texture, 71U, 0, 2);
		(void)eglDestroyContext(display, gone);
	} else {
		(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		(void)eglDestroyContext(display, gone);
		open_context(surface);
		texture = texture_of(70U);
		draw_columns(texture, 71U, 0, 2);
	}

	/* The draws of both, and the second one's after. */
	draw_columns(texture, 72U, 6, 2);
	held = 0;
	if (pixel_is(1, 70U, 71U) && pixel_is(4, 60U, 61U) && pixel_is(7, 70U, 72U))
		held = 1;
	check("a context destroyed leaves its draws", held);
	close_display(surface, EGL_NO_SURFACE);
}

/* A framebuffer object's texture, drawn into on the first surface, is read on the second and again on the first. */
static void
test_drawn_into(
	void)
{
	EGLSurface first;
	EGLSurface second;
	GLuint framebuffer;
	GLuint picture;
	GLuint drawn;
	int held;

	/* The textures and the framebuffer object, used once. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_context(first);
	picture = texture_of(30U);
	drawn = texture_of(0U);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, drawn, 0);
	draw_columns(picture, 1U, 0, SIDE);
	(void)eglSwapBuffers(display, first);

	/* Drawn into on the first, its pass left open; drawn with on the second. */
	draw_columns(picture, 40U, 0, SIDE);
	use_surface(second);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	draw_columns(drawn, 50U, 0, SIDE);
	held = pixel_is(2, 30U, 50U);
	check("a framebuffer object's texture on the second surface", held);

	/* On the first again. */
	use_surface(first);
	draw_columns(drawn, 60U, 0, 4);
	held = pixel_is(2, 30U, 60U);
	check("a framebuffer object's texture on the first surface", held);
	close_display(first, second);
}

/* The surfaces take turns many times, each drawing a little more before either is read. */
static void
test_many_turns(
	void)
{
	EGLSurface first;
	EGLSurface second;
	GLuint texture;
	int turn;
	int held;

	/* Both in turn, the frame ended on the second each time. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_context(first);
	texture = texture_of(70U);
	held = 1;
	for (turn = 0; turn < TURNS; turn++) {
		use_surface(first);
		draw_columns(texture, (unsigned char)(100 + turn), turn % SIDE, 1);
		use_surface(second);
		draw_columns(texture, (unsigned char)(200 + turn), turn % SIDE, 1);
		glFinish();
	}
	if (!pixel_is((TURNS - 1) % SIDE, 70U, 200U + TURNS - 1))
		held = 0;

	/* The first has each column's last draw. */
	use_surface(first);
	for (turn = TURNS - SIDE; turn < TURNS; turn++) {
		if (!pixel_is(turn % SIDE, 70U, (unsigned char)(100 + turn)))
			held = 0;
	}
	check("many turns", held);
	close_display(first, second);
}

/* The second surface is read back while the first one records. */
static void
test_read_apart(
	void)
{
	EGLSurface first;
	EGLSurface second;
	GLuint texture;
	EGLBoolean made;
	int turn;
	int held;

	/* The second surface has a picture. */
	open_display();
	first = make_surface(0);
	second = make_surface(0);
	open_context(second);
	texture = texture_of(90U);
	draw_columns(texture, 5U, 0, SIDE);
	(void)eglSwapBuffers(display, second);

	/* Drawn to the first, read from the second, in turn. */
	made = eglMakeCurrent(display, first, second, context);
	held = 0;
	if (made == EGL_TRUE)
		held = 1;
	for (turn = 0; turn < SIDE; turn++) {
		draw_columns(texture, (unsigned char)(100 + turn), turn, 1);
		if (!pixel_is(2, 90U, 5U))
			held = 0;
	}
	check("read apart: the surface read", held);

	/* The first has every draw. */
	use_surface(first);
	held = 1;
	for (turn = 0; turn < SIDE; turn++) {
		if (!pixel_is(turn, 90U, (unsigned char)(100 + turn)))
			held = 0;
	}
	check("read apart: the surface drawn to", held);
	close_display(first, second);
}

/* A context that keeps to one surface is released in the middle of a frame: nothing is submitted or waited for. */
static void
test_released(
	void)
{
	EGLSurface surface;
	GLuint texture;
	unsigned submitted;
	unsigned waited;
	int turn;

	/* The texture's image stands. */
	open_display();
	surface = make_surface(0);
	open_context(surface);
	texture = texture_of(80U);
	draw_columns(texture, 1U, 0, SIDE);
	(void)eglSwapBuffers(display, surface);

	/* A draw between each release. */
	submitted = submissions;
	waited = waits;
	for (turn = 0; turn < SIDE; turn++) {
		draw_columns(texture, (unsigned char)(10 + turn), turn, 1);
		(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		use_surface(surface);
	}
	check("released: no submission", submissions == submitted);
	check("released: no wait", waits == waited);
	check("released: the draws", pixel_is(0, 80U, 10U) && pixel_is(7, 80U, 17U));
	close_display(surface, EGL_NO_SURFACE);
}
