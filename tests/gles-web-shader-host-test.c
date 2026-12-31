/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of zedBSD's libGLESv2 for a web page's shaders: compiling them
 * with glCompileWebShaderZEDBSD (GL_ZEDBSD_web_shader), names of 256
 * characters, many bound attribute names, arrays of one element, and the
 * extensions of a page's shaders that pick a level of a texture, write
 * the depth and write every draw buffer.  It
 * runs on the host's Vulkan (lavapipe) and prints one line a case.
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the framebuffer object drawn into. */
#define SIDE		16

/* The longest name a WebGL 1.0 shader may give, and room for one and its "[0]". */
#define LONG_NAME	256
#define NAME_ROOM	512

/* The most names glBindAttribLocation records for one program. */
#define BOUND_NAMES	1024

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

/* The vertex shader of the drawing cases: the position, and where it is from 0 to 1. */
static const char *const vertex_source =
	"attribute vec2 position;\n"
	"varying vec2 place;\n"
	"void main() { place = position * 0.5 + 0.5; gl_Position = vec4(position, 0.0, 1.0); }\n";

/* The fragment shader of a plain colour. */
static const char *const colour_source =
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { gl_FragColor = colour; }\n";

/* A fragment shader WebGL 1.0 refuses (a while loop), which OpenGL ES takes. */
static const char *const while_source =
	"precision mediump float;\n"
	"uniform vec4 colour;\n"
	"void main() { int i = 0; while (i < 2) { i++; } gl_FragColor = colour; }\n";

/* A fragment shader of derivatives: red is half as the place rises 1/16 a pixel. */
static const char *const derivative_source =
	"#extension GL_OES_standard_derivatives : enable\n"
	"precision mediump float;\n"
	"varying vec2 place;\n"
	"void main() { gl_FragColor = vec4(dFdx(place.x) * 8.0, 0.0, 0.0, 1.0); }\n";

/* A shader of GLSL ES 3.00. */
static const char *const three_source =
	"#version 300 es\n"
	"precision mediump float;\n"
	"out vec4 colour;\n"
	"void main() { colour = vec4(1.0); }\n";

/* A vertex shader and a fragment shader of arrays of one element, beside plain ones. */
static const char *const array_vertex_source =
	"#version 300 es\n"
	"in vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const array_fragment_source =
	"#version 300 es\n"
	"precision mediump float;\n"
	"struct light { float power; };\n"
	"uniform float one[1];\n"
	"uniform float plain;\n"
	"uniform sampler2D textures[1];\n"
	"uniform light lights[1];\n"
	"uniform Block { float held[1]; };\n"
	"out vec4 colour;\n"
	"void main() { colour = vec4(one[0], plain, lights[0].power, held[0]) + texture(textures[0], vec2(0.5)); }\n";

/* Fragment shaders of a page's extensions: a level named (1, then 2 by a projection), a level from gradients, the depth written. */
static const char *const level_source =
	"#extension GL_EXT_shader_texture_lod : require\n"
	"precision mediump float;\n"
	"uniform sampler2D tex;\n"
	"void main() { gl_FragColor = texture2DLodEXT(tex, vec2(0.5), 1.0); }\n";
static const char *const projected_level_source =
	"#extension GL_EXT_shader_texture_lod : require\n"
	"precision mediump float;\n"
	"uniform sampler2D tex;\n"
	"void main() { gl_FragColor = texture2DProjLodEXT(tex, vec3(1.0, 1.0, 2.0), 2.0); }\n";
static const char *const gradient_source =
	"#extension GL_EXT_shader_texture_lod : require\n"
	"precision mediump float;\n"
	"uniform sampler2D tex;\n"
	"void main() { gl_FragColor = texture2DGradEXT(tex, vec2(0.5), vec2(0.5, 0.0), vec2(0.0, 0.5)); }\n";
static const char *const depth_source =
	"#extension GL_EXT_frag_depth : require\n"
	"precision mediump float;\n"
	"uniform float depth;\n"
	"void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); gl_FragDepthEXT = depth; }\n";

/* Fragment shaders of a page's draw buffers: green, returning early (stop 1), discarding (stop 2) or going on to blue. */
#define COLOUR_BODY \
	"precision mediump float;\n" \
	"uniform float stop;\n" \
	"void main() {\n" \
	"	gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0);\n" \
	"	if (stop > 1.5) discard;\n" \
	"	if (stop > 0.5) return;\n" \
	"	gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0);\n" \
	"}\n"
static const char *const broadcast_source =
	"#extension GL_EXT_draw_buffers : require\n"
	COLOUR_BODY;
