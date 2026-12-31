/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the values a shader leaves behind when it writes through a
 * swizzle of a swizzle, a subscript of a swizzle, or an out argument that is
 * one of them.  A write the compiler loses gives no error, only a wrong
 * picture, so every form is run on every kind of place that can be written,
 * and the vector is read back.  A continue inside a switch, which leaves two
 * constructs at once, is read back the same way.
 *
 * It runs through libEGL and libGLESv2 on the host's Vulkan (lavapipe).
 * Linked with another OpenGL ES and run with the argument "reference", it
 * runs what is not a web page's on that one, which shows that the values
 * wanted here are the language's and not this compiler's.  (Mesa 25.0 itself
 * loses the swizzle under a subscript of a buffer's or a shared vector:
 * those lines fail there, and glslang agrees with the values here.)
 */

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The side of the framebuffer object drawn into. */
#define SIDE		4

/* Room for a shader's source, and for one line of it. */
#define SOURCE_ROOM	(256U * 1024U)
#define LINE_ROOM	2048U

/* The else-ifs of the long chain. */
#define CHAIN_LENGTH	300U

/* Which language a shader is written in, and how it is compiled. */
#define ES100		0x01U
#define WEB100		0x02U
#define ES300		0x04U
#define WEB300		0x08U
#define ES310		0x10U
#define ANY_LANGUAGE	0x1fU
#define NEW_LANGUAGE	(ES300 | WEB300 | ES310)

/* Which stage runs the writes. */
#define VERTEX		0x01U
#define FRAGMENT	0x02U
#define COMPUTE		0x04U
#define ANY_STAGE	0x07U

/* What a form needs of a place: a computed subscript of its own, and the place named more than once. */
#define COMPUTED	0x01U
#define REPEATED	0x02U

/*
 * One kind of vec4 that can be written.
 *
 * The place starts as (1, 2, 3, 4) and what is around it as (20, 21, 22, 23).
 * "written" names it where a form writes and "read" where the test reads it
 * back; they differ when naming it has a side effect.  "around" is false when
 * the write changed anything else.
 */
struct place {
	const char *name;
	unsigned languages;
	unsigned stages;
	unsigned flags;
	const char *globals;
	const char *start;
	const char *written;
	const char *read;
	const char *around;
};

/* One way to write a part of a vec4: "@" is the place, and t takes the value the expression has. */
struct form {
	const char *text;
	unsigned languages;
	unsigned flags;
	unsigned char wanted[4];
	unsigned char value;
};

/* One body of its own, which leaves its answer in the global "answer", and the functions it calls ("" for none). */
struct body {
	const char *functions;
	const char *text;
	unsigned languages;
	unsigned flags;
	unsigned char wanted[4];
};

