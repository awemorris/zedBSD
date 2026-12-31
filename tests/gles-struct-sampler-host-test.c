/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of zedBSD's libGLESv2 for samplers in structs: each sampler of
 * a struct uniform is a uniform of its own with the name GL gives it, read
 * from its own texture unit, directly, through constant subscripts and as
 * a function argument, while the struct's data keeps its values.  It runs
 * on the host's Vulkan (lavapipe) and prints one line a case.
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

/* Room for a uniform's name. */
#define NAME_ROOM	512

/* The texture units the cases read. */
#define UNITS		4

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

/* The vertex shader of the drawing cases of WebGL 1.0 and 2.0. */
static const char *const vertex_source =
	"attribute vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const vertex_source_three =
	"#version 300 es\n"
	"in vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";

/* A struct of a sampler and a colour. */
static const char *const material_source =
	"precision mediump float;\n"
	"struct Material { sampler2D map; vec3 color; };\n"
	"uniform Material m;\n"
	"void main() { gl_FragColor = texture2D(m.map, vec2(0.5)) * vec4(m.color, 1.0); }\n";

/* The same struct read by both stages. */
static const char *const both_vertex_source =
	"struct Material { sampler2D map; mediump vec3 color; };\n"
	"uniform Material m;\n"
	"attribute vec2 position;\n"
	"varying vec4 seen;\n"
	"void main() { seen = texture2DLod(m.map, vec2(0.5), 0.0) * vec4(m.color, 1.0); gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *const both_fragment_source =
	"precision mediump float;\n"
	"struct Material { sampler2D map; vec3 color; };\n"
	"uniform Material m;\n"
	"varying vec4 seen;\n"
	"void main() { gl_FragColor = vec4(seen.rgb * 0.5 + texture2D(m.map, vec2(0.5)).rgb * m.color * 0.5, 1.0); }\n";

/* Data before, between and after the samplers: each value is compared, and the samplers are read only when all are right. */
static const char *const data_source =
	"precision mediump float;\n"
	"struct S { vec3 a; sampler2D s; vec3 b; mat2 c; };\n"
	"struct Tex { sampler2D s; };\n"
	"struct Mid { float a; Tex t; float b; };\n"
	"uniform S pair[2];\n"
	"uniform Mid mid;\n"
	"uniform float last;\n"
	"uniform int which;\n"
	"void main() {\n"
	"  bool right = pair[0].a == vec3(0.5, 0.25, 0.125) && pair[0].b == vec3(1.0, 2.0, 4.0) &&\n"
	"    pair[0].c == mat2(8.0, 16.0, 32.0, 64.0) && pair[1].a == vec3(3.0, 5.0, 6.0) &&\n"
	"    pair[1].b == vec3(7.0, 9.0, 10.0) && pair[1].c == mat2(11.0, 12.0, 13.0, 14.0) &&\n"
	"    mid.a == 0.5 && mid.b == 0.25 && last == 0.75;\n"
	"  if (!right)\n"
	"    gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n"
	"  else if (which == 0)\n"
	"    gl_FragColor = texture2D(pair[0].s, vec2(0.5)) + texture2D(pair[1].s, vec2(0.5));\n"
	"  else\n"
	"    gl_FragColor = texture2D(mid.t.s, vec2(0.5));\n"
	"}\n";

/* The data of a struct array at a computed subscript, beside a sampler at a constant one (GLSL ES 3.00). */
static const char *const computed_source =
	"#version 300 es\n"
	"precision mediump float;\n"
	"struct Light { sampler2D map; vec3 color; };\n"
	"uniform Light lights[2];\n"
	"uniform int n;\n"
	"out vec4 colour;\n"
	"void main() { colour = texture(lights[1].map, vec2(0.5)) * vec4(lights[n].color, 1.0); }\n";