static const char *const single_source =
	COLOUR_BODY;
static const char *const elements_source =
	"#extension GL_EXT_draw_buffers : require\n"
	"precision mediump float;\n"
	"void main() { gl_FragData[0] = vec4(0.0, 1.0, 0.0, 1.0); gl_FragData[2] = vec4(0.0, 0.0, 1.0, 1.0); }\n";

/* How many cases failed. */
static int failures;

/* glCompileWebShaderZEDBSD, as eglGetProcAddress gives it. */
static PFNGLCOMPILEWEBSHADERZEDBSDPROC compile_web;

static void check(const char *name, int condition);
static int session_open(struct session *session, EGLint version);
static void session_close(struct session *session);
static GLuint shader_compile(GLenum type, const char *source, GLuint webgl, GLbitfield extensions);
static GLuint program_link(GLuint vertex, GLuint fragment);
static int draws(struct session *session, GLuint program, const char *position, const unsigned char wanted[4]);
static int error_is(GLenum wanted);
static int extension_listed(void);
static void test_arguments(void);
static void test_drawing(void);
static void test_long_names(void);
static void test_bound_names(void);
static void test_arrays(void);
static void test_texture_level(void);
static void test_depth_written(void);
static void test_draw_buffers(void);
static int buffers_are(const unsigned char first[4], const unsigned char others[4]);
static int pixel_is(unsigned buffer, const unsigned char wanted[4]);
static void draw_level(struct session *session, const char *name, const char *source, const unsigned char wanted[4]);
static void name_of(char *name, char letter, int length, char last);
static int uniform_listed(GLuint program, const char *wanted, GLint size);

/*
 * Runs every case and reports whether all passed.
 */
