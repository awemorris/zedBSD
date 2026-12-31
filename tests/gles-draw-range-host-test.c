/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the range checks of zedBSD's libGLESv2 draws: nothing outside
 * the bound buffers is read, whatever offsets, pointers, divisors and indices
 * a caller gives.  It runs on the host's Vulkan (lavapipe) and prints one line
 * a case.
 */

#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the framebuffer object drawn into. */
#define SIDE		16

/* The attributes of the plain program. */
#define POSITION	0U
#define TINT		1U

/*
 * One surfaceless display with its 1x1 pbuffer, context and framebuffer
 * object, current on this thread.
 */
struct session {
	EGLDisplay display;
	EGLContext context;
	EGLSurface surface;
	GLuint texture;
	GLuint framebuffer;
};

/* The vertex shader of the plain program: a position and the colour of the vertex or instance. */
static const char *const plain_vertex =
	"#version 300 es\n"
	"layout(location = 0) in vec2 position;\n"
	"layout(location = 1) in vec4 tint;\n"
	"out vec4 shade;\n"
	"void main() { shade = tint; gl_Position = vec4(position, 0.0, 1.0); }\n";

/* The fragment shader of the plain program. */
static const char *const plain_fragment =
	"#version 300 es\n"
	"precision mediump float;\n"
	"in vec4 shade;\n"
	"out vec4 colour;\n"
	"void main() { colour = shade; }\n";

/* The vertex shader of the programs that have only a position. */
static const char *const position_vertex =
	"#version 300 es\n"
	"layout(location = 0) in vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";

/* The fragment shader whose colour comes from a uniform block. */
static const char *const block_fragment =
	"#version 300 es\n"
	"precision mediump float;\n"
	"uniform Block { vec4 held; };\n"
	"out vec4 colour;\n"
	"void main() { colour = held; }\n";

/* The fragment shader of a plain green. */
static const char *const green_fragment =
	"#version 300 es\n"
	"precision mediump float;\n"
	"out vec4 colour;\n"
	"void main() { colour = vec4(0.0, 1.0, 0.0, 1.0); }\n";

/* A triangle over the whole framebuffer. */
static const float triangle[6] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };

/* How many cases failed. */
static int failures;

static void check(const char *name, int condition);
static int session_open(struct session *session);
static void session_close(struct session *session);
static GLuint shader_compile(GLenum type, const char *source);
static GLuint program_link(const char *vertex_source, const char *fragment_source, const char *captured);
static void clear_red(void);
static int pixel_is(int red, int green);
static int drew_green(void);
static int refused(void);
static GLuint buffer_make(GLenum target, const void *data, size_t bytes);
static void plain_setup(GLuint *program, GLuint *vertices);
static void test_index_offsets(void);
static void test_pointers(void);
static void test_divisors(void);
static void test_indices(void);
static void test_mapped(void);
static void test_capture(void);
static void test_discard(void);

/*
 * Runs every case and reports whether all passed.
 */
