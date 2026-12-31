/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what libGLESv2 keeps between the draws of one recording, over
 * the host's Vulkan (lavapipe): the dynamic state (viewport, scissor, blend
 * colour, stencil values, depth range) changed, put back and left alone from
 * draw to draw, across a masked clear, glFlush, a framebuffer object and two
 * contexts on one surface.
 *
 * The expected pixels follow from the state set.  The program's own Vulkan
 * functions stand before the library's and count the viewports and scissors
 * recorded, so that a draw that records nothing anew is seen as such.
 */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the surface and of the framebuffer object, and half of it. */
#define SIDE		16
#define HALF		8

/* A colour of pure channels, as the pixels read it. */
#define RED		0x0000ffU
#define GREEN		0x00ff00U
#define BLUE		0xff0000U
#define WHITE		0xffffffU
#define BLACK		0x000000U
#define YELLOW		0x00ffffU

/* A context with the one program and its quad. */
struct drawer {
	EGLContext context;
	GLint color;
	GLint depth;
};

/* The display, its surface and config. */
static EGLDisplay display;
static EGLConfig config;
static EGLSurface surface;

/* The cases that failed. */
static int failures;

/* The viewports and scissors recorded. */
static unsigned viewports;
static unsigned scissors;

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_display(void);
static void open_drawer(struct drawer *drawer);
static void use_drawer(const struct drawer *drawer);
static GLuint shader(GLenum type, const char *source);
static void fill(const struct drawer *drawer, unsigned color);
static int pixel_is(int x, int y, unsigned color);
static int area_is(int left, int bottom, int width, int height, unsigned color);
static void clear_all(void);
static void test_boxes(const struct drawer *drawer);
static void test_values(const struct drawer *drawer);
static void test_stencil(const struct drawer *drawer);
static void test_depth(const struct drawer *drawer);
static void test_clears(const struct drawer *drawer);
static void test_framebuffer(const struct drawer *drawer);
static void test_contexts(const struct drawer *first, const struct drawer *second);

/*
 * Runs each case with one context, then the two contexts on the surface,
 * and reports the cases that did not hold.
 */
int
main(
	void)
{
	struct drawer first;
	struct drawer second;

	/* The surface, and two contexts that draw into it. */
	open_display();
	open_drawer(&second);
	open_drawer(&first);

	/* One context's state from draw to draw. */
	test_boxes(&first);
	test_values(&first);
	test_stencil(&first);
	test_depth(&first);
	test_clears(&first);
	test_framebuffer(&first);

	/* The two contexts in turn. */
	test_contexts(&first, &second);

	/* Reports the cases that failed. */
	if (failures != 0) {
		printf("%d cases FAIL\n", failures);
		return 1;
	}

	/* Succeeded: every case held. */
	printf("all cases ok\n");
	return 0;
}

/* Counts the viewports recorded. */
VKAPI_ATTR void VKAPI_CALL
vkCmdSetViewport(
	VkCommandBuffer command,
	uint32_t first,
	uint32_t count,
	const VkViewport *list)
{
	static PFN_vkCmdSetViewport next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCmdSetViewport");

	/* Counted and passed on. */
	viewports++;
	next(command, first, count, list);
}

/* Counts the scissors recorded. */
VKAPI_ATTR void VKAPI_CALL
vkCmdSetScissor(
	VkCommandBuffer command,
	uint32_t first,
	uint32_t count,
	const VkRect2D *list)
{
	static PFN_vkCmdSetScissor next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCmdSetScissor");

	/* Counted and passed on. */
	scissors++;
	next(command, first, count, list);
}

/* Prints a case's result and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* A case that did not hold. */
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", name);
		return;
	}

	/* Succeeded: the case held. */
	printf("ok: %s\n", name);
}

/* Finds the Vulkan library's function of a name, which this program's stands before. */
static void *
vulkan_next(
	const char *name)
{
	void *found;

	/* The next definition after the program's. */
	found = dlsym(RTLD_NEXT, name);
	if (found == NULL) {
		printf("FAIL: no %s behind the test's\n", name);
		exit(1);
	}

	/* Succeeded: the library's function. */
	return found;
}