/* The places.  A computed subscript of a variable is not in WebGL 1.0's language. */
static const struct place places[] = {
	{ "a local", ANY_LANGUAGE, ANY_STAGE, 0U, "", "vec4 v = START;", "v", "v", "true" },
	{ "a global", ANY_LANGUAGE, ANY_STAGE, 0U, "vec4 g;\n", "g = START;", "g", "g", "true" },
	{ "an inout parameter", ANY_LANGUAGE, ANY_STAGE, 0U, "", NULL, "v", "q", "true" },
	{ "an element", ANY_LANGUAGE, ANY_STAGE, 0U, "",
	  "vec4 a[3]; a[0] = OTHER; a[1] = START; a[2] = OTHER;", "a[1]", "a[1]", "a[0] == OTHER && a[2] == OTHER" },
	{ "a computed element", ANY_LANGUAGE, ANY_STAGE, COMPUTED, "",
	  "vec4 a[3]; a[0] = OTHER; a[1] = START; a[2] = OTHER;", "a[one]", "a[1]", "a[0] == OTHER && a[2] == OTHER" },
	{ "an element stepped to", ANY_LANGUAGE, ANY_STAGE, COMPUTED | REPEATED, "",
	  "vec4 a[3]; a[0] = OTHER; a[1] = START; a[2] = OTHER; int k = one;", "a[k++]", "a[1]",
	  "k == 2 && a[0] == OTHER && a[2] == OTHER" },
	{ "a struct's member", ANY_LANGUAGE, ANY_STAGE, COMPUTED, "",
	  "outer s; s.f = 5.0; s.v = OTHER; s.a[0].v = OTHER; s.a[1].v = START; s.a[1].f = 6.0; s.a[2].v = OTHER;",
	  "s.a[one].v", "s.a[1].v",
	  "s.f == 5.0 && s.v == OTHER && s.a[0].v == OTHER && s.a[1].f == 6.0 && s.a[2].v == OTHER" },
	{ "a column", ANY_LANGUAGE, ANY_STAGE, 0U, "", "mat4 m = mat4(OTHER, START, OTHER, OTHER);", "m[1]", "m[1]",
	  "m[0] == OTHER && m[2] == OTHER && m[3] == OTHER" },
	{ "a computed column", ANY_LANGUAGE, ANY_STAGE, COMPUTED, "", "mat4 m = mat4(OTHER, START, OTHER, OTHER);", "m[one]", "m[1]",
	  "m[0] == OTHER && m[2] == OTHER && m[3] == OTHER" },
	{ "a column of an element", ANY_LANGUAGE, ANY_STAGE, COMPUTED, "",
	  "mat4 m[2]; m[0] = mat4(OTHER, OTHER, OTHER, OTHER); m[1] = mat4(OTHER, OTHER, START, OTHER);", "m[one][two]", "m[1][2]",
	  "m[0][2] == OTHER && m[1][1] == OTHER && m[1][3] == OTHER" },
	{ "gl_FragColor", ES100 | WEB100, FRAGMENT, 0U, "", "gl_FragColor = START;", "gl_FragColor", "gl_FragColor", "true" },
	{ "a fragment output", ES300 | WEB300, FRAGMENT, 0U, "", "colour = START;", "colour", "colour", "true" },
	{ "gl_Position", ES100 | WEB100 | ES300 | WEB300, VERTEX, 0U, "", "gl_Position = START;", "gl_Position", "gl_Position", "true" },
	{ "a vertex output", ES100 | WEB100 | ES300 | WEB300, VERTEX, 0U, "", "made = START;", "made", "made", "true" },
	{ "a buffer's vector", ES310, COMPUTE, 0U, "", "b = START;", "b", "b", "true" },
	{ "a buffer's element", ES310, COMPUTE, COMPUTED, "",
	  "list[0] = OTHER; list[1] = START; list[2] = OTHER;", "list[one]", "list[1]", "list[0] == OTHER && list[2] == OTHER" },
	{ "a buffer's column", ES310, COMPUTE, COMPUTED, "", "columns = mat4(OTHER, START, OTHER, OTHER);", "columns[one]", "columns[1]",
	  "columns[0] == OTHER && columns[2] == OTHER" },
	{ "a named buffer's struct", ES310, COMPUTE, COMPUTED, "",
	  "held.s.f = 5.0; held.s.a[1].v = START; held.s.a[2].v = OTHER;", "held.s.a[one].v", "held.s.a[1].v",
	  "held.s.f == 5.0 && held.s.a[2].v == OTHER" },
	{ "a shared vector", ES310, COMPUTE, 0U, "shared vec4 w;\n", "w = START;", "w", "w", "true" },
	{ "a shared column", ES310, COMPUTE, COMPUTED, "shared mat4 w;\n", "w = mat4(OTHER, START, OTHER, OTHER);", "w[one]", "w[1]",
	  "w[0] == OTHER && w[2] == OTHER" },
};