int
main(void)
{
	struct session session;
	int opened;

	/* One context of OpenGL ES 3. */
	opened = session_open(&session);
	if (opened != 0) {
		printf("no OpenGL ES 3 context: FAIL\n");
		return 1;
	}

	/* The cases. */
	test_index_offsets();
	test_pointers();
	test_divisors();
	test_indices();
	test_mapped();
	test_capture();
	test_discard();
	session_close(&session);

	/* A case that failed fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Prints a case's result and counts a failure. */
static void
check(
	const char *name,
	int condition)
{
	/* A case that did not hold is counted. */
	if (!condition) {
		failures++;
		printf("%s: FAIL\n", name);
		return;
	}

	/* The case held. */
	printf("%s: PASS\n", name);
}

/* Opens a surfaceless display with an ES 3 context and a SIDE x SIDE framebuffer object.  Returns 0 or -1. */
static int
session_open(
	struct session *session)
{
	static const EGLint pbuffer_attributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	static const EGLint config_attributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLConfig config;
	EGLBoolean ok;
	EGLint count;
	GLenum complete;

	/* The display, initialized. */
	memset(session, 0, sizeof(*session));
	session->display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (session->display == EGL_NO_DISPLAY)
		return -1;
	ok = eglInitialize(session->display, NULL, NULL);
	if (ok != EGL_TRUE)
		return -1;

	/* A config with a pbuffer. */
	count = 0;
	ok = eglChooseConfig(session->display, config_attributes, &config, 1, &count);
	if (ok != EGL_TRUE || count == 0)
		return -1;

	/* The context and its surface, current. */
	session->context = eglCreateContext(session->display, config, EGL_NO_CONTEXT, context_attributes);
	if (session->context == EGL_NO_CONTEXT)
		return -1;
	session->surface = eglCreatePbufferSurface(session->display, config, pbuffer_attributes);
	if (session->surface == EGL_NO_SURFACE)
		return -1;
	ok = eglMakeCurrent(session->display, session->surface, session->surface, session->context);
	if (ok != EGL_TRUE)
		return -1;

	/* The framebuffer object every case draws into. */
	glGenTextures(1, &session->texture);
	glBindTexture(GL_TEXTURE_2D, session->texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffers(1, &session->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, session->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, session->texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (complete != GL_FRAMEBUFFER_COMPLETE)
		return -1;
	glViewport(0, 0, SIDE, SIDE);

	/* Succeeded: ready to draw. */
	return 0;
}

/* Closes a session. */
static void
session_close(
	struct session *session)
{
	/* The context released and gone with its surface. */
	eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroySurface(session->display, session->surface);
	eglDestroyContext(session->display, session->context);
	eglTerminate(session->display);
}

/* Compiles a shader. */
static GLuint
shader_compile(
	GLenum type,
	const char *source)
{
	GLuint shader;

	/* The source, compiled. */
	shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);

	/* Succeeded: the shader, compiled or not (the link tells). */
	return shader;
}

/* Links a program, capturing the named output when there is one.  Returns 0 when it does not link. */
static GLuint
program_link(
	const char *vertex_source,
	const char *fragment_source,
	const char *captured)
{
	GLuint program;
	GLuint vertex;
	GLuint fragment;
	GLint status;

	/* The two shaders attached. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source);
	fragment = shader_compile(GL_FRAGMENT_SHADER, fragment_source);
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);

	/* The output transform feedback takes, which the link needs to know. */
	if (captured != NULL)
		glTransformFeedbackVaryings(program, 1, &captured, GL_INTERLEAVED_ATTRIBS);

	/* Linked. */
	glLinkProgram(program);
	status = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE)
		return 0U;

	/* Succeeded: the program. */
	return program;
}

/* Fills the framebuffer with red, so that a draw that happens shows. */
static void
clear_red(void)
{
	glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
}

/* Whether the middle pixel holds the red and green given. */
static int
pixel_is(
	int red,
	int green)
{
	unsigned char pixel[4];

	/* The middle of the framebuffer. */
	memset(pixel, 0x7f, sizeof(pixel));
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	if (pixel[0] != red || pixel[1] != green) {
		printf("pixel %u %u %u %u\n", pixel[0], pixel[1], pixel[2], pixel[3]);
		return 0;
	}

	/* Succeeded: as wanted. */
	return 1;
}

/* Whether the last draw ran without an error and made the framebuffer green. */
static int
drew_green(void)
{
	GLenum error;
	int green;

	/* The error, then the picture. */
	error = glGetError();
	if (error != GL_NO_ERROR) {
		printf("error 0x%x\n", error);
		return 0;
	}
	green = pixel_is(0, 255);

	/* Succeeded: whether it is green. */
	return green;
}

/* Whether the last draw was refused with INVALID_OPERATION and drew nothing. */
static int
refused(void)
{
	GLenum error;
	int red;

	/* The error, then the untouched picture. */
	error = glGetError();
	if (error != GL_INVALID_OPERATION) {
		printf("error 0x%x\n", error);
		return 0;
	}
	red = pixel_is(255, 0);

	/* Succeeded: whether nothing was drawn. */
	return red;
}

/* A buffer of bytes, bound to its target. */
static GLuint
buffer_make(
	GLenum target,
	const void *data,
	size_t bytes)
{
	GLuint buffer;

	/* Made, bound and filled. */
	glGenBuffers(1, &buffer);
	glBindBuffer(target, buffer);
	glBufferData(target, (GLsizeiptr)bytes, data, GL_STATIC_DRAW);

	/* Succeeded: the buffer. */
	return buffer;
}

/* The plain program in use, an array of the triangle and green as the current tint. */
static void
plain_setup(
	GLuint *program,
	GLuint *vertices)
{
	/* The program. */
	*program = program_link(plain_vertex, plain_fragment, NULL);
	glUseProgram(*program);

	/* The positions of the triangle; the tint is off and green. */
	*vertices = buffer_make(GL_ARRAY_BUFFER, triangle, sizeof(triangle));
	glEnableVertexAttribArray(POSITION);
	glVertexAttribPointer(POSITION, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	glDisableVertexAttribArray(TINT);
	glVertexAttribDivisor(TINT, 0U);
	glVertexAttrib4f(TINT, 0.0f, 1.0f, 0.0f, 1.0f);
}

/* The offsets of glDrawElements into the element buffer: at the end, past it and negative. */
static void
test_index_offsets(void)
{
	static const uint16_t shorts[4] = { 0U, 0U, 1U, 2U };
	static const uint8_t bytes[3] = { 0U, 1U, 2U };
	GLuint program;
	GLuint vertices;
	GLuint elements;

	plain_setup(&program, &vertices);
	elements = buffer_make(GL_ELEMENT_ARRAY_BUFFER, shorts + 1, 3U * sizeof(uint16_t));

	/* The indices that end exactly at the end of the buffer draw. */
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	check("indices that end at the end of the buffer draw", drew_green());

	/* Negative offsets, which a sum of offset and size would wrap back into range. */
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)-4);
	check("an index offset of -4 is refused", refused());
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)-64);
	check("an index offset of -64 is refused", refused());

	/* A range that ends one byte past. */
	glDeleteBuffers(1, &elements);
	elements = buffer_make(GL_ELEMENT_ARRAY_BUFFER, bytes, sizeof(bytes));
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, (const void *)(uintptr_t)1);
	check("an index range one byte past the end is refused", refused());

	/* An offset inside the buffer, the range ending at the end. */
	glDeleteBuffers(1, &elements);
	elements = buffer_make(GL_ELEMENT_ARRAY_BUFFER, shorts, sizeof(shorts));
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)2);
	check("an offset whose range ends at the end draws", drew_green());

	/* The end. */
	glDeleteBuffers(1, &elements);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(program);
}