/* Opens the display and a pbuffer with depth and stencil. */
static void
open_display(
	void)
{
	static const EGLint wanted[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_DEPTH_SIZE, 24,
		EGL_STENCIL_SIZE, 8,
		EGL_NONE
	};
	static const EGLint sizes[] = { EGL_WIDTH, SIDE, EGL_HEIGHT, SIDE, EGL_NONE };
	EGLBoolean ready;
	EGLint count;

	/* A display with no window system, initialized. */
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	ready = eglInitialize(display, NULL, NULL);
	if (ready != EGL_TRUE) {
		printf("FAIL: no display\n");
		exit(1);
	}

	/* One config and its pbuffer. */
	count = 0;
	ready = eglChooseConfig(display, wanted, &config, 1, &count);
	if (ready != EGL_TRUE || count < 1) {
		printf("FAIL: no config\n");
		exit(1);
	}
	surface = eglCreatePbufferSurface(display, config, sizes);
	if (surface == EGL_NO_SURFACE) {
		printf("FAIL: no surface\n");
		exit(1);
	}
}

/* Makes a context current with the program of one colour and depth, and its quad over the surface. */
static void
open_drawer(
	struct drawer *drawer)
{
	static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	static const float quad[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
	static const char vertex[] =
		"#version 300 es\n"
		"layout(location = 0) in vec2 position;\n"
		"uniform float depth;\n"
		"void main() { gl_Position = vec4(position, depth, 1.0); }\n";
	static const char fragment[] =
		"#version 300 es\n"
		"precision mediump float;\n"
		"uniform vec4 color;\n"
		"out vec4 result;\n"
		"void main() { result = color; }\n";
	GLuint program;
	GLuint vertex_shader;
	GLuint fragment_shader;
	GLuint buffer;
	GLint linked;

	/* A context of its own. */
	drawer->context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
	if (drawer->context == EGL_NO_CONTEXT) {
		printf("FAIL: no context\n");
		exit(1);
	}
	use_drawer(drawer);

	/* The program. */
	vertex_shader = shader(GL_VERTEX_SHADER, vertex);
	fragment_shader = shader(GL_FRAGMENT_SHADER, fragment);
	program = glCreateProgram();
	glAttachShader(program, vertex_shader);
	glAttachShader(program, fragment_shader);
	glLinkProgram(program);
	linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		printf("FAIL: the program does not link\n");
		exit(1);
	}
	glUseProgram(program);
	drawer->color = glGetUniformLocation(program, "color");
	drawer->depth = glGetUniformLocation(program, "depth");

	/* The quad. */
	glGenBuffers(1, &buffer);
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glEnableVertexAttribArray(0);
}

/* Makes a drawer's context current on the surface. */
static void
use_drawer(
	const struct drawer *drawer)
{
	EGLBoolean current;

	/* The one surface, to draw and to read. */
	current = eglMakeCurrent(display, surface, surface, drawer->context);
	if (current != EGL_TRUE) {
		printf("FAIL: the context cannot be made current\n");
		exit(1);
	}
}

/* Compiles a shader, ending the test when it does not. */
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
	if (!compiled) {
		printf("FAIL: a shader does not compile\n");
		exit(1);
	}

	/* Succeeded: the shader. */
	return made;
}