int
main(void)
{
	/* The new function, found by its name. */
	compile_web = (PFNGLCOMPILEWEBSHADERZEDBSDPROC)eglGetProcAddress("glCompileWebShaderZEDBSD");
	if (compile_web == NULL) {
		printf("eglGetProcAddress finds glCompileWebShaderZEDBSD: FAIL\n");
		return 1;
	}

	/* The calls' arguments and what only a web page's compile refuses. */
	test_arguments();

	/* A web page's program draws, with and without derivatives. */
	test_drawing();

	/* Names of 256 characters. */
	test_long_names();

	/* Many bound attribute names. */
	test_bound_names();

	/* Arrays of one element. */
	test_arrays();

	/* The extensions of a page's shaders. */
	test_texture_level();
	test_depth_written();
	test_draw_buffers();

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

/* Opens a surfaceless display with a context of a version and a SIDE x SIDE framebuffer object.  Returns 0 or -1. */
static int
session_open(
	struct session *session,
	EGLint version)
{
	static const EGLint pbuffer_attributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	EGLint config_attributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
	EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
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

	/* A config of the version asked for, with a pbuffer. */
	if (version == 3)
		config_attributes[3] = EGL_OPENGL_ES3_BIT;
	count = 0;
	ok = eglChooseConfig(session->display, config_attributes, &config, 1, &count);
	if (ok != EGL_TRUE || count != 1)
		return -1;

	/* The pbuffer and the context, current on this thread. */
	session->surface = eglCreatePbufferSurface(session->display, config, pbuffer_attributes);
	context_attributes[1] = version;
	session->context = eglCreateContext(session->display, config, EGL_NO_CONTEXT, context_attributes);
	if (session->surface == EGL_NO_SURFACE || session->context == EGL_NO_CONTEXT)
		return -1;
	ok = eglMakeCurrent(session->display, session->surface, session->surface, session->context);
	if (ok != EGL_TRUE)
		return -1;

	/* The framebuffer object over a texture. */
	glGenTextures(1, &session->texture);
	glBindTexture(GL_TEXTURE_2D, session->texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glGenFramebuffers(1, &session->framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, session->framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, session->texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (complete != GL_FRAMEBUFFER_COMPLETE)
		return -1;
	glBindTexture(GL_TEXTURE_2D, 0);

	/* Succeeded: the session draws. */
	return 0;
}

/* Releases a session and its device, so the validation layer sees what was left. */
static void
session_close(
	struct session *session)
{
	/* The objects, the context and the display. */
	glDeleteFramebuffers(1, &session->framebuffer);
	glDeleteTextures(1, &session->texture);
	(void)eglMakeCurrent(session->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(session->display, session->context);
	(void)eglDestroySurface(session->display, session->surface);
	(void)eglTerminate(session->display);
}

/* Compiles a shader, with glCompileShader (webgl 0) or as a web page's of a WebGL version.  Returns it, or 0. */
static GLuint
shader_compile(
	GLenum type,
	const char *source,
	GLuint webgl,
	GLbitfield extensions)
{
	char log[1024];
	GLuint shader;
	GLint status;

	/* The source compiled. */
	shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	if (webgl == 0U) {
		glCompileShader(shader);
	} else {
		compile_web(shader, webgl, extensions);
	}

	/* A shader that did not compile says why. */
	status = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
	if (status != GL_TRUE) {
		log[0] = '\0';
		glGetShaderInfoLog(shader, (GLsizei)sizeof(log), NULL, log);
		printf("  log: %s", log);
		glDeleteShader(shader);
		return 0U;
	}

	/* Succeeded: the shader. */
	return shader;
}

/* Links a program of two shaders (deleted with it).  Returns it, or 0. */
static GLuint
program_link(
	GLuint vertex,
	GLuint fragment)
{
	GLuint program;
	GLint status;

	/* Both shaders there. */
	if (vertex == 0U || fragment == 0U)
		return 0U;

	/* Linked. */
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glLinkProgram(program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	status = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE) {
		glDeleteProgram(program);
		return 0U;
	}

	/* Succeeded: the program. */
	return program;
}

/* Draws a triangle over the framebuffer object with a program and reports whether the middle pixel is the colour wanted. */
static int
draws(
	struct session *session,
	GLuint program,
	const char *position,
	const unsigned char wanted[4])
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	unsigned char pixel[4];
	unsigned channel;
	GLint location;
	GLenum error;

	/* The triangle over a black clear. */
	location = glGetAttribLocation(program, position);
	if (location < 0)
		return 0;
	glBindFramebuffer(GL_FRAMEBUFFER, session->framebuffer);
	glViewport(0, 0, SIDE, SIDE);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glUseProgram(program);
	glVertexAttribPointer((GLuint)location, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray((GLuint)location);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray((GLuint)location);

	/* The middle pixel. */
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	error = glGetError();
	if (error != GL_NO_ERROR)
		return 0;

	/* Each channel within one step. */
	for (channel = 0U; channel < 4U; channel++) {
		if (pixel[channel] > wanted[channel] + 1 || pixel[channel] + 1 < wanted[channel]) {
			printf("  pixel: %u %u %u %u\n", pixel[0], pixel[1], pixel[2], pixel[3]);
			return 0;
		}
	}

	/* Succeeded: the pixel has the colour. */
	return 1;
}

/* Reports whether the one error recorded is the one wanted. */
static int
error_is(
	GLenum wanted)
{
	GLenum error;
	GLenum next;

	/* The first, and no other. */
	error = glGetError();
	next = glGetError();
	if (error != wanted || next != GL_NO_ERROR)
		return 0;

	/* Succeeded: it. */
	return 1;
}

/* Reports whether glGetString lists GL_ZEDBSD_web_shader as a word of its own. */
static int
extension_listed(void)
{
	static const char name[] = "GL_ZEDBSD_web_shader";
	const char *list;
	const char *found;

	/* The word, ending the list or before a space. */
	list = (const char *)glGetString(GL_EXTENSIONS);
	if (list == NULL)
		return 0;
	found = strstr(list, name);
	if (found == NULL)
		return 0;
	if (found[sizeof(name) - 1U] != '\0' && found[sizeof(name) - 1U] != ' ')
		return 0;

	/* Succeeded: listed. */
	return 1;
}

/* The arguments, the extension, the refusals only a web page's compile makes, and linking with the other kind. */
static void
test_arguments(void)
{
	struct session session;
	const char *extension;
	GLuint shader;
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint names;
	GLint index;
	int listed;
	int differs;
	int status;

	/* An OpenGL ES 2 context. */
	status = session_open(&session, 2);
	check("ES 2 session", status == 0);
	if (status != 0)
		return;
	listed = extension_listed();
	check("ES 2 lists GL_ZEDBSD_web_shader", listed);

	/* Versions and extensions there are not. */
	shader = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(shader, 1, &colour_source, NULL);
	compile_web(shader, 0U, 0U);
	check("version 0 is refused", error_is(GL_INVALID_VALUE));
	compile_web(shader, 3U, 0U);
	check("version 3 is refused", error_is(GL_INVALID_VALUE));
	compile_web(shader, 1U, 0x10U);
	check("an unknown extension bit is refused", error_is(GL_INVALID_VALUE));
	compile_web(shader + 1000U, 1U, 0U);
	check("a name of nothing is refused", error_is(GL_INVALID_VALUE));
	program = glCreateProgram();
	compile_web(program, 1U, 0U);
	check("a program is refused", error_is(GL_INVALID_OPERATION));
	glDeleteProgram(program);
	glDeleteShader(shader);

	/* A while loop: taken by glCompileShader, refused to a web page. */
	shader = shader_compile(GL_FRAGMENT_SHADER, while_source, 0U, 0U);
	check("glCompileShader takes a while loop", shader != 0U);
	glDeleteShader(shader);
	shader = shader_compile(GL_FRAGMENT_SHADER, while_source, 1U, 0U);
	check("a web page's shader has no while loop", shader == 0U);

	/* GLSL ES 3.00 needs an OpenGL ES 3 context here too. */
	shader = shader_compile(GL_FRAGMENT_SHADER, three_source, 2U, 0U);
	check("GLSL ES 3.00 is refused in ES 2", shader == 0U);

	/* A web page's shader links only with another. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, colour_source, 0U, 0U);
	program = program_link(vertex, fragment);
	check("a web page's shader does not link with another kind", program == 0U);
	session_close(&session);

	/* An OpenGL ES 3 context lists it one by one too. */
	status = session_open(&session, 3);
	check("ES 3 session", status == 0);
	if (status != 0)
		return;
	listed = extension_listed();
	check("ES 3 lists GL_ZEDBSD_web_shader", listed);
	names = 0;
	glGetIntegerv(GL_NUM_EXTENSIONS, &names);
	listed = 0;
	for (index = 0; index < names; index++) {
		extension = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)index);
		if (extension == NULL)
			continue;
		differs = strcmp(extension, "GL_ZEDBSD_web_shader");
		if (differs == 0)
			listed++;
	}
	check("glGetStringi lists it once", listed == 1);
	session_close(&session);
}

/* A web page's program draws; derivatives need their extension in WebGL 1.0. */
static void
test_drawing(void)
{
	static const unsigned char colour[4] = { 51, 102, 153, 255 };
	static const unsigned char half[4] = { 128, 0, 0, 255 };
	struct session session;
	GLuint vertex;
	GLuint fragment;
	GLuint shader;
	GLuint program;
	int status;

	/* An OpenGL ES 2 context, as WebGL 1.0 has. */
	status = session_open(&session, 2);
	check("drawing session", status == 0);
	if (status != 0)
		return;

	/* A plain colour. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, colour_source, 1U, 0U);
	program = program_link(vertex, fragment);
	check("a web page's program links", program != 0U);
	if (program != 0U) {
		glUseProgram(program);
		glUniform4f(glGetUniformLocation(program, "colour"), 0.2f, 0.4f, 0.6f, 1.0f);
		check("a web page's program draws", draws(&session, program, "position", colour));
		glDeleteProgram(program);
	}

	/* Derivatives without and with the extension. */
	shader = shader_compile(GL_FRAGMENT_SHADER, derivative_source, 1U, 0U);
	check("derivatives need their extension", shader == 0U);
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, derivative_source, 1U, GL_WEB_SHADER_STANDARD_DERIVATIVES_BIT_ZEDBSD);
	program = program_link(vertex, fragment);
	check("derivatives with their extension", program != 0U);
	if (program != 0U) {
		check("derivatives draw", draws(&session, program, "position", half));
		glDeleteProgram(program);
	}
	session_close(&session);
}

/* Writes a name of a length: a letter repeated, then a last character. */
static void
name_of(
	char *name,
	char letter,
	int length,
	char last)
{
	/* The letters, the last one, and the terminator. */
	memset(name, letter, (size_t)length);
	name[length - 1] = last;
	name[length] = '\0';
}

/* Reports whether a program's active uniforms have one of a name and a size. */
static int
uniform_listed(
	GLuint program,
	const char *wanted,
	GLint size)
{
	char name[NAME_ROOM];
	GLint count;
	GLint index;
	GLint found_size;
	GLenum type;
	int differs;

	/* Each active uniform. */
	count = 0;
	glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
	for (index = 0; index < count; index++) {
		name[0] = '\0';
		glGetActiveUniform(program, (GLuint)index, (GLsizei)sizeof(name), NULL, &found_size, &type, name);
		differs = strcmp(name, wanted);
		if (differs == 0 && found_size == size)
			return 1;
	}

	/* None. */
	return 0;
}

/* Uniforms and an attribute of 256 characters (two differing only in the last) are kept whole. */
static void
test_long_names(void)
{
	static const unsigned char colour[4] = { 51, 102, 153, 204 };
	static char source[8 * NAME_ROOM];
	struct session session;
	char shorter[LONG_NAME + 1];
	char first[LONG_NAME + 1];
	char second[LONG_NAME + 1];
	char array[LONG_NAME + 1];
	char array_name[LONG_NAME + 4];
	char attribute[LONG_NAME + 1];
	char name[NAME_ROOM];
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint location_first;
	GLint location_second;
	GLint length;
	GLint size;
	GLenum type;
	int status;
	int differs;

	/* An OpenGL ES 2 context. */
	status = session_open(&session, 2);
	check("long names session", status == 0);
	if (status != 0)
		return;

	/* The names: 255 and 256 characters. */
	name_of(shorter, 'a', LONG_NAME - 1, 'z');
	name_of(first, 'b', LONG_NAME, 'x');
	name_of(second, 'b', LONG_NAME, 'y');
	name_of(array, 'q', LONG_NAME, 'q');
	name_of(attribute, 'p', LONG_NAME, 'p');
	(void)snprintf(array_name, sizeof(array_name), "%s[0]", array);

	/* The shaders of those names, compiled as a web page's. */
	(void)snprintf(source, sizeof(source),
		       "attribute vec2 %s;\nvoid main() { gl_Position = vec4(%s, 0.0, 1.0); }\n", attribute, attribute);
	vertex = shader_compile(GL_VERTEX_SHADER, source, 1U, 0U);
	(void)snprintf(source, sizeof(source),
		       "precision mediump float;\nuniform float %s;\nuniform float %s;\nuniform float %s;\nuniform float %s[1];\n"
		       "void main() { gl_FragColor = vec4(%s, %s, %s, %s[0]); }\n",
		       shorter, first, second, array, shorter, first, second, array);
	fragment = shader_compile(GL_FRAGMENT_SHADER, source, 1U, 0U);
	program = 0U;
	if (vertex != 0U && fragment != 0U) {
		program = glCreateProgram();
		glAttachShader(program, vertex);
		glAttachShader(program, fragment);
		glBindAttribLocation(program, 3U, attribute);
		glLinkProgram(program);
		status = GL_FALSE;
		glGetProgramiv(program, GL_LINK_STATUS, &status);
		if (status != GL_TRUE) {
			name[0] = '\0';
			glGetProgramInfoLog(program, (GLsizei)sizeof(name), NULL, name);
			printf("  log: %s", name);
			program = 0U;
		}
	}
	check("long names link", program != 0U);
	if (program == 0U) {
		session_close(&session);
		return;
	}

	/* The active names, whole, and the longest reported. */
	check("255 characters listed", uniform_listed(program, shorter, 1));
	check("256 characters listed", uniform_listed(program, first, 1));
	check("256 characters listed, the other", uniform_listed(program, second, 1));
	check("256 characters of a one-element array listed with [0]", uniform_listed(program, array_name, 1));
	length = 0;
	glGetProgramiv(program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &length);
	check("the longest uniform name is reported", length >= LONG_NAME + 4);
	length = 0;
	glGetProgramiv(program, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &length);
	check("the longest attribute name is reported", length == LONG_NAME + 1);
	name[0] = '\0';
	glGetActiveAttrib(program, 0U, (GLsizei)sizeof(name), NULL, &size, &type, name);
	differs = strcmp(name, attribute);
	check("a 256 character attribute is listed", differs == 0);
	check("its bound location", glGetAttribLocation(program, attribute) == 3);

	/* The locations tell the two apart, and each value shows. */
	location_first = glGetUniformLocation(program, first);
	location_second = glGetUniformLocation(program, second);
	check("names differing in the last character are two", location_first >= 0 && location_second >= 0 && location_first != location_second);
	glUseProgram(program);
	glUniform1f(glGetUniformLocation(program, shorter), 0.2f);
	glUniform1f(location_first, 0.4f);
	glUniform1f(location_second, 0.6f);
	glUniform1f(glGetUniformLocation(program, array_name), 0.8f);
	check("long names draw their values", draws(&session, program, attribute, colour));
	glDeleteProgram(program);
	session_close(&session);
}

/* Many names bound, among them a real attribute's; the later binding of a name wins; 1024 at most. */
static void
test_bound_names(void)
{
	struct session session;
	char name[32];
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint status;
	int index;
	int opened;
	int bound;

	/* An OpenGL ES 2 context. */
	opened = session_open(&session, 2);
	check("bound names session", opened == 0);
	if (opened != 0)
		return;
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, colour_source, 1U, 0U);
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);

	/* A hundred names, then the real one. */
	for (index = 0; index < 100; index++) {
		(void)snprintf(name, sizeof(name), "n%d", index);
		glBindAttribLocation(program, (GLuint)(index % 16), name);
	}
	glBindAttribLocation(program, 5U, "position");
	check("101 names bind without an error", error_is(GL_NO_ERROR));
	glLinkProgram(program);
	status = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &status);
	check("a program of 101 bound names links", status == GL_TRUE);
	check("the real name gets its location", glGetAttribLocation(program, "position") == 5);

	/* A later binding replaces it. */
	glBindAttribLocation(program, 7U, "position");
	glLinkProgram(program);
	check("the later binding wins", glGetAttribLocation(program, "position") == 7);

	/* Up to 1024 names, and no more. */
	bound = 101;
	for (index = 0; bound < BOUND_NAMES; index++) {
		(void)snprintf(name, sizeof(name), "m%d", index);
		glBindAttribLocation(program, 1U, name);
		bound++;
	}
	check("1024 names bind", error_is(GL_NO_ERROR));
	glBindAttribLocation(program, 1U, "one_more");
	check("a 1025th name is refused", error_is(GL_OUT_OF_MEMORY));
	glBindAttribLocation(program, 9U, "position");
	check("a bound name can be bound again", error_is(GL_NO_ERROR));
	glLinkProgram(program);
	check("the rebinding shows", glGetAttribLocation(program, "position") == 9);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	glDeleteProgram(program);
	session_close(&session);
}