/* The forms.  one is 1, two is 2 and u is 9 when the shader runs. */
static const struct form forms[] = {
	{ "@.x = u;", ANY_LANGUAGE, 0U, { 9, 2, 3, 4 }, 0 },
	{ "@.xyz.x = u;", ANY_LANGUAGE, 0U, { 9, 2, 3, 4 }, 0 },
	{ "@.zyx.x = u;", ANY_LANGUAGE, 0U, { 1, 2, 9, 4 }, 0 },
	{ "@.yz.x = u;", ANY_LANGUAGE, 0U, { 1, 9, 3, 4 }, 0 },
	{ "@.bgr.st.y = u;", ANY_LANGUAGE, 0U, { 1, 9, 3, 4 }, 0 },
	{ "@.wzyx.yzw.zx = vec2(7.0, 8.0);", ANY_LANGUAGE, 0U, { 7, 2, 8, 4 }, 0 },
	{ "@.wzyx.wzyx = vec4(5.0, 6.0, 7.0, 8.0);", ANY_LANGUAGE, 0U, { 5, 6, 7, 8 }, 0 },
	{ "t = (@.zyx.x = u);", ANY_LANGUAGE, 0U, { 1, 2, 9, 4 }, 9 },
	{ "@.zyx.xy *= vec2(2.0, 4.0);", ANY_LANGUAGE, 0U, { 1, 8, 6, 4 }, 0 },
	{ "@.wzyx.xy.x -= 1.0;", ANY_LANGUAGE, 0U, { 1, 2, 3, 3 }, 0 },
	{ "t = (@.wzyx.yx.y /= 2.0);", ANY_LANGUAGE, 0U, { 1, 2, 3, 2 }, 2 },
	{ "@[0] = u;", ANY_LANGUAGE, 0U, { 9, 2, 3, 4 }, 0 },
	{ "@.zyx[0] = u;", ANY_LANGUAGE, 0U, { 1, 2, 9, 4 }, 0 },
	{ "@.xy[1] += u;", ANY_LANGUAGE, 0U, { 1, 11, 3, 4 }, 0 },
	{ "@.wzyx.zyx[2] = u;", ANY_LANGUAGE, 0U, { 1, 2, 3, 9 }, 0 },
	{ "@[one] = u;", ANY_LANGUAGE, COMPUTED, { 1, 9, 3, 4 }, 0 },
	{ "@[two] += u;", ANY_LANGUAGE, COMPUTED, { 1, 2, 12, 4 }, 0 },
	{ "@.zyx[two] = u;", ANY_LANGUAGE, COMPUTED, { 9, 2, 3, 4 }, 0 },
	{ "@.zy[one] *= u;", ANY_LANGUAGE, COMPUTED, { 1, 18, 3, 4 }, 0 },
	{ "@.zyx.yx[one] = u;", ANY_LANGUAGE, COMPUTED, { 1, 2, 9, 4 }, 0 },
	{ "t = (@.zyx[one] -= 1.0);", ANY_LANGUAGE, COMPUTED, { 1, 1, 3, 4 }, 1 },
	{ "for (int i = 0; i < 3; i++) @.zyx[i] = float(i) + 5.0;", ANY_LANGUAGE, REPEATED, { 7, 6, 5, 4 }, 0 },
	{ "t = @.zyx.x++;", ANY_LANGUAGE, 0U, { 1, 2, 4, 4 }, 3 },
	{ "t = ++@.zyx.x;", ANY_LANGUAGE, 0U, { 1, 2, 4, 4 }, 4 },
	{ "t = @.wzyx.yx.y--;", ANY_LANGUAGE, 0U, { 1, 2, 3, 3 }, 4 },
	{ "t = (--@.wzyx.zyx).z;", ANY_LANGUAGE, 0U, { 1, 1, 2, 3 }, 3 },
	{ "t = (@.zyx.zy++).y;", ANY_LANGUAGE, 0U, { 2, 3, 3, 4 }, 2 },
	{ "t = @.zyx[one]++;", ANY_LANGUAGE, COMPUTED, { 1, 3, 3, 4 }, 2 },
	{ "t = --@.zyx[one];", ANY_LANGUAGE, COMPUTED, { 1, 1, 3, 4 }, 1 },
	{ "put(@.zyx.x);", ANY_LANGUAGE, 0U, { 1, 2, 9, 4 }, 0 },
	{ "put(@.zyx[1]);", ANY_LANGUAGE, 0U, { 1, 9, 3, 4 }, 0 },
	{ "put(@.zyx[two]);", ANY_LANGUAGE, COMPUTED, { 9, 2, 3, 4 }, 0 },
	{ "putpair(@.wzyx.xy);", ANY_LANGUAGE, 0U, { 1, 2, 8, 7 }, 0 },
	{ "add(@.zyx.x);", ANY_LANGUAGE, 0U, { 1, 2, 8, 4 }, 0 },
	{ "add(@.zyx[one]);", ANY_LANGUAGE, COMPUTED, { 1, 7, 3, 4 }, 0 },
	{ "addpair(@.zyx.zx);", ANY_LANGUAGE, 0U, { 6, 2, 9, 4 }, 0 },
	{ "t = 10.0 * modf(5.5, @.zyx.x);", NEW_LANGUAGE, 0U, { 1, 2, 5, 4 }, 5 },
	{ "t = 10.0 * modf(5.5, @.zyx[one]);", NEW_LANGUAGE, COMPUTED, { 1, 5, 3, 4 }, 5 },
	{ "t = @.wzyx.yx.x;", ANY_LANGUAGE, 0U, { 1, 2, 3, 4 }, 3 },
	{ "t = @.wzy[two];", ANY_LANGUAGE, COMPUTED, { 1, 2, 3, 4 }, 2 },
	{ "t = (@.wzyx + 0.0).zyx.zy.x;", ANY_LANGUAGE, 0U, { 1, 2, 3, 4 }, 4 },
};