/* Draws the quad over the viewport in a colour. */
static void
fill(
	const struct drawer *drawer,
	unsigned color)
{
	float red;
	float green;
	float blue;

	/* The colour's channels, then the two triangles. */
	red = (float)(color & 0xffU) / 255.0f;
	green = (float)((color >> 8) & 0xffU) / 255.0f;
	blue = (float)((color >> 16) & 0xffU) / 255.0f;
	glUniform4f(drawer->color, red, green, blue, 1.0f);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* Returns whether the pixel at a place is a colour. */
static int
pixel_is(
	int x,
	int y,
	unsigned color)
{
	unsigned char pixel[4];
	unsigned read;

	/* One pixel read back. */
	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	read = (unsigned)pixel[0] | ((unsigned)pixel[1] << 8) | ((unsigned)pixel[2] << 16);
	if (read != color) {
		printf("pixel %d,%d is %06x, not %06x\n", x, y, read, color);
		return 0;
	}

	/* Succeeded: the colour. */
	return 1;
}

/* Returns whether every pixel of an area is a colour (the first that is not is printed). */
static int
area_is(
	int left,
	int bottom,
	int width,
	int height,
	unsigned color)
{
	int x;
	int y;
	int held;

	/* Each pixel in turn. */
	for (y = bottom; y < bottom + height; y++) {
		for (x = left; x < left + width; x++) {
			held = pixel_is(x, y, color);
			if (!held)
				return 0;
		}
	}

	/* Succeeded: the whole area. */
	return 1;
}

/* Clears the whole surface to black, the depth to 1 and the stencil to 0, with no test in the way. */
static void
clear_all(
	void)
{
	/* The state a clear follows, put to its start, then the clear. */
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glViewport(0, 0, SIDE, SIDE);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glStencilMask(0xffU);
	glDepthMask(GL_TRUE);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClearDepthf(1.0f);
	glClearStencil(0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

/* The viewport and scissor changed, put back and left alone. */
static void
test_boxes(
	const struct drawer *drawer)
{
	unsigned viewports_before;
	unsigned scissors_before;
	int held;

	/* Two draws with the same state: the second records no box anew. */
	clear_all();
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, HALF, SIDE);
	fill(drawer, RED);
	viewports_before = viewports;
	scissors_before = scissors;
	fill(drawer, GREEN);
	check("the same state records no viewport anew", viewports == viewports_before);
	check("the same state records no scissor anew", scissors == scissors_before);

	/* The scissor moved, then put back. */
	glScissor(HALF, 0, HALF, SIDE);
	fill(drawer, BLUE);
	held = area_is(0, 0, HALF, SIDE, GREEN);
	check("the left half keeps the second draw", held);
	held = area_is(HALF, 0, HALF, SIDE, BLUE);
	check("the right half is the draw after the scissor moved", held);
	glScissor(0, 0, HALF, SIDE);
	fill(drawer, RED);
	held = area_is(0, 0, HALF, SIDE, RED);
	check("the scissor put back draws the left half", held);
	held = area_is(HALF, 0, HALF, SIDE, BLUE);
	check("the scissor put back leaves the right half", held);

	/* The viewport made a quarter, then left alone, then whole again. */
	glDisable(GL_SCISSOR_TEST);
	glViewport(0, 0, HALF, HALF);
	fill(drawer, WHITE);
	fill(drawer, YELLOW);
	held = area_is(0, 0, HALF, HALF, YELLOW);
	check("a quarter viewport draws its quarter", held);
	held = area_is(0, HALF, HALF, HALF, RED);
	check("a quarter viewport leaves the rest", held);
	glViewport(0, 0, SIDE, SIDE);
	fill(drawer, WHITE);
	held = area_is(0, 0, SIDE, SIDE, WHITE);
	check("the viewport put back draws all", held);
}

/* The blend colour changed and left alone. */
static void
test_values(
	const struct drawer *drawer)
{
	int held;

	/* White times the blend colour: green, green again, then blue. */
	clear_all();
	glEnable(GL_BLEND);
	glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO);
	glBlendColor(0.0f, 1.0f, 0.0f, 1.0f);
	fill(drawer, WHITE);
	held = pixel_is(3, 3, GREEN);
	check("white times a green blend colour", held);
	glViewport(0, 0, HALF, SIDE);
	fill(drawer, WHITE);
	held = pixel_is(3, 3, GREEN);
	check("the blend colour left alone", held);
	glBlendColor(0.0f, 0.0f, 1.0f, 1.0f);
	fill(drawer, WHITE);
	held = area_is(0, 0, HALF, SIDE, BLUE);
	check("the blend colour changed", held);
	held = area_is(HALF, 0, HALF, SIDE, GREEN);
	check("the half outside keeps the first colour", held);
	glDisable(GL_BLEND);
	glBlendColor(0.0f, 0.0f, 0.0f, 0.0f);
}

/* The stencil values changed one at a time. */
static void
test_stencil(
	const struct drawer *drawer)
{
	int held;

	/* The left half marked with 1, the right with 2. */
	clear_all();
	glEnable(GL_STENCIL_TEST);
	glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	glStencilFunc(GL_ALWAYS, 1, 0xffU);
	glViewport(0, 0, HALF, SIDE);
	fill(drawer, BLACK);
	glStencilFunc(GL_ALWAYS, 2, 0xffU);
	glViewport(HALF, 0, HALF, SIDE);
	fill(drawer, BLACK);
	glViewport(0, 0, SIDE, SIDE);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);

	/* Only the reference changes from draw to draw. */
	glStencilFunc(GL_EQUAL, 1, 0xffU);
	fill(drawer, RED);
	glStencilFunc(GL_EQUAL, 2, 0xffU);
	fill(drawer, GREEN);
	held = area_is(0, 0, HALF, SIDE, RED);
	check("reference 1 draws the left half", held);
	held = area_is(HALF, 0, HALF, SIDE, GREEN);
	check("reference 2 draws the right half", held);

	/* Only the compare mask: under mask 0 everything passes. */
	glStencilFunc(GL_EQUAL, 2, 0x00U);
	fill(drawer, BLUE);
	held = area_is(0, 0, SIDE, SIDE, BLUE);
	check("a compare mask of 0 passes all", held);
	glStencilFunc(GL_EQUAL, 1, 0xffU);
	fill(drawer, WHITE);
	held = area_is(0, 0, HALF, SIDE, WHITE);
	check("the compare mask put back", held);
	held = area_is(HALF, 0, HALF, SIDE, BLUE);
	check("the compare mask put back leaves the right half", held);

	/* Only the write mask: a replace under mask 0 writes nothing, under 0xff it writes 3. */
	glStencilFunc(GL_ALWAYS, 3, 0xffU);
	glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	glStencilMask(0x00U);
	fill(drawer, BLACK);
	glStencilMask(0xffU);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glStencilFunc(GL_EQUAL, 1, 0xffU);
	fill(drawer, YELLOW);
	held = area_is(0, 0, HALF, SIDE, YELLOW);
	check("nothing written under a write mask of 0", held);
	glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	glStencilFunc(GL_ALWAYS, 3, 0xffU);
	fill(drawer, BLACK);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glStencilFunc(GL_EQUAL, 3, 0xffU);
	fill(drawer, RED);
	held = area_is(0, 0, SIDE, SIDE, RED);
	check("3 written under the mask put back", held);
	glDisable(GL_STENCIL_TEST);
}