/* The pointer of an array into its buffer: at the end, past it and negative. */
static void
test_pointers(void)
{
	float padded[8];
	GLuint program;
	GLuint vertices;
	GLuint held;

	plain_setup(&program, &vertices);

	/* Eight bytes in front of the triangle, so that the positions end at the end. */
	memset(padded, 0, sizeof(padded));
	memcpy(padded + 2, triangle, sizeof(triangle));
	held = buffer_make(GL_ARRAY_BUFFER, padded, sizeof(padded));
	glVertexAttribPointer(POSITION, 2, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)8);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("an array that ends at the end of the buffer draws", drew_green());

	/* One element past the end. */
	glVertexAttribPointer(POSITION, 2, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)16);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("an array one element past the end is refused", refused());

	/* Negative pointers. */
	glVertexAttribPointer(POSITION, 2, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)-4);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("a pointer of -4 is refused", refused());
	glVertexAttribPointer(POSITION, 2, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)-64);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("a pointer of -64 is refused", refused());

	/* The end. */
	glDeleteBuffers(1, &held);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(program);
}

/* Huge divisors: the one element of the array serves every instance. */
static void
test_divisors(void)
{
	static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	static const GLuint divisors[3] = { 131072U, 0x7fffffffU, 0xffffffffU };
	static const char *const names[3] = {
		"a divisor of 131072 draws with one element",
		"a divisor of 0x7fffffff draws with one element",
		"a divisor of 0xffffffff draws with one element"
	};
	GLuint program;
	GLuint vertices;
	GLuint tints;
	unsigned index;

	plain_setup(&program, &vertices);

	/* One tint of one instance, green, and the current tint red. */
	tints = buffer_make(GL_ARRAY_BUFFER, green, sizeof(green));
	glEnableVertexAttribArray(TINT);
	glVertexAttribPointer(TINT, 4, GL_FLOAT, GL_FALSE, 0, NULL);
	glVertexAttrib4f(TINT, 1.0f, 0.0f, 0.0f, 1.0f);

	/* Two instances with each divisor. */
	for (index = 0U; index < 3U; index++) {
		glVertexAttribDivisor(TINT, divisors[index]);
		clear_red();
		glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2);
		check(names[index], drew_green());
	}

	/* The end. */
	glVertexAttribDivisor(TINT, 0U);
	glDisableVertexAttribArray(TINT);
	glDeleteBuffers(1, &tints);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(program);
}