/* The bodies: other types, several writes in one expression, constants, and jumps. */
static const struct body bodies[] = {
	{ "", "vec4 v = START; v.xy.x = 5.0, v.zy.y = 6.0; answer = v;", ANY_LANGUAGE, 0U, { 5, 6, 3, 4 } },
	{ "", "vec4 v = START; v.zyx.x = v.wz.x = u; answer = v;", ANY_LANGUAGE, 0U, { 1, 2, 9, 9 } },
	{ "", "vec4 v = START; v.xy.x = (v.xy.y = 7.0) + 1.0; answer = v;", ANY_LANGUAGE, 0U, { 8, 7, 3, 4 } },
	{ "", "vec4 v = START; v.zyx.xy = v.xy; answer = v;", ANY_LANGUAGE, 0U, { 1, 2, 1, 4 } },
	{ "", "vec4 v = START; swap(v.xy.x, v.wz.x); answer = v;", ANY_LANGUAGE, 0U, { 4, 2, 3, 1 } },
	{ "", "vec4 v = START; v = v.wzyx.yxwz; answer = v;", ANY_LANGUAGE, 0U, { 3, 4, 1, 2 } },
	{ "", "vec4 v = START; if (v.zyx.x++ > 3.5) v.xy.x = 9.0; answer = v;", ANY_LANGUAGE, 0U, { 1, 2, 4, 4 } },
	{ "", "vec4 v = START; v.xy.x = one == 1 ? v.zyx.x++ : 0.0; answer = v;", ANY_LANGUAGE, 0U, { 3, 2, 4, 4 } },
	{ "", "ivec4 v = ivec4(1, 2, 3, 4); v.zyx.x += 7; v.xy.x--; answer = vec4(v);", ANY_LANGUAGE, 0U, { 0, 2, 10, 4 } },
	{ "", "ivec4 v = ivec4(1, 2, 3, 4); v.zyx.x <<= 2; v.wzyx[one] %= 5; answer = vec4(v);", NEW_LANGUAGE, COMPUTED, { 1, 2, 2, 4 } },
	{ "", "uvec3 v = uvec3(1u, 2u, 3u); v.zy.y |= 8u; answer = vec4(v, 0.0);", NEW_LANGUAGE, 0U, { 1, 10, 3, 0 } },
	{ "", "bvec4 v = bvec4(false); v.wzy.y = true; answer = vec4(v);", ANY_LANGUAGE, 0U, { 0, 0, 1, 0 } },
	{ "", "bvec4 v = bvec4(false); v.zyx[one] = true; answer = vec4(v);", ANY_LANGUAGE, COMPUTED, { 0, 1, 0, 0 } },
	{ "", "mat3 m = mat3(1.0); m[1].yz.x = 5.0; m[2].zyx.zy += vec2(7.0, 8.0); answer = vec4(m[1].xy, m[2].xy);", ANY_LANGUAGE, 0U,
	  { 0, 5, 7, 8 } },
	{ "", "mat2 m = mat2(1.0, 2.0, 3.0, 4.0); m[one].yx[one] = u; answer = vec4(m[0], m[1]);", ANY_LANGUAGE, COMPUTED, { 1, 2, 9, 4 } },
	{ "", "const vec4 c = vec4(1.0, 2.0, 3.0, 4.0); answer = vec4(c.wzyx.yx.x, c.zyx[1], c.wzyx.zyx.zy);", ANY_LANGUAGE, 0U, { 3, 2, 4, 3 } },
	{ "", "answer = vec4(chained(17.0), chained(280.0), chained(1000.0), 0.0);", ANY_LANGUAGE, 0U, { 17, 24, 99, 0 } },
	/* A continue inside a switch, which skips what is left of the loop's body and nothing else. */
	{ "", "int s = 0; for (int i = 0; i < 5; i++) { switch (i * one) { case 1: continue; case 3: s += 10; continue; default: s += 1; } s += 20; }"
	  " answer = vec4(float(s), 0.0, 0.0, 0.0);", NEW_LANGUAGE, 0U, { 73, 0, 0, 0 } },
	{ "", "int s = 0; int i = 0; while (i < 6) { i++; switch (i * one) { case 1: case 2: s += 1; case 3: if (i == two) continue; s += 10; break;"
	  " case 4: { continue; } } s += 30; } answer = vec4(float(s), float(i), 0.0, 0.0);", NEW_LANGUAGE, 0U, { 142, 6, 0, 0 } },
	{ "", "int s = 0; int i = 0; do { i++; switch (i * one) { case 2: s += 1; continue; case 9: s += 100; } s += 5; } while (i < 4);"
	  " answer = vec4(float(s), float(i), 0.0, 0.0);", NEW_LANGUAGE, 0U, { 16, 4, 0, 0 } },
	{ "", "ivec3 s = ivec3(0); for (int i = 0; i < 4; i++) { switch (one) { case 1: switch (i * one) { case 1: continue; case 2: break; default: s.x++; }"
	  " s.y++; break; default: s.y += 50; } s.z++; } answer = vec4(vec3(s), 0.0);", NEW_LANGUAGE, 0U, { 2, 3, 3, 0 } },
	{ "", "ivec2 s = ivec2(0); for (int i = 0; i < 3; i++) { switch (one) { case 1: for (int k = 0; k < 4; k++) { switch (k * one) { case 2: continue; }"
	  " s.x++; } s.y++; } } answer = vec4(vec2(s), 0.0, 0.0);", NEW_LANGUAGE, 0U, { 9, 3, 0, 0 } },
	{ "int picked(int n) { int s = 0; for (int i = 0; i < 9; i++) { switch (i * one) { case 1: continue; case 4: if (n == one) return s; default: s += 1; }"
	  " s += 10; } return s + 100; }\n",
	  "answer = vec4(float(picked(one)), float(picked(two)), 0.0, 0.0);", NEW_LANGUAGE, 0U, { 33, 188, 0, 0 } },
};

/* How many cases failed. */
static unsigned failures;

/* How many cases ran. */
static unsigned cases;

/* Set when the library is another OpenGL ES: only what is not a web page's runs. */
static int reference;

/* glCompileWebShaderZEDBSD, as eglGetProcAddress gives it (NULL for another OpenGL ES). */
static PFNGLCOMPILEWEBSHADERZEDBSDPROC compile_web;