/* The depth range changed between draws of one depth. */
static void
test_depth(
	const struct drawer *drawer)
{
	int held;

	/*
	 * Depth 0 lands at (near + far) / 2: 0.75 of [0.5, 1], then 0.25 of
	 * [0, 0.5], which alone passes GL_LESS against 0.75; put back it
	 * fails against 0.25.
	 */
	clear_all();
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glUniform1f(drawer->depth, 0.0f);
	glDepthRangef(0.5f, 1.0f);
	fill(drawer, RED);
	glDepthRangef(0.0f, 0.5f);
	fill(drawer, GREEN);
	glDepthRangef(0.5f, 1.0f);
	fill(drawer, BLUE);
	held = area_is(0, 0, SIDE, SIDE, GREEN);
	check("the depth range changed and put back", held);
	glDepthRangef(0.0f, 1.0f);
	glDisable(GL_DEPTH_TEST);
}

/* A clear of some channels and stencil bits sets state of its own between two draws. */
static void
test_clears(
	const struct drawer *drawer)
{
	int held;

	/*
	 * A quarter viewport, then a clear of the red channel over the whole
	 * surface, then the same viewport again: the draw stays in its quarter.
	 */
	clear_all();
	glViewport(0, 0, HALF, HALF);
	fill(drawer, GREEN);
	glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_FALSE);
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	held = area_is(HALF, HALF, HALF, HALF, RED);
	check("the masked clear reaches the whole surface", held);
	fill(drawer, BLUE);
	held = area_is(0, 0, HALF, HALF, BLUE);
	check("the draw after a masked clear stays in its viewport", held);
	held = area_is(HALF, HALF, HALF, HALF, RED);
	check("the draw after a masked clear leaves the rest", held);

	/* A stencil clear of one bit writes its own mask and reference; the draw's are put back. */
	glViewport(0, 0, SIDE, SIDE);
	glEnable(GL_STENCIL_TEST);
	glStencilFunc(GL_EQUAL, 0, 0xffU);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	fill(drawer, BLACK);
	glStencilMask(0x01U);
	glClearStencil(1);
	glClear(GL_STENCIL_BUFFER_BIT);
	glStencilMask(0xffU);
	fill(drawer, GREEN);
	held = area_is(0, 0, SIDE, SIDE, BLACK);
	check("the draw after a stencil clear compares with its own reference", held);
	glStencilFunc(GL_EQUAL, 1, 0xffU);
	fill(drawer, YELLOW);
	held = area_is(0, 0, SIDE, SIDE, YELLOW);
	check("the bit the clear wrote", held);
	glDisable(GL_STENCIL_TEST);

	/* glFlush ends the recording: the next one has the same boxes. */
	clear_all();
	glViewport(0, 0, HALF, SIDE);
	fill(drawer, RED);
	glFlush();
	fill(drawer, GREEN);
	held = area_is(0, 0, HALF, SIDE, GREEN);
	check("the draw after glFlush keeps the viewport", held);
	held = area_is(HALF, 0, HALF, SIDE, BLACK);
	check("the draw after glFlush leaves the rest", held);
}

