/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what libGLESv2 keeps between draws, over the host's Vulkan
 * (lavapipe): the dynamic state (viewport, scissor, blend colour, stencil
 * values, depth range) changed, put back and left alone from draw to draw,
 * across a masked clear, glFlush, a framebuffer object and two contexts on
 * one surface; and glDrawElements from the element buffer's device copy,
 * with each type, mode, offset and restart, and after each way the buffer's
 * bytes change.
 *
 * The expected pixels of the state cases follow from the state set; those of
 * the index cases are glDrawArrays of the vertices the indices name, in their
 * order (each piece apart where the restart index splits them).  The
 * program's own Vulkan functions stand before the library's: they count the
 * viewports and scissors recorded, so that a draw that records nothing anew
 * is seen as such, and keep the type and offset of the indices bound.
 */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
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

/* The vertices of the index cases, and the floats each has: position, then colour. */
#define VERTICES	12
#define FLOATS		5

/* The most indices of a case, the restart mark of a case's list, and the bytes of an image of the surface. */
#define INDICES		32
#define CUT		0xffffffffU
#define IMAGE		(SIDE * SIDE * 4)

/* The size of an element buffer large enough to be written into its device copy. */
#define LARGE_BYTES	(1024 * 1024)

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

/* The viewports and scissors recorded, and the indices bound last: how many times, their type and offset. */
static unsigned viewports;
static unsigned scissors;
static unsigned binds;
static VkIndexType bound_type;
static VkDeviceSize bound_offset;

/* The vertices of the index cases, scattered over the surface, each with a colour of its own. */
static const float vertices[VERTICES * FLOATS] = {
	-0.9f, -0.9f, 1.0f, 0.0f, 0.0f,
	-0.3f, -0.8f, 0.0f, 1.0f, 0.0f,
	-0.8f, -0.2f, 0.0f, 0.0f, 1.0f,
	 0.1f, -0.9f, 1.0f, 1.0f, 0.0f,
	 0.8f, -0.7f, 0.0f, 1.0f, 1.0f,
	 0.3f, -0.1f, 1.0f, 0.0f, 1.0f,
	-0.9f,  0.3f, 1.0f, 1.0f, 1.0f,
	-0.2f,  0.2f, 0.5f, 1.0f, 0.0f,
	-0.5f,  0.9f, 1.0f, 0.5f, 0.0f,
	 0.2f,  0.8f, 0.0f, 0.5f, 1.0f,
	 0.9f,  0.2f, 0.5f, 0.0f, 1.0f,
	 0.8f,  0.9f, 0.5f, 0.5f, 0.5f
};

static void check(const char *name, int condition);
static void *vulkan_next(const char *name);
static void open_display(void);
static void close_display(const struct drawer *first, const struct drawer *second);
static void open_drawer(struct drawer *drawer, const EGLint *attributes);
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
static GLuint vertex_program(int flat);
static void attribs(GLuint buffer, const float *memory);
static void start_picture(void);
static void read_picture(unsigned char *image);
static void expect(const char *name, const unsigned char *expected, const unsigned char *got);
static void reference(GLenum mode, const unsigned *list, unsigned count, unsigned base);
static size_t index_size(GLenum type);
static void pack(GLenum type, const unsigned *list, unsigned count, unsigned char *bytes);
static void fill_elements(GLuint buffer, GLenum type, const unsigned *list, unsigned count, size_t offset);
static void test_indexed(GLenum mode, GLenum type, size_t offset, int restarts, GLuint vertex_buffer, GLuint element_buffer);
static void test_forms(GLuint vertex_buffer, GLuint element_buffer);
static void test_bases(GLuint vertex_buffer, GLuint element_buffer);
static void test_changes(GLuint element_buffer);
static void test_written(GLuint element_buffer);
static void test_indices(void);
static void test_no_client_arrays(const struct drawer *back);

/*
 * Runs each case with one context, then the two contexts on the surface,
 * and reports the cases that did not hold.
 */