/* A nested member, an element of a struct array and an element of a sampler array, one at a time. */
static const char *const names_source =
	"precision mediump float;\n"
	"struct Light { sampler2D map; vec3 color; };\n"
	"struct Inner { sampler2D map; };\n"
	"struct Material { Inner inner; sampler2D maps[2]; };\n"
	"uniform Light lights[2];\n"
	"uniform Material m;\n"
	"uniform int which;\n"
	"void main() {\n"
	"  if (which == 0)\n"
	"    gl_FragColor = texture2D(lights[1].map, vec2(0.5)) * vec4(lights[1].color, 1.0);\n"
	"  else if (which == 1)\n"
	"    gl_FragColor = texture2D(m.inner.map, vec2(0.5));\n"
	"  else\n"
	"    gl_FragColor = texture2D(m.maps[1], vec2(0.5));\n"
	"}\n";

/* Samplers in structs passed to functions, a function passing them on, and a struct parameter's data written. */
static const char *const functions_source =
	"precision mediump float;\n"
	"struct Holder { sampler2D source; };\n"
	"struct Pair { sampler2D both[2]; };\n"
	"struct Tint { sampler2D map; vec3 color; };\n"
	"uniform Holder single;\n"
	"uniform Holder two[2];\n"
	"uniform Pair pairs;\n"
	"uniform Tint tint;\n"
	"uniform int which;\n"
	"vec4 first(Holder h) { return texture2D(h.source, vec2(0.5)); }\n"
	"vec4 array_first(Holder h[2]) { return texture2D(h[0].source, vec2(0.5)); }\n"
	"vec4 second_of(Pair p) { return texture2D(p.both[1], vec2(0.5)); }\n"
	"vec4 given(sampler2D s) { return texture2D(s, vec2(0.5)); }\n"
	"vec4 passed(Holder h) { return first(h); }\n"
	"vec4 passed_array(Holder h[2]) { return passed(h[1]); }\n"
	"vec4 changed(Tint t) { t.color = vec3(1.0, 0.0, 0.0); return texture2D(t.map, vec2(0.5)) * vec4(t.color, 1.0); }\n"
	"void main() {\n"
	"  if (which == 0)\n"
	"    gl_FragColor = first(single);\n"
	"  else if (which == 1)\n"
	"    gl_FragColor = array_first(two);\n"
	"  else if (which == 2)\n"
	"    gl_FragColor = second_of(pairs);\n"
	"  else if (which == 3)\n"
	"    gl_FragColor = passed(two[0]);\n"
	"  else if (which == 4)\n"
	"    gl_FragColor = passed_array(two);\n"
	"  else if (which == 5)\n"
	"    gl_FragColor = given(pairs.both[0]);\n"
	"  else if (which == 6)\n"
	"    gl_FragColor = given(single.source);\n"
	"  else\n"
	"    gl_FragColor = vec4(changed(tint).r, (texture2D(tint.map, vec2(0.5)) * vec4(tint.color, 1.0)).g, 0.0, 1.0);\n"
	"}\n";

/* A struct with a cube map sampler that no code reads. */
static const char *const unused_source =
	"precision mediump float;\n"
	"struct M { sampler2D map; samplerCube cube; };\n"
	"uniform M m;\n"
	"void main() { gl_FragColor = texture2D(m.map, vec2(0.5)); }\n";

/* The vertex shader of the desktop GLSL cases. */
static const char *const vertex_source_desktop =
	"#version 110\n"
	"attribute vec2 position;\n"
	"void main() { gl_Position = vec4(position, 0.0, 1.0); }\n";

/* Two structs of two structs, each sampler and its data chosen by two loops' subscripts. */
static const char *const rooms_source =
	"precision mediump float;\n"
	"struct Light { sampler2D map; vec3 tint; };\n"
	"struct Room { Light lights[2]; };\n"
	"uniform Room rooms[2];\n"
	"uniform int room;\n"
	"uniform int light;\n"
	"void main() {\n"
	"  vec4 c = vec4(0.0);\n"
	"  for (int i = 0; i < 2; i++)\n"
	"    for (int j = 0; j < 2; j++)\n"
	"      if (i == room && j == light)\n"
	"        c = texture2D(rooms[i].lights[j].map, vec2(0.5)) * vec4(rooms[i].lights[j].tint, 1.0);\n"
	"  gl_FragColor = c;\n"
	"}\n";