/* A framebuffer object's pass between two draws to the surface. */
static void
test_framebuffer(
	const struct drawer *drawer)
{
	GLuint framebuffer;
	GLuint renderbuffer;
	int held;

	/* Its own image. */
	clear_all();
	glGenRenderbuffers(1, &renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, SIDE, SIDE);
	glGenFramebuffers(1, &framebuffer);

	/* The surface's left half, then the object's whole with its own box, then the surface again. */
	glViewport(0, 0, HALF, SIDE);
	fill(drawer, RED);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	glViewport(0, 0, SIDE, HALF);
	glClear(GL_COLOR_BUFFER_BIT);
	fill(drawer, GREEN);
	held = area_is(0, 0, SIDE, HALF, GREEN);
	check("the framebuffer object's own viewport", held);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glViewport(0, 0, HALF, SIDE);
	fill(drawer, BLUE);
	held = area_is(0, 0, HALF, SIDE, BLUE);
	check("back on the surface, its viewport", held);
	held = area_is(HALF, 0, HALF, SIDE, BLACK);
	check("back on the surface, the rest left", held);
}

/* Two contexts draw into the surface's one recording in turn, each with its own scissor. */
static void
test_contexts(
	const struct drawer *first,
	const struct drawer *second)
{
	int held;

	/* The first context keeps to the left half. */
	use_drawer(first);
	clear_all();
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, HALF, SIDE);
	fill(first, RED);

	/* The second to the right half. */
	use_drawer(second);
	glViewport(0, 0, SIDE, SIDE);
	glEnable(GL_SCISSOR_TEST);
	glScissor(HALF, 0, HALF, SIDE);
	fill(second, GREEN);

	/* The first again, its state unchanged, then the second again. */
	use_drawer(first);
	fill(first, BLUE);
	held = area_is(0, 0, HALF, SIDE, BLUE);
	check("the first context's scissor after the second drew", held);
	held = area_is(HALF, 0, HALF, SIDE, GREEN);
	check("the second context's half left", held);
	use_drawer(second);
	fill(second, YELLOW);
	held = area_is(HALF, 0, HALF, SIDE, YELLOW);
	check("the second context's scissor after the first drew", held);
	held = area_is(0, 0, HALF, SIDE, BLUE);
	check("the first context's half left", held);
}