/* Indices past the vertices, and the index of every bit. */
static void
test_indices(void)
{
	static const uint32_t every[3] = { 0U, 1U, 0xffffffffU };
	static const uint32_t past[3] = { 0U, 1U, 3U };
	GLuint program;
	GLuint vertices;
	GLuint elements;
	GLenum error;

	plain_setup(&program, &vertices);

	/* The index of every bit, without primitive restart. */
	elements = buffer_make(GL_ELEMENT_ARRAY_BUFFER, every, sizeof(every));
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, NULL);
	check("an index of 0xffffffff is refused", refused());

	/* With restart on it only ends the primitive. */
	glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, NULL);
	error = glGetError();
	check("an index of 0xffffffff restarts without an error", error == GL_NO_ERROR);
	glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
	glDeleteBuffers(1, &elements);

	/* A vertex past the end of the array, of an index and of a range. */
	elements = buffer_make(GL_ELEMENT_ARRAY_BUFFER, past, sizeof(past));
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, NULL);
	check("an index past the vertices is INVALID_OPERATION", refused());
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 6);
	check("a range past the vertices is INVALID_OPERATION", refused());

	/* The end. */
	glDeleteBuffers(1, &elements);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(program);
}

/* A mapped buffer of indices, of vertices or of a uniform block is not drawn from. */
static void
test_mapped(void)
{
	static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	static const uint16_t order[3] = { 0U, 1U, 2U };
	GLuint program;
	GLuint vertices;
	GLuint elements;
	GLuint held;
	GLuint block;
	const void *mapped;
	int stopped;

	/* The indices. */
	plain_setup(&program, &vertices);
	elements = buffer_make(GL_ELEMENT_ARRAY_BUFFER, order, sizeof(order));
	mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr)sizeof(order), GL_MAP_READ_BIT);
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	stopped = refused();
	check("a mapped buffer of indices is refused", mapped != NULL && stopped);
	glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
	clear_red();
	glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL);
	check("unmapped indices draw", drew_green());

	/* The vertices. */
	glBindBuffer(GL_ARRAY_BUFFER, vertices);
	mapped = glMapBufferRange(GL_ARRAY_BUFFER, 0, (GLsizeiptr)sizeof(triangle), GL_MAP_READ_BIT);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	stopped = refused();
	check("a mapped buffer of vertices is refused", mapped != NULL && stopped);
	glUnmapBuffer(GL_ARRAY_BUFFER);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("unmapped vertices draw", drew_green());
	glDeleteBuffers(1, &elements);
	glDeleteProgram(program);

	/* The uniform block, with the same vertices. */
	held = program_link(position_vertex, block_fragment, NULL);
	glUseProgram(held);
	block = buffer_make(GL_UNIFORM_BUFFER, green, sizeof(green));
	glBindBufferBase(GL_UNIFORM_BUFFER, 0U, block);
	mapped = glMapBufferRange(GL_UNIFORM_BUFFER, 0, (GLsizeiptr)sizeof(green), GL_MAP_READ_BIT);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	stopped = refused();
	check("a mapped buffer of a uniform block is refused", mapped != NULL && stopped);
	glUnmapBuffer(GL_UNIFORM_BUFFER);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("an unmapped uniform block draws", drew_green());

	/* The end. */
	glDeleteBuffers(1, &block);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(held);
}