int
main(
	void)
{
	static const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	struct drawer first;
	struct drawer second;

	/* The surface, and two contexts that draw into it. */
	open_display();
	open_drawer(&second, version);
	open_drawer(&first, version);

	/* One context's state from draw to draw. */
	test_boxes(&first);
	test_values(&first);
	test_stencil(&first);
	test_depth(&first);
	test_clears(&first);
	test_framebuffer(&first);

	/* The two contexts in turn. */
	test_contexts(&first, &second);

	/* The indices, in the first context. */
	use_drawer(&first);
	test_indices();

	/* A context that reads no client arrays. */
	test_no_client_arrays(&first);
	close_display(&first, &second);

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

/* Keeps the type and the offset of the indices bound. */
VKAPI_ATTR void VKAPI_CALL
vkCmdBindIndexBuffer(
	VkCommandBuffer command,
	VkBuffer buffer,
	VkDeviceSize offset,
	VkIndexType type)
{
	static PFN_vkCmdBindIndexBuffer next;

	/* The Vulkan library's, found the first time. */
	if (next == NULL)
		*(void **)&next = vulkan_next("vkCmdBindIndexBuffer");

	/* Kept and passed on. */
	binds++;
	bound_type = type;
	bound_offset = offset;
	next(command, buffer, offset, type);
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

/* Destroys the contexts and the surface, and terminates the display. */
static void
close_display(
	const struct drawer *first,
	const struct drawer *second)
{
	/* Nothing current, then each in turn. */
	(void)eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(display, first->context);
	(void)eglDestroyContext(display, second->context);
	(void)eglDestroySurface(display, surface);
	(void)eglTerminate(display);
	(void)eglReleaseThread();
}

/* Makes a context current with the program of one colour and depth, and its quad over the surface. */
static void
open_drawer(
	struct drawer *drawer,
	const EGLint *attributes)
{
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
	drawer->context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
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
	glDeleteShader(vertex_shader);
	glDeleteShader(fragment_shader);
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

/* Links the program of the index cases: a position and a colour of each vertex, flat or blended, instances moved apart. */
static GLuint
vertex_program(
	int flat)
{
	static const char smooth_vertex[] =
		"#version 300 es\n"
		"layout(location = 0) in vec2 position;\n"
		"layout(location = 1) in vec3 tint;\n"
		"out vec3 shade;\n"
		"void main() { gl_PointSize = 3.0; shade = tint;\n"
		"  gl_Position = vec4(position + vec2(float(gl_InstanceID) * 0.2), 0.0, 1.0); }\n";
	static const char smooth_fragment[] =
		"#version 300 es\n"
		"precision mediump float;\n"
		"in vec3 shade;\n"
		"out vec4 result;\n"
		"void main() { result = vec4(shade, 1.0); }\n";
	static const char flat_vertex[] =
		"#version 300 es\n"
		"layout(location = 0) in vec2 position;\n"
		"layout(location = 1) in vec3 tint;\n"
		"flat out vec3 shade;\n"
		"void main() { gl_PointSize = 3.0; shade = tint; gl_Position = vec4(position, 0.0, 1.0); }\n";
	static const char flat_fragment[] =
		"#version 300 es\n"
		"precision mediump float;\n"
		"flat in vec3 shade;\n"
		"out vec4 result;\n"
		"void main() { result = vec4(shade, 1.0); }\n";
	GLuint program;
	GLuint vertex_shader;
	GLuint fragment_shader;
	GLint linked;

	/* The two shaders of the kind asked for. */
	if (flat) {
		vertex_shader = shader(GL_VERTEX_SHADER, flat_vertex);
		fragment_shader = shader(GL_FRAGMENT_SHADER, flat_fragment);
	} else {
		vertex_shader = shader(GL_VERTEX_SHADER, smooth_vertex);
		fragment_shader = shader(GL_FRAGMENT_SHADER, smooth_fragment);
	}
	program = glCreateProgram();
	glAttachShader(program, vertex_shader);
	glAttachShader(program, fragment_shader);
	glLinkProgram(program);
	glDeleteShader(vertex_shader);
	glDeleteShader(fragment_shader);
	linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		printf("FAIL: the program of the index cases does not link\n");
		exit(1);
	}

	/* Succeeded: the program. */
	return program;
}

/* Points the two attributes into a vertex buffer, or (buffer 0) into the application's memory. */
static void
attribs(
	GLuint buffer,
	const float *memory)
{
	const char *start;

	/* Offsets 0 and two floats into the buffer, or the same into the memory. */
	start = (const char *)memory;
	if (buffer != 0U)
		start = NULL;
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, FLOATS * sizeof(float), start);
	glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, FLOATS * sizeof(float), start + 2 * sizeof(float));
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
}