static int session_open(void);
static void run_place(const struct place *place, unsigned language, unsigned stage);
static void run_bodies(unsigned language, unsigned stage);
static int form_runs(const struct place *place, const struct form *form, unsigned language);
static void append(char *source, const char *text);
static void append_replaced(char *source, const char *text, const char *place);
static void append_head(char *source, unsigned language, unsigned stage);
static void append_chain(char *source);
static void append_tail(char *source, unsigned language, unsigned stage);
static GLuint program_make(char *source, unsigned language, unsigned stage);
static GLuint shader_make(GLenum type, const char *source, unsigned language);
static int answer_read(GLuint program, unsigned stage, unsigned which, unsigned what, unsigned char answer[4]);
static void report(const char *place, const char *form, unsigned language, unsigned stage, int ran, const unsigned char *wanted, const unsigned char *got);

/*
 * Runs every form on every place in every language and stage it is in.
 * With "reference" as the argument the library is another OpenGL ES.
 */
int
main(
	int argc,
	char **argv)
{
	static const unsigned stages[] = { VERTEX, FRAGMENT, COMPUTE };
	size_t place;
	size_t stage;
	unsigned language;
	int differs;
	int status;

	/* Whose library it is. */
	if (argc > 1) {
		differs = strcmp(argv[1], "reference");
		if (differs == 0)
			reference = 1;
	}

	/* The context, and the web page's compile. */
	status = session_open();
	if (status != 0) {
		printf("the context: FAIL\n");
		return 1;
	}
	if (!reference) {
		compile_web = (PFNGLCOMPILEWEBSHADERZEDBSDPROC)eglGetProcAddress("glCompileWebShaderZEDBSD");
		if (compile_web == NULL) {
			printf("eglGetProcAddress finds glCompileWebShaderZEDBSD: FAIL\n");
			return 1;
		}
	}

	/* Each language in each stage. */
	for (language = ES100; language <= ES310; language <<= 1) {
		if (reference && (language & (WEB100 | WEB300)) != 0U)
			continue;
		for (stage = 0U; stage < sizeof(stages) / sizeof(stages[0]); stage++) {
			if ((language == ES310) != (stages[stage] == COMPUTE))
				continue;
			for (place = 0U; place < sizeof(places) / sizeof(places[0]); place++)
				run_place(&places[place], language, stages[stage]);
			run_bodies(language, stages[stage]);
		}
	}

	/* A case that failed fails the run. */
	printf("%u cases, %u failed\n", cases, failures);
	if (failures != 0U || cases == 0U)
		return 1;

	/* Succeeded: every write was there. */
	return 0;
}

/* Makes a surfaceless OpenGL ES 3 context current, with a SIDE x SIDE framebuffer object.  Returns 0 or -1. */
static int
session_open(void)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE
	};
	static const EGLint surface_attributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	static const EGLint context_attributes[] = {
		EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE
	};
	EGLDisplay display;
	EGLContext context;
	EGLSurface surface;
	EGLConfig config;
	EGLBoolean ok;
	EGLint count;
	GLuint texture;
	GLuint framebuffer;
	GLenum complete;

	/* The display and its config. */
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (display == EGL_NO_DISPLAY)
		return -1;
	ok = eglInitialize(display, NULL, NULL);
	if (ok != EGL_TRUE)
		return -1;
	count = 0;
	ok = eglChooseConfig(display, config_attributes, &config, 1, &count);
	if (ok != EGL_TRUE || count != 1)
		return -1;

	/* The context, current on this thread. */
	(void)eglBindAPI(EGL_OPENGL_ES_API);
	surface = eglCreatePbufferSurface(display, config, surface_attributes);
	context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT)
		return -1;
	ok = eglMakeCurrent(display, surface, surface, context);
	if (ok != EGL_TRUE)
		return -1;
	printf("renderer: %s\n", (const char *)glGetString(GL_RENDERER));

	/* What is drawn into. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIDE, SIDE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (complete != GL_FRAMEBUFFER_COMPLETE)
		return -1;
	glViewport(0, 0, SIDE, SIDE);

	/* Succeeded: the context draws. */
	return 0;
}