/* Each element of each struct's member array, and a constant struct's computed one. */
static const char *const members_source =
	"precision mediump float;\n"
	"struct Light { sampler2D maps[2]; };\n"
	"uniform Light lights[2];\n"
	"uniform int which;\n"
	"vec4 given(sampler2D s) { return texture2D(s, vec2(0.5)); }\n"
	"vec4 pick(Light l, int k) { vec4 r = vec4(0.0); for (int j = 0; j < 2; j++) if (j == k) r = given(l.maps[j]); return r; }\n"
	"void main() {\n"
	"  vec4 c = vec4(0.0);\n"
	"  for (int i = 0; i < 2; i++) {\n"
	"    for (int j = 0; j < 2; j++) {\n"
	"      if (which == i * 2 + j)\n"
	"        c = texture2D(lights[i].maps[j], vec2(0.5));\n"
	"      if (which == 4 + i * 2 + j)\n"
	"        c = given(lights[i].maps[j]);\n"
	"    }\n"
	"    if (which == 8 + i)\n"
	"      c = pick(lights[i], 1);\n"
	"    if (which == 10 + i)\n"
	"      c = texture2D(lights[1].maps[i], vec2(0.5));\n"
	"  }\n"
	"  gl_FragColor = c;\n"
	"}\n";

/* A struct and a sampler given to a function by a computed subscript the function then changes. */
static const char *const arguments_source =
	"#version 110\n"
	"struct Light { sampler2D map; vec3 tint; };\n"
	"uniform Light lights[2];\n"
	"uniform int which;\n"
	"uniform int form;\n"
	"vec4 given(sampler2D s, inout int n) { n = 1 - n; return texture2D(s, vec2(0.5)); }\n"
	"vec4 read(Light l, inout int n) { n = 1 - n; return texture2D(l.map, vec2(0.5)) * vec4(l.tint, 1.0); }\n"
	"vec4 passed(Light l, inout int n) { return read(l, n); }\n"
	"void main() {\n"
	"  int n = which;\n"
	"  if (form == 0)\n"
	"    gl_FragColor = read(lights[n], n);\n"
	"  else if (form == 1)\n"
	"    gl_FragColor = passed(lights[n], n);\n"
	"  else\n"
	"    gl_FragColor = given(lights[n].map, n);\n"
	"}\n";

/* Desktop subscripts outside the arrays read none of the samplers, not a neighbour's. */
static const char *const outside_source =
	"#version 110\n"
	"struct Light { sampler2D map; };\n"
	"struct Room { Light lights[2]; };\n"
	"uniform Room rooms[2];\n"
	"uniform int room;\n"
	"uniform int light;\n"
	"void main() { gl_FragColor = vec4(texture2D(rooms[room].lights[light].map, vec2(0.5)).rgb, 1.0); }\n";

/* A subscript with a side effect runs once. */
static const char *const effect_source =
	"#version 110\n"
	"struct Light { sampler2D map; };\n"
	"uniform Light lights[2];\n"
	"uniform int start;\n"
	"void main() {\n"
	"  int n = start;\n"
	"  vec4 c = texture2D(lights[n++].map, vec2(0.5));\n"
	"  gl_FragColor = vec4(c.rg, float(n - start) * 0.25, 1.0);\n"
	"}\n";

/* The textures' colours, unit by unit: orange, white, blue and purple. */
static const unsigned char unit_colours[UNITS][4] = {
	{ 255, 128, 0, 255 },
	{ 255, 255, 255, 255 },
	{ 0, 0, 255, 255 },
	{ 128, 0, 255, 255 }
};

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
static int uniform_listed(GLuint program, const char *wanted, GLint size);
static void textures_open(GLuint textures[UNITS]);
static GLuint program_of(const char *vertex, const char *fragment, GLuint webgl);
static void test_material(struct session *session);
static void test_both_stages(struct session *session);
static void test_data(struct session *session);
static void test_computed(struct session *session);
static void test_names(struct session *session);
static void test_functions(struct session *session);
static void test_unused(struct session *session);
static void test_choices(struct session *session);
static void test_choice_arguments(struct session *session);
static void test_outside(struct session *session);

/*
 * Runs every case and reports whether all passed.
 */