/* Starts a picture: black all over. */
static void
start_picture(
	void)
{
	/* The whole surface cleared. */
	glViewport(0, 0, SIDE, SIDE);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
}

/* Reads the picture drawn. */
static void
read_picture(
	unsigned char *image)
{
	/* The whole surface. */
	glReadPixels(0, 0, SIDE, SIDE, GL_RGBA, GL_UNSIGNED_BYTE, image);
}

/* Checks that a picture is the expected one, which shows something. */
static void
expect(
	const char *name,
	const unsigned char *expected,
	const unsigned char *got)
{
	unsigned lit;
	int index;
	int differs;

	/* A blank picture would hold nothing. */
	lit = 0U;
	for (index = 0; index < IMAGE; index += 4) {
		if (expected[index] != 0U || expected[index + 1] != 0U || expected[index + 2] != 0U)
			lit++;
	}
	differs = memcmp(expected, got, IMAGE);
	check(name, lit != 0U && differs == 0);
}

/* Draws with glDrawArrays the vertices a list names (each plus base), split at the restart marks. */
static void
reference(
	GLenum mode,
	const unsigned *list,
	unsigned count,
	unsigned base)
{
	static float named[INDICES * FLOATS];
	unsigned index;
	unsigned kept;
	unsigned first;

	/* The named vertices, in the order of the indices, in the application's memory. */
	kept = 0U;
	for (index = 0U; index < count; index++) {
		if (list[index] == CUT)
			continue;
		memcpy(named + kept * FLOATS, vertices + (list[index] + base) * FLOATS, FLOATS * sizeof(float));
		kept++;
	}
	attribs(0U, named);

	/* Each piece apart. */
	first = 0U;
	kept = 0U;
	for (index = 0U; index <= count; index++) {
		if (index < count && list[index] != CUT) {
			kept++;
			continue;
		}
		if (kept != first)
			glDrawArrays(mode, (GLint)first, (GLsizei)(kept - first));
		first = kept;
	}
}

/* Returns the bytes of an index of a type. */
static size_t
index_size(
	GLenum type)
{
	/* One, two or four. */
	if (type == GL_UNSIGNED_BYTE)
		return 1U;
	if (type == GL_UNSIGNED_SHORT)
		return 2U;

	/* Succeeded: 32 bits. */
	return 4U;
}

/* Writes a list as indices of a type, a restart mark as the largest of the type. */
static void
pack(
	GLenum type,
	const unsigned *list,
	unsigned count,
	unsigned char *bytes)
{
	uint16_t half;
	uint32_t word;
	unsigned index;

	/* Each index in turn. */
	for (index = 0U; index < count; index++) {
		if (type == GL_UNSIGNED_BYTE) {
			bytes[index] = (unsigned char)list[index];
		} else if (type == GL_UNSIGNED_SHORT) {
			half = (uint16_t)list[index];
			memcpy(bytes + index * 2U, &half, 2U);
		} else {
			word = list[index];
			memcpy(bytes + index * 4U, &word, 4U);
		}
	}
}

/* Fills an element buffer with a list as indices of a type from an offset on. */
static void
fill_elements(
	GLuint buffer,
	GLenum type,
	const unsigned *list,
	unsigned count,
	size_t offset)
{
	static unsigned char bytes[(INDICES + 4) * 4];
	size_t size;

	/* Zeros ahead of the offset, the indices from it. */
	size = index_size(type);
	memset(bytes, 0, sizeof(bytes));
	pack(type, list, count, bytes + offset);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(offset + count * size), bytes, GL_STATIC_DRAW);
}

/*
 * One mode, type, offset and restart: glDrawElements against glDrawArrays,
 * drawn twice (the second from what was read the first time), and the type
 * and offset bound where the indices are drawn as they stand.
 */