/* Runs every form on one place, in one language and stage: one program, the form chosen by a uniform. */
static void
run_place(
	const struct place *place,
	unsigned language,
	unsigned stage)
{
	static char source[SOURCE_ROOM];
	char line[LINE_ROOM];
	unsigned char answer[4];
	unsigned char value[4];
	unsigned char wanted[4];
	GLuint program;
	size_t index;
	int around;
	int ran;
	int runs;

	/* A place the language or the stage does not have. */
	if ((place->languages & language) == 0U || (place->stages & stage) == 0U)
		return;
	if (language == WEB100 && (place->flags & COMPUTED) != 0U)
		return;

	/* A function for each form; an inout parameter's is written by a second one. */
	append_head(source, language, stage);
	append(source, place->globals);
	for (index = 0U; index < sizeof(forms) / sizeof(forms[0]); index++) {
		runs = form_runs(place, &forms[index], language);
		if (!runs)
			continue;
		if (place->start == NULL) {
			snprintf(line, sizeof(line), "void body%u(inout vec4 v, inout float t) { ", (unsigned)index);
			append(source, line);
			append_replaced(source, forms[index].text, place->written);
			snprintf(line, sizeof(line), " }\nvoid run%u() { float t = 0.0; vec4 q = START; body%u(q, t); ",
				 (unsigned)index, (unsigned)index);
			append(source, line);
		} else {
			snprintf(line, sizeof(line), "void run%u() { float t = 0.0; %s ", (unsigned)index, place->start);
			append(source, line);
			append_replaced(source, forms[index].text, place->written);
		}
		snprintf(line, sizeof(line), " answer = %s; told = vec4(t, (%s) ? 1.0 : 0.0, 0.0, 0.0); }\n", place->read, place->around);
		append(source, line);
	}

	/* main runs the one asked for. */
	append(source, "void run() {\n");
	for (index = 0U; index < sizeof(forms) / sizeof(forms[0]); index++) {
		runs = form_runs(place, &forms[index], language);
		if (!runs)
			continue;
		snprintf(line, sizeof(line), "if (which == %u) run%u();\n", (unsigned)index, (unsigned)index);
		append(source, line);
	}
	append(source, "}\n");
	append_tail(source, language, stage);
	program = program_make(source, language, stage);

	/* Each form's vector, its expression's value, and what is around the place. */
	for (index = 0U; index < sizeof(forms) / sizeof(forms[0]); index++) {
		runs = form_runs(place, &forms[index], language);
		if (!runs)
			continue;
		memset(answer, 0, sizeof(answer));
		memset(value, 0, sizeof(value));
		ran = answer_read(program, stage, (unsigned)index, 0U, answer);
		if (ran)
			ran = answer_read(program, stage, (unsigned)index, 1U, value);
		report(place->name, forms[index].text, language, stage, ran, forms[index].wanted, answer);
		memset(wanted, 0, sizeof(wanted));
		wanted[0] = forms[index].value;
		wanted[1] = 1U;
		around = memcmp(wanted, value, sizeof(wanted));
		if (ran && around != 0)
			report("the value and what is around", forms[index].text, language, stage, ran, wanted, value);
	}
	glDeleteProgram(program);
}

/* Runs the bodies in one language and stage: one program each. */
static void
run_bodies(
	unsigned language,
	unsigned stage)
{
	static char source[SOURCE_ROOM];
	unsigned char answer[4];
	GLuint program;
	size_t index;
	int ran;

	/* Each body the language has. */
	for (index = 0U; index < sizeof(bodies) / sizeof(bodies[0]); index++) {
		if ((bodies[index].languages & language) == 0U)
			continue;
		if (language == WEB100 && (bodies[index].flags & COMPUTED) != 0U)
			continue;
		append_head(source, language, stage);
		append_chain(source);
		append(source, bodies[index].functions);
		append(source, "void run() { ");
		append(source, bodies[index].text);
		append(source, " }\n");
		append_tail(source, language, stage);
		program = program_make(source, language, stage);
		memset(answer, 0, sizeof(answer));
		ran = answer_read(program, stage, 0U, 0U, answer);
		report("a body", bodies[index].text, language, stage, ran, bodies[index].wanted, answer);
		glDeleteProgram(program);
	}
}

/* Reports whether a form is run on a place in a language. */
static int
form_runs(
	const struct place *place,
	const struct form *form,
	unsigned language)
{
	/* Not in the language. */
	if ((form->languages & language) == 0U)
		return 0;

	/* WebGL 1.0's language takes no subscript of a variable computed from a uniform. */
	if (language == WEB100 && (form->flags & COMPUTED) != 0U)
		return 0;

	/* A place whose name has a side effect is named once. */
	if ((place->flags & REPEATED) != 0U && (form->flags & REPEATED) != 0U)
		return 0;

	/* Succeeded: run. */
	return 1;
}

/* Appends text to a source; a source too long ends the test. */
static void
append(
	char *source,
	const char *text)
{
	size_t used;
	size_t length;

	/* The room left. */
	used = strlen(source);
	length = strlen(text);
	if (used + length + 1U > SOURCE_ROOM) {
		printf("the source is longer than its room: FAIL\n");
		exit(1);
	}
	memcpy(source + used, text, length + 1U);
}

/* Appends text to a source with the place written for each "@". */
static void
append_replaced(
	char *source,
	const char *text,
	const char *place)
{
	char one[2];
	const char *at;

	/* A character at a time. */
	one[1] = '\0';
	for (at = text; *at != '\0'; at++) {
		if (*at == '@') {
			append(source, place);
			continue;
		}
		one[0] = *at;
		append(source, one);
	}
}