int
main(void)
{
	struct session session;
	GLuint textures[UNITS];
	int status;

	/* The web page's compile, found by its name. */
	compile_web = (PFNGLCOMPILEWEBSHADERZEDBSDPROC)eglGetProcAddress("glCompileWebShaderZEDBSD");
	if (compile_web == NULL) {
		printf("eglGetProcAddress finds glCompileWebShaderZEDBSD: FAIL\n");
		return 1;
	}

	/* An OpenGL ES 3 context with a texture of its own colour on each unit. */
	status = session_open(&session, 3);
	check("session", status == 0);
	if (status != 0)
		return 1;
	textures_open(textures);

	/* The cases. */
	test_material(&session);
	test_both_stages(&session);
	test_data(&session);
	test_computed(&session);
	test_names(&session);
	test_functions(&session);
	test_unused(&session);
	test_choices(&session);
	test_choice_arguments(&session);
	test_outside(&session);

	/* The textures and the session released, so the validation layer sees what was left. */
	glDeleteTextures(UNITS, textures);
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

/* Binds a 1x1 texture of its own colour to each unit, leaving unit 0 active. */
static void
textures_open(
	GLuint textures[UNITS])
{
	unsigned unit;

	/* Each texture. */
	glGenTextures(UNITS, textures);
	for (unit = 0U; unit < UNITS; unit++) {
		glActiveTexture(GL_TEXTURE0 + unit);
		glBindTexture(GL_TEXTURE_2D, textures[unit]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, unit_colours[unit]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	}

	/* The first unit is the active one again. */
	glActiveTexture(GL_TEXTURE0);
}

/* Compiles a web page's program of a WebGL version.  Returns it, or 0. */
static GLuint
program_of(
	const char *vertex,
	const char *fragment,
	GLuint webgl)
{
	GLuint first;
	GLuint second;
	GLuint program;

	/* Both shaders, linked. */
	first = shader_compile(GL_VERTEX_SHADER, vertex, webgl, 0U);
	second = shader_compile(GL_FRAGMENT_SHADER, fragment, webgl, 0U);
	program = program_link(first, second);

	/* Succeeded: the program, or 0. */
	return program;
}

/* A struct's sampler is read from the unit its uniform names, and its colour member multiplies it. */
static void
test_material(
	struct session *session)
{
	static const unsigned char white_green[4] = { 0, 255, 0, 255 };
	static const unsigned char orange_green[4] = { 0, 128, 0, 255 };
	static const unsigned char purple[4] = { 128, 0, 255, 255 };
	GLuint program;
	GLint map;
	GLint color;

	/* The program. */
	program = program_of(vertex_source, material_source, 1U);
	check("a struct with a sampler links", program != 0U);
	if (program == 0U)
		return;

	/* The names GL gives its uniforms. */
	map = glGetUniformLocation(program, "m.map");
	color = glGetUniformLocation(program, "m.color");
	check("m.map and m.color have locations", map >= 0 && color >= 0);
	check("the struct itself has none", glGetUniformLocation(program, "m") == -1);
	check("m.map is listed", uniform_listed(program, "m.map", 1));
	check("m.color is listed", uniform_listed(program, "m.color", 1));

	/* The unit chosen at run time. */
	glUseProgram(program);
	glUniform1i(map, 1);
	glUniform3f(color, 0.0f, 1.0f, 0.0f);
	check("unit 1 times green", draws(session, program, "position", white_green));
	glUniform1i(map, 0);
	check("unit 0 times green", draws(session, program, "position", orange_green));
	glUniform1i(map, 3);
	glUniform3f(color, 1.0f, 1.0f, 1.0f);
	check("unit 3 times white", draws(session, program, "position", purple));
	glDeleteProgram(program);
}

/* Both stages use one uniform: one location sets what both read. */
static void
test_both_stages(
	struct session *session)
{
	static const unsigned char green[4] = { 0, 255, 0, 255 };
	static const unsigned char dark_green[4] = { 0, 128, 0, 255 };
	GLuint program;
	GLint map;

	/* The program. */
	program = program_of(both_vertex_source, both_fragment_source, 1U);
	check("both stages' struct links", program != 0U);
	if (program == 0U)
		return;

	/* The one location. */
	map = glGetUniformLocation(program, "m.map");
	glUseProgram(program);
	glUniform3f(glGetUniformLocation(program, "m.color"), 0.0f, 1.0f, 0.0f);
	glUniform1i(map, 1);
	check("both stages read unit 1", draws(session, program, "position", green));
	glUniform1i(map, 0);
	check("both stages read unit 0", draws(session, program, "position", dark_green));
	glDeleteProgram(program);
}

/* The data members keep their values whatever samplers lie among them. */
static void
test_data(
	struct session *session)
{
	static const unsigned char pair_colour[4] = { 255, 128, 255, 255 };
	static const unsigned char purple[4] = { 128, 0, 255, 255 };
	static const GLfloat first_matrix[4] = { 8.0f, 16.0f, 32.0f, 64.0f };
	static const GLfloat second_matrix[4] = { 11.0f, 12.0f, 13.0f, 14.0f };
	GLuint program;
	GLint which;

	/* The program. */
	program = program_of(vertex_source, data_source, 1U);
	check("data among samplers links", program != 0U);
	if (program == 0U)
		return;

	/* Every value set by name. */
	glUseProgram(program);
	glUniform3f(glGetUniformLocation(program, "pair[0].a"), 0.5f, 0.25f, 0.125f);
	glUniform3f(glGetUniformLocation(program, "pair[0].b"), 1.0f, 2.0f, 4.0f);
	glUniformMatrix2fv(glGetUniformLocation(program, "pair[0].c"), 1, GL_FALSE, first_matrix);
	glUniform3f(glGetUniformLocation(program, "pair[1].a"), 3.0f, 5.0f, 6.0f);
	glUniform3f(glGetUniformLocation(program, "pair[1].b"), 7.0f, 9.0f, 10.0f);
	glUniformMatrix2fv(glGetUniformLocation(program, "pair[1].c"), 1, GL_FALSE, second_matrix);
	glUniform1f(glGetUniformLocation(program, "mid.a"), 0.5f);
	glUniform1f(glGetUniformLocation(program, "mid.b"), 0.25f);
	glUniform1f(glGetUniformLocation(program, "last"), 0.75f);
	glUniform1i(glGetUniformLocation(program, "pair[0].s"), 0);
	glUniform1i(glGetUniformLocation(program, "pair[1].s"), 2);
	glUniform1i(glGetUniformLocation(program, "mid.t.s"), 3);

	/* The samplers of the array, then the nested one. */
	which = glGetUniformLocation(program, "which");
	glUniform1i(which, 0);
	check("every member of a struct array is right", draws(session, program, "position", pair_colour));
	glUniform1i(which, 1);
	check("members around a nested struct of samplers are right", draws(session, program, "position", purple));
	check("data: no error", glGetError() == GL_NO_ERROR);
	glDeleteProgram(program);
}

/* A struct array's data at a computed subscript, in GLSL ES 3.00. */
static void
test_computed(
	struct session *session)
{
	static const unsigned char blue[4] = { 0, 0, 255, 255 };
	static const unsigned char black[4] = { 0, 0, 0, 255 };
	GLuint program;
	GLint n;

	/* The program. */
	program = program_of(vertex_source_three, computed_source, 2U);
	check("data at a computed subscript links", program != 0U);
	if (program == 0U)
		return;

	/* The second element has blue, the first nothing blue. */
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "lights[1].map"), 2);
	glUniform3f(glGetUniformLocation(program, "lights[0].color"), 1.0f, 1.0f, 0.0f);
	glUniform3f(glGetUniformLocation(program, "lights[1].color"), 0.0f, 0.0f, 1.0f);
	n = glGetUniformLocation(program, "n");
	glUniform1i(n, 1);
	check("lights[1].color", draws(session, program, "position", blue));
	glUniform1i(n, 0);
	check("lights[0].color", draws(session, program, "position", black));
	glDeleteProgram(program);
}