static void
test_indexed(
	GLenum mode,
	GLenum type,
	size_t offset,
	int restarts,
	GLuint vertex_buffer,
	GLuint element_buffer)
{
	static const unsigned plain[] = { 2U, 0U, 1U, 5U, 3U, 4U, 8U, 7U, 6U, 11U, 9U, 10U };
	static const unsigned split[] = { 2U, 0U, 1U, 5U, CUT, 3U, 4U, 8U, CUT, 7U, 6U, 11U, 9U, 10U };
	unsigned char expected[IMAGE];
	unsigned char got[IMAGE];
	const unsigned *list;
	unsigned count;
	unsigned binds_before;
	size_t size;
	char name[96];
	int direct;
	int whole;

	/* The list of the case. */
	list = plain;
	count = sizeof(plain) / sizeof(plain[0]);
	if (restarts == 2) {
		list = split;
		count = sizeof(split) / sizeof(split[0]);
	}

	/* The expected picture. */
	if (restarts != 0)
		glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
	start_picture();
	reference(mode, list, count, 0U);
	read_picture(expected);

	/* The indexed draw, twice over. */
	fill_elements(element_buffer, type, list, count, offset);
	attribs(vertex_buffer, NULL);
	start_picture();
	glDrawElements(mode, (GLsizei)count, type, (const void *)offset);
	binds_before = binds;
	glDrawElements(mode, (GLsizei)count, type, (const void *)offset);
	read_picture(got);
	glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
	(void)snprintf(name, sizeof(name), "mode %u type 0x%x offset %u restart %d", (unsigned)mode, (unsigned)type, (unsigned)offset, restarts);
	expect(name, expected, got);

	/* The indices are bound as they stand only where Vulkan draws them so. */
	size = index_size(type);
	direct = 0;
	whole = 0;
	if (mode == GL_POINTS || mode == GL_LINES || mode == GL_TRIANGLES)
		whole = 1;
	if (whole && size != 1U && offset % size == 0U && restarts != 2)
		direct = 1;
	if (direct) {
		(void)snprintf(name, sizeof(name), "mode %u type 0x%x offset %u restart %d bound as it stands",
			       (unsigned)mode, (unsigned)type, (unsigned)offset, restarts);
		check(name, binds == binds_before + 1U && bound_offset == offset &&
		      (type == GL_UNSIGNED_SHORT) == (bound_type == VK_INDEX_TYPE_UINT16));
	} else {
		(void)snprintf(name, sizeof(name), "mode %u type 0x%x offset %u restart %d made anew",
			       (unsigned)mode, (unsigned)type, (unsigned)offset, restarts);
		check(name, bound_type == VK_INDEX_TYPE_UINT32);
	}
}

/*
 * Every type, mode, offset (the start, a few indices on, and one not a
 * multiple of the size) and restart (off, on with none, on with some).
 */
static void
test_forms(
	GLuint vertex_buffer,
	GLuint element_buffer)
{
	static const GLenum modes[] = { GL_POINTS, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN };
	static const GLenum types[] = { GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT };
	size_t offsets[3];
	unsigned offset_count;
	unsigned mode;
	unsigned type;
	unsigned offset;
	int restarts;

	/* All of them. */
	for (type = 0U; type < 3U; type++) {
		offsets[0] = 0U;
		offsets[1] = 3U * index_size(types[type]);
		offset_count = 2U;
		if (types[type] != GL_UNSIGNED_BYTE) {
			offsets[2] = 1U;
			offset_count = 3U;
		}
		for (mode = 0U; mode < 7U; mode++) {
			for (offset = 0U; offset < offset_count; offset++) {
				for (restarts = 0; restarts < 3; restarts++)
					test_indexed(modes[mode], types[type], offsets[offset], restarts, vertex_buffer, element_buffer);
			}
		}
	}
}