/* Arrays of one element are named "a[0]" and have no "s[0]" for a plain uniform. */
static void
test_arrays(void)
{
	static const char *const wanted[] = { "one[0]", "one", "plain[0]", "textures[0]", "textures" };
	struct session session;
	GLuint indices[5];
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLuint resource;
	GLint length;
	GLint one;
	char name[NAME_ROOM];
	int status;
	int differs;

	/* An OpenGL ES 3 context. */
	status = session_open(&session, 3);
	check("arrays session", status == 0);
	if (status != 0)
		return;
	vertex = shader_compile(GL_VERTEX_SHADER, array_vertex_source, 2U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, array_fragment_source, 2U, 0U);
	program = program_link(vertex, fragment);
	check("a program of one-element arrays links", program != 0U);
	if (program == 0U) {
		session_close(&session);
		return;
	}

	/* The active names. */
	check("a one-element array is listed with [0]", uniform_listed(program, "one[0]", 1));
	check("a plain uniform is listed without it", uniform_listed(program, "plain", 1));
	check("a one-element sampler array is listed with [0]", uniform_listed(program, "textures[0]", 1));
	check("a one-element block member array is listed with [0]", uniform_listed(program, "held[0]", 1));
	check("a struct array's member keeps its element", uniform_listed(program, "lights[0].power", 1));

	/* Locations: the array by both names, the plain one only by its own. */
	one = glGetUniformLocation(program, "one");
	check("a one-element array has a location", one >= 0);
	check("its first element's location is the same", glGetUniformLocation(program, "one[0]") == one);
	check("a plain uniform has no element", glGetUniformLocation(program, "plain[0]") == -1);
	check("a plain uniform has a location", glGetUniformLocation(program, "plain") >= 0);
	check("a struct array's member has a location", glGetUniformLocation(program, "lights[0].power") >= 0);
	check("a sampler array's element", glGetUniformLocation(program, "textures[0]") == glGetUniformLocation(program, "textures"));

	/* The indices by name. */
	glGetUniformIndices(program, 5, wanted, indices);
	check("an index by a[0] and by a", indices[0] != GL_INVALID_INDEX && indices[0] == indices[1]);
	check("no index by a plain uniform's [0]", indices[2] == GL_INVALID_INDEX);
	check("an index of a sampler array by both", indices[3] != GL_INVALID_INDEX && indices[3] == indices[4]);
	length = 0;
	glGetActiveUniformsiv(program, 1, &indices[0], GL_UNIFORM_NAME_LENGTH, &length);
	check("the name length counts [0]", length == 7);

	/* OpenGL ES 3.1's resource names. */
	resource = glGetProgramResourceIndex(program, GL_UNIFORM, "one");
	name[0] = '\0';
	if (resource != GL_INVALID_INDEX)
		glGetProgramResourceName(program, GL_UNIFORM, resource, (GLsizei)sizeof(name), NULL, name);
	differs = strcmp(name, "one[0]");
	check("the resource name has [0]", differs == 0);
	check("no error", error_is(GL_NO_ERROR));
	glDeleteProgram(program);
	session_close(&session);
}