/* Nested members and elements have GL's names, sizes and units. */
static void
test_names(
	struct session *session)
{
	static const unsigned char blue[4] = { 0, 0, 255, 255 };
	static const unsigned char purple[4] = { 128, 0, 255, 255 };
	static const unsigned char white[4] = { 255, 255, 255, 255 };
	static const GLint units[2] = { 0, 1 };
	GLuint program;
	GLint which;

	/* The program. */
	program = program_of(vertex_source, names_source, 1U);
	check("nested samplers link", program != 0U);
	if (program == 0U)
		return;

	/* The names and their sizes; a member no code reads is not listed. */
	check("lights[1].map is listed", uniform_listed(program, "lights[1].map", 1));
	check("m.inner.map is listed", uniform_listed(program, "m.inner.map", 1));
	check("m.maps[0] is listed with its length", uniform_listed(program, "m.maps[0]", 2));
	check("lights[0].map is not listed", !uniform_listed(program, "lights[0].map", 1));
	check("an unused sampler has no location", glGetUniformLocation(program, "lights[0].map") == -1);
	check("m.maps has a location", glGetUniformLocation(program, "m.maps") >= 0);
	check("m.inner has no location", glGetUniformLocation(program, "m.inner") == -1);

	/* Each from its own unit. */
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "lights[1].map"), 2);
	glUniform3f(glGetUniformLocation(program, "lights[1].color"), 1.0f, 1.0f, 1.0f);
	glUniform1i(glGetUniformLocation(program, "m.inner.map"), 3);
	glUniform1iv(glGetUniformLocation(program, "m.maps[0]"), 2, units);
	which = glGetUniformLocation(program, "which");
	glUniform1i(which, 0);
	check("lights[1].map's unit", draws(session, program, "position", blue));
	glUniform1i(which, 1);
	check("m.inner.map's unit", draws(session, program, "position", purple));
	glUniform1i(which, 2);
	check("m.maps[1]'s unit", draws(session, program, "position", white));
	glDeleteProgram(program);
}