/* Starts a source: the version, the uniforms, the outputs, the structs and the functions the forms call. */
static void
append_head(
	char *source,
	unsigned language,
	unsigned stage)
{
	/* The version and the precisions. */
	source[0] = '\0';
	if ((language & (ES300 | WEB300)) != 0U)
		append(source, "#version 300 es\n");
	if (language == ES310)
		append(source, "#version 310 es\nlayout(local_size_x = 1) in;\n");
	append(source, "precision highp float;\nprecision highp int;\n");
	append(source, "#define START vec4(1.0, 2.0, 3.0, 4.0)\n#define OTHER vec4(20.0, 21.0, 22.0, 23.0)\n");

	/* What the test sets, and where the answers go. */
	append(source, "uniform int one;\nuniform int two;\nuniform int which;\nuniform int what;\nuniform float u;\n");
	append(source, "vec4 answer;\nvec4 told;\n");
	append(source, "struct inner { vec4 v; float f; };\nstruct outer { float f; inner a[3]; vec4 v; };\n");

	/* The stage's outputs. */
	if (stage == VERTEX && (language & (ES100 | WEB100)) != 0U)
		append(source, "attribute vec2 position;\nvarying vec4 made;\n");
	if (stage == VERTEX && (language & (ES300 | WEB300)) != 0U)
		append(source, "in vec2 position;\nout vec4 made;\n");
	if (stage == FRAGMENT && (language & (ES300 | WEB300)) != 0U)
		append(source, "out vec4 colour;\n");
	if (stage == COMPUTE) {
		append(source, "layout(std430, binding = 0) buffer Result { vec4 result; };\n");
		append(source, "layout(std430, binding = 1) buffer Place { float pad; vec4 b; vec4 list[3]; mat4 columns; };\n");
		append(source, "layout(std430, binding = 2) buffer Held { float pad; outer s; } held;\n");
	}

	/* The functions that write their arguments. */
	append(source, "void put(out float x) { x = 9.0; }\nvoid putpair(out vec2 x) { x = vec2(7.0, 8.0); }\n");
	append(source, "void add(inout float x) { x += 5.0; }\nvoid addpair(inout vec2 x) { x += vec2(5.0, 6.0); }\n");
	append(source, "void swap(inout float x, inout float y) { float z = x; x = y; y = z; }\n");
}

/*
 * Appends chained(x): CHAIN_LENGTH else-ifs, of which the last returns 24
 * from inside the chain, and 99 after it for an x no condition takes.
 */
static void
append_chain(
	char *source)
{
	char line[LINE_ROOM];
	unsigned index;

	/* The chain; only its last branch returns. */
	append(source, "float chained(float x) {\nfloat y = 99.0;\nif (x < 0.5) y = 0.0;\n");
	for (index = 1U; index < CHAIN_LENGTH; index++) {
		if (index == 280U) {
			append(source, "else if (x < 280.5) return 24.0;\n");
			continue;
		}
		snprintf(line, sizeof(line), "else if (x < %u.5) y = %u.0;\n", index, index);
		append(source, line);
	}
	append(source, "y += 1.0;\nreturn y - 1.0;\n}\n");
}

/* Ends a source: main runs the form and gives the answer asked for. */
static void
append_tail(
	char *source,
	unsigned language,
	unsigned stage)
{
	/* The answers, 0 unless a form gives them. */
	append(source, "void main() {\nanswer = vec4(0.0);\ntold = vec4(0.0);\nrun();\nif (what == 1) answer = told;\n");

	/* A buffer takes it whole, a colour a byte a component. */
	if (stage == COMPUTE) {
		append(source, "result = answer;\n");
	} else if (stage == VERTEX) {
		append(source, "made = answer / 255.0;\ngl_Position = vec4(position, 0.0, 1.0);\n");
	} else if ((language & (ES100 | WEB100)) != 0U) {
		append(source, "gl_FragColor = answer / 255.0;\n");
	} else {
		append(source, "colour = answer / 255.0;\n");
	}
	append(source, "}\n");
}

/* Compiles and links a source with the stage that goes with it.  Returns the program, or 0 after saying why. */
static GLuint
program_make(
	char *source,
	unsigned language,
	unsigned stage)
{
	static const char *const old_vertex = "attribute vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
	static const char *const old_fragment = "precision highp float;\nvarying vec4 made;\nvoid main() { gl_FragColor = made; }\n";
	static const char *const new_vertex =
		"#version 300 es\nin vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n";
	static const char *const new_fragment =
		"#version 300 es\nprecision highp float;\nin vec4 made;\nout vec4 colour;\nvoid main() { colour = made; }\n";
	const char *vertex_source;
	const char *fragment_source;
	char log[1024];
	GLuint program;
	GLuint shader;
	GLint status;

	/* The program and its stages. */
	program = glCreateProgram();
	if (stage == COMPUTE) {
		shader = shader_make(GL_COMPUTE_SHADER, source, language);
		glAttachShader(program, shader);
		glDeleteShader(shader);
	} else {
		vertex_source = new_vertex;
		fragment_source = new_fragment;
		if ((language & (ES100 | WEB100)) != 0U) {
			vertex_source = old_vertex;
			fragment_source = old_fragment;
		}
		if (stage == VERTEX) {
			vertex_source = source;
		} else {
			fragment_source = source;
		}
		shader = shader_make(GL_VERTEX_SHADER, vertex_source, language);
		glAttachShader(program, shader);
		glDeleteShader(shader);
		shader = shader_make(GL_FRAGMENT_SHADER, fragment_source, language);
		glAttachShader(program, shader);
		glDeleteShader(shader);
		glBindAttribLocation(program, 0U, "position");
	}

	/* Linked, or why not. */
	glLinkProgram(program);
	status = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE) {
		log[0] = '\0';
		glGetProgramInfoLog(program, (GLsizei)sizeof(log), NULL, log);
		printf("  link: %s\n", log);
		glDeleteProgram(program);
		(void)glGetError();
		return 0U;
	}

	/* Succeeded: the program. */
	return program;
}