/* A draw out of range while transform feedback captures. */
static void
test_capture(void)
{
	GLuint program;
	GLuint vertices;
	GLuint captured;
	GLenum error;

	/* A program that captures its position, and room for twice the triangle. */
	program = program_link(position_vertex, green_fragment, "gl_Position");
	glUseProgram(program);
	vertices = buffer_make(GL_ARRAY_BUFFER, triangle, sizeof(triangle));
	glEnableVertexAttribArray(POSITION);
	glVertexAttribPointer(POSITION, 2, GL_FLOAT, GL_FALSE, 0, NULL);
	captured = buffer_make(GL_TRANSFORM_FEEDBACK_BUFFER, NULL, 96U);
	glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0U, captured);

	/* Six vertices of an array of three, while capturing. */
	clear_red();
	glBeginTransformFeedback(GL_TRIANGLES);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	error = glGetError();
	check("a capturing draw past the vertices is refused", error == GL_INVALID_OPERATION);
	glEndTransformFeedback();
	error = glGetError();
	check("the capture ends afterwards", error == GL_NO_ERROR);

	/* The end. */
	glDeleteBuffers(1, &captured);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(program);
}

/* A draw that discards draws nothing, and the next one that rasterizes uses the blend colour and stencil values set meanwhile. */
static void
test_discard(void)
{
	GLuint program;
	GLuint vertices;
	GLuint stencil;
	GLenum error;
	int held;

	/* The plain program with a white tint, so that the picture is the blend colour. */
	plain_setup(&program, &vertices);
	glVertexAttrib4f(TINT, 1.0f, 1.0f, 1.0f, 1.0f);

	/* A stencil of 5, which the test wants. */
	glGenRenderbuffers(1, &stencil);
	glBindRenderbuffer(GL_RENDERBUFFER, stencil);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, SIDE, SIDE);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, stencil);
	glClearStencil(5);
	glClear(GL_STENCIL_BUFFER_BIT);
	glEnable(GL_STENCIL_TEST);
	glStencilFunc(GL_EQUAL, 5, 0xffU);
	glEnable(GL_BLEND);
	glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO);
	glBlendColor(0.0f, 1.0f, 0.0f, 1.0f);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	check("a draw with a blend colour and a stencil test draws", drew_green());

	/* Discarding, the same draw leaves the picture. */
	clear_red();
	glEnable(GL_RASTERIZER_DISCARD);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	error = glGetError();
	held = pixel_is(255, 0);
	check("a discarding draw leaves the picture without an error", error == GL_NO_ERROR && held);

	/* New values given while discarding, then a draw with each discarding setting again. */
	glBlendColor(1.0f, 1.0f, 0.0f, 1.0f);
	glStencilFunc(GL_EQUAL, 7, 0xffU);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisable(GL_RASTERIZER_DISCARD);
	glClearStencil(7);
	glClear(GL_STENCIL_BUFFER_BIT);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	error = glGetError();
	held = pixel_is(255, 255);
	check("the draw after discarding uses the new blend colour and stencil values", error == GL_NO_ERROR && held);

	/* The stencil test is still the one deciding. */
	glStencilFunc(GL_EQUAL, 3, 0xffU);
	clear_red();
	glDrawArrays(GL_TRIANGLES, 0, 3);
	error = glGetError();
	held = pixel_is(255, 0);
	check("a stencil value that differs draws nothing", error == GL_NO_ERROR && held);

	/* The end. */
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_BLEND);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0U);
	glDeleteRenderbuffers(1, &stencil);
	glDeleteBuffers(1, &vertices);
	glDeleteProgram(program);
}