/* A function given a struct, a struct array or a sampler member reads the argument's samplers. */
static void
test_functions(
	struct session *session)
{
	static const struct {
		const char *name;
		unsigned char wanted[4];
	} cases[] = {
		{ "a struct argument", { 128, 0, 255, 255 } },
		{ "a struct array argument", { 0, 0, 255, 255 } },
		{ "a member array of a struct argument", { 255, 128, 0, 255 } },
		{ "an element passed on through two functions", { 0, 0, 255, 255 } },
		{ "a struct array passed on through two functions", { 255, 255, 255, 255 } },
		{ "a member of a sampler array as an argument", { 255, 255, 255, 255 } },
		{ "a sampler member as an argument", { 128, 0, 255, 255 } },
		{ "a parameter's data written does not change the uniform", { 255, 255, 0, 255 } },
	};
	static const GLint pair_units[2] = { 1, 0 };
	GLuint program;
	GLint which;
	unsigned index;

	/* The program. */
	program = program_of(vertex_source, functions_source, 1U);
	check("samplers in structs as arguments link", program != 0U);
	if (program == 0U)
		return;

	/* The units and the data. */
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "single.source"), 3);
	glUniform1i(glGetUniformLocation(program, "two[0].source"), 2);
	glUniform1i(glGetUniformLocation(program, "two[1].source"), 1);
	glUniform1iv(glGetUniformLocation(program, "pairs.both[0]"), 2, pair_units);
	glUniform1i(glGetUniformLocation(program, "tint.map"), 1);
	glUniform3f(glGetUniformLocation(program, "tint.color"), 0.0f, 1.0f, 0.0f);

	/* Each function. */
	which = glGetUniformLocation(program, "which");
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		glUniform1i(which, (GLint)index);
		check(cases[index].name, draws(session, program, "position", cases[index].wanted));
	}
	glDeleteProgram(program);
}

/* A sampler member no code reads is not a uniform, so its unit's texture of another kind refuses nothing. */
static void
test_unused(
	struct session *session)
{
	static const unsigned char blue[4] = { 0, 0, 255, 255 };
	GLuint program;

	/* The program. */
	program = program_of(vertex_source, unused_source, 1U);
	check("an unused cube map sampler member links", program != 0U);
	if (program == 0U)
		return;

	/* Only the 2D sampler is there. */
	check("m.cube is not listed", !uniform_listed(program, "m.cube", 1));
	check("m.cube has no location", glGetUniformLocation(program, "m.cube") == -1);
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "m.map"), 2);
	check("the 2D member draws", draws(session, program, "position", blue));
	check("unused: no error", glGetError() == GL_NO_ERROR);
	glDeleteProgram(program);
}