/* A base vertex, instances, and a flat colour (the last vertex of each primitive's). */
static void
test_bases(
	GLuint vertex_buffer,
	GLuint element_buffer)
{
	static const unsigned list[] = { 2U, 0U, 1U, 5U, 3U, 4U, 8U, 7U, 6U };
	static const unsigned first[] = { 0U, 1U, 2U };
	static const GLuint command[5] = { 9U, 1U, 0U, 3U, 0U };
	unsigned char expected[IMAGE];
	unsigned char got[IMAGE];
	GLuint array;
	GLuint indirect;
	GLuint flat;
	GLint smooth;
	unsigned binds_before;

	/* Three added to each index, by an indirect command (count, instances, first index, base vertex). */
	start_picture();
	reference(GL_TRIANGLES, list, 9U, 3U);
	read_picture(expected);
	glGenVertexArrays(1, &array);
	glBindVertexArray(array);
	fill_elements(element_buffer, GL_UNSIGNED_SHORT, list, 9U, 0U);
	attribs(vertex_buffer, NULL);
	glGenBuffers(1, &indirect);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, indirect);
	glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(command), command, GL_STATIC_DRAW);
	start_picture();
	glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
	glBindVertexArray(0);
	glDeleteVertexArrays(1, &array);
	glDeleteBuffers(1, &indirect);
	expect("a base vertex", expected, got);
	check("a base vertex is added in a list made anew", bound_type == VK_INDEX_TYPE_UINT32);

	/* Three instances, each moved on. */
	start_picture();
	attribs(0U, vertices);
	glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 3);
	read_picture(expected);
	fill_elements(element_buffer, GL_UNSIGNED_SHORT, first, 3U, 0U);
	attribs(vertex_buffer, NULL);
	start_picture();
	binds_before = binds;
	glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL, 3);
	read_picture(got);
	expect("instances", expected, got);
	check("instances are drawn from the indices as they stand", binds == binds_before + 1U && bound_type == VK_INDEX_TYPE_UINT16);

	/* A flat colour is the last vertex's in OpenGL ES, which the indices are rearranged for. */
	flat = vertex_program(1);
	smooth = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &smooth);
	glUseProgram(flat);
	start_picture();
	reference(GL_TRIANGLES, list, 9U, 0U);
	read_picture(expected);
	fill_elements(element_buffer, GL_UNSIGNED_SHORT, list, 9U, 0U);
	attribs(vertex_buffer, NULL);
	start_picture();
	glDrawElements(GL_TRIANGLES, 9, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("a flat colour", expected, got);
	glUseProgram((GLuint)smooth);
}

/*
 * The bytes of an element buffer changed after a draw of them: by
 * glBufferSubData, glBufferData, a mapping and a copy, with the vertices in
 * the application's memory (only those up to the largest index are given to
 * the device, so a largest kept from before would leave vertices out), and
 * with a large buffer written into its device copy.
 */
static void
test_changes(
	GLuint element_buffer)
{
	static const unsigned low[] = { 0U, 1U, 2U };
	static const unsigned high[] = { 9U, 10U, 11U };
	static const unsigned both[] = { 0U, 1U, 2U, 9U, 10U, 11U };
	static unsigned char large[LARGE_BYTES];
	unsigned char expected[IMAGE];
	unsigned char got[IMAGE];
	unsigned char low_bytes[6];
	unsigned char high_bytes[6];
	GLuint source;
	void *mapped;

	/* The indices of the two triangles. */
	pack(GL_UNSIGNED_SHORT, low, 3U, low_bytes);
	pack(GL_UNSIGNED_SHORT, high, 3U, high_bytes);

	/* The high triangle, the expected picture of what follows. */
	start_picture();
	reference(GL_TRIANGLES, high, 3U, 0U);
	read_picture(expected);

	/* Low twice, then high by glBufferSubData. */
	fill_elements(element_buffer, GL_UNSIGNED_SHORT, low, 3U, 0U);
	attribs(0U, vertices);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(high_bytes), high_bytes);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("indices changed by glBufferSubData", expected, got);

	/* By glBufferData. */
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(low_bytes), low_bytes, GL_STATIC_DRAW);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(high_bytes), high_bytes, GL_STATIC_DRAW);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("indices changed by glBufferData", expected, got);

	/* By a mapping. */
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(low_bytes), low_bytes, GL_STATIC_DRAW);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(high_bytes), GL_MAP_WRITE_BIT);
	if (mapped != NULL) {
		memcpy(mapped, high_bytes, sizeof(high_bytes));
		(void)glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
	}
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("indices changed through a mapping", expected, got);

	/* By a copy from another buffer. */
	glGenBuffers(1, &source);
	glBindBuffer(GL_COPY_READ_BUFFER, source);
	glBufferData(GL_COPY_READ_BUFFER, sizeof(high_bytes), high_bytes, GL_STATIC_DRAW);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(low_bytes), low_bytes, GL_STATIC_DRAW);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_ELEMENT_ARRAY_BUFFER, 0, 0, sizeof(high_bytes));
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("indices changed by a copy", expected, got);
	glDeleteBuffers(1, &source);

	/* Both triangles in one frame: the draw before the change keeps its indices. */
	start_picture();
	reference(GL_TRIANGLES, both, 6U, 0U);
	read_picture(expected);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(low_bytes), low_bytes, GL_STATIC_DRAW);
	attribs(0U, vertices);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(high_bytes), high_bytes);
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("a change between two draws of one frame", expected, got);

	/* The same with a large buffer, whose bytes are its device copy's. */
	memcpy(large, low_bytes, sizeof(low_bytes));
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, LARGE_BYTES, large, GL_STATIC_DRAW);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(high_bytes), high_bytes);
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("a change of a large buffer between two draws", expected, got);

	/* glFlush between two draws of the same indices. */
	start_picture();
	reference(GL_TRIANGLES, low, 3U, 0U);
	read_picture(expected);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(low_bytes), low_bytes, GL_STATIC_DRAW);
	attribs(0U, vertices);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	glFlush();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	read_picture(got);
	expect("the draw after glFlush", expected, got);
}