/* Draws with a program of one fragment shader of a page's texture lookups and checks the colour. */
static void
draw_level(
	struct session *session,
	const char *name,
	const char *source,
	const unsigned char wanted[4])
{
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	int drawn;

	/* The program, its sampler on unit 0. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, source, 1U, GL_WEB_SHADER_TEXTURE_LOD_BIT_ZEDBSD);
	program = program_link(vertex, fragment);
	drawn = 0;
	if (program != 0U)
		drawn = draws(session, program, "position", wanted);
	check(name, drawn);
	if (program != 0U)
		glDeleteProgram(program);
}

/* EXT_shader_texture_lod picks the level named, or the one the gradients give. */
static void
test_texture_level(void)
{
	static const unsigned char green[4] = { 0, 255, 0, 255 };
	static const unsigned char blue[4] = { 0, 0, 255, 255 };
	unsigned char texels[16 * 4];
	struct session session;
	GLuint texture;
	unsigned index;
	int status;

	/* An OpenGL ES 2 context, as WebGL 1.0 has. */
	status = session_open(&session, 2);
	check("level session", status == 0);
	if (status != 0)
		return;

	/* A texture of three levels, each of one colour: red, green, blue. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	memset(texels, 0, sizeof(texels));
	for (index = 0U; index < 16U; index++) {
		texels[index * 4U] = 255U;
		texels[index * 4U + 3U] = 255U;
	}
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	memset(texels, 0, sizeof(texels));
	for (index = 0U; index < 4U; index++) {
		texels[index * 4U + 1U] = 255U;
		texels[index * 4U + 3U] = 255U;
	}
	glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	memset(texels, 0, sizeof(texels));
	texels[2] = 255U;
	texels[3] = 255U;
	glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	/* Level 1 by name, level 2 by a projected coordinate, and level 1 by gradients of half a 4x4 texture a pixel. */
	draw_level(&session, "texture2DLodEXT reads level 1", level_source, green);
	draw_level(&session, "texture2DProjLodEXT reads level 2", projected_level_source, blue);
	draw_level(&session, "texture2DGradEXT reads the gradients' level", gradient_source, green);
	glDeleteTextures(1, &texture);
	check("level: no error", error_is(GL_NO_ERROR));
	session_close(&session);
}

/* EXT_frag_depth's depth is the one the test compares, not the triangle's (0.5). */
static void
test_depth_written(void)
{
	static const unsigned char red[4] = { 255, 0, 0, 255 };
	static const unsigned char black[4] = { 0, 0, 0, 255 };
	struct session session;
	GLuint depth_buffer;
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint location;
	GLenum complete;
	int status;

	/* An OpenGL ES 2 context with a depth buffer cleared to 0.5. */
	status = session_open(&session, 2);
	check("depth session", status == 0);
	if (status != 0)
		return;
	glGenRenderbuffers(1, &depth_buffer);
	glBindRenderbuffer(GL_RENDERBUFFER, depth_buffer);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, SIDE, SIDE);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_buffer);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	check("depth: the framebuffer is complete", complete == GL_FRAMEBUFFER_COMPLETE);
	glEnable(GL_DEPTH_TEST);
	glClearDepthf(0.5f);

	/* The program. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, depth_source, 1U, GL_WEB_SHADER_FRAG_DEPTH_BIT_ZEDBSD);
	program = program_link(vertex, fragment);
	check("a program writing gl_FragDepthEXT links", program != 0U);
	if (program != 0U) {
		glUseProgram(program);
		location = glGetUniformLocation(program, "depth");
		glUniform1f(location, 0.25f);
		glClear(GL_DEPTH_BUFFER_BIT);
		check("a nearer depth is drawn", draws(&session, program, "position", red));
		glUniform1f(location, 0.75f);
		glClear(GL_DEPTH_BUFFER_BIT);
		check("a farther depth is not", draws(&session, program, "position", black));
		glDeleteProgram(program);
	}
	glDeleteRenderbuffers(1, &depth_buffer);
	check("depth: no error", error_is(GL_NO_ERROR));
	session_close(&session);
}

/* Reports whether the middle pixel of a colour attachment has the colour wanted. */
static int
pixel_is(
	unsigned buffer,
	const unsigned char wanted[4])
{
	unsigned char pixel[4];
	int differs;

	/* The pixel of the attachment. */
	memset(pixel, 0x7f, sizeof(pixel));
	glReadBuffer(GL_COLOR_ATTACHMENT0 + buffer);
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	glReadBuffer(GL_COLOR_ATTACHMENT0);

	/* The colour exactly: the colours are whole. */
	differs = memcmp(pixel, wanted, sizeof(pixel));
	if (differs != 0) {
		printf("  buffer %u: %u %u %u %u\n", buffer, pixel[0], pixel[1], pixel[2], pixel[3]);
		return 0;
	}

	/* Succeeded: the pixel has the colour. */
	return 1;
}