/* Each sampler two loops' subscripts, or a member array's, can name is read from its own unit. */
static void
test_choices(
	struct session *session)
{
	static const struct {
		const char *name;
		GLint room;
		GLint light;
		unsigned char wanted[4];
	} rooms[] = {
		{ "rooms[0].lights[0]", 0, 0, { 255, 128, 0, 255 } },
		{ "rooms[0].lights[1] and its tint", 0, 1, { 0, 255, 0, 255 } },
		{ "rooms[1].lights[0]", 1, 0, { 0, 0, 255, 255 } },
		{ "rooms[1].lights[1]", 1, 1, { 128, 0, 255, 255 } },
	};
	static const struct {
		const char *name;
		GLint which;
		unsigned char wanted[4];
	} members[] = {
		{ "lights[0].maps[0]", 0, { 0, 0, 255, 255 } },
		{ "lights[0].maps[1]", 1, { 128, 0, 255, 255 } },
		{ "lights[1].maps[0]", 2, { 255, 255, 255, 255 } },
		{ "lights[1].maps[1]", 3, { 255, 128, 0, 255 } },
		{ "a given lights[0].maps[0]", 4, { 0, 0, 255, 255 } },
		{ "a given lights[0].maps[1]", 5, { 128, 0, 255, 255 } },
		{ "a given lights[1].maps[0]", 6, { 255, 255, 255, 255 } },
		{ "a given lights[1].maps[1]", 7, { 255, 128, 0, 255 } },
		{ "a given lights[0]'s second map", 8, { 128, 0, 255, 255 } },
		{ "a given lights[1]'s second map", 9, { 255, 128, 0, 255 } },
		{ "lights[1].maps[0] at a computed element", 10, { 255, 255, 255, 255 } },
		{ "lights[1].maps[1] at a computed element", 11, { 255, 128, 0, 255 } },
	};
	static const GLint first_units[2] = { 2, 3 };
	static const GLint second_units[2] = { 1, 0 };
	GLuint program;
	unsigned index;

	/* Two levels of structs. */
	program = program_of(vertex_source, rooms_source, 1U);
	check("subscripts of two struct arrays link", program != 0U);
	if (program != 0U) {
		glUseProgram(program);
		glUniform1i(glGetUniformLocation(program, "rooms[0].lights[0].map"), 0);
		glUniform1i(glGetUniformLocation(program, "rooms[0].lights[1].map"), 1);
		glUniform1i(glGetUniformLocation(program, "rooms[1].lights[0].map"), 2);
		glUniform1i(glGetUniformLocation(program, "rooms[1].lights[1].map"), 3);
		glUniform3f(glGetUniformLocation(program, "rooms[0].lights[0].tint"), 1.0f, 1.0f, 1.0f);
		glUniform3f(glGetUniformLocation(program, "rooms[0].lights[1].tint"), 0.0f, 1.0f, 0.0f);
		glUniform3f(glGetUniformLocation(program, "rooms[1].lights[0].tint"), 1.0f, 1.0f, 1.0f);
		glUniform3f(glGetUniformLocation(program, "rooms[1].lights[1].tint"), 1.0f, 1.0f, 1.0f);
		for (index = 0U; index < sizeof(rooms) / sizeof(rooms[0]); index++) {
			glUniform1i(glGetUniformLocation(program, "room"), rooms[index].room);
			glUniform1i(glGetUniformLocation(program, "light"), rooms[index].light);
			check(rooms[index].name, draws(session, program, "position", rooms[index].wanted));
		}
		glDeleteProgram(program);
	}

	/* Member arrays. */
	program = program_of(vertex_source, members_source, 1U);
	check("subscripts of member arrays link", program != 0U);
	if (program == 0U)
		return;
	glUseProgram(program);
	glUniform1iv(glGetUniformLocation(program, "lights[0].maps[0]"), 2, first_units);
	glUniform1iv(glGetUniformLocation(program, "lights[1].maps[0]"), 2, second_units);
	for (index = 0U; index < sizeof(members) / sizeof(members[0]); index++) {
		glUniform1i(glGetUniformLocation(program, "which"), members[index].which);
		check(members[index].name, draws(session, program, "position", members[index].wanted));
	}
	glDeleteProgram(program);
}