/*
 * Indices the device writes into the element buffer (transform feedback),
 * read back by a mapping: the draw after sees them.
 */
static void
test_written(
	GLuint element_buffer)
{
	static const unsigned low[] = { 0U, 1U, 2U };
	static const unsigned high[] = { 9U, 10U, 11U };
	static const char *const varyings[] = { "index" };
	static const char vertex[] =
		"#version 300 es\n"
		"flat out highp uint index;\n"
		"void main() { index = uint(gl_VertexID) + 9u; gl_Position = vec4(0.0); gl_PointSize = 1.0; }\n";
	static const char fragment[] =
		"#version 300 es\n"
		"precision mediump float;\n"
		"out vec4 result;\n"
		"void main() { result = vec4(1.0); }\n";
	unsigned char expected[IMAGE];
	unsigned char got[IMAGE];
	GLuint program;
	GLuint vertex_shader;
	GLuint fragment_shader;
	GLint drawing;
	GLint linked;
	void *mapped;

	/* A program that writes 9, 10 and 11. */
	vertex_shader = shader(GL_VERTEX_SHADER, vertex);
	fragment_shader = shader(GL_FRAGMENT_SHADER, fragment);
	program = glCreateProgram();
	glAttachShader(program, vertex_shader);
	glAttachShader(program, fragment_shader);
	glTransformFeedbackVaryings(program, 1, varyings, GL_INTERLEAVED_ATTRIBS);
	glLinkProgram(program);
	glDeleteShader(vertex_shader);
	glDeleteShader(fragment_shader);
	linked = 0;
	glGetProgramiv(program, GL_LINK_STATUS, &linked);
	if (!linked) {
		printf("FAIL: the program that writes indices does not link\n");
		exit(1);
	}
	drawing = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &drawing);

	/* The expected picture: the high triangle. */
	start_picture();
	reference(GL_TRIANGLES, high, 3U, 0U);
	read_picture(expected);

	/* Low drawn, then the device writes high into the buffer. */
	fill_elements(element_buffer, GL_UNSIGNED_INT, low, 3U, 0U);
	attribs(0U, vertices);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, NULL);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	glUseProgram(program);
	glDisableVertexAttribArray(0);
	glDisableVertexAttribArray(1);
	glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, element_buffer);
	glEnable(GL_RASTERIZER_DISCARD);
	glBeginTransformFeedback(GL_POINTS);
	glDrawArrays(GL_POINTS, 0, 3);
	glEndTransformFeedback();
	glDisable(GL_RASTERIZER_DISCARD);
	glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);

	/* Read back by a mapping, then drawn. */
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, element_buffer);
	mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, 12, GL_MAP_READ_BIT);
	if (mapped != NULL)
		(void)glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
	glUseProgram((GLuint)drawing);
	attribs(0U, vertices);
	start_picture();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, NULL);
	read_picture(got);
	expect("indices the device wrote, read back", expected, got);
	glDeleteProgram(program);
}