/* Compiles a shader, a web page's with the web page's compile.  Returns it, after saying why it did not compile. */
static GLuint
shader_make(
	GLenum type,
	const char *source,
	unsigned language)
{
	char log[1024];
	GLuint shader;
	GLint status;

	/* Compiled as its language says. */
	shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	if (language == WEB100) {
		compile_web(shader, 1U, 0U);
	} else if (language == WEB300) {
		compile_web(shader, 2U, 0U);
	} else {
		glCompileShader(shader);
	}

	/* Why it did not compile. */
	status = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
	if (status != GL_TRUE) {
		log[0] = '\0';
		glGetShaderInfoLog(shader, (GLsizei)sizeof(log), NULL, log);
		printf("  compile: %s\n", log);
	}

	/* The shader; one that did not compile does not link. */
	return shader;
}

/* Runs one form (which) of a program and reads its vector (what 0) or its value (what 1).  Returns whether it ran. */
static int
answer_read(
	GLuint program,
	unsigned stage,
	unsigned which,
	unsigned what,
	unsigned char answer[4])
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	GLfloat *result;
	GLuint buffers[3];
	GLenum error;
	unsigned index;

	/* The uniforms. */
	if (program == 0U)
		return 0;
	glUseProgram(program);
	glUniform1i(glGetUniformLocation(program, "one"), 1);
	glUniform1i(glGetUniformLocation(program, "two"), 2);
	glUniform1i(glGetUniformLocation(program, "which"), (GLint)which);
	glUniform1i(glGetUniformLocation(program, "what"), (GLint)what);
	glUniform1f(glGetUniformLocation(program, "u"), 9.0f);

	/* A compute shader's answer is in the first of its buffers. */
	if (stage == COMPUTE) {
		glGenBuffers(3, buffers);
		for (index = 0U; index < 3U; index++) {
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, index, buffers[index]);
			glBufferData(GL_SHADER_STORAGE_BUFFER, 1024, NULL, GL_DYNAMIC_COPY);
		}
		glDispatchCompute(1U, 1U, 1U);
		glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[0]);
		result = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 4 * (GLsizeiptr)sizeof(*result), GL_MAP_READ_BIT);
		if (result != NULL) {
			for (index = 0U; index < 4U; index++)
				answer[index] = (unsigned char)(result[index] + 0.5f);
			(void)glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
		}
		glDeleteBuffers(3, buffers);
		error = glGetError();
		return error == GL_NO_ERROR && result != NULL;
	}

	/* The others' is the colour drawn. */
	glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glVertexAttribPointer(0U, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray(0U);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableVertexAttribArray(0U);
	glReadPixels(SIDE / 2, SIDE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, answer);
	error = glGetError();
	return error == GL_NO_ERROR;
}

/* Counts a case, and prints one that failed. */
static void
report(
	const char *place,
	const char *form,
	unsigned language,
	unsigned stage,
	int ran,
	const unsigned char *wanted,
	const unsigned char *got)
{
	const char *language_name;
	const char *stage_name;
	int differs;

	/* A case that ran and gave what the language says. */
	cases++;
	differs = memcmp(wanted, got, 4U);
	if (ran && differs == 0)
		return;
	failures++;

	/* Where it ran. */
	language_name = "310 es";
	if (language == ES100)
		language_name = "100";
	if (language == WEB100)
		language_name = "WebGL 1";
	if (language == ES300)
		language_name = "300 es";
	if (language == WEB300)
		language_name = "WebGL 2";
	stage_name = "compute";
	if (stage == VERTEX)
		stage_name = "vertex";
	if (stage == FRAGMENT)
		stage_name = "fragment";

	/* What it gave. */
	if (!ran) {
		printf("FAIL %s, %s, %s: %s (did not run)\n", language_name, stage_name, place, form);
		return;
	}
	printf("FAIL %s, %s, %s: %s gave %u %u %u %u, not %u %u %u %u\n", language_name, stage_name, place, form,
	       got[0], got[1], got[2], got[3], wanted[0], wanted[1], wanted[2], wanted[3]);
}