/* A function reads the sampler named when it was called, whatever its argument's subscript becomes. */
static void
test_choice_arguments(
	struct session *session)
{
	static const struct {
		const char *name;
		GLint form;
		GLint which;
		unsigned char wanted[4];
	} cases[] = {
		{ "a struct given by lights[0]", 0, 0, { 255, 0, 0, 255 } },
		{ "a struct given by lights[1]", 0, 1, { 0, 0, 255, 255 } },
		{ "a struct passed on by lights[0]", 1, 0, { 255, 0, 0, 255 } },
		{ "a struct passed on by lights[1]", 1, 1, { 0, 0, 255, 255 } },
		{ "a sampler given by lights[0]", 2, 0, { 255, 255, 255, 255 } },
		{ "a sampler given by lights[1]", 2, 1, { 0, 0, 255, 255 } },
	};
	GLuint program;
	unsigned index;

	/* The program. */
	program = program_of(vertex_source_desktop, arguments_source, 0U);
	check("computed arguments link", program != 0U);
	if (program == 0U)
		return;

	/* White tinted red, and blue. */
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "lights[0].map"), 1);
	glUniform1i(glGetUniformLocation(program, "lights[1].map"), 2);
	glUniform3f(glGetUniformLocation(program, "lights[0].tint"), 1.0f, 0.0f, 0.0f);
	glUniform3f(glGetUniformLocation(program, "lights[1].tint"), 1.0f, 1.0f, 1.0f);
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		glUniform1i(glGetUniformLocation(program, "form"), cases[index].form);
		glUniform1i(glGetUniformLocation(program, "which"), cases[index].which);
		check(cases[index].name, draws(session, program, "position", cases[index].wanted));
	}
	glDeleteProgram(program);
}

/* Desktop subscripts outside the arrays give zero, and a subscript with a side effect runs once. */
static void
test_outside(
	struct session *session)
{
	static const struct {
		const char *name;
		GLint room;
		GLint light;
		unsigned char wanted[4];
	} cases[] = {
		{ "the last room's last light", 1, 1, { 128, 0, 255, 255 } },
		{ "a light past the end reads none", 0, 2, { 0, 0, 0, 255 } },
		{ "a room past the end reads none", 2, 0, { 0, 0, 0, 255 } },
		{ "a negative light reads none", 1, -1, { 0, 0, 0, 255 } },
		{ "a negative room reads none", -1, 0, { 0, 0, 0, 255 } },
	};
	static const unsigned char first[4] = { 255, 255, 64, 255 };
	static const unsigned char second[4] = { 0, 0, 64, 255 };
	GLuint program;
	unsigned index;

	/* Outside the arrays. */
	program = program_of(vertex_source_desktop, outside_source, 0U);
	check("desktop subscripts of struct arrays link", program != 0U);
	if (program != 0U) {
		glUseProgram(program);
		glUniform1i(glGetUniformLocation(program, "rooms[0].lights[0].map"), 0);
		glUniform1i(glGetUniformLocation(program, "rooms[0].lights[1].map"), 1);
		glUniform1i(glGetUniformLocation(program, "rooms[1].lights[0].map"), 2);
		glUniform1i(glGetUniformLocation(program, "rooms[1].lights[1].map"), 3);
		for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
			glUniform1i(glGetUniformLocation(program, "room"), cases[index].room);
			glUniform1i(glGetUniformLocation(program, "light"), cases[index].light);
			check(cases[index].name, draws(session, program, "position", cases[index].wanted));
		}
		glDeleteProgram(program);
	}

	/* The subscript's increment. */
	program = program_of(vertex_source_desktop, effect_source, 0U);
	check("a subscript with a side effect links", program != 0U);
	if (program == 0U)
		return;
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "lights[0].map"), 1);
	glUniform1i(glGetUniformLocation(program, "lights[1].map"), 2);
	glUniform1i(glGetUniformLocation(program, "start"), 0);
	check("lights[n++] reads the first once", draws(session, program, "position", first));
	glUniform1i(glGetUniformLocation(program, "start"), 1);
	check("lights[n++] reads the second once", draws(session, program, "position", second));
	glDeleteProgram(program);
}