/* The index cases, with their own program, vertices and element buffer. */
static void
test_indices(
	void)
{
	GLuint program;
	GLuint vertex_buffer;
	GLuint element_buffer;
	GLenum error;

	/* A state the index cases start from. */
	clear_all();
	program = vertex_program(0);
	glUseProgram(program);
	glGenBuffers(1, &vertex_buffer);
	glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
	glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
	glGenBuffers(1, &element_buffer);

	/* The forms, then the changes. */
	test_forms(vertex_buffer, element_buffer);
	test_bases(vertex_buffer, element_buffer);
	test_changes(element_buffer);
	test_written(element_buffer);

	/* No error was left behind. */
	error = glGetError();
	check("no error in the index cases", error == GL_NO_ERROR);
}

/*
 * A context made without client arrays (EGL_ANGLE_create_context_client_arrays)
 * draws from buffer objects, and refuses a draw that would read the
 * application's memory.  The context back is current again afterwards.
 */
static void
test_no_client_arrays(
	const struct drawer *back)
{
	static const EGLint bad[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_CLIENT_ARRAYS_ENABLED_ANGLE, 2, EGL_NONE };
	static const EGLint off[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_CLIENT_ARRAYS_ENABLED_ANGLE, EGL_FALSE, EGL_NONE };
	static const float quad[] = { -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
	static const uint16_t corners[] = { 0U, 1U, 2U };
	struct drawer drawer;
	EGLContext refused;
	const char *extensions;
	const char *listed;
	GLuint buffer;
	GLuint elements;
	GLenum error;
	EGLint recorded;
	int held;

	/* The extension is listed, and a value that is no boolean is refused. */
	extensions = eglQueryString(display, EGL_EXTENSIONS);
	listed = NULL;
	if (extensions != NULL)
		listed = strstr(extensions, "EGL_ANGLE_create_context_client_arrays");
	check("the client arrays extension is listed", listed != NULL);
	refused = eglCreateContext(display, config, EGL_NO_CONTEXT, bad);
	recorded = eglGetError();
	check("a value that is no boolean is refused", refused == EGL_NO_CONTEXT && recorded == EGL_BAD_ATTRIBUTE);

	/* A context without them draws its quad from a buffer object. */
	open_drawer(&drawer, off);
	glViewport(0, 0, SIDE, SIDE);
	glUniform1f(drawer.depth, 0.0f);
	fill(&drawer, 0x00ff00U);
	error = glGetError();
	held = pixel_is(SIDE / 2, SIDE / 2, 0x00ff00U);
	check("a draw from a buffer object", error == GL_NO_ERROR && held);

	/* Indices in the application's memory are refused, and draw nothing. */
	glUniform4f(drawer.color, 1.0f, 0.0f, 0.0f, 1.0f);
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, corners);
	error = glGetError();
	held = pixel_is(SIDE / 4, SIDE / 4, 0x00ff00U);
	check("indices of the application's memory are refused", error == GL_INVALID_OPERATION && held);

	/* The same indices from an element buffer draw. */
	glGenBuffers(1, &elements);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, elements);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	error = glGetError();
	held = pixel_is(SIDE / 4, SIDE / 4, 0x0000ffU);
	check("indices of an element buffer draw", error == GL_NO_ERROR && held);

	/* An array in the application's memory is refused. */
	glGetVertexAttribiv(0U, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, (GLint *)&buffer);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, quad);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	error = glGetError();
	check("an array of the application's memory is refused", error == GL_INVALID_OPERATION);

	/* So is one whose buffer was deleted, though it keeps the offset it had there. */
	glBindBuffer(GL_ARRAY_BUFFER, buffer);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, (const void *)8);
	glDeleteBuffers(1, &buffer);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	error = glGetError();
	check("an array whose buffer was deleted is refused", error == GL_INVALID_OPERATION);

	/* Back to the first context; this one goes. */
	glDeleteBuffers(1, &elements);
	use_drawer(back);
	(void)eglDestroyContext(display, drawer.context);
}