/* Reports whether the first colour attachment has one colour and the three others another. */
static int
buffers_are(
	const unsigned char first[4],
	const unsigned char others[4])
{
	unsigned buffer;
	int matched;
	int same;

	/* Each of the four. */
	matched = pixel_is(0U, first);
	for (buffer = 1U; buffer < 4U; buffer++) {
		same = pixel_is(buffer, others);
		if (!same)
			matched = 0;
	}

	/* Succeeded: whether all matched. */
	return matched;
}

/*
 * EXT_draw_buffers: gl_FragColor goes to all four draw buffers where main
 * ends or returns, to none when the shader discards, and to the first only
 * without #extension; the program says which draw buffers it writes.
 */
static void
test_draw_buffers(void)
{
	static const GLenum all[4] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3 };
	static const unsigned char green[4] = { 0, 255, 0, 255 };
	static const unsigned char blue[4] = { 0, 0, 255, 255 };
	static const unsigned char black[4] = { 0, 0, 0, 255 };
	struct session session;
	GLuint textures[3];
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint outputs;
	GLint location;
	unsigned index;
	int status;

	/* An OpenGL ES 3 context, as the browser's WebGL draws with, and four colour attachments. */
	status = session_open(&session, 3);
	check("draw buffers session", status == 0);
	if (status != 0)
		return;
	glGenTextures(3, textures);
	for (index = 0U; index < 3U; index++) {
		glBindTexture(GL_TEXTURE_2D, textures[index]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1 + index, GL_TEXTURE_2D, textures[index], 0);
	}
	glDrawBuffers(4, all);
	check("draw buffers: four attachments", glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

	/* Broadcast, returning early, going on, and discarding. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, broadcast_source, 1U, GL_WEB_SHADER_DRAW_BUFFERS_BIT_ZEDBSD);
	program = program_link(vertex, fragment);
	check("a broadcasting program links", program != 0U);
	if (program != 0U) {
		outputs = 0;
		glGetProgramiv(program, GL_PROGRAM_DRAW_OUTPUTS_ZEDBSD, &outputs);
		check("broadcast: it writes all four", outputs == 0xf);
		glUseProgram(program);
		location = glGetUniformLocation(program, "stop");
		glUniform1f(location, 1.0f);
		check("broadcast: the first drawn", draws(&session, program, "position", green));
		check("broadcast: every buffer at an early return", buffers_are(green, green));
		glUniform1f(location, 0.0f);
		check("broadcast: the first at main's end", draws(&session, program, "position", blue));
		check("broadcast: every buffer at main's end", buffers_are(blue, blue));
		glUniform1f(location, 2.0f);
		check("broadcast: discarded", draws(&session, program, "position", black));
		check("broadcast: no buffer written by a discard", buffers_are(black, black));
		glDeleteProgram(program);
	}

	/* Without #extension, only draw buffer 0 is written (the others' values are not defined). */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, single_source, 1U, GL_WEB_SHADER_DRAW_BUFFERS_BIT_ZEDBSD);
	program = program_link(vertex, fragment);
	check("a program without #extension links", program != 0U);
	if (program != 0U) {
		outputs = 0;
		glGetProgramiv(program, GL_PROGRAM_DRAW_OUTPUTS_ZEDBSD, &outputs);
		check("no #extension: it writes the first only", outputs == 0x1);
		check("no #extension: the first drawn", draws(&session, program, "position", blue));
		glDeleteProgram(program);
	}

	/* gl_FragData's elements, each to its buffer. */
	vertex = shader_compile(GL_VERTEX_SHADER, vertex_source, 1U, 0U);
	fragment = shader_compile(GL_FRAGMENT_SHADER, elements_source, 1U, GL_WEB_SHADER_DRAW_BUFFERS_BIT_ZEDBSD);
	program = program_link(vertex, fragment);
	check("a program writing two elements links", program != 0U);
	if (program != 0U) {
		outputs = 0;
		glGetProgramiv(program, GL_PROGRAM_DRAW_OUTPUTS_ZEDBSD, &outputs);
		check("gl_FragData: it writes elements 0 and 2", outputs == 0x5);
		check("gl_FragData: the first drawn", draws(&session, program, "position", green));
		check("gl_FragData: the third drawn", pixel_is(2U, blue));
		glDeleteProgram(program);
	}

	glDeleteTextures(3, textures);
	check("draw buffers: no error", error_is(GL_NO_ERROR));
	session_close(&session);
}
