/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the GLSL compiler's WebGL mode (glsl_compile_webgl in
 * userland/desktop/libglesv2/glsl): the shaders of a web page are trusted
 * with nothing, so the test holds the compiler to WebGL's language and to
 * the limits it keeps.  Build and run it with tests/glsl-webgl-host-test.sh,
 * with AddressSanitizer and UndefinedBehaviorSanitizer.
 *
 * Built with WEBGL_TEST_FRONT_END defined, this file is instead the GPU
 * drivers' SPIR-V parser (src/drivers/gpu/compiler/spirv.c), linked into the
 * test so that the modules made are read as a driver reads them.  Built with
 * WEBGL_TEST_RUN defined, it is instead the program that draws with shaders
 * of long loops through zedBSD's libGLESv2 on the host's Vulkan (lavapipe)
 * and reads back how many rounds they ran.
 *
 * usage: glsl-webgl-host-test [DIR]   One line per check, PASS or FAIL; the
 * modules of the subscript and size checks are written into DIR for spirv-val.
 * Nothing here is evidence about any GPU.
 */

const char *webgl_front_end(const unsigned int *words, unsigned long count, int fragment, int arrays);

#ifdef WEBGL_TEST_FRONT_END

#include "src/drivers/gpu/compiler/spirv.c"

#include <stdlib.h>

/* The parser's memory, from the host's heap. */
void *
kern_malloc(
	size_t size)
{
	/* The block. */
	return malloc(size);
}

/* The parser's zeroed memory. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	/* The zeroed blocks. */
	return calloc(count, size);
}

/* Returns the parser's memory. */
void
kern_free(
	void *pointer)
{
	/* The block. */
	free(pointer);
}

/*
 * Parses a module as the GPU drivers do (with the GHCI profile, and with
 * arrays as a driver that binds arrays of samplers does): NULL when it is
 * taken, the reason when it is refused.
 */
const char *
webgl_front_end(
	const unsigned int *words,
	unsigned long count,
	int fragment,
	int arrays)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	uint32_t features;
	unsigned stage;
	int error;

	/* The module's stage. */
	stage = DRV_GPU_STAGE_VERTEX;
	if (fragment)
		stage = DRV_GPU_STAGE_FRAGMENT;
	features = DRV_GPU_SPIRV_FEATURES_GHCI;
	if (arrays)
		features |= DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS;

	/* Parsed, and what it made released. */
	ir = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(words, (uint32_t)count, stage, features, &ir, &diagnostic);
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);
	if (error == 0)
		return NULL;

	/* Succeeded: why it was refused. */
	if (diagnostic.reason == NULL)
		return "refused";
	return diagnostic.reason;
}

#elif defined(WEBGL_TEST_RUN)

#define EGL_EGLEXT_PROTOTYPES	1
#define GL_GLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <stdio.h>
#include <string.h>

/* The heads of a fragment shader of 1.00 and of 3.00 es. */
#define RUN_HEAD_1	"precision highp float;\nprecision highp int;\n"
#define RUN_HEAD_3	"#version 300 es\nprecision highp float;\nprecision highp int;\nout vec4 colour;\n"

/* The end of a fragment shader's main: the int "n" in the red, green and blue bytes of "to". */
#define RUN_PUT(to) \
	"int hi = n / 65536; int mid = (n - hi * 65536) / 256; int lo = n - hi * 65536 - mid * 256;\n" \
	to " = vec4(float(lo), float(mid), float(hi), 255.0) / 255.0; }\n"

/* The vertex shaders of a triangle over the target. */
#define RUN_VERTEX_1	"attribute vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n"
#define RUN_VERTEX_3	"#version 300 es\nin vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n"

/* One program to draw, and the number its pixel must hold. */
struct run_case {
	const char *name;
	GLuint webgl;
	const char *vertex;
	const char *fragment;
	int expected;
};

/* The cases that did not hold. */
static int run_failures;

/* glCompileWebShaderZEDBSD, as eglGetProcAddress gives it. */
static PFNGLCOMPILEWEBSHADERZEDBSDPROC run_compile_web;

/* The display, its context and pbuffer, and the 1x1 target, from run_open to run_close. */
static EGLDisplay run_display;
static EGLContext run_context;
static EGLSurface run_surface;
static GLuint run_texture;
static GLuint run_framebuffer;

static int run_open(void);
static void run_close(void);
static GLuint run_shader(GLenum type, const char *source, GLuint webgl);
static void run_draw(const struct run_case *form);

/* Draws each case and reports the number it made. */
int
main(void)
{
	/*
	 * The expected numbers follow from the guard: each test of a loop's
	 * condition counts one, a body runs while the count is at most a
	 * million, and every loop of an invocation shares the count.
	 */
	static const struct run_case cases[] = {
		{ "run: a counted loop", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int n = 0; for (int i = 0; i < 100; i++) n++;\n" RUN_PUT("colour"), 100 },
		{ "run: while (true)", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int n = 0; while (true) { n++; }\n" RUN_PUT("colour"), 1000000 },
		{ "run: do while (true)", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int n = 0; do { n++; } while (true);\n" RUN_PUT("colour"), 1000000 },
		{ "run: continue", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int i = 0; int n = 0; while (true) { i++; if ((i & 1) == 0) continue; n++; }\n"
		  RUN_PUT("colour"), 500000 },
		/* The condition's increment runs on the test that leaves too. */
		{ "run: the condition runs before its round is counted", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int n = 0; while (n++ < 2000000) { }\n" RUN_PUT("colour"), 1000001 },
		/* The outer loop counts the first; the inner one the other 999999. */
		{ "run: nested loops share the count", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int n = 0; for (;;) { for (;;) n++; }\n" RUN_PUT("colour"), 999999 },
		{ "run: a loop after the limit runs no round", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "void main() { int n = 0; for (int i = 0; i < 2000000; i++) n++;\n"
		  "for (int j = 0; j < 10; j++) n += 1000; n += 7;\n" RUN_PUT("colour"), 1000007 },
		{ "run: a function with an early return", 2U, RUN_VERTEX_3,
		  RUN_HEAD_3 "int m = 0;\nint f() { for (;;) { m++; if (m > 5000000) return 100; } return 3; }\n"
		  "void main() { int r = f(); int n = m + r;\n" RUN_PUT("colour"), 1000003 },
		/* An outer round counts 2002: itself and 2001 tests of the inner loop; 499 whole ones, then 1001 inner rounds. */
		{ "run: 1.00 nested past the limit", 1U, RUN_VERTEX_1,
		  RUN_HEAD_1 "void main() { int n = 0; for (int i = 0; i < 2000; i++) for (int j = 0; j < 2000; j++) n++;\n"
		  RUN_PUT("gl_FragColor"), 999001 },
		{ "run: a vertex shader", 2U,
		  "#version 300 es\nin vec2 position;\nflat out int v;\n"
		  "void main() { int n = 0; while (true) n++; v = n; gl_Position = vec4(position, 0.0, 1.0); }\n",
		  RUN_HEAD_3 "flat in int v;\nvoid main() { int n = v;\n" RUN_PUT("colour"), 1000000 },
	};
	unsigned index;
	int status;

	/* A context of OpenGL ES 3 over a 1x1 target. */
	status = run_open();
	if (status != 0) {
		printf("run: no context: FAIL\n");
		return 1;
	}

	/* Each case. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++)
		run_draw(&cases[index]);

	/* The device released, so that the validation layer and the sanitizer see what was left. */
	run_close();

	/* A case that did not hold fails the run. */
	if (run_failures != 0)
		return 1;

	/* Succeeded: every case held. */
	return 0;
}

/* Opens a surfaceless display, a context of OpenGL ES 3 and a 1x1 framebuffer object.  Returns 0 or -1. */
static int
run_open(void)
{
	static const EGLint pbuffer_attributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	static const EGLint config_attributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLConfig config;
	EGLBoolean ok;
	EGLint count;
	GLenum complete;

	/* The display and a config. */
	run_display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	if (run_display == EGL_NO_DISPLAY)
		return -1;
	ok = eglInitialize(run_display, NULL, NULL);
	if (ok != EGL_TRUE)
		return -1;
	count = 0;
	ok = eglChooseConfig(run_display, config_attributes, &config, 1, &count);
	if (ok != EGL_TRUE || count != 1)
		return -1;

	/* The context, current. */
	run_surface = eglCreatePbufferSurface(run_display, config, pbuffer_attributes);
	run_context = eglCreateContext(run_display, config, EGL_NO_CONTEXT, context_attributes);
	ok = eglMakeCurrent(run_display, run_surface, run_surface, run_context);
	if (ok != EGL_TRUE)
		return -1;

	/* The 1x1 target. */
	glGenTextures(1, &run_texture);
	glBindTexture(GL_TEXTURE_2D, run_texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glGenFramebuffers(1, &run_framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, run_framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, run_texture, 0);
	complete = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (complete != GL_FRAMEBUFFER_COMPLETE)
		return -1;
	glViewport(0, 0, 1, 1);

	/* The compile of a web page's shaders. */
	run_compile_web = (PFNGLCOMPILEWEBSHADERZEDBSDPROC)eglGetProcAddress("glCompileWebShaderZEDBSD");
	if (run_compile_web == NULL)
		return -1;

	/* Succeeded: ready to draw. */
	return 0;
}

/* Releases the target, the context and the display. */
static void
run_close(void)
{
	/* The objects, then the context and the display. */
	glDeleteFramebuffers(1, &run_framebuffer);
	glDeleteTextures(1, &run_texture);
	(void)eglMakeCurrent(run_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	(void)eglDestroyContext(run_display, run_context);
	(void)eglDestroySurface(run_display, run_surface);
	(void)eglTerminate(run_display);
}

/* Compiles a web page's shader; returns it, or 0 after printing its log. */
static GLuint
run_shader(
	GLenum type,
	const char *source,
	GLuint webgl)
{
	char log[1024];
	GLuint shader;
	GLint status;

	/* Compiled as a page's. */
	shader = glCreateShader(type);
	glShaderSource(shader, 1, &source, NULL);
	run_compile_web(shader, webgl, 0U);
	status = GL_FALSE;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
	if (status == GL_TRUE)
		return shader;

	/* Why it was refused. */
	log[0] = '\0';
	glGetShaderInfoLog(shader, (GLsizei)sizeof(log), NULL, log);
	printf("  log: %s", log);
	glDeleteShader(shader);
	return 0U;
}

/* Draws one case's program and reads the number its pixel holds. */
static void
run_draw(
	const struct run_case *form)
{
	static const GLfloat corners[] = { -1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f };
	unsigned char pixel[4];
	GLuint vertex;
	GLuint fragment;
	GLuint program;
	GLint status;
	GLint location;
	GLenum error;
	int made;

	/* The program. */
	vertex = run_shader(GL_VERTEX_SHADER, form->vertex, form->webgl);
	fragment = run_shader(GL_FRAGMENT_SHADER, form->fragment, form->webgl);
	program = glCreateProgram();
	glAttachShader(program, vertex);
	glAttachShader(program, fragment);
	glLinkProgram(program);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	status = GL_FALSE;
	glGetProgramiv(program, GL_LINK_STATUS, &status);
	if (status != GL_TRUE) {
		printf("%s: does not link: FAIL\n", form->name);
		run_failures++;
		glDeleteProgram(program);
		return;
	}

	/* The draw over the one pixel. */
	glUseProgram(program);
	location = glGetAttribLocation(program, "position");
	glVertexAttribPointer((GLuint)location, 2, GL_FLOAT, GL_FALSE, 0, corners);
	glEnableVertexAttribArray((GLuint)location);
	glClear(GL_COLOR_BUFFER_BIT);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	memset(pixel, 0, sizeof(pixel));
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	error = glGetError();
	glDeleteProgram(program);
	made = (int)pixel[0] + (int)pixel[1] * 256 + (int)pixel[2] * 65536;

	/* A wrong number, or nothing drawn. */
	if (error != GL_NO_ERROR || pixel[3] != 255U || made != form->expected) {
		printf("%s: %d (expected %d), error 0x%x: FAIL\n", form->name, made, form->expected, error);
		run_failures++;
		return;
	}

	/* The case held. */
	printf("%s: %d: PASS\n", form->name, made);
}

#else

#include "userland/desktop/libglesv2/glsl/glsl.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most bytes one generated source takes. */
#define SOURCE_ROOM	(4U * 1024U * 1024U)

/* What the log says of a loop that leaves Appendix A. */
#define LOG_CONDITION	"a loop's condition compares its index with a constant expression"
#define LOG_STEP	"a loop's expression steps its index by"
#define LOG_DECLARED	"a for loop declares one int or float index"
#define LOG_WRITTEN	"the index of a loop cannot be written in the loop"

/* The stack of the thread the long chains compile and link on: a small thread's. */
#define SMALL_STACK	(512U * 1024U)

/* The stack of the thread the deepest inlined shaders compile and link on: a thread's default. */
#define THREAD_STACK	(1024U * 1024U)

/* What the log says of a web page's shader past a limit of what it makes. */
#define LOG_DEEP_CALLS	"the calls nest deeper than 64 functions"
#define LOG_MANY_CALLS	"the shader makes more than 16384 calls when they are inlined"
#define LOG_MACROS	"the macros expand to more than 131072 tokens"
#define LOG_STRUCTS	"structs nest deeper than 4 levels"
#define LOG_DEEP_EMIT	"error: the shader nests too deeply once its functions are inlined"
#define LOG_LARGE	"error: the shader is too large once its functions are inlined"

/* The fragment shader header most cases start with. */
#define FRAGMENT_HEADER	"precision mediump float;\n"

/* The SPIR-V instructions the checks read. */
#define OP_EXT_INST			12U
#define OP_ENTRY_POINT			15U
#define OP_CONSTANT			43U
#define OP_LOOP_MERGE			246U
#define OP_U_LESS_THAN_EQUAL		178U
#define OP_ACCESS_CHAIN			65U
#define OP_VECTOR_EXTRACT_DYNAMIC	77U
#define OP_I_ADD			128U
#define OP_I_EQUAL			170U
#define OP_F_ADD			129U
#define OP_TYPE_ARRAY			28U
#define OP_TYPE_POINTER			32U
#define OP_VARIABLE			59U
#define OP_ATOMIC_I_ADD			234U
#define OP_IMAGE_SAMPLE_FIRST		87U
#define OP_IMAGE_SAMPLE_LAST		90U
#define OP_IMAGE_SAMPLE_EXPLICIT	88U
#define OP_EXECUTION_MODE		16U

/* The execution mode of a fragment shader that writes the depth. */
#define MODE_DEPTH_REPLACING		12U
#define OP_CONSTANT_COMPOSITE		44U
#define OP_COMPOSITE_EXTRACT		81U
#define OP_IMAGE_FETCH			95U
#define OP_F_DIV			136U
#define OP_NAME				5U
#define OP_DECORATE			71U

/* The Binding decoration. */
#define DECORATION_BINDING		33U

/* The image operands of a lookup. */
#define IMAGE_BIAS			1U
#define IMAGE_LOD			2U
#define IMAGE_GRAD			4U
#define IMAGE_CONST_OFFSET		8U

/* GLSL.std.450's InterpolateAtCentroid. */
#define STD450_INTERPOLATE_AT_CENTROID	76U

/* GLSL.std.450's UMin. */
#define STD450_UMIN	38U

/* A source being built. */
struct source {
	char *text;
	size_t length;
};

/* One program to compile and link, and how it went. */
struct job {
	unsigned webgl;
	const char *vertex;
	const char *fragment;
	int linked;
	char *log;
};

/* One program of a subscript check: its shaders, and the last elements its subscripts are brought to. */
struct subscripts {
	const char *name;
	unsigned webgl;
	const char *vertex;
	const char *fragment;
	uint32_t lasts;

	/*
	 * Whether the GPU drivers' parser takes it: they do not index the
	 * inputs, a sampler array, or a vector or matrix of the uniforms at
	 * run time (with or without WebGL), so those are only noted.
	 */
	int taken;
};

/* The structs the computed subscripts choose among. */
#define CHOICE_LIGHT	"struct Light { sampler2D map; sampler2D maps[2]; float k; };\nuniform Light lights[2];\n"
#define CHOICE_ROOMS	"struct Light { sampler2D map; float k; };\nstruct Room { Light lights[2]; };\nuniform Room rooms[2];\n"
#define CHOICE_WEB	FRAGMENT_HEADER CHOICE_LIGHT "vec4 one(sampler2D s) { return texture2D(s, vec2(0.5)); }\n"
#define CHOICE_LOOP	"void main() { vec4 c = vec4(0.0); for (int i = 0; i < 2; i++) "
#define CHOICE_LOOPS	CHOICE_LOOP "for (int j = 0; j < 2; j++) "
#define CHOICE_END	"; gl_FragColor = c; }\n"
#define CHOICE_VERTEX	"#version 110\nvoid main() { gl_Position = vec4(0.0); }\n"

/*
 * One program of samplers in structs: its WebGL version (0: not a web
 * page's), its shaders (a NULL vertex shader is a plain one), the stage
 * that samples, how many lookups its module makes, and the sampler
 * variables it declares (names, separated by spaces) and must not declare.
 */
struct struct_case {
	const char *name;
	unsigned webgl;
	const char *vertex;
	const char *fragment;
	unsigned stage;
	unsigned lookups;
	const char *present;
	const char *absent;
};

/*
 * One form of OpenGL ES 3.00's texture functions: its name, its types (the
 * sampler, then each argument: D a 2D, E a 3D, R a 2D array sampler of any
 * texel type, s a 2D, q a cube, p a 2D array shadow one; 2 3 4 a vec, j k an
 * ivec2 or ivec3, i an int, f a float), the image operands its lookup has in
 * a fragment shader, and whether it divides by the coordinate's last part.
 */
struct lookup {
	const char *function;
	const char *types;
	unsigned operands;
	int projected;
};

/* The checks that failed. */
static unsigned failures;

/* Where the modules are written for spirv-val (NULL: not written). */
static const char *module_directory;

static void report(const char *name, int passed, const char *log);
static void expect_ok(const char *name, unsigned webgl, unsigned stage, unsigned extensions, const char *source);
static void expect_log(const char *name, unsigned webgl, unsigned stage, unsigned extensions, const char *source, int compiles, const char *text);
static void expect_old_ok(const char *name, unsigned stage, const char *source);
static void test_versions(void);
static void test_extensions(void);
static void test_source_length(void);
static void test_names(void);
static void test_name_lengths(void);
static void append(struct source *source, const char *text);
static void append_times(struct source *source, const char *text, unsigned times);
static void build_link(struct job *job);
static void *run_link(void *argument);
static void link_on_stack(struct job *job, size_t stack);
static void expect_link(const char *name, unsigned webgl, const char *vertex, const char *fragment, size_t stack);
static void expect_macro_arguments(unsigned depth, const char *message);
static void expect_nesting(const char *form, unsigned deep, const char *head, const char *open, const char *middle, const char *close, const char *tail);
static void test_nesting(void);
static void expect_length(const char *form, const char *head, const char *first, const char *part, const char *tail, unsigned parts, int compiles);
static void test_lengths(void);
static const uint32_t *definition(const uint32_t *words, size_t count, uint32_t id);
static int inside(const uint32_t *words, size_t count, uint32_t lasts, unsigned *clamps);
static unsigned instructions(const uint32_t *words, size_t count, unsigned opcode);
static void write_module(const char *name, unsigned stage, const uint32_t *words, size_t count);
static struct glsl_shader *compile_case(unsigned stage, const char *source, unsigned webgl, char **log);
static int link_case(const struct subscripts *check, struct glsl_program *program);
static void check_subscripts(const struct subscripts *check);
static void test_subscripts(void);
static void test_once(void);
static void check_size(const char *form, unsigned webgl, unsigned parts, const char *fragment);
static void test_sizes(void);
static void test_values(void);
static void check_module(const char *label, unsigned webgl, const char *fragment);
static void test_modf(void);
static void test_mod(void);
static void test_units(void);
static void expect_limit(const char *name, unsigned stage, const char *source, const char *message);
static void test_loops(void);
static void expect_rounds(const char *name, unsigned webgl, const char *fragment, unsigned guards);
static void test_rounds(void);
static void test_indices(void);
static void test_long_chains(void);
static void expect_program(const char *name, unsigned vertex_webgl, const char *vertex, unsigned fragment_webgl, const char *fragment, const struct glsl_binding *bindings, unsigned binding_count, const char *message);
static void test_program_rules(void);
static void test_early_returns(void);
static void test_switch_continue(void);
static void test_give_up(void);
static void check_tables(const char *name, const char *vertex, const char *fragment);
static void expect_interface(const char *name, const char *vertex, const char *fragment, unsigned count);
static void test_tables(void);
static void deep_structs(struct source *source, unsigned levels);
static void expect_deep(const char *name, unsigned levels, const char *body, const char *message);
static void test_paths(void);
static void call_chain(struct source *source, unsigned functions, int shallow_first);
static void expect_chain(unsigned functions, int shallow_first, const char *message);
static void expect_doubled(unsigned levels, unsigned extra, const char *message);
static void test_calls(void);
static void expect_macro_chain(unsigned levels, const char *message);
static void expect_macro_body(const char *name, unsigned tokens, const char *message);
static void test_macros(void);
static void test_structs(void);
static void expect_stacked(const char *name, unsigned webgl, const char *fragment, const char *message);
static void expect_depth(const char *name, unsigned webgl, unsigned outer, unsigned middle, unsigned inner, unsigned arguments, const char *message);
static void test_depth(void);
static void expect_size(const char *name, unsigned webgl, const char *body, unsigned statements, unsigned calls, const char *message);
static void test_module_size(void);
static int sampler_chains(const uint32_t *words, size_t count, unsigned *chains);
static unsigned lookups(const uint32_t *words, size_t count);
static void test_sampler_arrays(void);
static void test_fragment_outputs(void);
static void expect_compute(const char *name, const char *source, const char *message, unsigned atomics);
static void test_picked_components(void);
static const uint32_t *made_by(const uint32_t *words, size_t count, uint32_t id);
static void lookup_source(const struct lookup *form, const char *prefix, int fragment, const char *offset, struct source *source);
static int lookup_offset_right(const uint32_t *words, size_t count, uint32_t id, char code);
static int lookup_right(const uint32_t *words, size_t count, const struct lookup *form, int fragment);
static void check_lookup_form(const struct lookup *form, const char *prefix, int fragment);
static void expect_lookup_error(const struct lookup *form, int fragment, unsigned webgl, const char *offset, const char *message);
static void test_texture_forms(void);
static void expect_version(const char *name, unsigned version, const char *source, const char *message);
static void test_overloads(void);
static void test_draw_buffers(void);
static unsigned sampler_variables(const uint32_t *words, size_t count, const char *name, uint32_t *binding);
static void check_struct_case(const struct struct_case *form);
static void test_struct_samplers(void);
static void test_struct_choices(void);
static void test_deep_structs(void);
static void deep_shader(struct source *source, unsigned depth, const char *function, const char *value, const char *members);
static void test_comments(void);
static void test_layout_name(void);
static void test_underscores(void);
static void test_directive_tails(void);
static void test_line_directive(void);
static void test_if_wraps(void);
static void test_skipped_operands(void);
static void test_macro_lines(void);
static void expect_rule(const char *name, unsigned webgl, unsigned stage, const char *source, const char *message);
static void test_rules_types(void);
static void test_rules_declarations(void);
static void test_rules_qualifiers(void);
static void expect_value(const char *name, const char *condition, const char *message);
static void test_constants(void);
static void test_initializers(void);
static void expect_active(const char *name, const struct glsl_program *program, const char *uniform, int active);
static void test_invariance(void);
static void test_member_precision(void);
static void test_packing(void);
static void expect_extension(const char *name, unsigned webgl, unsigned stage, unsigned extensions, const char *source, const char *message);
static int link_extension(const char *label, unsigned extensions, unsigned draw_buffers, const char *fragment, struct glsl_program *program);
static unsigned execution_modes(const uint32_t *words, size_t count, unsigned mode);
static void test_texture_lod(void);
static void test_frag_depth(void);
static void expect_draw_outputs(const char *label, const char *fragment, unsigned outputs);
static void test_shader_draw_buffers(void);

int
main(
	int argc,
	char **argv)
{
	/* Where the modules go. */
	if (argc > 1)
		module_directory = argv[1];

	/* Each group of checks. */
	test_versions();
	test_extensions();
	test_source_length();
	test_names();
	test_name_lengths();
	test_nesting();
	test_lengths();
	test_subscripts();
	test_once();
	test_sizes();
	test_values();
	test_modf();
	test_mod();
	test_units();
	test_loops();
	test_rounds();
	test_indices();
	test_long_chains();
	test_program_rules();
	test_early_returns();
	test_switch_continue();
	test_give_up();
	test_tables();
	test_paths();
	test_calls();
	test_macros();
	test_structs();
	test_depth();
	test_module_size();
	test_sampler_arrays();
	test_fragment_outputs();
	test_picked_components();
	test_texture_forms();
	test_overloads();
	test_draw_buffers();
	test_struct_samplers();
	test_comments();
	test_layout_name();
	test_underscores();
	test_directive_tails();
	test_line_directive();
	test_if_wraps();
	test_skipped_operands();
	test_macro_lines();
	test_rules_types();
	test_rules_declarations();
	test_rules_qualifiers();
	test_constants();
	test_initializers();
	test_invariance();
	test_member_precision();
	test_packing();
	test_texture_lod();
	test_frag_depth();
	test_shader_draw_buffers();

	/* The verdict. */
	if (failures != 0U) {
		printf("%u checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Prints one check's line, and the log of one that failed. */
static void
report(
	const char *name,
	int passed,
	const char *log)
{
	const char *verdict;

	/* The verdict of the check. */
	verdict = "PASS";
	if (!passed) {
		verdict = "FAIL";
		failures++;
	}
	printf("%s %s\n", verdict, name);

	/* What the compiler said, when it matters. */
	if (!passed && log != NULL)
		printf("%.2000s\n", log);
}

/* A web page's shader that compiles. */
static void
expect_ok(
	const char *name,
	unsigned webgl,
	unsigned stage,
	unsigned extensions,
	const char *source)
{
	struct glsl_shader *shader;
	char *log;
	int passed;

	/* Compiled, and kept. */
	shader = glsl_compile_webgl(stage, source, webgl, extensions, 1U, &log);
	passed = shader != NULL;
	report(name, passed, log);
	glsl_shader_free(shader);
	free(log);
}

/* A web page's shader whose log says text, compiling or not. */
static void
expect_log(
	const char *name,
	unsigned webgl,
	unsigned stage,
	unsigned extensions,
	const char *source,
	int compiles,
	const char *text)
{
	struct glsl_shader *shader;
	const char *found;
	char *log;
	int passed;

	/* Whether it compiled, as expected, with the text in the log. */
	shader = glsl_compile_webgl(stage, source, webgl, extensions, 1U, &log);
	passed = (shader != NULL) == (compiles != 0);
	found = NULL;
	if (log != NULL)
		found = strstr(log, text);
	if (found == NULL)
		passed = 0;
	report(name, passed, log);
	glsl_shader_free(shader);
	free(log);
}

/* The same shader compiles for a program that is not a web page. */
static void
expect_old_ok(
	const char *name,
	unsigned stage,
	const char *source)
{
	struct glsl_shader *shader;
	char *log;
	int passed;

	/* Compiled, without WebGL's rules. */
	shader = glsl_compile(stage, source, 100U, &log);
	passed = shader != NULL;
	report(name, passed, log);
	glsl_shader_free(shader);
	free(log);
}

/* Each context takes its own versions and stages only. */
static void
test_versions(
	void)
{
	static const char *plain =
		"void main() { gl_Position = vec4(0.0); }\n";
	static const char *version100 =
		"#version 100\n"
		"void main() { gl_Position = vec4(0.0); }\n";
	static const char *version300 =
		"#version 300 es\n"
		"void main() { gl_Position = vec4(0.0); }\n";
	static const char *version310 =
		"#version 310 es\n"
		"void main() { gl_Position = vec4(0.0); }\n";
	static const char *version330 =
		"#version 330\n"
		"void main() { gl_Position = vec4(0.0); }\n";
	static const char *es300_word =
		"#version 100\n"
		"void main() { uint x = 1u; gl_Position = vec4(float(x)); }\n";

	/* WebGL 1: 1.00 only, which is also what a source without #version is. */
	expect_ok("versions: webgl1 without #version", 1U, GLSL_STAGE_VERTEX, 0U, plain);
	expect_ok("versions: webgl1 100", 1U, GLSL_STAGE_VERTEX, 0U, version100);
	expect_log("versions: webgl1 300 es", 1U, GLSL_STAGE_VERTEX, 0U, version300, 0, "version 300 is not in WebGL 1");
	expect_log("versions: webgl1 310 es", 1U, GLSL_STAGE_VERTEX, 0U, version310, 0, "version 310 is not in WebGL 1");
	expect_log("versions: webgl1 330", 1U, GLSL_STAGE_VERTEX, 0U, version330, 0, "version 330 is not in WebGL 1");
	expect_log("versions: webgl1 uint in 100", 1U, GLSL_STAGE_VERTEX, 0U, es300_word, 0, "error");

	/* WebGL 2: 1.00 and 3.00 es. */
	expect_ok("versions: webgl2 without #version", 2U, GLSL_STAGE_VERTEX, 0U, plain);
	expect_ok("versions: webgl2 100", 2U, GLSL_STAGE_VERTEX, 0U, version100);
	expect_ok("versions: webgl2 300 es", 2U, GLSL_STAGE_VERTEX, 0U, version300);
	expect_log("versions: webgl2 310 es", 2U, GLSL_STAGE_VERTEX, 0U, version310, 0, "version 310 is not in WebGL 2");
	expect_log("versions: webgl2 330", 2U, GLSL_STAGE_VERTEX, 0U, version330, 0, "version 330 is not in WebGL 2");

	/* Only the two versions of a context, and only vertex and fragment shaders. */
	expect_log("versions: webgl 0", 0U, GLSL_STAGE_VERTEX, 0U, plain, 0, "no such WebGL version");
	expect_log("versions: webgl 3", 3U, GLSL_STAGE_VERTEX, 0U, plain, 0, "no such WebGL version");
	expect_log("stages: geometry", 2U, GLSL_STAGE_GEOMETRY, 0U, plain, 0, "WebGL has no such stage");
	expect_log("stages: compute", 2U, GLSL_STAGE_COMPUTE, 0U, plain, 0, "WebGL has no such stage");
	expect_log("stages: tessellation", 2U, GLSL_STAGE_TESS_CONTROL, 0U, plain, 0, "WebGL has no such stage");
	expect_ok("stages: fragment", 1U, GLSL_STAGE_FRAGMENT, 0U, FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n");

	/* A constant subscript out of range stays an error. */
	expect_log("subscripts: constant out of range", 1U, GLSL_STAGE_FRAGMENT, 0U,
		   FRAGMENT_HEADER "void main() { float a[4]; a[4] = 1.0; gl_FragColor = vec4(a[0]); }\n",
		   0, "outside");
}

/* The page's extensions, and no other. */
static void
test_extensions(
	void)
{
	static const char *derivative =
		"#extension GL_OES_standard_derivatives : enable\n"
		FRAGMENT_HEADER
		"varying float v;\n"
		"void main() { gl_FragColor = vec4(dFdx(v) + dFdy(v) + fwidth(v)); }\n";
	static const char *unenabled =
		FRAGMENT_HEADER
		"varying float v;\n"
		"void main() { gl_FragColor = vec4(dFdx(v)); }\n";
	static const char *required =
		"#extension GL_OES_standard_derivatives : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *enabled =
		"#extension GL_OES_standard_derivatives : enable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *other =
		"#extension GL_OES_texture_float : enable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *all =
		"#extension all : disable\n"
		"#extension all : warn\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *macro =
		"#ifdef GL_OES_standard_derivatives\n"
		"#error defined\n"
		"#endif\n"
		"void main() { gl_Position = vec4(0.0); }\n";
	unsigned flag;

	flag = GLSL_WEBGL_STANDARD_DERIVATIVES;

	/* Given and enabled: the built-ins; given only, or not given, none. */
	expect_ok("extensions: derivatives enabled", 1U, GLSL_STAGE_FRAGMENT, flag, derivative);
	expect_log("extensions: derivatives not enabled", 1U, GLSL_STAGE_FRAGMENT, flag, unenabled, 0, "dFdx");
	expect_log("extensions: derivatives not given", 1U, GLSL_STAGE_FRAGMENT, 0U, derivative, 0, "dFdx");
	expect_log("extensions: derivatives in webgl2 100", 2U, GLSL_STAGE_FRAGMENT, flag, derivative, 0, "dFdx");

	/* require is an error without the page's enabling, enable a warning. */
	expect_log("extensions: require without", 1U, GLSL_STAGE_FRAGMENT, 0U, required, 0,
		   "extension 'GL_OES_standard_derivatives' is not supported");
	expect_log("extensions: enable without", 1U, GLSL_STAGE_FRAGMENT, 0U, enabled, 1,
		   "extension 'GL_OES_standard_derivatives' is not supported");
	expect_ok("extensions: require with", 1U, GLSL_STAGE_FRAGMENT, flag, required);
	expect_log("extensions: another", 1U, GLSL_STAGE_FRAGMENT, flag, other, 1,
		   "extension 'GL_OES_texture_float' is not supported");
	expect_ok("extensions: all", 1U, GLSL_STAGE_FRAGMENT, flag, all);

	/* The macro only where the extension is. */
	expect_ok("extensions: macro without the flag", 1U, GLSL_STAGE_VERTEX, 0U, macro);
	expect_log("extensions: macro with the flag", 1U, GLSL_STAGE_VERTEX, flag, macro, 0, "defined");
	expect_ok("extensions: macro in webgl2", 2U, GLSL_STAGE_VERTEX, flag, macro);
}

/* A source of GLSL_WEBGL_SOURCE_BYTES compiles; one byte more does not. */
static void
test_source_length(
	void)
{
	static const char *start = "void main() { gl_Position = vec4(0.0); }\n//";
	char *source;
	size_t length;
	size_t head;

	/* The longest source: a shader and a comment to the last byte. */
	source = malloc(GLSL_WEBGL_SOURCE_BYTES + 2U);
	if (source == NULL) {
		report("source length: memory", 0, NULL);
		return;
	}
	head = strlen(start);
	length = GLSL_WEBGL_SOURCE_BYTES;
	memcpy(source, start, head);
	memset(source + head, 'a', length - head);
	source[length] = '\0';
	expect_ok("source length: at the limit", 1U, GLSL_STAGE_VERTEX, 0U, source);

	/* One byte more. */
	source[length] = 'a';
	source[length + 1U] = '\0';
	expect_log("source length: past the limit", 1U, GLSL_STAGE_VERTEX, 0U, source, 0,
		   "the shader is longer than 1048576 bytes");
	free(source);
}

/* WebGL's prefixes may not be declared in any place; a longer word that starts like them may. */
static void
test_names(
	void)
{
	static const char *const forms[] = {
		"void main() { float %s = 1.0; gl_Position = vec4(%s); }\n",
		"float %s;\nvoid main() { gl_Position = vec4(0.0); }\n",
		"void %s() {}\nvoid main() { gl_Position = vec4(0.0); }\n",
		"float f(float %s) { return 1.0; }\nvoid main() { gl_Position = vec4(f(0.0)); }\n",
		"struct %s { float x; };\nvoid main() { gl_Position = vec4(0.0); }\n",
		"struct s { float %s; };\nvoid main() { gl_Position = vec4(0.0); }\n",
		"#define %s 1\nvoid main() { gl_Position = vec4(0.0); }\n",
		"#version 300 es\nuniform %s { float x; };\nvoid main() { gl_Position = vec4(0.0); }\n",
		"#version 300 es\nuniform b { float %s; };\nvoid main() { gl_Position = vec4(0.0); }\n",
		"#version 300 es\nuniform b { float %s; } i;\nvoid main() { gl_Position = vec4(0.0); }\n",
		"#version 300 es\nuniform b { float x; } %s;\nvoid main() { gl_Position = vec4(0.0); }\n",
	};
	static const char *const places[] = {
		"variable", "global", "function", "parameter", "struct", "member", "macro",
		"block name", "block member", "instanced block member", "block instance",
	};
	static const char *const names[] = { "webgl_a", "_webgl_a" };
	static const char *const messages[] = {
		"names starting with 'webgl_' are reserved ('webgl_a')",
		"names starting with '_webgl_' are reserved ('_webgl_a')",
	};
	char source[512];
	char label[128];
	unsigned webgl;
	size_t form;
	size_t name;
	int versioned;

	/* Each place, each prefix, and the word that only looks like one. */
	for (form = 0U; form < sizeof(forms) / sizeof(forms[0]); form++) {
		versioned = strncmp(forms[form], "#version 300", 12U) == 0;
		webgl = 1U;
		if (versioned)
			webgl = 2U;
		for (name = 0U; name < 2U; name++) {
			snprintf(source, sizeof(source), forms[form], names[name], names[name]);
			snprintf(label, sizeof(label), "names: %s %s", places[form], names[name]);
			expect_log(label, webgl, GLSL_STAGE_VERTEX, 0U, source, 0, messages[name]);

			/* A program that is not a web page may use the names. */
			snprintf(label, sizeof(label), "names: %s %s, not WebGL", places[form], names[name]);
			expect_old_ok(label, GLSL_STAGE_VERTEX, source);
		}
		snprintf(source, sizeof(source), forms[form], "webglx", "webglx");
		snprintf(label, sizeof(label), "names: %s webglx", places[form]);
		expect_ok(label, webgl, GLSL_STAGE_VERTEX, 0U, source);
	}
}

/* Names to WebGL's lengths, and one character more. */
static void
test_name_lengths(
	void)
{
	static const unsigned limits[] = { 256U, 1024U };
	static const char *const messages[] = {
		"the name is longer than 256 characters",
		"the name is longer than 1024 characters",
	};
	char name[1100];
	char source[2600];
	char label[128];
	unsigned webgl;

	/* Each context's limit. */
	for (webgl = 1U; webgl <= 2U; webgl++) {
		memset(name, 'n', limits[webgl - 1U]);
		name[limits[webgl - 1U]] = '\0';
		snprintf(source, sizeof(source), "float %s;\nvoid main() { gl_Position = vec4(%s); }\n", name, name);
		snprintf(label, sizeof(label), "name length: webgl%u at %u", webgl, limits[webgl - 1U]);
		expect_ok(label, webgl, GLSL_STAGE_VERTEX, 0U, source);

		name[limits[webgl - 1U]] = 'n';
		name[limits[webgl - 1U] + 1U] = '\0';
		snprintf(source, sizeof(source), "float %s;\nvoid main() { gl_Position = vec4(%s); }\n", name, name);
		snprintf(label, sizeof(label), "name length: webgl%u past %u", webgl, limits[webgl - 1U]);
		expect_log(label, webgl, GLSL_STAGE_VERTEX, 0U, source, 0, messages[webgl - 1U]);

		snprintf(label, sizeof(label), "name length: webgl%u past %u, not WebGL", webgl, limits[webgl - 1U]);
		expect_old_ok(label, GLSL_STAGE_VERTEX, source);
	}
}

/* Appends text to a source. */
static void
append(
	struct source *source,
	const char *text)
{
	append_times(source, text, 1U);
}

/* Appends text to a source a number of times. */
static void
append_times(
	struct source *source,
	const char *text,
	unsigned times)
{
	size_t length;
	unsigned index;

	/* The room is one buffer for every case, more than the longest takes. */
	length = strlen(text);
	if (source->text == NULL) {
		source->text = malloc(SOURCE_ROOM);
		if (source->text == NULL)
			abort();
		source->length = 0U;
	}
	if (source->length + length * times + 1U > SOURCE_ROOM)
		abort();

	/* Each copy. */
	for (index = 0U; index < times; index++) {
		memcpy(source->text + source->length, text, length);
		source->length += length;
	}
	source->text[source->length] = '\0';
}

/* Compiles the two shaders of a web page and links them. */
static void
build_link(
	struct job *job)
{
	struct glsl_shader *vertex;
	struct glsl_shader *fragment;
	struct glsl_program program;
	int status;

	/* Both shaders. */
	job->linked = 0;
	vertex = compile_case(GLSL_STAGE_VERTEX, job->vertex, job->webgl, &job->log);
	if (vertex == NULL)
		return;
	free(job->log);
	fragment = compile_case(GLSL_STAGE_FRAGMENT, job->fragment, job->webgl, &job->log);
	if (fragment == NULL) {
		glsl_shader_free(vertex);
		return;
	}
	free(job->log);

	/* The program. */
	status = glsl_link(vertex, fragment, NULL, 0U, &program, &job->log);
	if (status == 0) {
		job->linked = 1;
		glsl_program_free(&program);
	}
	glsl_shader_free(vertex);
	glsl_shader_free(fragment);
}

/* A thread's start: compiles and links its job. */
static void *
run_link(
	void *argument)
{
	build_link(argument);

	/* Succeeded: the job says how it went. */
	return NULL;
}

/* Compiles and links a job on a thread of the given stack (0: this one). */
static void
link_on_stack(
	struct job *job,
	size_t stack)
{
	pthread_attr_t attributes;
	pthread_t thread;
	int status;

	/* Here, or on a small thread. */
	if (stack == 0U) {
		build_link(job);
	} else {
		status = pthread_attr_init(&attributes);
		if (status == 0)
			status = pthread_attr_setstacksize(&attributes, stack);
		if (status == 0)
			status = pthread_create(&thread, &attributes, run_link, job);
		if (status == 0)
			status = pthread_join(thread, NULL);
		(void)pthread_attr_destroy(&attributes);
		if (status != 0)
			job->linked = 0;
	}
}

/* A web page's program that compiles and links, on a thread of the given stack (0: this one). */
static void
expect_link(
	const char *name,
	unsigned webgl,
	const char *vertex,
	const char *fragment,
	size_t stack)
{
	struct job job;

	memset(&job, 0, sizeof(job));
	job.webgl = webgl;
	job.vertex = vertex;
	job.fragment = fragment;
	link_on_stack(&job, stack);
	report(name, job.linked, job.log);
	free(job.log);
}

/*
 * One form of nesting: deep levels compile and link, 100000 are refused
 * without a crash.  The source is head, open the given times, middle, close
 * the given times, tail.
 */
static void
expect_nesting(
	const char *form,
	unsigned deep,
	const char *head,
	const char *open,
	const char *middle,
	const char *close,
	const char *tail)
{
	unsigned depths[2];
	static const char *vertex = "void main() { gl_Position = vec4(0.0); }\n";
	struct source source;
	char label[128];
	unsigned depth;
	unsigned index;

	depths[0] = deep;
	depths[1] = 100000U;
	for (index = 0U; index < 2U; index++) {
		depth = depths[index];

		/* A source as deep as asked (no longer than WebGL takes). */
		memset(&source, 0, sizeof(source));
		append(&source, head);
		if (strlen(open) * depth + strlen(close) * depth > GLSL_WEBGL_SOURCE_BYTES - 4096U)
			depth = (GLSL_WEBGL_SOURCE_BYTES - 4096U) / (unsigned)(strlen(open) + strlen(close));
		append_times(&source, open, depth);
		append(&source, middle);
		append_times(&source, close, depth);
		append(&source, tail);

		snprintf(label, sizeof(label), "nesting: %s %u levels", form, depth);
		if (index == 0U) {
			expect_link(label, 2U, vertex, source.text, 0U);
		} else {
			expect_log(label, 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, "the shader nests deeper than 128 levels");
		}
		free(source.text);
	}
}

/* Every way a source nests. */
static void
test_nesting(
	void)
{
	static const char *head = "#version 300 es\nprecision mediump float;\nuniform float u;\nuniform int n;\n"
		"out vec4 color;\nfloat f(float x) { return x; }\nvoid main() { float a = u; bool b = u > 0.0; int i[4]; i[n] = n; ";
	struct source source;
	char name[16];
	unsigned index;

	expect_nesting("parentheses", 120U, head, "(", "u", ")", "; color = vec4(a); }\n");
	source.text = NULL;
	append(&source, head);
	append(&source, "a = ");
	expect_nesting("parentheses in an expression", 120U, source.text, "(", "u", " + u)", "; color = vec4(a); }\n");
	free(source.text);
	source.text = NULL;
	append(&source, head);
	append(&source, "a = ");
	expect_nesting("unary", 120U, source.text, "- ", "u", "", "; color = vec4(a); }\n");
	expect_nesting("ternary chain", 120U, source.text, "b ? u : ", "u", "", "; color = vec4(a); }\n");
	expect_nesting("ternary inside", 120U, source.text, "b ? ", "u", " : u", "; color = vec4(a); }\n");
	expect_nesting("assignment", 120U, source.text, "a = ", "u", "", "; color = vec4(a); }\n");
	expect_nesting("function calls", 120U, source.text, "f(", "u", ")", "; color = vec4(a); }\n");
	expect_nesting("constructors", 120U, source.text, "float(", "u", ")", "; color = vec4(a); }\n");
	free(source.text);
	source.text = NULL;
	append(&source, head);
	append(&source, "a = float(");
	expect_nesting("subscripts", 120U, source.text, "i[", "n", "]", "); color = vec4(a); }\n");
	free(source.text);
	expect_nesting("blocks", 120U, head, "{", "", "}", " color = vec4(a); }\n");
	expect_nesting("ifs", 120U, head, "if (b) ", "a = u;", "", " color = vec4(a); }\n");

	/* The checker takes 64 loops, one inside another, at the most. */
	expect_nesting("loops", 60U, head, "for (int k = 0; k < 1; k++) ", "a += u;", "", " color = vec4(a); }\n");
	expect_nesting("#if parentheses", 120U, "#version 300 es\n#if ", "(", "1", ")",
		       "\n#endif\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(0.0); }\n");
	expect_macro_arguments(120U, NULL);
	expect_macro_arguments(200U, "the shader nests deeper than 128 levels");
	expect_macro_arguments(100000U, LOG_MACROS);
	expect_log("nesting: array sizes 100000 levels", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nvoid main() { float a[float[float[float[float[float[float[float[float[float[float[float[float[float[float["
		   "float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float["
		   "float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float["
		   "float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float["
		   "float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float["
		   "float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float["
		   "float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[float[",
		   0, "the shader nests deeper than 128 levels");

	/* Struct types that each hold the one before: the types are walked by calls too. */
	for (index = 0U; index < 2U; index++) {
		unsigned count;
		unsigned level;

		count = 120U;
		if (index == 1U)
			count = 2000U;
		source.text = NULL;
		append(&source, "#version 300 es\nprecision mediump float;\nstruct s0 { float x; };\n");
		for (level = 1U; level < count; level++) {
			char line[64];

			snprintf(line, sizeof(line), "struct s%u { s%u m; };\n", level, level - 1U);
			append(&source, line);
		}
		snprintf(name, sizeof(name), "s%u", count - 1U);
		append(&source, "uniform ");
		append(&source, name);
		append(&source, " deep;\nout vec4 color;\nvoid main() { ");
		append(&source, name);
		append(&source, " copy = deep; color = vec4(copy == deep); }\n");
		if (index == 0U) {
			expect_log("nesting: struct types 120 levels", 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, LOG_STRUCTS);
		} else {
			expect_log("nesting: struct types 2000 levels", 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, LOG_STRUCTS);
		}
		free(source.text);
	}

	/* Struct definitions inside struct definitions. */
	source.text = NULL;
	append(&source, "#version 300 es\nprecision mediump float;\n");
	append_times(&source, "struct { ", 100000U);
	expect_log("nesting: struct definitions 100000 levels", 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0,
		   "the shader nests deeper than 128 levels");
	free(source.text);
}

/* A call of a macro with another as its argument, depth deep: it links, or the log says message. */
static void
expect_macro_arguments(
	unsigned depth,
	const char *message)
{
	static const char *vertex = "void main() { gl_Position = vec4(0.0); }\n";
	struct source source;
	char label[128];

	source.text = NULL;
	append(&source, "#version 300 es\n#define G(x) x\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(");
	append_times(&source, "G(", depth);
	append(&source, "1.0");
	append_times(&source, ")", depth);
	append(&source, "); }\n");
	snprintf(label, sizeof(label), "nesting: macro arguments %u levels", depth);
	if (message == NULL) {
		expect_link(label, 2U, vertex, source.text, 0U);
	} else {
		expect_log(label, 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, message);
	}
	free(source.text);
}

/*
 * One form of a long chain of a fragment shader: head, first, part repeated
 * to the given parts, tail.  It compiles and links on a small thread, or is
 * refused.
 */
static void
expect_length(
	const char *form,
	const char *head,
	const char *first,
	const char *part,
	const char *tail,
	unsigned parts,
	int compiles)
{
	static const char *vertex = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
	struct source source;
	char label[128];

	source.text = NULL;
	append(&source, head);
	append(&source, first);
	append_times(&source, part, parts - 1U);
	append(&source, tail);
	snprintf(label, sizeof(label), "length: %s %u parts", form, parts);
	if (compiles) {
		expect_link(label, 2U, vertex, source.text, SMALL_STACK);
	} else {
		expect_log(label, 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, "the expression has more than 4096 parts");
	}
	free(source.text);
}

/* Long chains that take no deeper calls, up to the most a shader may have. */
static void
test_lengths(
	void)
{
	static const char *head = "#version 300 es\nprecision mediump float;\nuniform float u;\nuniform vec4 w;\nout vec4 color;\n"
		"vec2 g() { return w.xy; }\nvoid main() { float a = u; vec4 v = w; bool b = u > 0.0; int i = int(u); ";
	static const char *tail = "; color = vec4(a) + v; }\n";
	static const unsigned counts[] = { 4000U, 5000U };
	unsigned parts;
	unsigned index;
	int compiles;

	for (index = 0U; index < 2U; index++) {
		parts = counts[index];
		compiles = index == 0U;
		expect_length("sum", head, "a = a", "+a", tail, parts, compiles);
		expect_length("sum of uniforms", head, "a = u", "+u", tail, parts, compiles);
		expect_length("comma", head, "a = (a", ",u", ")\n; color = vec4(a) + v; }\n", parts, compiles);
		expect_length("swizzles", head, "a = v.xy", ".yx", ".x; color = vec4(a) + v; }\n", parts - 1U, compiles);
		expect_length("swizzles written", head, "v.xy", ".yx", " = vec2(u); color = v; }\n", parts - 1U, compiles);
		expect_length("swizzles of a call", head, "a = g()", ".yx", ".x; color = vec4(a); }\n", parts - 1U, compiles);
		expect_length("logical and", head, "b = b", " && b", "; color = vec4(b); }\n", parts, compiles);
		expect_length("logical with side effects", head, "b = b", " || (i++ > 0)", "; color = vec4(b, i, 0.0, 0.0); }\n", parts - 2U, compiles);
		expect_length("cheap ternary", head, "a = b ? u", "+u", " : 0.0; color = vec4(a); }\n", parts - 1U, compiles);
		expect_length("else if", head, "if (u > 1.0) a = 1.0;", " else if (u > 2.0) a = 2.0;", " else a = 3.0; color = vec4(a); }\n", parts, compiles);
	}
}

/* Returns the instruction that made an id (NULL: none of the constants and extended instructions). */
static const uint32_t *
definition(
	const uint32_t *words,
	size_t count,
	uint32_t id)
{
	size_t at;
	unsigned opcode;
	unsigned length;

	/* The constants and the extended instructions, the two a subscript may be. */
	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			break;
		if ((opcode == OP_CONSTANT || opcode == OP_EXT_INST) && words[at + 2U] == id)
			return words + at;
	}

	/* Not one of them. */
	return NULL;
}

/*
 * Reports whether every subscript of a module is a constant or the UMin of
 * something and a last element the case names (lasts: a bit for each), and
 * nothing takes a vector's component by a computed index.  clamps counts
 * the UMins, and those a subscript of a sampler array is compared by.
 */
static int
inside(
	const uint32_t *words,
	size_t count,
	uint32_t lasts,
	unsigned *clamps)
{
	const uint32_t *made;
	const uint32_t *last;
	size_t at;
	unsigned opcode;
	unsigned length;
	unsigned index;

	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			return 0;
		if (opcode == OP_VECTOR_EXTRACT_DYNAMIC)
			return 0;
		if (opcode == OP_I_EQUAL) {
			made = definition(words, count, words[at + 3U]);
			if (made != NULL && (made[0] & 0xffffU) == OP_EXT_INST && made[4] == STD450_UMIN) {
				last = definition(words, count, made[6]);
				if (last != NULL && last[3] < 32U && (lasts & (1U << last[3])) != 0U)
					(*clamps)++;
			}
		}
		if (opcode != OP_ACCESS_CHAIN)
			continue;

		/* Each index of the chain. */
		for (index = 4U; index < length; index++) {
			made = definition(words, count, words[at + index]);
			if (made == NULL)
				return 0;
			if ((made[0] & 0xffffU) == OP_CONSTANT)
				continue;
			if (made[4] != STD450_UMIN)
				return 0;
			last = definition(words, count, made[6]);
			if (last == NULL || (last[0] & 0xffffU) != OP_CONSTANT)
				return 0;
			if (last[3] >= 32U || (lasts & (1U << last[3])) == 0U)
				return 0;
			(*clamps)++;
		}
	}

	/* Succeeded: every subscript stays inside. */
	return 1;
}

/* Counts a module's instructions of an opcode. */
static unsigned
instructions(
	const uint32_t *words,
	size_t count,
	unsigned opcode)
{
	size_t at;
	unsigned length;
	unsigned found;

	found = 0U;
	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		if (length == 0U)
			break;
		if ((words[at] & 0xffffU) == opcode)
			found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/* Writes one module for spirv-val. */
static void
write_module(
	const char *name,
	unsigned stage,
	const uint32_t *words,
	size_t count)
{
	char path[512];
	const char *suffix;
	FILE *file;
	size_t written;
	size_t at;

	if (module_directory == NULL)
		return;

	/* The case's name as a file's. */
	suffix = "vert";
	if (stage == GLSL_STAGE_FRAGMENT)
		suffix = "frag";
	snprintf(path, sizeof(path), "%s/%s.%s.spv", module_directory, name, suffix);
	for (at = strlen(module_directory) + 1U; path[at] != '\0'; at++) {
		if (path[at] == ' ')
			path[at] = '-';
	}

	/* The words. */
	file = fopen(path, "wb");
	if (file == NULL) {
		report("write module", 0, path);
		return;
	}
	written = fwrite(words, sizeof(*words), count, file);
	if (fclose(file) != 0 || written != count)
		report("write module", 0, path);
}

/* Compiles a case's shader: a web page's, or (version 0) any other program's. */
static struct glsl_shader *
compile_case(
	unsigned stage,
	const char *source,
	unsigned webgl,
	char **log)
{
	struct glsl_shader *shader;

	/* Not a web page's. */
	if (webgl == 0U) {
		shader = glsl_compile(stage, source, 100U, log);
		return shader;
	}

	/* A web page's. */
	shader = glsl_compile_webgl(stage, source, webgl, 0U, 1U, log);
	return shader;
}

/* Compiles and links a case's two shaders; returns whether they did. */
static int
link_case(
	const struct subscripts *check,
	struct glsl_program *program)
{
	struct glsl_shader *vertex;
	struct glsl_shader *fragment;
	char *log;
	int status;

	/* Both shaders, saying which failed. */
	vertex = compile_case(GLSL_STAGE_VERTEX, check->vertex, check->webgl, &log);
	if (vertex == NULL) {
		report(check->name, 0, log);
		free(log);
		return 0;
	}
	free(log);
	fragment = compile_case(GLSL_STAGE_FRAGMENT, check->fragment, check->webgl, &log);
	if (fragment == NULL) {
		report(check->name, 0, log);
		free(log);
		glsl_shader_free(vertex);
		return 0;
	}
	free(log);

	/* The program. */
	status = glsl_link(vertex, fragment, NULL, 0U, program, &log);
	if (status != 0)
		report(check->name, 0, log);
	free(log);
	glsl_shader_free(vertex);
	glsl_shader_free(fragment);
	return status == 0;
}

/*
 * A program whose every computed subscript is brought inside, and whose
 * modules the drivers' parser takes.
 */
static void
check_subscripts(
	const struct subscripts *check)
{
	struct glsl_program program;
	const uint32_t *words;
	const char *refused;
	char label[128];
	unsigned clamps;
	unsigned stage;
	size_t count;
	int linked;
	int passed;

	linked = link_case(check, &program);
	if (!linked)
		return;

	/* Each stage's module. */
	passed = 1;
	clamps = 0U;
	for (stage = GLSL_STAGE_VERTEX; stage <= GLSL_STAGE_FRAGMENT; stage += GLSL_STAGE_FRAGMENT - GLSL_STAGE_VERTEX) {
		words = program.code[stage];
		count = program.words[stage];
		if (!inside(words, count, check->lasts, &clamps))
			passed = 0;
		write_module(check->name, stage, words, count);
		refused = webgl_front_end(words, count, stage == GLSL_STAGE_FRAGMENT, 0);
		if (refused == NULL)
			continue;
		if (check->taken) {
			snprintf(label, sizeof(label), "front end: %s", check->name);
			report(label, 0, refused);
		} else {
			printf("NOTE the drivers' parser refuses %s: %s\n", check->name, refused);
		}
	}

	/* A subscript computed at run time was there to check. */
	if (clamps == 0U)
		passed = 0;
	snprintf(label, sizeof(label), "subscripts: %s (%u brought inside)", check->name, clamps);
	report(label, passed, NULL);
	glsl_program_free(&program);
}

/*
 * Every kind of thing a shader can index, at an index it computes.  A web
 * page's 1.00 shader computes a subscript only from loop indices, or in a
 * vertex shader's uniforms, so the other cases are 3.00 es shaders.
 */
static void
test_subscripts(
	void)
{
	static const char *flat1 = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *flat3 = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *head1 = FRAGMENT_HEADER "uniform float u;\nuniform int n;\nuniform mat4 m;\n";
	static const char *head3 = "#version 300 es\nprecision mediump float;\nuniform float u;\nuniform int n;\nuniform uint k;\n"
		"uniform mat4 m;\nuniform mat4 q;\nout vec4 color;\n";
	static const struct {
		const char *name;
		unsigned webgl;
		const char *body;
		uint32_t lasts;
		int taken;
	} fragments[] = {
		{ "uniform array", 2U, "uniform float a[4];\nvoid main() { color = vec4(a[n]); }\n", 1U << 3, 1 },
		{ "uniform vector array", 2U, "uniform vec3 a[5];\nvoid main() { color = vec4(a[n].x); }\n", 1U << 4, 1 },
		{ "uniform vector component", 2U, "uniform vec3 a[5];\nvoid main() { color = vec4(a[n][n]); }\n",
		  (1U << 4) | (1U << 2), 1 },
		{ "local array read and written", 2U,
		  "void main() { float a[5]; a[n] = u; a[n + 1] += u; color = vec4(a[n]); }\n", 1U << 4, 1 },
		{ "global array", 2U, "float a[6];\nvoid main() { a[n] = u; color = vec4(a[n]); }\n", 1U << 5, 1 },
		{ "vector", 2U, "void main() { vec3 v = vec3(u); v[n] = u; v[n] += 1.0; color = vec4(v[n]); }\n", 1U << 2, 1 },
		{ "matrix column", 2U, "void main() { mat3 a = mat3(u); a[n] = vec3(u); color = vec4(a[n][n], a[n].x, 0.0, 1.0); }\n", 1U << 2, 1 },
		{ "struct arrays of arrays", 2U,
		  "struct s { float x[3]; };\nvoid main() { s a[4]; a[n].x[n] = u; color = vec4(a[n].x[n]); }\n", (1U << 3) | (1U << 2), 1 },
		{ "computed vector", 2U, "void main() { vec4 a = vec4(u); color = vec4((a * a)[n]); }\n", 1U << 3, 1 },
		{ "function vector", 2U, "vec2 f() { return vec2(u); }\nvoid main() { color = vec4(f()[n]); }\n", 1U << 1, 1 },
		{ "computed matrix", 2U, "void main() { color = (m * m)[n]; }\n", 1U << 3, 1 },
		{ "constructor", 2U, "void main() { color = vec4(vec3(u, 0.0, 1.0)[n]); }\n", 1U << 2, 1 },
		{ "out argument", 2U,
		  "void g(out float x) { x = u; }\nvoid main() { float a[3]; g(a[n]); color = vec4(a[n]); }\n", 1U << 2, 1 },
		{ "loop index", 1U,
		  "uniform float a[4];\nvoid main() { float s = 0.0; for (int i = 0; i < 4; i++) s += a[i]; gl_FragColor = vec4(s); }\n", 1U << 3, 1 },
		{ "sampler array", 1U,
		  "uniform sampler2D t[2];\nvoid main() { vec4 s = vec4(0.0); for (int i = 0; i < 2; i++) s += texture2D(t[i], vec2(u)); gl_FragColor = s; }\n",
		  1U << 1, 0 },
		{ "swizzle of swizzle", 2U,
		  "void main() { vec4 a[3]; a[n].zyx.x = u; color = vec4(a[n].xy.y, a[n].wz.yx.x, 0.0, 1.0); }\n", 1U << 2, 1 },
		{ "uniform block array", 2U, "uniform B { float a[3]; vec4 v[2]; } b;\n"
		  "void main() { color = vec4(b.a[n], b.v[n].x, 0.0, 1.0); }\n", (1U << 2) | (1U << 1), 1 },
		{ "uniform block vector and matrix", 2U, "uniform B { vec4 v; mat2x3 h; } b;\n"
		  "void main() { color = vec4(b.v[n], b.h[n][n], 0.0, 1.0); }\n", (1U << 3) | (1U << 1) | (1U << 2), 1 },
		{ "unsigned index", 2U, "void main() { float a[7]; a[k] = u; color = vec4(a[k]); }\n", 1U << 6, 1 },
		{ "function array", 2U, "float[3] f() { float a[3]; a[0] = u; a[1] = u; a[2] = u; return a; }\n"
		  "void main() { color = vec4(f()[n]); }\n", 1U << 2, 1 },
		{ "computed array", 2U, "void main() { float a[2] = float[2](u, u); float b[2]; b = a; color = vec4((b = a)[n]); }\n", 1U << 1, 1 },
		{ "non-square matrix", 2U, "void main() { mat4x2 a = mat4x2(u); color = vec4(a[n][n], 0.0, 0.0, 1.0); }\n", (1U << 3) | (1U << 1), 1 },
	};
	static const struct subscripts stages[] = {
		{ "varying array", 2U,
		  "#version 300 es\nin vec4 p;\nout float v[3];\nvoid main() { int i = int(p.x); v[i] = p.y; gl_Position = p; }\n",
		  "#version 300 es\nprecision mediump float;\nuniform int n;\nin float v[3];\nout vec4 color;\nvoid main() { color = vec4(v[n]); }\n",
		  1U << 2, 1 },
		{ "attribute matrix", 2U,
		  "#version 300 es\nin mat3 a;\nuniform int n;\nvoid main() { gl_Position = vec4(a[n], 1.0); }\n",
		  "#version 300 es\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(0.0); }\n",
		  1U << 2, 1 },
		{ "vertex uniform array", 1U,
		  "attribute vec4 p;\nuniform mat4 bones[24];\nvoid main() { gl_Position = bones[int(p.w)] * p; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  1U << 23, 1 },
	};
	struct subscripts check;
	struct source source;
	size_t index;

	/* The fragment shader's cases, then those of the two stages. */
	for (index = 0U; index < sizeof(fragments) / sizeof(fragments[0]); index++) {
		source.text = NULL;
		if (fragments[index].webgl == 1U) {
			append(&source, head1);
			check.vertex = flat1;
		} else {
			append(&source, head3);
			check.vertex = flat3;
		}
		append(&source, fragments[index].body);
		check.name = fragments[index].name;
		check.webgl = fragments[index].webgl;
		check.fragment = source.text;
		check.lasts = fragments[index].lasts;
		check.taken = fragments[index].taken;
		check_subscripts(&check);
		free(source.text);
	}
	for (index = 0U; index < sizeof(stages) / sizeof(stages[0]); index++)
		check_subscripts(&stages[index]);
}

/* A subscript with a side effect runs once: one integer addition for each i++ (3.00 es shaders, as above). */
static void
test_once(
	void)
{
	static const char *vertex = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *head = "#version 300 es\nprecision mediump float;\nuniform int n;\nuniform float u;\nout vec4 color;\n";
	static const struct {
		const char *name;
		const char *body;
		unsigned additions;
	} cases[] = {
		{ "array add", "void main() { float a[3]; int i = n; a[i++] += 1.0; color = vec4(a[0]); }\n", 1U },
		{ "vector add", "void main() { vec3 a; int i = n; a[i++] += 1.0; color = vec4(a, 1.0); }\n", 1U },
		{ "swizzle written", "void main() { vec4 a[3]; int i = n; a[i++].xy.x = u; color = a[0]; }\n", 1U },
		{ "swizzle read", "void main() { vec4 a[3]; int i = n; color = vec4(a[i++].zy.x); }\n", 1U },
		{ "index of a swizzle", "void main() { vec4 a[3]; int i = n; color = vec4(a[i++].zy[0]); }\n", 1U },
		{ "swizzle of a computed index", "vec4 f() { return vec4(u); }\n"
		  "void main() { int i = n; color = vec4(f()[i++]) + f().xy.yx.xxxx; }\n", 1U },
		{ "matrix", "void main() { mat3 a; int i = n; a[i++][i++] += 1.0; color = vec4(a[0], 1.0); }\n", 2U },
		{ "component of a swizzle added to", "void main() { vec4 a[3]; int i = n; a[i++].zyx[n] += 1.0; color = a[0]; }\n", 1U },
		{ "component of a swizzle stepped", "void main() { vec4 a[3]; int i = n; a[i++].zyx[n]++; color = a[0]; }\n", 1U },
		{ "component of a swizzle given", "void g(inout float x) { x = u; }\n"
		  "void main() { vec4 a[3]; int i = n; g(a[i++].zyx[n]); color = a[0]; }\n", 1U },
		{ "component of two swizzles", "void main() { vec4 a[3]; int i = n; a[i++].xy.yx[n] = u; color = a[0]; }\n", 1U },
	};
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	char label[128];
	unsigned additions;
	unsigned webgl;
	size_t index;
	int linked;

	/* Each shader as a web page's, then as any other program's. */
	for (webgl = 0U; webgl <= 2U; webgl += 2U)
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		append(&source, head);
		append(&source, cases[index].body);
		check.name = cases[index].name;
		check.webgl = webgl;
		check.vertex = vertex;
		check.fragment = source.text;
		linked = link_case(&check, &program);
		if (linked) {
			additions = instructions(program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT], OP_I_ADD);
			snprintf(label, sizeof(label), "once: %s, webgl %u (%u additions)", cases[index].name, webgl, additions);
			report(label, additions == cases[index].additions, NULL);
			snprintf(label, sizeof(label), "once %u %s", webgl, cases[index].name);
			write_module(label, GLSL_STAGE_FRAGMENT, program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT]);
			glsl_program_free(&program);
		}
		free(source.text);
	}
}


/* A program of an aggregate of many parts, whose modules the drivers' parser takes. */
static void
check_size(
	const char *form,
	unsigned webgl,
	unsigned parts,
	const char *fragment)
{
	char label[128];

	/* Named by the form and the size. */
	snprintf(label, sizeof(label), "size: %s of %u, webgl %u", form, parts, webgl);
	check_module(label, webgl, fragment);
}

/* A fragment shader that compiles and links, and whose module the drivers' parser takes. */
static void
check_module(
	const char *label,
	unsigned webgl,
	const char *fragment)
{
	static const char *vertex = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n";
	struct subscripts check;
	struct glsl_program program;
	const uint32_t *words;
	const char *refused;
	size_t count;
	int linked;

	/* Compiled and linked. */
	memset(&check, 0, sizeof(check));
	check.name = label;
	check.webgl = webgl;
	check.vertex = vertex;
	check.fragment = fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;

	/* The fragment module, as spirv-val and a driver read it. */
	words = program.code[GLSL_STAGE_FRAGMENT];
	count = program.words[GLSL_STAGE_FRAGMENT];
	write_module(label, GLSL_STAGE_FRAGMENT, words, count);
	refused = webgl_front_end(words, count, 1, 0);
	report(label, refused == NULL, refused);
	glsl_program_free(&program);
}

/* Aggregates of about as many parts as the compiler's small tables hold, and of many more. */
static void
test_sizes(
	void)
{
	static const char *head = "#version 300 es\nprecision highp float;\nuniform int n;\nuniform float u;\nout vec4 color;\n";
	static const unsigned sizes[] = { 1U, 61U, 62U, 63U, 64U, 65U, 66U, 100U, 200U };
	struct source source;
	char text[256];
	unsigned parts;
	unsigned webgl;
	unsigned size;
	unsigned index;

	/* Each size in both languages. */
	memset(&source, 0, sizeof(source));
	for (size = 0U; size < sizeof(sizes) / sizeof(sizes[0]); size++) {
		parts = sizes[size];
		for (webgl = 0U; webgl <= 2U; webgl += 2U) {
			/* A local array, first zero. */
			snprintf(text, sizeof(text), "void main() { float a[%u]; a[%u] = u; color = vec4(a[0], a[%u], 0.0, 1.0); }\n", parts, parts - 1U, parts - 1U);
			source.length = 0U;
			append(&source, head);
			append(&source, text);
			check_size("local array", webgl, parts, source.text);

			/* A constant array from as many arguments, its last value followed by another member. */
			source.length = 0U;
			append(&source, head);
			snprintf(text, sizeof(text), "struct s { float a[%u]; float b; };\nconst s k = s(float[](1.0", parts);
			append(&source, text);
			append_times(&source, ", 2.0", parts - 1U);
			append(&source, "), 3.0);\nvoid main() { s v = k; color = vec4(v.a[0], v.b, k.b, 1.0); }\n");
			check_size("constant array", webgl, parts, source.text);

			/* An array made of values known at run time. */
			source.length = 0U;
			append(&source, head);
			append(&source, "void main() { color = vec4(float[](u");
			append_times(&source, ", u", parts - 1U);
			append(&source, ")[0]); }\n");
			check_size("constructed array", webgl, parts, source.text);

			/* A uniform struct of as many members, read whole and by its last member. */
			source.length = 0U;
			append(&source, head);
			append(&source, "struct s {");
			for (index = 0U; index < parts; index++) {
				snprintf(text, sizeof(text), " float m%u;", index);
				append(&source, text);
			}
			snprintf(text, sizeof(text), " };\nuniform s k;\nvoid main() { s v = k; color = vec4(v.m0, v.m%u, k.m%u, 1.0); }\n", parts - 1U, parts - 1U);
			append(&source, text);
			check_size("uniform struct", webgl, parts, source.text);

			/* The same struct in a uniform block. */
			source.length = 0U;
			append(&source, head);
			append(&source, "struct s {");
			for (index = 0U; index < parts; index++) {
				snprintf(text, sizeof(text), " float m%u;", index);
				append(&source, text);
			}
			snprintf(text, sizeof(text), " };\nuniform b { s k; };\nvoid main() { s v = k; color = vec4(v.m0, k.m%u, 0.0, 1.0); }\n", parts - 1U);
			append(&source, text);
			check_size("struct in a block", webgl, parts, source.text);

			/* As many uniforms, all used. */
			source.length = 0U;
			append(&source, head);
			for (index = 0U; index < parts; index++) {
				snprintf(text, sizeof(text), "uniform vec4 v%u;\n", index);
				append(&source, text);
			}
			append(&source, "void main() { color = vec4(0.0);\n");
			for (index = 0U; index < parts; index++) {
				snprintf(text, sizeof(text), "color += v%u;\n", index);
				append(&source, text);
			}
			append(&source, "}\n");
			check_size("uniforms", webgl, parts, source.text);
		}
	}

	/* A uniform array read whole. */
	snprintf(text, sizeof(text), "uniform float a[200];\nvoid main() { float v[200] = a; color = vec4(v[199]); }\n");
	source.length = 0U;
	append(&source, head);
	append(&source, text);
	check_size("uniform array", 2U, 200U, source.text);
	free(source.text);
}

/* Types of more values than one may hold are refused with the reason. */
static void
test_values(
	void)
{
	static const char *more = "a type of more than 32768 values";
	static const char *const refused[] = {
		"void main() { float a[32769]; color = vec4(a[0]); }\n",
		"void main() { vec4 a[1073741825]; color = a[0]; }\n",
		"void main() { mat4 a[2147483647]; color = a[0][0]; }\n",
		"struct s { float a[20000]; float b[20000]; };\nvoid main() { s v; color = vec4(v.a[0]); }\n",
		"struct s { float a[256]; };\nstruct t { s b[16777216]; };\nvoid main() { t v; color = vec4(v.b[0].a[0]); }\n",
		"uniform float a[40000];\nvoid main() { color = vec4(a[0]); }\n",
		"struct s { float a[32768]; };\nvoid main() { s v; color = vec4(s[](v, v)[0].a[0]); }\n"
	};
	static const char *head = "#version 300 es\nprecision highp float;\nout vec4 color;\n";
	struct source source;
	unsigned index;

	/* Each form. */
	memset(&source, 0, sizeof(source));
	for (index = 0U; index < sizeof(refused) / sizeof(refused[0]); index++) {
		source.length = 0U;
		append(&source, head);
		append(&source, refused[index]);
		expect_log("values: too many", 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, more);
	}

	/* The most a web page's may hold. */
	expect_ok("values: the most", 2U, GLSL_STAGE_FRAGMENT, 0U,
		  "#version 300 es\nprecision highp float;\nout vec4 color;\nvoid main() { float a[32768]; color = vec4(a[0]); }\n");
	free(source.text);
}

/* mod of a float and of each vector, the divisor a vector of the same size or a float. */
static void
test_mod(
	void)
{
	static const char *head = "#version 300 es\nprecision highp float;\nuniform vec4 u;\nout vec4 color;\n";
	static const char *types[] = { "float", "vec2", "vec3", "vec4" };
	static const char *swizzles[] = { ".x", ".xy", ".xyz", "" };
	struct source source;
	char text[256];
	char label[128];
	unsigned index;

	/* A divisor of the same type, then a float divisor. */
	memset(&source, 0, sizeof(source));
	for (index = 0U; index < 4U; index++) {
		snprintf(text, sizeof(text), "void main() { %s f = mod(u%s, u%s); color = vec4(0.0); color%s = f; }\n",
			 types[index], swizzles[index], swizzles[index], swizzles[index]);
		source.length = 0U;
		append(&source, head);
		append(&source, text);
		snprintf(label, sizeof(label), "mod: %s %s", types[index], types[index]);
		check_module(label, 2U, source.text);

		snprintf(text, sizeof(text), "void main() { %s f = mod(u%s, u.w); color = vec4(0.0); color%s = f; }\n",
			 types[index], swizzles[index], swizzles[index]);
		source.length = 0U;
		append(&source, head);
		append(&source, text);
		snprintf(label, sizeof(label), "mod: %s float", types[index]);
		check_module(label, 2U, source.text);
	}

	/* The one buffer all the cases were written in. */
	free(source.text);
}

/* The built-in count of texture units is the one the context answers, sixteen. */
static void
test_units(
	void)
{
	static const char *fragment =
		"#version 300 es\nprecision highp float;\nout vec4 color;\n"
		"int above[17 - gl_MaxCombinedTextureImageUnits];\n"
		"int below[gl_MaxCombinedTextureImageUnits - 15];\n"
		"void main() { above[0] = 1; below[0] = 2; color = vec4(float(above[0] + below[0])); }\n";

	/* Both arrays have one element only when the count is sixteen. */
	check_module("units: combined texture image units", 2U, fragment);
}

/* modf of a float and of each vector, its whole part into every kind of place; and the constants of the language's limits. */
static void
test_modf(
	void)
{
	static const char *head = "#version 300 es\nprecision highp float;\nuniform vec4 u;\nout vec4 color;\n";
	static const char *types[] = { "float", "vec2", "vec3", "vec4" };
	static const char *swizzles[] = { ".x", ".xy", ".xyz", "" };
	static const char *others[] = {
		"void main() { vec4 v = u; float f = modf(v.x * 8.0, v.x); color = vec4(f, v.x, 0.0, 1.0); }\n",
		"void main() { vec4 v; float f = modf(u.x, v.w); f += modf(v.w, v.w); color = vec4(f, v.w, 0.0, 1.0); }\n",
		"void main() { vec4 v; vec2 f = modf(u.xy, v.zx); color = vec4(f, v.zx); }\n",
		"void main() { float a[3]; int i = int(u.y); float f = modf(u.x, a[i]); color = vec4(f, a[i], 0.0, 1.0); }\n",
		"void main() { mat2 m; vec2 f = modf(u.xy, m[1]); color = vec4(f, m[1]); }\n",
		"float g(float x) { float w; return modf(x, w) + w; }\nvoid main() { color = vec4(g(1.5), g(u.x), 0.0, 1.0); }\n",
		"void main() { modf(u.x, color.x); color.yzw = u.yzw; }\n",
		"int a[gl_MaxVertexOutputVectors + gl_MaxFragmentInputVectors + gl_MaxProgramTexelOffset + gl_MinProgramTexelOffset];\n"
		"void main() { a[0] = gl_MaxVertexUniformVectors + gl_MaxFragmentUniformVectors; color = vec4(float(a[0])); }\n"
	};
	struct source source;
	char text[256];
	char label[128];
	unsigned index;

	/* Each type. */
	memset(&source, 0, sizeof(source));
	for (index = 0U; index < 4U; index++) {
		snprintf(text, sizeof(text), "void main() { %s w; %s f = modf(u%s, w); color = vec4(0.0); color%s = f + w; }\n",
			 types[index], types[index], swizzles[index], swizzles[index]);
		source.length = 0U;
		append(&source, head);
		append(&source, text);
		snprintf(label, sizeof(label), "modf: %s", types[index]);
		check_module(label, 2U, source.text);
	}

	/* The whole part into a component, a swizzle, an element, a column, an output, and the constants. */
	for (index = 0U; index < sizeof(others) / sizeof(others[0]); index++) {
		source.length = 0U;
		append(&source, head);
		append(&source, others[index]);
		snprintf(label, sizeof(label), "modf: place %u", index);
		check_module(label, 2U, source.text);
	}

	/* It came with GLSL ES 3.00, and its whole part must be a place. */
	expect_log("modf: not in 1.00", 1U, GLSL_STAGE_FRAGMENT, 0U,
		   FRAGMENT_HEADER "void main() { float w; gl_FragColor = vec4(modf(1.5, w)); }\n", 0, "built-in 'modf'");
	expect_ok("modf: a 1.00 shader's own, and round", 1U, GLSL_STAGE_FRAGMENT, 0U,
		  FRAGMENT_HEADER "uniform float u;\nfloat round(float x) { return floor(x + 0.5); }\nfloat modf(float x, out float w) { w = round(x); return x - w; }\n"
		  "void main() { float w; gl_FragColor = vec4(modf(u, w), w, round(u), 1.0); }\n");
	expect_log("modf: not redefined in 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision highp float;\nout vec4 color;\nfloat round(float x) { return x; }\nvoid main() { color = vec4(round(1.0)); }\n",
		   0, "cannot redefine built-in function 'round'");
	source.length = 0U;
	append(&source, head);
	append(&source, "void main() { color = vec4(modf(u.x, 1.0)); }\n");
	expect_log("modf: into a constant", 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, "error");
	free(source.text);
}

/*
 * A 1.00 shader that a web page may have (message NULL) or may not, with a
 * log that says message, in a context of either WebGL version.  A refused
 * one still compiles outside a web page, where Appendix A does not apply.
 */
static void
expect_limit(
	const char *name,
	unsigned stage,
	const char *source,
	const char *message)
{
	struct glsl_shader *shader;
	char label[160];
	char *log;

	/* Both versions of WebGL. */
	snprintf(label, sizeof(label), "%s, webgl 2", name);
	if (message == NULL) {
		expect_ok(name, 1U, stage, 0U, source);
		expect_ok(label, 2U, stage, 0U, source);
		return;
	}
	expect_log(name, 1U, stage, 0U, source, 0, message);
	expect_log(label, 2U, stage, 0U, source, 0, message);

	/* A program that is not a web page takes it. */
	shader = glsl_compile_features(stage, source, 100U, GLSL_FEATURES_ALL, &log);
	snprintf(label, sizeof(label), "%s, not WebGL", name);
	report(label, shader != NULL, log);
	glsl_shader_free(shader);
	free(log);
}

/*
 * Links a fragment shader (of 1.00 when webgl is 1, of 3.00 es when 2, not
 * a web page's when 0, then 3.00 es) and checks how many of its loops
 * count their rounds: each counting loop compares the count with the limit
 * once.  The module is read by the drivers' parser and kept for spirv-val.
 */
static void
expect_rounds(
	const char *name,
	unsigned webgl,
	const char *fragment,
	unsigned guards)
{
	static const char *vertex1 = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *vertex3 = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n";
	struct subscripts check;
	struct glsl_program program;
	const uint32_t *words;
	const char *refused;
	char label[128];
	unsigned found;
	size_t count;
	int linked;

	/* The program, of the version of its fragment shader. */
	memset(&check, 0, sizeof(check));
	check.name = name;
	check.webgl = webgl;
	check.vertex = vertex1;
	if (webgl != 1U)
		check.vertex = vertex3;
	check.fragment = fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;

	/* The comparisons the guard of a loop makes. */
	words = program.code[GLSL_STAGE_FRAGMENT];
	count = program.words[GLSL_STAGE_FRAGMENT];
	found = instructions(words, count, OP_U_LESS_THAN_EQUAL);
	snprintf(label, sizeof(label), "rounds: %s (%u counting loops, expected %u)", name, found, guards);
	report(label, found == guards, NULL);

	/* As a driver reads it, and for spirv-val. */
	refused = webgl_front_end(words, count, 1, 0);
	if (refused != NULL) {
		snprintf(label, sizeof(label), "front end: %s", name);
		report(label, 0, refused);
	}
	write_module(name, GLSL_STAGE_FRAGMENT, words, count);
	glsl_program_free(&program);
}

/*
 * A web page's shader counts the rounds of its loops only when they may
 * run past a million: every loop's rounds times those around it, the calls'
 * with them.  The expected counting loops follow from that sum.
 */
static void
test_rounds(
	void)
{
	static const char *head1 = FRAGMENT_HEADER "uniform float u;\nfloat s = 0.0;\n"
		"void f() { for (int i = 0; i < 600000; i++) s += u; }\n";
	static const char *head3 = "#version 300 es\nprecision mediump float;\nuniform float u;\nuniform int n;\n"
		"float s = 0.0;\nout vec4 colour;\n"
		"void f() { for (int i = 0; i < 600; i++) s += u; }\n"
		"void g(inout int x) { x += 0; }\n";
	static const struct {
		const char *name;
		unsigned webgl;
		const char *body;
		unsigned guards;
	} cases[] = {
		{ "1.00, 100 by 100", 1U, "for (int i = 0; i < 100; i++) for (int j = 0; j < 100; j++) s += u;", 0U },
		{ "1.00, 2000 by 2000", 1U, "for (int i = 0; i < 2000; i++) for (int j = 0; j < 2000; j++) s += u;", 2U },
		{ "1.00, the limit itself", 1U, "for (int i = 0; i < 1000000; i++) s += u;", 0U },
		{ "1.00, one past the limit", 1U, "for (int i = 0; i < 1000001; i++) s += u;", 1U },
		{ "1.00, or-equal under", 1U, "for (int i = 0; i <= 999999; i++) s += u;", 0U },
		{ "1.00, or-equal past", 1U, "for (int i = 0; i <= 1000000; i++) s += u;", 1U },
		{ "1.00, falling under", 1U, "for (int i = 1000000; i > 0; i--) s += u;", 0U },
		{ "1.00, falling past", 1U, "for (int i = 1000000; i >= 0; i--) s += u;", 1U },
		{ "1.00, not equal under", 1U, "for (int i = 0; i != 2000000; i += 2) s += u;", 0U },
		{ "1.00, not equal that never lands", 1U, "for (int i = 0; i != 3; i += 2) s += u;", 1U },
		{ "1.00, a step away from the bound", 1U, "for (int i = 0; i < 4; i--) s += u;", 1U },
		{ "1.00, an int past its range", 1U, "for (int i = 2147483640; i < 2147483647; i += 10) s += u;", 1U },
		{ "1.00, a float loop", 1U, "for (float x = 0.0; x < 1000.0; x += 1.0) s += u;", 0U },
		{ "1.00, a float step rounded away", 1U, "for (float x = 16777216.0; x < 16777220.0; x += 1.0) s += u;", 1U },
		{ "1.00, two loops in a row under", 1U, "for (int i = 0; i < 500000; i++) s += u; for (int i = 0; i < 500000; i++) s += u;", 0U },
		{ "1.00, two loops in a row past", 1U, "for (int i = 0; i < 500000; i++) s += u; for (int i = 0; i < 500001; i++) s += u;", 2U },
		{ "1.00, both branches", 1U, "if (u > 0.0) { for (int i = 0; i < 600000; i++) s += u; } else { for (int i = 0; i < 600000; i++) s -= u; }", 2U },
		{ "1.00, a function once", 1U, "f();", 0U },
		{ "1.00, a function twice", 1U, "f(); f();", 2U },
		{ "3.00, a counted loop", 2U, "for (int i = 0; i < 100; i++) s += u;", 0U },
		{ "3.00, while (true)", 2U, "while (true) { s += u; if (s > 1.0) break; }", 1U },
		{ "3.00, do", 2U, "do { s += u; } while (s < 1.0);", 1U },
		{ "3.00, a body that writes the index", 2U, "for (int i = 0; i < 4; i++) { i += 0; }", 1U },
		{ "3.00, an inout argument writes the index", 2U, "for (int i = 0; i < 4; i++) g(i);", 1U },
		{ "3.00, a bound not constant", 2U, "for (int i = 0; i < n; i++) s += u;", 1U },
		{ "3.00, a while in a loop that runs no round", 2U, "for (int i = 0; i < 0; i++) { while (true) { } }", 0U },
		{ "3.00, a function's loop in a loop", 2U, "for (int i = 0; i < 2000; i++) f();", 2U },
		{ "3.00, a function's loop in a short loop", 2U, "for (int i = 0; i < 1000; i++) f();", 0U },
		{ "not a web page, while (true)", 0U, "while (true) { s += u; if (s > 1.0) break; }", 0U },
	};
	struct source source;
	unsigned index;

	/* Room for a case's source. */
	memset(&source, 0, sizeof(source));
	source.text = malloc(SOURCE_ROOM);
	if (source.text == NULL) {
		report("rounds: room", 0, NULL);
		return;
	}

	/* Each case's main. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.length = 0U;
		source.text[0] = '\0';
		if (cases[index].webgl == 1U) {
			append(&source, head1);
			append(&source, "void main() { ");
			append(&source, cases[index].body);
			append(&source, " gl_FragColor = vec4(s); }\n");
		} else {
			append(&source, head3);
			append(&source, "void main() { ");
			append(&source, cases[index].body);
			append(&source, " colour = vec4(s); }\n");
		}
		expect_rounds(cases[index].name, cases[index].webgl, source.text, cases[index].guards);
	}

	/* A long sum inside a loop is counted without a deep stack of calls. */
	source.length = 0U;
	source.text[0] = '\0';
	append(&source, head3);
	append(&source, "void main() { while (s < 1.0) { s += u");
	append_times(&source, " + u", 4000U);
	append(&source, "; } colour = vec4(s); }\n");
	expect_link("rounds: a long sum in a loop, on a small thread", 2U,
		    "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n", source.text, SMALL_STACK);
	free(source.text);
}

/* Appendix A's loops: what a for loop's head may be, and what may not write its index. */
static void
test_loops(
	void)
{
	static const char *head = FRAGMENT_HEADER "uniform int n;\nuniform float u;\nvoid f(inout int x) { x = 1; }\n"
		"int g(int x) { return x; }\nconst int N = 4;\n";
	static const struct {
		const char *name;
		const char *body;
		const char *message;
	} cases[] = {
		{ "less", "for (int i = 0; i < 4; i++) { s += u; }", NULL },
		{ "greater", "for (int i = 4; i > 0; i--) { s += u; }", NULL },
		{ "less or equal", "for (int i = 0; i <= 4; ++i) { s += u; }", NULL },
		{ "greater or equal", "for (int i = 4; i >= 0; --i) { s += u; }", NULL },
		{ "equal", "for (int i = 0; i == 0; i += 2) { s += u; }", NULL },
		{ "not equal", "for (int i = 4; i != 0; i -= 2) { s += u; }", NULL },
		{ "float index", "for (float x = 0.0; x < 1.0; x += 0.25) { s += x; }", NULL },
		{ "constant expressions", "for (int i = 2 * 3; i < N + int(1.5); i++) { s += u; }", NULL },
		{ "break and continue", "for (int i = 0; i < 4; i++) { if (i == 2) continue; if (s > u) break; s += u; }", NULL },
		{ "nested", "float a[16]; for (int i = 0; i < 16; i++) a[i] = 0.0; for (int i = 0; i < 4; i++) "
		  "{ for (int j = 0; j < 2; j++) { s += a[i * 2 + j] + a[i + j] + a[N - 1 - i]; } }", NULL },
		{ "an index passed in", "for (int i = 0; i < 4; i++) { s += float(g(i)); }", NULL },
		{ "while", "while (s < 1.0) { s += 0.1; }", "a WebGL shader of 1.00 cannot use 'while' loops" },
		{ "do", "do { s += 0.1; } while (s < 1.0);", "a WebGL shader of 1.00 cannot use 'do' loops" },
		{ "no init", "int i = 0; for (; i < 4; i++) { s += u; }", "a for loop needs its declaration" },
		{ "no condition", "for (int i = 0; ; i++) { if (i > 3) break; }", "a for loop needs its declaration" },
		{ "no expression", "for (int i = 0; i < 4; ) { break; }", "a for loop needs its declaration" },
		{ "declared outside", "int i; for (i = 0; i < 4; i++) { s += u; }", LOG_DECLARED },
		{ "two variables", "for (int i = 0, j = 0; i < 4; i++) { s += u; }", LOG_DECLARED },
		{ "bool index", "for (bool b = false; b == false; b = true) { s += u; }", LOG_DECLARED },
		{ "start at a variable", "int m = 0; for (int i = m; i < 4; i++) { s += u; }", LOG_DECLARED },
		{ "constant on the left", "for (int i = 0; 4 > i; i++) { s += u; }", LOG_CONDITION },
		{ "uniform bound", "for (int i = 0; i < n; i++) { s += u; }", LOG_CONDITION },
		{ "variable bound", "int m = 4; for (int i = 0; i < m; i++) { s += u; }", LOG_CONDITION },
		{ "two conditions", "for (int i = 0; i < 4 && true; i++) { s += u; }", LOG_CONDITION },
		{ "times", "for (int i = 1; i < 4; i *= 2) { s += u; }", LOG_STEP },
		{ "add and assign", "for (int i = 0; i < 4; i = i + 1) { s += u; }", LOG_STEP },
		{ "variable step", "for (int i = 0; i < 4; i += n) { s += u; }", LOG_STEP },
		{ "comma step", "int j = 0; for (int i = 0; i < 4; i++, j++) { s += u; }", LOG_STEP },
		{ "assigned in the body", "for (int i = 0; i < 4; i++) { i = 0; }", LOG_WRITTEN },
		{ "added to in the body", "for (int i = 0; i < 4; i++) { i += 1; }", LOG_WRITTEN },
		{ "incremented in the body", "for (int i = 0; i < 4; i++) { i++; }", LOG_WRITTEN },
		{ "written through inout", "for (int i = 0; i < 4; i++) { f(i); }", LOG_WRITTEN },
		{ "outer index in an inner loop", "for (int i = 0; i < 4; i++) { for (int j = 0; j < 4; j++) { i = j; } }", LOG_WRITTEN },
		{ "outer index in an inner head", "for (int i = 0; i < 4; i++) { for (int j = 0; j < 4; i++) { } }", LOG_WRITTEN },
	};
	char source[1024];
	char label[128];
	size_t index;

	/* Each body in a main of a fragment shader. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(source, sizeof(source), "%svoid main() { float s = 0.0; %s gl_FragColor = vec4(s); }\n", head, cases[index].body);
		snprintf(label, sizeof(label), "loops: %s", cases[index].name);
		expect_limit(label, GLSL_STAGE_FRAGMENT, source, cases[index].message);
	}

	/* A 3.00 es shader of WebGL 2 is not held to them. */
	expect_ok("loops: 3.00 es", 2U, GLSL_STAGE_FRAGMENT, 0U,
		  "#version 300 es\nprecision mediump float;\nuniform int n;\nout vec4 color;\n"
		  "void main() { float a[4]; int i = 0; while (i < n) { a[i] = 1.0; i++; } do { i--; } while (i > 0); "
		  "for (int k = 0; k < n; k++) a[k] = 2.0; color = vec4(a[n]); }\n");

	/* A function that nothing calls keeps the rules too. */
	snprintf(source, sizeof(source), "%svoid unused() { float x = 0.0; while (x < 1.0) x += 0.1; }\nvoid main() { gl_FragColor = vec4(0.0); }\n", head);
	expect_limit("loops: in a function not called", GLSL_STAGE_FRAGMENT, source, "a WebGL shader of 1.00 cannot use 'while' loops");
}

/* Appendix A's subscripts: constant-index expressions, but for a vertex shader's uniforms. */
static void
test_indices(
	void)
{
	static const char *refused = "a subscript is built of constants and loop indices only";
	static const char *fragment_head = FRAGMENT_HEADER "uniform int n;\nuniform float u;\n";
	static const struct {
		const char *name;
		unsigned stage;
		const char *source;
		int allowed;
	} cases[] = {
		{ "vertex uniform array by an attribute", GLSL_STAGE_VERTEX,
		  "attribute float k;\nuniform vec4 a[8];\nvoid main() { gl_Position = a[int(k)]; }\n", 1 },
		{ "fragment uniform array", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "uniform int n;\nuniform vec4 a[8];\nvoid main() { gl_FragColor = a[n]; }\n", 0 },
		{ "vertex array of its own", GLSL_STAGE_VERTEX,
		  "attribute float k;\nvoid main() { float a[4]; a[0] = 1.0; gl_Position = vec4(a[int(k)]); }\n", 0 },
		{ "vertex varying", GLSL_STAGE_VERTEX,
		  "attribute float k;\nvarying float v[4];\nvoid main() { v[int(k)] = 1.0; gl_Position = vec4(0.0); }\n", 0 },
		{ "uniform struct array member", GLSL_STAGE_VERTEX,
		  "struct s { float a[4]; };\nattribute float k;\nuniform s u;\nvoid main() { gl_Position = vec4(u.a[int(k)]); }\n", 1 },
		{ "uniform vector", GLSL_STAGE_VERTEX,
		  "attribute float k;\nuniform vec4 w;\nvoid main() { gl_Position = vec4(w[int(k)]); }\n", 1 },
		{ "vertex sampler array", GLSL_STAGE_VERTEX,
		  "attribute float k;\nuniform sampler2D t[2];\nvoid main() { gl_Position = texture2D(t[int(k)], vec2(0.0)); }\n", 0 },
		{ "function value", GLSL_STAGE_VERTEX,
		  "attribute float k;\nvec4 f() { return vec4(1.0); }\nvoid main() { gl_Position = vec4(f()[int(k)]); }\n", 0 },
		{ "vector by loop index", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "void main() { vec4 v = vec4(1.0); float s = 0.0; for (int i = 0; i < 4; i++) s += v[i]; gl_FragColor = vec4(s); }\n", 1 },
		{ "matrix by loop indices", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "void main() { mat4 m = mat4(1.0); float s = 0.0; for (int i = 0; i < 4; i++) "
		  "for (int j = 0; j < 4; j++) s += m[i][j]; gl_FragColor = vec4(s); }\n", 1 },
		{ "built-in of a loop index", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "void main() { float a[4]; float s = 0.0; for (int i = 0; i < 4; i++) "
		  "{ a[i] = 1.0; s += a[int(min(float(i), 3.0))] + a[int(vec2(i, 0)[0])]; } gl_FragColor = vec4(s); }\n", 1 },
		{ "loop index after its loop", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "void main() { float a[4]; int k = 0; for (int i = 0; i < 4; i++) a[i] = 1.0; gl_FragColor = vec4(a[k]); }\n", 0 },
		{ "function of a loop index", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "int g(int x) { return x; }\nvoid main() { float a[4]; for (int i = 0; i < 4; i++) a[g(i)] = 1.0; gl_FragColor = vec4(a[0]); }\n", 0 },
		{ "variable in an index expression", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "uniform int n;\nvoid main() { float a[4]; for (int i = 0; i < 4; i++) a[i + n] = 1.0; gl_FragColor = vec4(a[0]); }\n", 0 },
		{ "written in a subscript", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "void main() { float a[4]; int k = 0; a[k++] = 1.0; gl_FragColor = vec4(a[0]); }\n", 0 },
	};
	const char *message;
	char source[1024];
	char label[128];
	size_t index;

	/* Each shader. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(label, sizeof(label), "indices: %s", cases[index].name);
		message = refused;
		if (cases[index].allowed)
			message = NULL;
		expect_limit(label, cases[index].stage, cases[index].source, message);
	}

	/* A function that nothing calls keeps the rules too. */
	snprintf(source, sizeof(source), "%sfloat unused() { float a[2]; a[0] = 1.0; return a[n]; }\nvoid main() { gl_FragColor = vec4(u); }\n", fragment_head);
	expect_limit("indices: in a function not called", GLSL_STAGE_FRAGMENT, source, refused);
}

/* A long chain is read to its last part: a write of the index or a bad subscript there is found. */
static void
test_long_chains(
	void)
{
	static const char *head = FRAGMENT_HEADER "uniform int n;\nuniform float u;\n"
		"void main() { float a[4]; a[0] = u; float s = 0.0; for (int i = 0; i < 4; i++) s = u";
	static const char *tails[] = {
		" + float(i++); gl_FragColor = vec4(s); }\n",
		" + a[n]; gl_FragColor = vec4(s); }\n",
	};
	static const char *messages[] = {
		"the index of a loop cannot be written in the loop",
		"a subscript is built of constants and loop indices only",
	};
	struct source source;
	char label[128];
	size_t index;

	/* Each last part after 4000 others. */
	for (index = 0U; index < 2U; index++) {
		source.text = NULL;
		append(&source, head);
		append_times(&source, " + u", 4000U);
		append(&source, tails[index]);
		snprintf(label, sizeof(label), "long chain: %u", (unsigned)index);
		expect_log(label, 1U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, messages[index]);
		free(source.text);
	}
}

/*
 * A program of two shaders, each a web page's of its version (0: not a web
 * page's), with the bindings given: it links (message NULL) or its log
 * says message.
 */
static void
expect_program(
	const char *name,
	unsigned vertex_webgl,
	const char *vertex,
	unsigned fragment_webgl,
	const char *fragment,
	const struct glsl_binding *bindings,
	unsigned binding_count,
	const char *message)
{
	struct glsl_shader *first;
	struct glsl_shader *second;
	struct glsl_program program;
	const char *found;
	char *log;
	int status;
	int passed;

	/* Both shaders, which must compile. */
	first = compile_case(GLSL_STAGE_VERTEX, vertex, vertex_webgl, &log);
	if (first == NULL) {
		report(name, 0, log);
		free(log);
		return;
	}
	free(log);
	second = compile_case(GLSL_STAGE_FRAGMENT, fragment, fragment_webgl, &log);
	if (second == NULL) {
		report(name, 0, log);
		free(log);
		glsl_shader_free(first);
		return;
	}
	free(log);

	/* The link, as expected. */
	status = glsl_link(first, second, bindings, binding_count, &program, &log);
	passed = status == 0;
	if (message != NULL) {
		found = NULL;
		if (log != NULL)
			found = strstr(log, message);
		passed = status != 0 && found != NULL;
	}
	report(name, passed, log);
	if (status == 0)
		glsl_program_free(&program);
	free(log);
	glsl_shader_free(first);
	glsl_shader_free(second);
}

/* WebGL's rules of a program: attributes that share a location, uniform precisions, versions. */
static void
test_program_rules(
	void)
{
	static const char *two = "attribute vec4 a;\nattribute vec4 b;\nvoid main() { gl_Position = a + b; }\n";
	static const char *matrix = "attribute mat4 m;\nattribute vec4 b;\nvoid main() { gl_Position = m * b; }\n";
	static const char *one_used = "attribute vec4 a;\nattribute vec4 b;\nvoid main() { gl_Position = a; }\n";
	static const char *fragment = FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *aliased = "bound to a location another attribute has";
	static const char *precisions = "has different precisions in the two shaders";
	static const char *explicit_two = "#version 300 es\nlayout(location = 1) in vec4 a;\nlayout(location = 1) in vec4 b;\n"
		"void main() { gl_Position = a + b; }\n";
	static const char *fragment3 = "#version 300 es\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(0.0); }\n";
	static const struct glsl_binding same[] = { { "a", 2U }, { "b", 2U } };
	static const struct glsl_binding over[] = { { "m", 0U }, { "b", 3U } };
	static const struct glsl_binding apart[] = { { "m", 0U }, { "b", 4U } };
	static const struct {
		const char *name;
		const char *vertex;
		const char *fragment;
		int differs;
	} uniforms[] = {
		{ "float default against mediump", "uniform float u;\nvoid main() { gl_Position = vec4(u); }\n",
		  FRAGMENT_HEADER "uniform float u;\nvoid main() { gl_FragColor = vec4(u); }\n", 1 },
		{ "int default against mediump", "uniform int u;\nvoid main() { gl_Position = vec4(u); }\n",
		  FRAGMENT_HEADER "uniform int u;\nvoid main() { gl_FragColor = vec4(u); }\n", 1 },
		{ "vector array qualified", "uniform highp vec3 u[2];\nvoid main() { gl_Position = vec4(u[0], 1.0); }\n",
		  FRAGMENT_HEADER "uniform mediump vec3 u[2];\nvoid main() { gl_FragColor = vec4(u[0], 1.0); }\n", 1 },
		{ "the same qualifier", "uniform mediump float u;\nvoid main() { gl_Position = vec4(u); }\n",
		  FRAGMENT_HEADER "uniform mediump float u;\nvoid main() { gl_FragColor = vec4(u); }\n", 0 },
		{ "the same default", "precision mediump float;\nuniform float u;\nvoid main() { gl_Position = vec4(u); }\n",
		  FRAGMENT_HEADER "uniform float u;\nvoid main() { gl_FragColor = vec4(u); }\n", 0 },
		{ "int made highp", "uniform int u;\nvoid main() { gl_Position = vec4(u); }\n",
		  FRAGMENT_HEADER "precision highp int;\nuniform int u;\nvoid main() { gl_FragColor = vec4(u); }\n", 0 },
		{ "bool and sampler", "uniform bool b;\nvoid main() { gl_Position = vec4(b); }\n",
		  FRAGMENT_HEADER "uniform bool b;\nuniform sampler2D t;\nvoid main() { gl_FragColor = texture2D(t, vec2(b)); }\n", 0 },
	};
	const char *message;
	char label[128];
	size_t index;

	/* Two used attributes may not share a location, nor a column of a matrix. */
	expect_program("attributes: one location", 1U, two, 1U, fragment, same, 2U, aliased);
	expect_program("attributes: a matrix's column", 1U, matrix, 1U, fragment, over, 2U, aliased);
	expect_program("attributes: after a matrix", 1U, matrix, 1U, fragment, apart, 2U, NULL);
	expect_program("attributes: one not used", 1U, one_used, 1U, fragment, same, 2U, NULL);
	expect_program("attributes: one location, not WebGL", 0U, two, 0U, fragment, same, 2U, NULL);
	expect_program("attributes: layout locations", 2U, explicit_two, 2U, fragment3, NULL, 0U,
		       "is at a location another attribute has");

	/* Uniforms of both stages have one precision. */
	for (index = 0U; index < sizeof(uniforms) / sizeof(uniforms[0]); index++) {
		snprintf(label, sizeof(label), "precision: %s", uniforms[index].name);
		message = NULL;
		if (uniforms[index].differs)
			message = precisions;
		expect_program(label, 1U, uniforms[index].vertex, 1U, uniforms[index].fragment, NULL, 0U, message);
		snprintf(label, sizeof(label), "precision: %s, not WebGL", uniforms[index].name);
		expect_program(label, 0U, uniforms[index].vertex, 0U, uniforms[index].fragment, NULL, 0U, NULL);
	}

	/* A web page's shader is linked with another of the same version only. */
	expect_program("versions: webgl1 and webgl2", 1U, one_used, 2U, fragment, NULL, 0U, "of the same version");
	expect_program("versions: webgl1 and none", 1U, one_used, 0U, fragment, NULL, 0U, "of the same version");
	expect_program("versions: none and webgl2", 0U, one_used, 2U, fragment, NULL, 0U, "of the same version");
}

/*
 * A return far down a long function, after more statements than a small
 * table holds, is still an early one.  The emitter runs a function that
 * returns early inside a loop that runs once, and the source has no other
 * loop, so the module has one OpLoopMerge.
 */
static void
test_early_returns(
	void)
{
	static const char *head = FRAGMENT_HEADER "uniform float u;\nfloat f(float x) {\n";
	static const char *tail = "}\nvoid main() { gl_FragColor = vec4(f(u)); }\n";
	static const struct {
		const char *name;
		const char *before;
		const char *after;
	} cases[] = {
		{ "a return after 300 statements", "", "if (x > 0.5) return 1.0;\nreturn x;\n" },
		{ "a return in a block after 300 statements", "{\n", "if (x > 0.5) { return 1.0; }\n}\nreturn x;\n" },
		{ "a return before 300 statements", "if (x > 0.5) return 1.0;\n", "return x;\n" },
		{ "a return 40 blocks deep", "",
		  "{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{\n"
		  "if (x > 0.5) return 1.0;\n"
		  "}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}\nreturn x;\n" },
	};
	static const char *vertex = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	char label[128];
	unsigned merges;
	size_t index;
	int linked;

	/* Each form, between 300 additions. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		append(&source, head);
		append(&source, cases[index].before);
		append_times(&source, "x += 1.0;\n", 300U);
		append(&source, cases[index].after);
		append(&source, tail);
		memset(&check, 0, sizeof(check));
		check.name = cases[index].name;
		check.webgl = 1U;
		check.vertex = vertex;
		check.fragment = source.text;
		linked = link_case(&check, &program);
		if (linked) {
			merges = instructions(program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT], OP_LOOP_MERGE);
			snprintf(label, sizeof(label), "early return: %s (%u loops)", cases[index].name, merges);
			report(label, merges == 1U, NULL);
			write_module(cases[index].name, GLSL_STAGE_FRAGMENT, program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT]);
			glsl_program_free(&program);
		}
		free(source.text);
	}
}

/* A continue inside a switch: one and two switches deep, in each kind of loop, and with no loop around it. */
static void
test_switch_continue(
	void)
{
	static const char *head = "#version 300 es\nprecision highp float;\nuniform int n;\nout vec4 color;\n";
	static const char *bodies[] = {
		"void main() { float s = 0.0; for (int i = 0; i < 4; i++) { switch (n) { case 1: continue; default: s += 1.0; } s += 2.0; } color = vec4(s); }\n",
		"void main() { float s = 0.0; int i = 0; do { i++; switch (n) { case 1: switch (i) { case 2: continue; } s += 1.0; } s += 2.0; } while (i < 4); color = vec4(s); }\n",
		"float f() { int i = 0; while (i < 4) { i++; switch (n) { case 1: continue; case 2: return 1.0; } } return 0.0; }\nvoid main() { color = vec4(f() + f()); }\n"
	};
	struct source source;
	char label[128];
	unsigned index;

	/* Each is a valid module the GPU drivers' parser takes. */
	memset(&source, 0, sizeof(source));
	for (index = 0U; index < sizeof(bodies) / sizeof(bodies[0]); index++) {
		source.length = 0U;
		append(&source, head);
		append(&source, bodies[index]);
		snprintf(label, sizeof(label), "continue in a switch: %u", index);
		check_module(label, 2U, source.text);
	}
	free(source.text);

	/* A switch is no loop. */
	expect_log("continue in a switch outside a loop", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision highp float;\nuniform int n;\nvoid main() { switch (n) { case 1: continue; } }\n",
		   0, "continue outside a loop");
}

/*
 * A link that gives up for a reason says it: an instruction longer than
 * SPIR-V's word count holds (a constant array of 70000 elements).
 */
static void
test_give_up(
	void)
{
	static const char *vertex = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
	struct source source;

	/* The array, read at a computed index so that all of it is declared. */
	source.text = NULL;
	append(&source, "#version 300 es\nprecision mediump float;\nuniform int n;\nout vec4 color;\n"
		"const float a[70000] = float[70000](1.0");
	append_times(&source, ", 1.0", 69999U);
	append(&source, ");\nvoid main() { color = vec4(a[n]); }\n");
	expect_program("give up: an instruction of more than 65535 words", 0U, vertex, 0U, source.text, NULL, 0U,
		       "error: the shader is too large once its functions are inlined");
	free(source.text);
}

/* A program that is not a web page's links, and both its modules are written for spirv-val. */
static void
check_tables(
	const char *name,
	const char *vertex,
	const char *fragment)
{
	struct subscripts check;
	struct glsl_program program;
	int linked;

	/* Compiled and linked. */
	memset(&check, 0, sizeof(check));
	check.name = name;
	check.vertex = vertex;
	check.fragment = fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;

	/* Both modules. */
	report(name, 1, NULL);
	write_module(name, GLSL_STAGE_VERTEX, program.code[0], program.words[0]);
	write_module(name, GLSL_STAGE_FRAGMENT, program.code[1], program.words[1]);
	glsl_program_free(&program);
}

/* A program that is not a web page's links, its vertex entry point listing count inputs and outputs. */
static void
expect_interface(
	const char *name,
	const char *vertex,
	const char *fragment,
	unsigned count)
{
	struct subscripts check;
	struct glsl_program program;
	const uint32_t *words;
	size_t at;
	unsigned listed;
	int linked;

	/* Compiled and linked. */
	memset(&check, 0, sizeof(check));
	check.name = name;
	check.vertex = vertex;
	check.fragment = fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;

	/* OpEntryPoint: its length, the model, main's id and name (two words), then one id each. */
	words = program.code[0];
	listed = 0U;
	for (at = 5U; at < program.words[0] && words[at] >> 16 != 0U; at += words[at] >> 16) {
		if ((words[at] & 0xffffU) == OP_ENTRY_POINT)
			listed = (words[at] >> 16) - 5U;
	}
	report(name, listed == count, NULL);
	glsl_program_free(&program);
}

/*
 * The tables of the emitter grow: functions with early returns inlined 70
 * deep (more break targets than one function's statements can open), and
 * an entry point with more than 64 inputs and outputs.
 */
static void
test_tables(
	void)
{
	static const char *plain_vertex = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *plain_fragment = "precision mediump float;\nvoid main() { gl_FragColor = vec4(0.0); }\n";
	struct source vertex;
	struct source fragment;
	char line[160];
	unsigned index;

	/* The innermost returns from inside a loop it may also break. */
	fragment.text = NULL;
	append(&fragment, "precision mediump float;\nuniform float u;\n"
		"float f0(float x) { for (int i = 0; i < 4; i++) { if (x > 0.5) return 1.0; if (x > 0.2) break; x += 0.1; } return x; }\n");
	for (index = 1U; index < 70U; index++) {
		snprintf(line, sizeof(line), "float f%u(float x) { if (x > 0.5) return 1.0; return f%u(x); }\n", index, index - 1U);
		append(&fragment, line);
	}
	append(&fragment, "void main() { gl_FragColor = vec4(f69(u)); }\n");
	check_tables("tables: 70 functions with early returns", plain_vertex, fragment.text);
	free(fragment.text);

	/*
	 * 70 attributes, which a desktop program may put at one location (the
	 * link holds any other program to 16 of each), and gl_Position: an
	 * entry point of 71 inputs and outputs.  Vulkan takes no two at one
	 * location, so the module is read here rather than by spirv-val.
	 */
	vertex.text = NULL;
	append(&vertex, "#version 330\n");
	for (index = 0U; index < 70U; index++) {
		snprintf(line, sizeof(line), "layout(location = 0) in float a%u;\n", index);
		append(&vertex, line);
	}
	append(&vertex, "void main() { float s = 0.0;\n");
	for (index = 0U; index < 70U; index++) {
		snprintf(line, sizeof(line), "s += a%u;\n", index);
		append(&vertex, line);
	}
	append(&vertex, "gl_Position = vec4(s); }\n");
	expect_interface("tables: 71 inputs and outputs", vertex.text, "#version 330\nvoid main() { }\n", 71U);
	free(vertex.text);
	check_tables("tables: a plain program", plain_vertex, plain_fragment);
}

/* Appends struct s0 (a float x) and s1 to sLEVELS, each holding the one before as m. */
static void
deep_structs(
	struct source *source,
	unsigned levels)
{
	char line[64];
	unsigned index;

	append(source, "#version 300 es\nprecision mediump float;\nstruct s0 { float x; };\n");
	for (index = 1U; index <= levels; index++) {
		snprintf(line, sizeof(line), "struct s%u { s%u m; };\n", index, index - 1U);
		append(source, line);
	}
}

/*
 * A fragment shader over structs nested LEVELS deep (not a web page's, whose
 * structs nest 4 levels): body is main's, with "@" for the deepest type and
 * "~" for the members down to its float.  It links, or the link says message.
 */
static void
expect_deep(
	const char *name,
	unsigned levels,
	const char *body,
	const char *message)
{
	static const char *vertex = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
	struct source source;
	char type[16];
	char text[2];
	unsigned index;
	const char *at;

	/* The structs, and a uniform of the deepest. */
	source.text = NULL;
	deep_structs(&source, levels);
	snprintf(type, sizeof(type), "s%u", levels);
	append(&source, "uniform float u;\nuniform ");
	append(&source, type);
	append(&source, " k;\nout vec4 color;\nvoid main() { ");

	/* The body with the type and the members written out. */
	for (at = body; *at != '\0'; at++) {
		if (*at == '@') {
			append(&source, type);
		} else if (*at == '~') {
			for (index = 0U; index < levels; index++)
				append(&source, ".m");
			append(&source, ".x");
		} else {
			text[0] = *at;
			text[1] = '\0';
			append(&source, text);
		}
	}
	append(&source, " }\n");
	expect_program(name, 0U, vertex, 0U, source.text, NULL, 0U, message);
	free(source.text);
}

/* A chain reaches 16 levels; one more gives the link up, and is never lost. */
static void
test_paths(
	void)
{
	static const char *message = "error: a member is reached through more than 16 levels";

	/* The uniform read whole: its member of the block, then one level a struct. */
	expect_deep("paths: a uniform struct read whole, 16 levels", 14U, "@ v = k; color = vec4(v~);", NULL);
	expect_deep("paths: a uniform struct read whole, 17 levels", 15U, "@ v = k; color = vec4(u);", message);

	/* A local written: one index a level. */
	expect_deep("paths: a member written, 16 levels", 15U, "@ v; v~ = u; color = vec4(u);", NULL);
	expect_deep("paths: a member written, 17 levels", 16U, "@ v; v~ = u; color = vec4(u);", message);
	expect_deep("paths: a member added to, 17 levels", 16U, "@ v; v~ += u; color = vec4(u);", message);
	expect_deep("paths: a member incremented, 17 levels", 16U, "@ v; v~++; color = vec4(u);", message);

	/* A read further down goes on from the value. */
	expect_deep("paths: a member read, 20 levels", 19U, "@ v; color = vec4(v~);", NULL);
}

/*
 * functions float f1 .. fN, each calling the one before, and a main that
 * calls the last, or with shallow_first calls each from f1 on, so that
 * every function is walked before the one that calls it is.
 */
static void
call_chain(
	struct source *source,
	unsigned functions,
	int shallow_first)
{
	char line[96];
	unsigned index;

	append(source, FRAGMENT_HEADER "uniform float u;\nfloat f1(float x) { return x; }\n");
	for (index = 2U; index <= functions; index++) {
		snprintf(line, sizeof(line), "float f%u(float x) { return f%u(x); }\n", index, index - 1U);
		append(source, line);
	}
	append(source, "void main() { float s = 0.0;\n");
	if (shallow_first) {
		for (index = 1U; index <= functions; index++) {
			snprintf(line, sizeof(line), "s += f%u(u);\n", index);
			append(source, line);
		}
	} else {
		snprintf(line, sizeof(line), "s += f%u(u);\n", functions);
		append(source, line);
	}
	append(source, "gl_FragColor = vec4(s); }\n");
}

/* A chain of calls below main, in both versions of WebGL and in a program that is not a web page's. */
static void
expect_chain(
	unsigned functions,
	int shallow_first,
	const char *message)
{
	struct source source;
	char label[128];

	source.text = NULL;
	call_chain(&source, functions, shallow_first);
	snprintf(label, sizeof(label), "calls: %u deep%s", functions, shallow_first ? ", the shallow walked first" : "");
	expect_limit(label, GLSL_STAGE_FRAGMENT, source.text, message);
	free(source.text);
}

/*
 * g0 adds to a global, g1 .. gLEVELS-1 each call the one before twice, and
 * main calls the last twice (2^(levels+1) - 2 calls), then g0 extra times.
 */
static void
expect_doubled(
	unsigned levels,
	unsigned extra,
	const char *message)
{
	struct source source;
	char line[96];
	char label[128];
	unsigned index;
	struct timespec before;
	struct timespec after;
	long long milliseconds;

	source.text = NULL;
	append(&source, FRAGMENT_HEADER "uniform float u;\nfloat a;\nvoid g0() { a += u; }\n");
	for (index = 1U; index < levels; index++) {
		snprintf(line, sizeof(line), "void g%u() { g%u(); g%u(); }\n", index, index - 1U, index - 1U);
		append(&source, line);
	}
	snprintf(line, sizeof(line), "void main() { g%u(); g%u();\n", levels - 1U, levels - 1U);
	append(&source, line);
	append_times(&source, "g0(); ", extra);
	append(&source, "gl_FragColor = vec4(a); }\n");

	/* Refused or not before anything is inlined: at once, however many calls. */
	snprintf(label, sizeof(label), "calls: %u doubled levels and %u more", levels, extra);
	(void)timespec_get(&before, TIME_UTC);
	expect_limit(label, GLSL_STAGE_FRAGMENT, source.text, message);
	(void)timespec_get(&after, TIME_UTC);
	milliseconds = (long long)(after.tv_sec - before.tv_sec) * 1000 + (after.tv_nsec - before.tv_nsec) / 1000000;
	snprintf(label, sizeof(label), "calls: %u doubled levels and %u more within a second (%lld ms)", levels, extra, milliseconds);
	report(label, milliseconds < 1000, NULL);
	free(source.text);
}

/* Calls of a web page's shader: how deep, and how many once inlined. */
static void
test_calls(
	void)
{
	static const char *vertex = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	struct source source;

	/* 64 functions below main at the most, whichever way the walk meets them. */
	expect_chain(64U, 0, NULL);
	expect_chain(65U, 0, LOG_DEEP_CALLS);
	expect_chain(10000U, 0, LOG_DEEP_CALLS);
	expect_chain(64U, 1, NULL);
	expect_chain(65U, 1, LOG_DEEP_CALLS);

	/* The deepest taken links too. */
	source.text = NULL;
	call_chain(&source, 64U, 0);
	expect_link("calls: 64 deep links", 1U, vertex, source.text, SMALL_STACK);
	free(source.text);

	/* 16384 calls at the most: 13 doubled levels are 16382, 14 are 32766. */
	expect_doubled(13U, 0U, NULL);
	expect_doubled(13U, 2U, NULL);
	expect_doubled(13U, 3U, LOG_MANY_CALLS);
	expect_doubled(14U, 0U, LOG_MANY_CALLS);
	expect_doubled(25U, 0U, LOG_MANY_CALLS);
}

/* #define M0 as a statement and M1 .. MLEVELS each twice the one before, MLEVELS used once. */
static void
expect_macro_chain(
	unsigned levels,
	const char *message)
{
	struct source source;
	char line[128];
	char label[128];
	unsigned index;

	source.text = NULL;
	append(&source, FRAGMENT_HEADER "#define M0 a += 1.0;\n");
	for (index = 1U; index <= levels; index++) {
		snprintf(line, sizeof(line), "#define M%u M%u M%u\n", index, index - 1U, index - 1U);
		append(&source, line);
	}
	snprintf(line, sizeof(line), "void main() { float a = 0.0; M%u gl_FragColor = vec4(a); }\n", levels);
	append(&source, line);
	snprintf(label, sizeof(label), "macros: %u doubled levels", levels);
	expect_limit(label, GLSL_STAGE_FRAGMENT, source.text, message);
	free(source.text);
}

/* A macro of as many empty statements, used once: its body and the output are twice as many tokens. */
static void
expect_macro_body(
	const char *name,
	unsigned tokens,
	const char *message)
{
	struct source source;

	source.text = NULL;
	append(&source, FRAGMENT_HEADER "#define S ");
	append_times(&source, ";", tokens);
	append(&source, "\nvoid main() { S gl_FragColor = vec4(0.0); }\n");
	expect_limit(name, GLSL_STAGE_FRAGMENT, source.text, message);
	free(source.text);
}

/* The tokens a web page's macros may make; what the source writes is not counted. */
static void
test_macros(
	void)
{
	struct source source;

	expect_macro_chain(10U, NULL);
	expect_macro_chain(17U, LOG_MACROS);
	expect_macro_body("macros: 131072 tokens made", 65536U, NULL);
	expect_macro_body("macros: 131074 tokens made", 65537U, LOG_MACROS);

	/* 200000 tokens written in the source. */
	source.text = NULL;
	append(&source, FRAGMENT_HEADER "void main() { ");
	append_times(&source, ";", 200000U);
	append(&source, " gl_FragColor = vec4(0.0); }\n");
	expect_limit("macros: 200000 tokens in the source", GLSL_STAGE_FRAGMENT, source.text, NULL);
	free(source.text);
}

/* Four levels of structs at the most, with or without arrays between them. */
static void
test_structs(
	void)
{
	static const char *four = FRAGMENT_HEADER "struct a { float x; };\nstruct b { a m; };\nstruct c { b m; };\nstruct d { c m; };\n"
		"uniform d k;\nvoid main() { gl_FragColor = vec4(k.m.m.m.x); }\n";
	static const char *five = FRAGMENT_HEADER "struct a { float x; };\nstruct b { a m; };\nstruct c { b m; };\nstruct d { c m; };\n"
		"struct e { d m; };\nuniform e k;\nvoid main() { gl_FragColor = vec4(k.m.m.m.m.x); }\n";
	static const char *four_arrays = FRAGMENT_HEADER "struct a { float x; };\nstruct b { a m[2]; };\nstruct c { b m[2]; };\n"
		"struct d { c m[2]; };\nuniform d k;\nvoid main() { gl_FragColor = vec4(k.m[1].m[0].m[1].x); }\n";
	static const char *five_arrays = FRAGMENT_HEADER "struct a { float x; };\nstruct b { a m[2]; };\nstruct c { b m[2]; };\n"
		"struct d { c m[2]; };\nstruct e { d m[2]; };\nuniform e k;\nvoid main() { gl_FragColor = vec4(k.m[1].m[0].m[1].m[0].x); }\n";

	expect_limit("structs: 4 levels", GLSL_STAGE_FRAGMENT, four, NULL);
	expect_limit("structs: 5 levels", GLSL_STAGE_FRAGMENT, five, LOG_STRUCTS);
	expect_limit("structs: 4 levels of arrays", GLSL_STAGE_FRAGMENT, four_arrays, NULL);
	expect_limit("structs: 5 levels of arrays", GLSL_STAGE_FRAGMENT, five_arrays, LOG_STRUCTS);
}

/* A fragment shader that links on a thread of the default stack, or whose link says message. */
static void
expect_stacked(
	const char *name,
	unsigned webgl,
	const char *fragment,
	const char *message)
{
	static const char *vertex = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
	const char *found;
	struct job job;
	int passed;

	memset(&job, 0, sizeof(job));
	job.webgl = webgl;
	job.vertex = vertex;
	job.fragment = fragment;
	link_on_stack(&job, THREAD_STACK);
	passed = job.linked;
	if (message != NULL) {
		found = NULL;
		if (job.log != NULL)
			found = strstr(job.log, message);
		passed = !job.linked && found != NULL;
	}
	report(name, passed, job.log);
	free(job.log);
}

/*
 * main nests outer ifs around a call of f, f nests middle ifs around a call
 * of g, and g nests inner ifs around "a = h(h(...u...))" of as many calls.
 * With no calls of h, "a = u" is at level outer + middle + inner + 7.
 */
static void
expect_depth(
	const char *name,
	unsigned webgl,
	unsigned outer,
	unsigned middle,
	unsigned inner,
	unsigned arguments,
	const char *message)
{
	struct source source;

	source.text = NULL;
	append(&source, "#version 300 es\nprecision mediump float;\nuniform float u;\nout vec4 color;\nfloat a;\n"
		"float h(float x) { return x; }\nvoid g() { ");
	append_times(&source, "if (u > 0.0) ", inner);
	append(&source, "a = ");
	append_times(&source, "h(", arguments);
	append(&source, "u");
	append_times(&source, ")", arguments);
	append(&source, "; }\nvoid f() { ");
	append_times(&source, "if (u > 0.0) ", middle);
	append(&source, "g(); }\nvoid main() { ");
	append_times(&source, "if (u > 0.0) ", outer);
	append(&source, "f(); color = vec4(a); }\n");
	expect_stacked(name, webgl, source.text, message);
	free(source.text);
}

/* The levels a web page's shader may emit once its functions are inlined. */
static void
test_depth(
	void)
{
	expect_depth("depth: 256 levels inlined", 2U, 83U, 83U, 83U, 0U, NULL);
	expect_depth("depth: 257 levels inlined", 2U, 84U, 83U, 83U, 0U, LOG_DEEP_EMIT);
	expect_depth("depth: 257 levels inlined, not WebGL", 0U, 84U, 83U, 83U, 0U, NULL);
	expect_depth("depth: calls in arguments below 256 levels", 2U, 40U, 40U, 20U, 60U, NULL);
	expect_depth("depth: calls in arguments past 256 levels", 2U, 100U, 100U, 50U, 60U, LOG_DEEP_EMIT);
	expect_depth("depth: calls in arguments past 256 levels, not WebGL", 0U, 100U, 100U, 50U, 60U, NULL);
}

/*
 * A function of as many statements (body) called as many times: it links,
 * or its link says message.
 */
static void
expect_size(
	const char *name,
	unsigned webgl,
	const char *body,
	unsigned statements,
	unsigned calls,
	const char *message)
{
	struct source source;

	source.text = NULL;
	append(&source, "#version 300 es\nprecision mediump float;\nuniform float u;\nout vec4 color;\nfloat a;\nvoid f() { ");
	append_times(&source, body, statements);
	append(&source, "}\nvoid main() { ");
	append_times(&source, "f(); ", calls);
	append(&source, "color = vec4(a); }\n");
	expect_stacked(name, webgl, source.text, message);
	free(source.text);
}

/* The ids and the words a web page's module may have. */
static void
test_module_size(
	void)
{
	/* Each addition takes ids: 2000 calls of 100 of them pass 65535 ids. */
	expect_size("size: ids past 65535", 2U, "a += u; ", 100U, 2000U, LOG_LARGE);
	expect_size("size: ids past 65535, not WebGL", 0U, "a += u; ", 100U, 2000U, NULL);

	/* A store of a constant takes none: 400 calls of 1000 of them are 1.2 million words. */
	expect_size("size: words past 1048576", 2U, "a = 1.0; ", 1000U, 400U, LOG_LARGE);
	expect_size("size: words past 1048576, not WebGL", 0U, "a = 1.0; ", 1000U, 400U, NULL);
}

/*
 * Reports whether every access chain into an array of samplers takes only
 * constants, and counts the chains.
 */
static int
sampler_chains(
	const uint32_t *words,
	size_t count,
	unsigned *chains)
{
	static uint32_t arrays[256];
	static uint32_t pointers[256];
	static uint32_t variables[256];
	const uint32_t *made;
	unsigned array_count;
	unsigned pointer_count;
	unsigned variable_count;
	unsigned opcode;
	unsigned length;
	unsigned found;
	unsigned index;
	unsigned other;
	size_t at;

	/* The types and variables come before the code that reaches them. */
	array_count = 0U;
	pointer_count = 0U;
	variable_count = 0U;
	found = 0U;
	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			return 0;
		if (opcode == OP_TYPE_ARRAY && array_count < 256U)
			arrays[array_count++] = words[at + 1U];
		if (opcode == OP_TYPE_POINTER && words[at + 2U] == 0U) {
			for (index = 0U; index < array_count; index++) {
				if (arrays[index] == words[at + 3U] && pointer_count < 256U)
					pointers[pointer_count++] = words[at + 1U];
			}
		}
		if (opcode == OP_VARIABLE) {
			for (index = 0U; index < pointer_count; index++) {
				if (pointers[index] == words[at + 1U] && variable_count < 256U)
					variables[variable_count++] = words[at + 2U];
			}
		}
		if (opcode != OP_ACCESS_CHAIN)
			continue;

		/* A chain into one of the arrays: each index a constant. */
		for (other = 0U; other < variable_count; other++) {
			if (variables[other] != words[at + 3U])
				continue;
			found++;
			for (index = 4U; index < length; index++) {
				made = definition(words, count, words[at + index]);
				if (made == NULL || (made[0] & 0xffffU) != OP_CONSTANT)
					return 0;
			}
		}
	}

	/* Succeeded: every chain is constant. */
	*chains = found;
	return 1;
}

/* Counts a module's texture lookups. */
static unsigned
lookups(
	const uint32_t *words,
	size_t count)
{
	unsigned opcode;
	unsigned found;

	found = 0U;
	for (opcode = OP_IMAGE_SAMPLE_FIRST; opcode <= OP_IMAGE_SAMPLE_LAST; opcode++)
		found += instructions(words, count, opcode);

	/* Succeeded: how many there are. */
	return found;
}

/*
 * A sampler of an array at a computed subscript: each element is looked up
 * in a selection of its own, so no chain into the array takes anything but
 * a constant, and the other arguments are evaluated once.
 */
static void
test_sampler_arrays(
	void)
{
	static const char *flat1 = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *flat110 = "#version 110\nvoid main() { gl_Position = vec4(0.0); }\n";
	static const struct {
		const char *name;
		unsigned webgl;
		const char *vertex;
		const char *fragment;
		unsigned stage;
		unsigned elements;
		unsigned additions;
	} cases[] = {
		{ "choice in a loop", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[3];\nvoid main() { for (int i = 0; i < 3; i++) gl_FragColor = texture2D(t[i], vec2(u)); }\n",
		  GLSL_STAGE_FRAGMENT, 3U, 0U },
		{ "choice through two functions", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[2];\nvec4 f(sampler2D s, vec2 p) { return texture2D(s, p); }\n"
		  "vec4 g(sampler2D s) { return f(s, vec2(u)); }\nvoid main() { for (int i = 0; i < 2; i++) gl_FragColor = g(t[i]); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, 0U },
		{ "choice by an index expression", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[4];\nvoid main() { for (int i = 0; i < 2; i++) gl_FragColor = texture2D(t[i * 2 + 1], vec2(u)); }\n",
		  GLSL_STAGE_FRAGMENT, 4U, 0U },
		{ "choice of a cube", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform samplerCube c[2];\nvoid main() { for (int i = 0; i < 2; i++) gl_FragColor = textureCube(c[i], vec3(u, 1.0, 0.0)); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, 0U },
		{ "choice with a level in a vertex shader", 1U,
		  "uniform sampler2D t[2];\nattribute vec4 p;\nvoid main() { for (int i = 0; i < 2; i++) gl_Position = texture2DLod(t[i], p.xy, 0.0); }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  GLSL_STAGE_VERTEX, 2U, 0U },
		{ "choice projected", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[2];\nvoid main() { for (int i = 0; i < 2; i++) gl_FragColor = texture2DProj(t[i], vec3(u, u, 1.0)); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, 0U },
		{ "choice of an argument once", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[2];\nvec2 p() { return vec2(u + 1.0); }\n"
		  "void main() { for (int i = 0; i < 2; i++) gl_FragColor = texture2D(t[i], p()); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, 1U },
		{ "choice outside a web page", 0U, NULL,
		  "#version 110\nuniform sampler2D t[3];\nuniform int n;\nvoid main() { gl_FragColor = texture2D(t[n], vec2(0.5)); }\n",
		  GLSL_STAGE_FRAGMENT, 3U, 0U },
		{ "choice outside a web page, two functions", 0U, NULL,
		  "#version 120\nuniform sampler2D t[2];\nuniform int n;\nvec4 f(sampler2D s) { return texture2D(s, vec2(0.5)); }\n"
		  "vec4 g(sampler2D s) { return f(s) + f(s); }\nvoid main() { gl_FragColor = g(t[n]); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, 0U },
		{ "choice in a function given the array", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[3];\nvec4 f(sampler2D s[3]) { vec4 c = vec4(0.0); for (int i = 0; i < 3; i++) c = texture2D(s[i], vec2(u)); return c; }\n"
		  "void main() { gl_FragColor = f(t); }\n",
		  GLSL_STAGE_FRAGMENT, 3U, 0U },
		{ "an element of an array through two functions", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[2];\nvec4 f(sampler2D s) { return texture2D(s, vec2(u)); }\n"
		  "vec4 g(sampler2D s[2]) { return f(s[1]); }\nvoid main() { gl_FragColor = g(t); }\n",
		  GLSL_STAGE_FRAGMENT, 1U, 0U },
		{ "constant element", 1U, NULL,
		  FRAGMENT_HEADER "uniform float u;\nuniform sampler2D t[2];\nvoid main() { gl_FragColor = texture2D(t[1], vec2(u)); }\n",
		  GLSL_STAGE_FRAGMENT, 1U, 0U },
	};
	struct subscripts check;
	struct glsl_program program;
	const uint32_t *words;
	const char *refused;
	char label[160];
	unsigned chains;
	unsigned looked;
	unsigned wanted;
	unsigned additions;
	size_t index;
	size_t count;
	int linked;
	int constant;

	/* Each shader. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&check, 0, sizeof(check));
		check.name = cases[index].name;
		check.webgl = cases[index].webgl;
		check.vertex = cases[index].vertex;
		if (check.vertex == NULL)
			check.vertex = cases[index].webgl != 0U ? flat1 : flat110;
		check.fragment = cases[index].fragment;
		linked = link_case(&check, &program);
		if (!linked)
			continue;

		/* The stage that samples. */
		words = program.code[cases[index].stage];
		count = program.words[cases[index].stage];
		chains = 0U;
		constant = sampler_chains(words, count, &chains);
		looked = lookups(words, count);
		wanted = cases[index].elements;
		if (strcmp(cases[index].name, "choice outside a web page, two functions") == 0)
			wanted *= 2U;
		additions = instructions(words, count, OP_F_ADD);
		snprintf(label, sizeof(label), "sampler array: %s (%u lookups, %u chains)", cases[index].name, looked, chains);
		report(label, constant && looked == wanted && chains >= 1U &&
		       (cases[index].additions == 0U || additions == cases[index].additions), NULL);
		write_module(cases[index].name, cases[index].stage, words, count);
		refused = webgl_front_end(words, count, cases[index].stage == GLSL_STAGE_FRAGMENT, 1);
		snprintf(label, sizeof(label), "sampler array: the drivers' parser takes %s", cases[index].name);
		report(label, refused == NULL, refused);
		glsl_program_free(&program);
	}

	/* A sampler is named by itself, never by the value of an operator or a call. */
	expect_log("sampler: a comma's operand", 1U, GLSL_STAGE_FRAGMENT, 0U,
		   FRAGMENT_HEADER "uniform sampler2D s;\nvec4 f(sampler2D q) { return texture2D(q, vec2(0.0)); }\nvoid main() { gl_FragColor = f((1, s)); }\n",
		   0, "samplers cannot be the operands of a comma");
	expect_log("sampler: a function's value", 1U, GLSL_STAGE_FRAGMENT, 0U,
		   FRAGMENT_HEADER "uniform sampler2D s;\nsampler2D f() { return s; }\nvoid main() { gl_FragColor = texture2D(f(), vec2(0.0)); }\n",
		   0, "a function cannot return a sampler");
}

/*
 * OpenGL ES 3.00 and later index an array of fragment outputs by constants
 * only; a component of one is indexed as any vector is.
 */
static void
test_fragment_outputs(
	void)
{
	static const char *message = "an array of fragment outputs takes a constant index in OpenGL ES 3.00 and 3.10";
	static const char *head = "#version 300 es\nprecision mediump float;\nuniform int n;\nout vec4 c[4];\n";
	static const struct {
		const char *name;
		const char *body;
		int allowed;
	} cases[] = {
		{ "an output at a computed index", "void main() { c[n] = vec4(0.0); }\n", 0 },
		{ "an output at a loop index", "void main() { for (int i = 0; i < 4; i++) c[i] = vec4(0.0); }\n", 0 },
		{ "a component of an output at a computed index", "void main() { c[n].x = 1.0; }\n", 0 },
		{ "a component at a computed index", "void main() { c[0][n] = 1.0; }\n", 1 },
		{ "an output at a constant index", "void main() { c[2] = vec4(0.0); }\n", 1 },
	};
	static const char *old = "precision mediump float;\nvoid main() { for (int i = 0; i < 1; i++) gl_FragData[i] = vec4(1.0); }\n";
	struct glsl_shader *shader;
	struct source source;
	char label[128];
	char *log;
	size_t index;

	/* Each body in a web page, then the same in OpenGL ES 3.10. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		append(&source, head);
		append(&source, cases[index].body);
		snprintf(label, sizeof(label), "fragment outputs: %s", cases[index].name);
		if (cases[index].allowed)
			expect_ok(label, 2U, GLSL_STAGE_FRAGMENT, 0U, source.text);
		else
			expect_log(label, 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, message);
		free(source.text);

		source.text = NULL;
		append(&source, "#version 310 es\nprecision mediump float;\nuniform int n;\nlayout(location = 0) out vec4 c[4];\n");
		append(&source, cases[index].body);
		log = NULL;
		shader = glsl_compile(GLSL_STAGE_FRAGMENT, source.text, 310U, &log);
		snprintf(label, sizeof(label), "fragment outputs: %s, 3.10", cases[index].name);
		if (cases[index].allowed)
			report(label, shader != NULL, log);
		else
			report(label, shader == NULL && log != NULL && strstr(log, message) != NULL, log);
		glsl_shader_free(shader);
		free(log);
		free(source.text);
	}

	/* WebGL 1's gl_FragData is as it was. */
	expect_ok("fragment outputs: gl_FragData at a loop index", 1U, GLSL_STAGE_FRAGMENT, 0U, old);
}

/* A compute shader that links, with that many atomics, or whose log says message. */
static void
expect_compute(
	const char *name,
	const char *source,
	const char *message,
	unsigned atomics)
{
	struct glsl_program program;
	struct glsl_shader *shader;
	char *log;
	int status;
	int passed;

	log = NULL;
	shader = glsl_compile(GLSL_STAGE_COMPUTE, source, 310U, &log);
	if (shader == NULL) {
		report(name, 0, log);
		free(log);
		return;
	}
	free(log);
	log = NULL;
	status = glsl_link_compute(shader, &program, &log);
	glsl_shader_free(shader);
	if (message != NULL) {
		report(name, status != 0 && log != NULL && strstr(log, message) != NULL, log);
		free(log);
		if (status == 0)
			glsl_program_free(&program);
		return;
	}
	passed = status == 0 &&
		 instructions(program.code[GLSL_STAGE_COMPUTE], program.words[GLSL_STAGE_COMPUTE], OP_ATOMIC_I_ADD) == atomics;
	report(name, passed, log);
	if (status == 0) {
		write_module(name, GLSL_STAGE_COMPUTE, program.code[GLSL_STAGE_COMPUTE], program.words[GLSL_STAGE_COMPUTE]);
		glsl_program_free(&program);
	}
	free(log);
}

/*
 * A component picked from a swizzle where it is not only loaded and stored:
 * an atomic (not lowered for a computed subscript) and an interpolation.
 */
static void
test_picked_components(
	void)
{
	static const char *head = "#version 310 es\nlayout(local_size_x = 1) in;\n"
		"layout(std430, binding = 0) buffer B { uvec4 v; int n; };\n";
	static const char *vertex = "#version 400\nout vec4 v;\nvoid main() { v = vec4(1.0); gl_Position = v; }\n";
	static const char *fragment = "#version 400\nin vec4 v;\nuniform int n;\nout vec4 c;\n"
		"void main() { c = vec4(interpolateAtCentroid(v.zyx[n]), interpolateAtCentroid(v.zyx[1]), 0.0, 1.0); }\n";
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	int linked;

	/* An atomic at a constant component of a swizzle is made; a computed one is not lost without a word. */
	source.text = NULL;
	append(&source, head);
	append(&source, "void main() { atomicAdd(v.zyx[1], 1u); atomicAdd(v.yx.x, 1u); }\n");
	expect_compute("picked: atomics at a component of a swizzle", source.text, NULL, 2U);
	free(source.text);
	source.text = NULL;
	append(&source, head);
	append(&source, "void main() { atomicAdd(v.zyx[n], 1u); }\n");
	expect_compute("picked: an atomic at a computed component of a swizzle", source.text,
		       "an atomic cannot take a component of a swizzle picked by a computed subscript", 0U);
	free(source.text);

	/* A storage buffer's component written and read, and a uniform's read, through a swizzle. */
	source.text = NULL;
	append(&source, "#version 310 es\nlayout(local_size_x = 1) in;\nuniform vec4 u;\nuniform int k;\n"
		"layout(std430, binding = 0) buffer B { bvec4 b; vec4 v; int n; };\n"
		"void main() { v.zyx[n] = u.wzyx[k]; v.zyx[n] += 1.0; b.zyx[n] = !b.yx[k]; }\n");
	expect_compute("picked: a storage buffer's and a uniform's component", source.text, NULL, 0U);
	free(source.text);

	/* An input interpolated at a component of a swizzle. */
	memset(&check, 0, sizeof(check));
	check.name = "picked interpolation";
	check.vertex = vertex;
	check.fragment = fragment;
	linked = link_case(&check, &program);
	if (linked) {
		write_module(check.name, GLSL_STAGE_FRAGMENT, program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT]);
		report("picked: interpolation", 1, NULL);
		glsl_program_free(&program);
	}
}

/* Returns the instruction of a module that made an id, or NULL: constants, extracts and divisions only. */
static const uint32_t *
made_by(
	const uint32_t *words,
	size_t count,
	uint32_t id)
{
	size_t at;
	unsigned opcode;
	unsigned length;

	/* Each instruction of the kinds the lookups' operands may be. */
	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			break;
		if (opcode != OP_CONSTANT && opcode != OP_CONSTANT_COMPOSITE && opcode != OP_COMPOSITE_EXTRACT && opcode != OP_F_DIV)
			continue;
		if (words[at + 2U] == id)
			return words + at;
	}

	/* Not one of them. */
	return NULL;
}

/* Writes a shader of one stage that makes one call of a form, its offset argument the text given. */
static void
lookup_source(
	const struct lookup *form,
	const char *prefix,
	int fragment,
	const char *offset,
	struct source *source)
{
	const char *sampler;
	const char *argument;
	char text[160];
	size_t index;

	/* The sampler's type by its letter. */
	sampler = "sampler2D";
	if (form->types[0] == 'E')
		sampler = "sampler3D";
	if (form->types[0] == 'R')
		sampler = "sampler2DArray";
	if (form->types[0] == 's')
		sampler = "sampler2DShadow";
	if (form->types[0] == 'q')
		sampler = "samplerCubeShadow";
	if (form->types[0] == 'p')
		sampler = "sampler2DArrayShadow";

	/* The declarations, and main's start with the call's. */
	source->length = 0U;
	append(source, "#version 300 es\nprecision highp float;\nprecision highp int;\nuniform vec4 u;\nuniform int n;\n");
	snprintf(text, sizeof(text), "uniform highp %s%s s;\n", prefix, sampler);
	append(source, text);
	if (fragment) {
		snprintf(text, sizeof(text), "out vec4 color;\nvoid main() { color = vec4(%s(s", form->function);
	} else {
		snprintf(text, sizeof(text), "void main() { gl_Position = vec4(%s(s", form->function);
	}
	append(source, text);

	/* Each argument after the sampler: the coordinate, then levels, biases, gradients and the offset. */
	for (index = 1U; form->types[index] != '\0'; index++) {
		argument = "u.w";
		switch (form->types[index]) {
		case '2':
			argument = index == 1U ? "u.xy" : "u.zw";
			break;
		case '3':
			argument = index == 1U ? "u.xyz" : "u.yzw";
			break;
		case '4':
			argument = "u";
			break;
		case 'i':
			argument = "n";
			break;
		case 'j':
			argument = index == 1U ? "ivec2(u.xy)" : offset;
			break;
		case 'k':
			argument = index == 1U ? "ivec3(u.xyz)" : offset;
			break;
		default:
			break;
		}
		append(source, ", ");
		append(source, argument);
	}

	/* The end of main. */
	append(source, ")); }\n");
}

/* Reports whether an id is the constant offset (-8, 7) of a code j, or (-8, 7, 1) of a k. */
static int
lookup_offset_right(
	const uint32_t *words,
	size_t count,
	uint32_t id,
	char code)
{
	static const int32_t wanted[3] = { -8, 7, 1 };
	const uint32_t *composite;
	const uint32_t *part;
	unsigned components;
	unsigned index;

	/* A constant vector of the code's size. */
	components = code == 'k' ? 3U : 2U;
	composite = made_by(words, count, id);
	if (composite == NULL || (composite[0] & 0xffffU) != OP_CONSTANT_COMPOSITE)
		return 0;
	if ((composite[0] >> 16) != 3U + components)
		return 0;

	/* Each component's value. */
	for (index = 0U; index < components; index++) {
		part = made_by(words, count, composite[3U + index]);
		if (part == NULL || (part[0] & 0xffffU) != OP_CONSTANT || (int32_t)part[3] != wanted[index])
			return 0;
	}

	/* Succeeded: the offset written. */
	return 1;
}

/*
 * Reports whether a module's one lookup is a form's: its instruction, its
 * image operands and offset, its divisions, its reference and its gradients
 * that are not divided.
 */
static int
lookup_right(
	const uint32_t *words,
	size_t count,
	const struct lookup *form,
	int fragment)
{
	const uint32_t *lookup;
	const uint32_t *made;
	const uint32_t *part;
	const char *wide;
	size_t at;
	unsigned opcode;
	unsigned length;
	unsigned found;
	unsigned wanted;
	unsigned operands;
	unsigned divisions;
	unsigned last;
	unsigned reference;
	unsigned next;
	unsigned offset_at;
	unsigned divided;
	int shadow;
	int fetch;
	int differs;
	char code;

	/* The one image instruction. */
	lookup = NULL;
	found = 0U;
	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			return 0;
		if ((opcode >= OP_IMAGE_SAMPLE_FIRST && opcode <= OP_IMAGE_SAMPLE_LAST) || opcode == OP_IMAGE_FETCH) {
			lookup = words + at;
			found++;
		}
	}
	if (found != 1U)
		return 0;

	/* The instruction: a level in a vertex shader, or where one or gradients are given; Dref's for a shadow sampler. */
	shadow = form->types[0] == 's' || form->types[0] == 'q' || form->types[0] == 'p';
	differs = strcmp(form->function, "texelFetchOffset");
	fetch = differs == 0;
	operands = form->operands;
	if (!fragment && (operands & (IMAGE_LOD | IMAGE_GRAD)) == 0U)
		operands |= IMAGE_LOD;
	wanted = OP_IMAGE_SAMPLE_FIRST;
	if ((operands & (IMAGE_LOD | IMAGE_GRAD)) != 0U)
		wanted += 1U;
	if (shadow)
		wanted += 2U;
	if (fetch)
		wanted = OP_IMAGE_FETCH;
	if ((lookup[0] & 0xffffU) != wanted)
		return 0;

	/* The divisions of a projective lookup: each part of the coordinate, and a shadow one's reference. */
	divisions = 0U;
	if (form->projected) {
		divisions = 2U;
		if (form->types[0] == 'E' || shadow)
			divisions = 3U;
	}
	divided = instructions(words, count, OP_F_DIV);
	if (divided != divisions)
		return 0;

	/* The divisor is the coordinate argument's last component. */
	last = form->types[1] == '4' ? 3U : 2U;
	if (form->projected) {
		made = NULL;
		for (at = 5U; at < count && made == NULL; at += words[at] >> 16) {
			if ((words[at] & 0xffffU) == OP_F_DIV)
				made = words + at;
		}
		if (made == NULL)
			return 0;
		part = made_by(words, count, made[4]);
		if (part == NULL || (part[0] & 0xffffU) != OP_COMPOSITE_EXTRACT || part[4] != last)
			return 0;
	}

	/* The reference: the component after the coordinate, divided with it. */
	next = 5U;
	if (shadow) {
		reference = form->types[0] == 's' ? 2U : 3U;
		made = made_by(words, count, lookup[5]);
		if (made != NULL && form->projected && (made[0] & 0xffffU) == OP_F_DIV)
			made = made_by(words, count, made[3]);
		if (made == NULL || (made[0] & 0xffffU) != OP_COMPOSITE_EXTRACT || made[4] != reference)
			return 0;
		next = 6U;
	}

	/* The image operands' mask. */
	if (operands == 0U)
		return (lookup[0] >> 16) == next;
	if ((lookup[0] >> 16) <= next || lookup[next] != operands)
		return 0;

	/* The operands in the order of their bits: the gradients are not divided, the offset is the one written. */
	offset_at = next + 1U;
	if ((operands & IMAGE_BIAS) != 0U)
		offset_at += 1U;
	if ((operands & IMAGE_LOD) != 0U)
		offset_at += 1U;
	if ((operands & IMAGE_GRAD) != 0U) {
		for (at = 0U; at < 2U; at++) {
			made = made_by(words, count, lookup[offset_at + at]);
			if (made != NULL && (made[0] & 0xffffU) == OP_F_DIV)
				return 0;
		}
		offset_at += 2U;
	}
	if ((operands & IMAGE_CONST_OFFSET) == 0U)
		return (lookup[0] >> 16) == offset_at;
	if ((lookup[0] >> 16) != offset_at + 1U)
		return 0;

	/* The offset is the size of the code after the coordinate's. */
	code = 'j';
	wide = strchr(form->types + 2, 'k');
	if (wide != NULL)
		code = 'k';
	differs = lookup_offset_right(words, count, lookup[offset_at], code);

	/* Succeeded: whether the offset is the one written. */
	return differs;
}

/* One form in a vertex or a fragment shader of a web page: it links, both profiles take it, and its lookup is right. */
static void
check_lookup_form(
	const struct lookup *form,
	const char *prefix,
	int fragment)
{
	static const char *vertex = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
	static const char *flat = "#version 300 es\nprecision mediump float;\nout vec4 c;\nvoid main() { c = vec4(1.0); }\n";
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	const uint32_t *words;
	const char *refused;
	const char *offset;
	char label[160];
	size_t count;
	unsigned stage;
	int linked;

	/* The shader of the stage that looks up. */
	offset = strchr(form->types + 2, 'k') != NULL ? "ivec3(-8, 7, 1)" : "ivec2(-8, 7)";
	source.text = NULL;
	lookup_source(form, prefix, fragment, offset, &source);
	snprintf(label, sizeof(label), "lookup: %s %s%s %s", form->function, prefix, form->types, fragment ? "fragment" : "vertex");

	/* Compiled and linked with the other stage. */
	memset(&check, 0, sizeof(check));
	check.name = label;
	check.webgl = 2U;
	check.vertex = fragment ? vertex : source.text;
	check.fragment = fragment ? source.text : flat;
	linked = link_case(&check, &program);
	free(source.text);
	if (!linked)
		return;

	/* The module of the stage, as spirv-val and a driver read it, and its instructions. */
	stage = fragment ? GLSL_STAGE_FRAGMENT : GLSL_STAGE_VERTEX;
	words = program.code[stage];
	count = program.words[stage];
	write_module(label, stage, words, count);
	refused = webgl_front_end(words, count, fragment, 0);
	if (refused == NULL)
		refused = webgl_front_end(words, count, fragment, 1);
	report(label, refused == NULL && lookup_right(words, count, form, fragment), refused);
	glsl_program_free(&program);
}

/* One form whose call, in a stage and a context, says message (NULL: it compiles). */
static void
expect_lookup_error(
	const struct lookup *form,
	int fragment,
	unsigned webgl,
	const char *offset,
	const char *message)
{
	struct source source;
	char label[200];
	unsigned stage;

	/* The shader, and what its compiling says. */
	source.text = NULL;
	lookup_source(form, "", fragment, offset, &source);
	snprintf(label, sizeof(label), "lookup: %s %s %s, webgl %u, %s: %s", form->function, form->types,
		 fragment ? "fragment" : "vertex", webgl, offset, message != NULL ? message : "compiles");
	stage = fragment ? GLSL_STAGE_FRAGMENT : GLSL_STAGE_VERTEX;
	if (message != NULL) {
		expect_log(label, webgl, stage, 0U, source.text, 0, message);
	} else if (webgl != 0U) {
		expect_ok(label, webgl, stage, 0U, source.text);
	} else {
		expect_old_ok(label, stage, source.text);
	}
	free(source.text);
}

/*
 * OpenGL ES 3.00's texture functions the table of the compiler did not have
 * (GLSL ES 3.00, section 8.8), each in a fragment shader, and those without
 * a bias in a vertex shader, with every texel type their sampler has; their
 * offsets constants, and in a web page from -8 to 7.
 */
static void
test_texture_forms(
	void)
{
	static const struct lookup forms[] = {
		{ "texture", "s3f", IMAGE_BIAS, 0 },
		{ "texture", "q4f", IMAGE_BIAS, 0 },
		{ "textureProj", "D3f", IMAGE_BIAS, 1 },
		{ "textureProj", "D4f", IMAGE_BIAS, 1 },
		{ "textureProj", "E4f", IMAGE_BIAS, 1 },
		{ "textureProj", "s4f", IMAGE_BIAS, 1 },
		{ "textureProj", "s4", 0U, 1 },
		{ "textureLod", "s3f", IMAGE_LOD, 0 },
		{ "textureOffset", "E3kf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 0 },
		{ "textureOffset", "R3jf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 0 },
		{ "textureOffset", "s3jf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 0 },
		{ "texelFetchOffset", "Djij", IMAGE_LOD | IMAGE_CONST_OFFSET, 0 },
		{ "texelFetchOffset", "Ekik", IMAGE_LOD | IMAGE_CONST_OFFSET, 0 },
		{ "texelFetchOffset", "Rkij", IMAGE_LOD | IMAGE_CONST_OFFSET, 0 },
		{ "textureProjOffset", "D3j", IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "D4j", IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "E4k", IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "s4j", IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "D3jf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "D4jf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "E4kf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjOffset", "s4jf", IMAGE_BIAS | IMAGE_CONST_OFFSET, 1 },
		{ "textureLodOffset", "s3fj", IMAGE_LOD | IMAGE_CONST_OFFSET, 0 },
		{ "textureProjLod", "s4f", IMAGE_LOD, 1 },
		{ "textureProjLodOffset", "D3fj", IMAGE_LOD | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjLodOffset", "D4fj", IMAGE_LOD | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjLodOffset", "E4fk", IMAGE_LOD | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjLodOffset", "s4fj", IMAGE_LOD | IMAGE_CONST_OFFSET, 1 },
		{ "textureGrad", "q433", IMAGE_GRAD, 0 },
		{ "textureGrad", "p422", IMAGE_GRAD, 0 },
		{ "textureGradOffset", "D222j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 0 },
		{ "textureGradOffset", "E333k", IMAGE_GRAD | IMAGE_CONST_OFFSET, 0 },
		{ "textureGradOffset", "R322j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 0 },
		{ "textureGradOffset", "s322j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 0 },
		{ "textureGradOffset", "p422j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 0 },
		{ "textureProjGrad", "D322", IMAGE_GRAD, 1 },
		{ "textureProjGrad", "D422", IMAGE_GRAD, 1 },
		{ "textureProjGrad", "E433", IMAGE_GRAD, 1 },
		{ "textureProjGrad", "s422", IMAGE_GRAD, 1 },
		{ "textureProjGradOffset", "D322j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjGradOffset", "D422j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjGradOffset", "E433k", IMAGE_GRAD | IMAGE_CONST_OFFSET, 1 },
		{ "textureProjGradOffset", "s422j", IMAGE_GRAD | IMAGE_CONST_OFFSET, 1 },
	};
	static const struct lookup present[] = {
		{ "textureOffset", "D2j", IMAGE_CONST_OFFSET, 0 },
		{ "textureLodOffset", "E3fk", IMAGE_LOD | IMAGE_CONST_OFFSET, 0 },
	};
	static const char *array_vertex = "#version 400\nvoid main() { gl_Position = vec4(0.0); }\n";
	static const char *array_fragment = "#version 400\nuniform sampler2D t[3];\nuniform int n;\nuniform vec4 u;\nout vec4 c;\n"
		"void main() { c = textureProjGradOffset(t[n], u.xyz, u.xy, u.zw, ivec2(-8, 7)); }\n";
	static const char *prefixes[3] = { "", "i", "u" };
	static const char *outside = "'s offset is outside -8 to 7";
	const struct lookup *form;
	struct subscripts check;
	struct glsl_program program;
	const uint32_t *words;
	const char *variable;
	const char *good;
	const char *low;
	const char *high;
	size_t index;
	size_t count;
	unsigned type;
	unsigned types;
	int linked;
	int wide;

	/* The forms of the table. */
	report("lookup: the table has 43 forms", sizeof(forms) / sizeof(forms[0]) == 43U, NULL);

	/* Each form, in each texel type its sampler has; without a bias, in a vertex shader too. */
	for (index = 0U; index < sizeof(forms) / sizeof(forms[0]); index++) {
		form = &forms[index];
		types = strchr("DER", form->types[0]) != NULL ? 3U : 1U;
		for (type = 0U; type < types; type++) {
			check_lookup_form(form, prefixes[type], 1);
			if ((form->operands & IMAGE_BIAS) == 0U)
				check_lookup_form(form, prefixes[type], 0);
		}

		/* A bias is a fragment shader's only. */
		if ((form->operands & IMAGE_BIAS) != 0U) {
			good = strchr(form->types + 2, 'k') != NULL ? "ivec3(-8, 7, 1)" : "ivec2(-8, 7)";
			expect_lookup_error(form, 0, 2U, good, "takes these arguments");
		}
	}

	/* Every offset is a constant, and in a web page from -8 to 7 (outside one, any constant). */
	for (index = 0U; index < sizeof(forms) / sizeof(forms[0]) + sizeof(present) / sizeof(present[0]); index++) {
		if (index < sizeof(forms) / sizeof(forms[0])) {
			form = &forms[index];
		} else {
			form = &present[index - sizeof(forms) / sizeof(forms[0])];
		}
		if ((form->operands & IMAGE_CONST_OFFSET) == 0U)
			continue;

		/* The texts of the offsets of the form's size. */
		wide = strchr(form->types + 2, 'k') != NULL;
		variable = wide ? "ivec3(n, 0, 0)" : "ivec2(n, 0)";
		good = wide ? "ivec3(-8, 7, -8)" : "ivec2(-8, 7)";
		low = wide ? "ivec3(0, 0, -9)" : "ivec2(0, -9)";
		high = wide ? "ivec3(8, 0, 0)" : "ivec2(8, 0)";
		expect_lookup_error(form, 1, 2U, variable, "'s offset must be a constant expression");
		expect_lookup_error(form, 1, 2U, good, NULL);
		expect_lookup_error(form, 1, 2U, low, outside);
		expect_lookup_error(form, 1, 2U, high, outside);
		expect_lookup_error(form, 1, 0U, low, NULL);
	}

	/*
	 * A sampler of an array at a computed subscript: the new forms are 1.30's
	 * and on, which refuses one below 4.00 and indexes the array from 4.00.
	 */
	memset(&check, 0, sizeof(check));
	check.name = "lookup: an array of samplers";
	check.vertex = array_vertex;
	check.fragment = array_fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;
	words = program.code[GLSL_STAGE_FRAGMENT];
	count = program.words[GLSL_STAGE_FRAGMENT];
	write_module("lookup array of samplers", GLSL_STAGE_FRAGMENT, words, count);
	report("lookup: an array of samplers is indexed at run time",
	       lookups(words, count) == 1U && instructions(words, count, OP_F_DIV) == 2U, NULL);
	glsl_program_free(&program);
}

/* A fragment shader outside a web page that compiles (message NULL) or whose log says message. */
static void
expect_version(
	const char *name,
	unsigned version,
	const char *source,
	const char *message)
{
	struct glsl_shader *shader;
	const char *found;
	char *log;
	int passed;

	/* Compiled, and the log's text when it must not. */
	shader = glsl_compile(GLSL_STAGE_FRAGMENT, source, version, &log);
	passed = shader != NULL;
	if (message != NULL) {
		found = NULL;
		if (log != NULL)
			found = strstr(log, message);
		passed = shader == NULL && found != NULL;
	}
	report(name, passed, log);
	glsl_shader_free(shader);
	free(log);
}

/*
 * OpenGL ES 1.00 lets a shader overload a built-in's name with other
 * parameter types; the same types, and any from 3.00 or in another version's
 * language, stay as they were.
 */
static void
test_overloads(
	void)
{
	static const char *head = FRAGMENT_HEADER "uniform float u;\nuniform sampler2D s;\n";
	static const struct {
		const char *name;
		const char *body;
		const char *message;
	} cases[] = {
		{ "overload: another parameter list",
		  "float sin(vec2 a, float b) { return a.x * b; }\nvoid main() { gl_FragColor = vec4(sin(vec2(u), 2.0), sin(u), sin(1.0), 1.0); }\n", NULL },
		{ "overload: a built-in's own parameters", "float sin(float x) { return x; }\nvoid main() { gl_FragColor = vec4(sin(u)); }\n",
		  "cannot redefine built-in function 'sin'" },
		{ "overload: a built-in's own parameters declared", "float sin(float x);\nvoid main() { gl_FragColor = vec4(u); }\n",
		  "cannot redefine built-in function 'sin'" },
		{ "overload: a built-in's parameters with other qualifiers", "float sin(out float x) { x = 1.0; return x; }\nvoid main() { gl_FragColor = vec4(u); }\n",
		  "cannot redefine built-in function 'sin'" },
		{ "overload: another result of a built-in's parameters", "int sin(float x) { return 1; }\nvoid main() { gl_FragColor = vec4(u); }\n",
		  "cannot redefine built-in function 'sin'" },
		{ "overload: declared and defined",
		  "float sin(vec2 a, float b);\nfloat sin(vec2 a, float b) { return a.x * b; }\nvoid main() { gl_FragColor = vec4(sin(vec2(u), 2.0), sin(u), 0.0, 1.0); }\n", NULL },
		{ "overload: only declared, never called",
		  "float sin(vec2 a, float b);\nvoid main() { gl_FragColor = vec4(sin(u)); }\n", NULL },
		{ "overload: only declared, called", "float sin(vec2 a, float b);\nvoid main() { gl_FragColor = vec4(sin(vec2(u), u)); }\n", "function 'sin' is declared but not defined" },
		{ "overload: a built-in's call in a constant beside one",
		  "float sin(vec2 a, float b) { return b; }\nconst float c = sin(0.0);\nvoid main() { float v[int(c) + 1]; v[0] = u; gl_FragColor = vec4(v[0], sin(vec2(u), u), 0.0, 1.0); }\n", NULL },
		{ "overload: arguments neither takes",
		  "float sin(vec2 a, float b) { return b; }\nvoid main() { gl_FragColor = vec4(sin(vec2(u), vec2(u))); }\n", "no overload of 'sin' takes these arguments" },
		{ "overload: a lookup of one's own beside the built-in",
		  "vec4 texture2D(sampler2D t, vec2 p, vec2 q) { return texture2D(t, p + q); }\n"
		  "void main() { gl_FragColor = texture2D(s, vec2(u), vec2(u)) + texture2D(s, vec2(u)) + texture2D(s, vec2(u), 1.0); }\n", NULL },
		{ "overload: the built-in lookup's own parameters",
		  "vec4 texture2D(sampler2D t, vec2 p, float bias) { return vec4(bias); }\nvoid main() { gl_FragColor = vec4(u); }\n",
		  "cannot redefine built-in function 'texture2D'" },
	};
	static const char *bias_in_vertex = "uniform sampler2D s;\nvec4 texture2D(sampler2D t, vec2 p, float bias) { return texture2DLod(t, p, bias); }\n"
		"void main() { gl_Position = texture2D(s, vec2(0.0), 0.0); }\n";
	static const char *redefined = "cannot redefine built-in function 'sin'";
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	char label[160];
	const uint32_t *words;
	const char *refused;
	size_t index;
	size_t count;
	unsigned ext;
	unsigned sampled;
	int linked;

	/* Each body in a web page and outside one. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		append(&source, head);
		append(&source, cases[index].body);
		if (cases[index].message == NULL) {
			expect_ok(cases[index].name, 1U, GLSL_STAGE_FRAGMENT, 0U, source.text);
			snprintf(label, sizeof(label), "%s, outside a web page", cases[index].name);
			expect_version(label, 100U, source.text, NULL);
		} else {
			expect_log(cases[index].name, 1U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, cases[index].message);
		}
		free(source.text);
	}

	/* A vertex shader has no bias, so its own lookup of one's parameters is free. */
	expect_ok("overload: the lookup with a bias in a vertex shader", 1U, GLSL_STAGE_VERTEX, 0U, bias_in_vertex);

	/* 3.00 and 3.10 take no function of a built-in's name. */
	expect_log("overload: none in 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision mediump float;\nfloat sin(vec2 a, float b) { return b; }\nout vec4 c;\nvoid main() { c = vec4(0.0); }\n",
		   0, redefined);
	expect_version("overload: none in 3.10", 310U,
		       "#version 310 es\nprecision mediump float;\nfloat sin(vec2 a, float b) { return b; }\nout vec4 c;\nvoid main() { c = vec4(0.0); }\n",
		       redefined);

	/* The desktop's language keeps its own rule: a function of the name hides the built-ins. */
	expect_version("overload: desktop, another parameter list", 110U,
		       "#version 110\nuniform float u;\nfloat sin(vec2 a, float b) { return b; }\nvoid main() { gl_FragColor = vec4(sin(vec2(u), u)); }\n", NULL);
	expect_version("overload: desktop, the built-ins hidden", 110U,
		       "#version 110\nuniform float u;\nfloat sin(vec2 a, float b) { return b; }\nvoid main() { gl_FragColor = vec4(sin(u)); }\n",
		       "no overload of 'sin' takes these arguments");

	/* The calls are the shader's and the built-ins' in the modules. */
	source.text = NULL;
	append(&source, head);
	append(&source, cases[0].body);
	memset(&check, 0, sizeof(check));
	check.name = "overload: the calls made";
	check.webgl = 1U;
	check.vertex = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	check.fragment = source.text;
	linked = link_case(&check, &program);
	free(source.text);
	if (!linked)
		return;
	words = program.code[GLSL_STAGE_FRAGMENT];
	count = program.words[GLSL_STAGE_FRAGMENT];
	write_module("overload sin", GLSL_STAGE_FRAGMENT, words, count);
	ext = instructions(words, count, OP_EXT_INST);
	refused = webgl_front_end(words, count, 1, 0);
	report("overload: sin(u) is the built-in's, sin(v2, 2.0) the shader's", ext == 1U && refused == NULL, refused);
	glsl_program_free(&program);

	/* The lookup of one's own reads the texture with the built-in's: three lookups in all. */
	source.text = NULL;
	append(&source, head);
	append(&source, cases[10].body);
	check.name = "overload: the lookups made";
	check.fragment = source.text;
	linked = link_case(&check, &program);
	free(source.text);
	if (!linked)
		return;
	words = program.code[GLSL_STAGE_FRAGMENT];
	count = program.words[GLSL_STAGE_FRAGMENT];
	write_module("overload texture2D", GLSL_STAGE_FRAGMENT, words, count);
	sampled = lookups(words, count);
	refused = webgl_front_end(words, count, 1, 0);
	report("overload: the shader's texture2D and the built-in's", sampled == 3U && refused == NULL, refused);
	glsl_program_free(&program);
}

/* gl_MaxDrawBuffers is 1 in the old languages and 4 from OpenGL ES 3.00 and GLSL 1.30. */
static void
test_draw_buffers(
	void)
{
	static const struct {
		const char *name;
		const char *head;
		unsigned version;
		unsigned buffers;
	} cases[] = {
		{ "1.00", FRAGMENT_HEADER, 100U, 1U },
		{ "3.00", "#version 300 es\nprecision mediump float;\n", 300U, 4U },
		{ "3.10", "#version 310 es\nprecision mediump float;\n", 310U, 4U },
		{ "1.10", "#version 110\n", 110U, 1U },
		{ "1.20", "#version 120\n", 120U, 1U },
		{ "1.30", "#version 130\n", 130U, 4U },
		{ "1.50", "#version 150\n", 150U, 4U },
		{ "4.00", "#version 400\n", 400U, 4U },
		{ "4.30", "#version 430\n", 430U, 4U },
	};
	struct source source;
	char text[160];
	char label[96];
	char message[64];
	size_t index;
	unsigned buffers;

	/* An array of gl_MaxDrawBuffers: its last element is in it, the one past it is not. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		buffers = cases[index].buffers;
		source.text = NULL;
		append(&source, cases[index].head);
		snprintf(text, sizeof(text), "void main() { float a[gl_MaxDrawBuffers]; a[%u] = 1.0; }\n", buffers - 1U);
		append(&source, text);
		snprintf(label, sizeof(label), "draw buffers: %u in %s", buffers, cases[index].name);
		expect_version(label, cases[index].version, source.text, NULL);

		source.length = 0U;
		append(&source, cases[index].head);
		snprintf(text, sizeof(text), "void main() { float a[gl_MaxDrawBuffers]; a[%u] = 1.0; }\n", buffers);
		append(&source, text);
		snprintf(label, sizeof(label), "draw buffers: no more than %u in %s", buffers, cases[index].name);
		snprintf(message, sizeof(message), "index %u is outside the %u elements", buffers, buffers);
		expect_version(label, cases[index].version, source.text, message);
		free(source.text);
	}
}


/*
 * Returns how many UniformConstant variables of a module have a name, and
 * the binding of the first of them.
 */
static unsigned
sampler_variables(
	const uint32_t *words,
	size_t count,
	const char *name,
	uint32_t *binding)
{
	char text[256];
	unsigned found;
	unsigned opcode;
	unsigned length;
	unsigned used;
	uint32_t target;
	size_t bytes;
	size_t at;
	size_t other;
	int variable;

	/* Each OpName of the name, whose target is a UniformConstant variable. */
	found = 0U;
	*binding = 0U;
	for (at = 5U; at < count; at += length) {
		length = words[at] >> 16;
		opcode = words[at] & 0xffffU;
		if (length == 0U)
			break;
		if (opcode != OP_NAME || length < 3U)
			continue;
		bytes = (length - 2U) * sizeof(*words);
		if (bytes >= sizeof(text))
			bytes = sizeof(text) - 1U;
		memcpy(text, &words[at + 2U], bytes);
		text[bytes] = '\0';
		if (strcmp(text, name) != 0)
			continue;

		/* A variable of the storage class of samplers (0), and its binding. */
		target = words[at + 1U];
		variable = 0;
		used = 0U;
		for (other = 5U; other < count; other += words[other] >> 16) {
			if ((words[other] >> 16) == 0U)
				break;
			opcode = words[other] & 0xffffU;
			if (opcode == OP_VARIABLE && words[other + 2U] == target && words[other + 3U] == 0U)
				variable = 1;
			if (opcode == OP_DECORATE && words[other + 1U] == target && words[other + 2U] == DECORATION_BINDING)
				used = words[other + 3U];
		}

		/* One found. */
		if (!variable)
			continue;
		if (found == 0U)
			*binding = used;
		found++;
	}

	/* Succeeded: how many there are. */
	return found;
}

/*
 * A program of samplers in structs: it links, each module is one that
 * spirv-val (written out) and a driver's parser take, the stage named
 * makes its lookups, and its sampler variables are the ones listed.
 */
static void
check_struct_case(
	const struct struct_case *form)
{
	static const char *flat1 = "attribute vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *flat2 = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n";
	struct subscripts check;
	struct glsl_program program;
	const uint32_t *words;
	const char *refused;
	const char *list;
	char label[192];
	char name[64];
	uint32_t binding;
	size_t count;
	size_t length;
	unsigned stage;
	unsigned variables;
	unsigned looked;
	unsigned wanted;
	uint32_t other;
	unsigned others;
	int linked;

	/* Compiled and linked. */
	memset(&check, 0, sizeof(check));
	check.name = form->name;
	check.webgl = form->webgl;
	check.vertex = form->vertex;
	if (check.vertex == NULL)
		check.vertex = form->webgl == 2U ? flat2 : flat1;
	check.fragment = form->fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;

	/* The stage that samples makes its lookups. */
	words = program.code[form->stage];
	count = program.words[form->stage];
	looked = lookups(words, count);
	snprintf(label, sizeof(label), "struct sampler: %s (%u lookups)", form->name, looked);
	report(label, looked == form->lookups, NULL);

	/* The modules, as spirv-val and a driver read them. */
	for (stage = 0U; stage < 2U; stage++) {
		snprintf(label, sizeof(label), "struct %s", form->name);
		write_module(label, stage, program.code[stage], program.words[stage]);
		refused = webgl_front_end(program.code[stage], program.words[stage], stage == GLSL_STAGE_FRAGMENT, 1);
		snprintf(label, sizeof(label), "struct sampler: the drivers' parser takes %s, stage %u", form->name, stage);
		report(label, refused == NULL, refused);
	}

	/* Each listed sampler is one variable, and each other none. */
	for (wanted = 0U; wanted < 2U; wanted++) {
		list = wanted == 0U ? form->present : form->absent;
		while (list != NULL && *list != '\0') {
			length = strcspn(list, " ");
			snprintf(name, sizeof(name), "%.*s", (int)length, list);
			variables = sampler_variables(words, count, name, &binding);
			snprintf(label, sizeof(label), "struct sampler: %s: %s %s", form->name, wanted == 0U ? "one" : "no", name);
			report(label, variables == (wanted == 0U ? 1U : 0U), NULL);

			/* The other stage's variable of the name has the same binding. */
			others = sampler_variables(program.code[1U - form->stage], program.words[1U - form->stage], name, &other);
			if (others != 0U && variables != 0U) {
				snprintf(label, sizeof(label), "struct sampler: %s: %s bound alike in both stages", form->name, name);
				report(label, others == 1U && other == binding, NULL);
			}
			list += length;
			while (*list == ' ')
				list++;
		}
	}
	glsl_program_free(&program);
}

/* The shaders of WebGL 1.0 and 2.0 whose bodies name a lookup TEX and the colour OUT. */
#define STRUCT_HEAD1	"precision mediump float;\n#define TEX texture2D\n#define OUT gl_FragColor\n"
#define STRUCT_HEAD2	"#version 300 es\nprecision mediump float;\nout vec4 colour;\n#define TEX texture\n#define OUT colour\n"

/* The samplers of a struct are its uniforms of their own, chosen by name, constant subscript and function. */
static void
test_struct_samplers(
	void)
{
	static const struct {
		const char *name;
		const char *body;
		unsigned lookups;
		const char *present;
		const char *absent;
	} bodies[] = {
		{ "a member",
		  "struct Material { sampler2D map; vec3 color; };\nuniform Material m;\n"
		  "void main() { OUT = TEX(m.map, vec2(0.5)) * vec4(m.color, 1.0); }\n",
		  1U, "m.map", "" },
		{ "a nested member and an element",
		  "struct Part { sampler2D map; float k; };\nstruct Material { float a; Part part; };\n"
		  "struct Light { sampler2D map; vec3 color; };\nuniform Material m;\nuniform Light lights[2];\n"
		  "void main() { OUT = TEX(m.part.map, vec2(0.5)) * m.part.k + TEX(lights[1].map, vec2(m.a)) * vec4(lights[1].color, 1.0); }\n",
		  2U, "m.part.map lights[1].map", "lights[0].map" },
		{ "an element of a sampler array",
		  "struct S { sampler2D maps[2]; float k; };\nuniform S m;\n"
		  "void main() { OUT = TEX(m.maps[1], vec2(m.k)); }\n",
		  1U, "m.maps", "" },
		{ "data around the samplers",
		  "struct Tex { sampler2D s; };\nstruct M { vec3 a; sampler2D s; vec3 b; Tex t; float d; };\nuniform M m;\n"
		  "void main() { OUT = TEX(m.s, m.a.xy) + TEX(m.t.s, m.b.xy) * m.d; }\n",
		  2U, "m.s m.t.s", "" },
		{ "a struct of samplers only",
		  "struct Tex { sampler2D s; };\nuniform Tex t;\nvoid main() { OUT = TEX(t.s, vec2(0.5)); }\n",
		  1U, "t.s", "" },
		{ "an array of structs of samplers only",
		  "struct Tex { sampler2D s; };\nuniform Tex ts[2];\nuniform float k;\n"
		  "void main() { OUT = TEX(ts[1].s, vec2(k)); }\n",
		  1U, "ts[1].s", "ts[0].s" },
		{ "an unused sampler member",
		  "struct M { sampler2D map; samplerCube cube; };\nuniform M m;\nvoid main() { OUT = TEX(m.map, vec2(0.5)); }\n",
		  1U, "m.map", "m.cube" },
		{ "function arguments",
		  "struct Part { sampler2D map; float k; };\n"
		  "struct Material { sampler2D map; Part part; sampler2D maps[2]; vec3 color; };\n"
		  "struct Light { sampler2D map; vec3 color; };\nuniform Material m;\nuniform Light lights[2];\n"
		  "vec4 one(sampler2D s) { return TEX(s, vec2(0.5)); }\n"
		  "vec4 pair(sampler2D s[2]) { return TEX(s[1], vec2(0.5)); }\n"
		  "vec4 inside(Part n) { return TEX(n.map, vec2(n.k)); }\n"
		  "vec4 light(Light l) { l.color *= 0.5; return TEX(l.map, vec2(0.5)) * vec4(l.color, 1.0); }\n"
		  "vec4 both(Light l[2]) { return light(l[1]) + one(l[0].map); }\n"
		  "vec4 whole(Material p) { p.color = vec3(1.0); return TEX(p.map, vec2(0.5)) * vec4(p.color, 1.0) + inside(p.part) + one(p.map) + pair(p.maps) + one(p.maps[1]); }\n"
		  "void main() { OUT = whole(m) + both(lights) + light(lights[1]) + inside(m.part) + one(m.map) + pair(m.maps) + one(m.maps[1]); }\n",
		  12U, "m.map m.part.map m.maps lights[0].map lights[1].map", "" },
		{ "statements of samplers and their structs",
		  "struct Tex { sampler2D s; };\nstruct M { sampler2D map; float k; };\nuniform Tex t;\nuniform M m;\n"
		  "void main() { m; m.map; t; OUT = vec4(m.k); }\n",
		  0U, "", "" },
	};
	static const struct {
		const char *name;
		const char *body;
		const char *message;
	} refusals[] = {
		{ "a local struct", "void main() { Material t; }\n", "samplers must be uniforms" },
		{ "a local struct's value", "void main() { Material t = m; }\n", "samplers must be uniforms" },
		{ "a comparison", "void main() { if (m == m) discard; }\n", "cannot compare" },
		{ "a choice", "void main() { TEX((true ? m : m).map, vec2(0.0)); }\n", "'?:' cannot choose" },
		{ "a constructor", "void main() { Material(m.map, vec3(0.0)); }\n", "cannot construct" },
		{ "an assignment of a sampler", "void f(Material p) { p.map = m.map; }\nvoid main() { f(m); }\n", "samplers cannot be assigned" },
		{ "an out parameter", "void f(out Material p) { }\nvoid main() { }\n", "samplers can only be in parameters" },
		{ "an inout parameter", "void f(inout Material p) { }\nvoid main() { }\n", "samplers can only be in parameters" },
		{ "a return", "Material f() { return m; }\nvoid main() { }\n", "a function cannot return a sampler" },
		{ "a varying", "varying Material v;\nvoid main() { }\n", "samplers must be uniforms" },
	};
	static const struct struct_case others[] = {
		{ "both stages", 1U,
		  "struct Material { sampler2D map; mediump vec3 color; };\nuniform Material m;\nattribute vec4 p;\nvarying vec4 v;\n"
		  "void main() { v = texture2DLod(m.map, p.xy, 0.0) * vec4(m.color, 1.0); gl_Position = p; }\n",
		  "precision mediump float;\nstruct Material { sampler2D map; vec3 color; };\nuniform Material m;\nvarying vec4 v;\n"
		  "void main() { gl_FragColor = texture2D(m.map, vec2(0.5)) * vec4(m.color, 1.0) + v; }\n",
		  GLSL_STAGE_FRAGMENT, 1U, "m.map", "" },
		{ "a vertex shader's lookup", 2U,
		  "#version 300 es\nstruct Material { sampler2D map; vec3 color; };\nuniform Material m;\nin vec4 p;\n"
		  "void main() { gl_Position = textureLod(m.map, p.xy, 0.0) * vec4(m.color, 1.0); }\n",
		  "#version 300 es\nprecision mediump float;\nout vec4 colour;\nvoid main() { colour = vec4(1.0); }\n",
		  GLSL_STAGE_VERTEX, 1U, "m.map", "" },
		{ "a computed element of a member array", 1U, NULL,
		  FRAGMENT_HEADER "struct S { sampler2D maps[2]; float k; };\nuniform S m;\n"
		  "void main() { for (int i = 0; i < 2; i++) gl_FragColor = texture2D(m.maps[i], vec2(m.k)); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, "m.maps", "" },
		{ "a computed element of a member array passed to a function", 1U, NULL,
		  FRAGMENT_HEADER "struct S { sampler2D maps[2]; float k; };\nuniform S m;\n"
		  "vec4 pick(sampler2D s[2]) { vec4 r = vec4(0.0); for (int i = 0; i < 2; i++) r += texture2D(s[i], vec2(0.5)); return r; }\n"
		  "void main() { gl_FragColor = pick(m.maps); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, "m.maps", "" },
		{ "a data member at a computed subscript", 2U, NULL,
		  "#version 300 es\nprecision mediump float;\nstruct Light { sampler2D map; vec3 color; };\nuniform Light lights[2];\n"
		  "uniform int n;\nout vec4 colour;\nvoid main() { colour = vec4(lights[n].color, 1.0) + texture(lights[1].map, vec2(0.5)); }\n",
		  GLSL_STAGE_FRAGMENT, 1U, "lights[1].map", "lights[0].map" },
		{ "a choice by GLSL 4.00", 0U, "#version 400\nvoid main() { gl_Position = vec4(0.0); }\n",
		  "#version 400\nstruct S { sampler2D maps[2]; };\nuniform S m;\nuniform int n;\nout vec4 colour;\n"
		  "void main() { colour = texture(m.maps[n], vec2(0.5)); }\n",
		  GLSL_STAGE_FRAGMENT, 1U, "m.maps", "" },
	};
	static const char *many16 =
		"struct S { sampler2D a[4]; };\nuniform S s[4];\nvoid main() { OUT = TEX(s[3].a[3], vec2(0.5)); }\n";
	static const char *many17 =
		"struct S { sampler2D a[4]; };\nuniform S s[4];\nuniform sampler2D extra;\n"
		"void main() { OUT = TEX(s[3].a[3], vec2(0.5)) + TEX(extra, vec2(0.5)); }\n";
	static const char *material = "struct Material { sampler2D map; vec3 color; };\nuniform Material m;\n";
	struct struct_case form;
	struct source source;
	char label[192];
	unsigned webgl;
	size_t index;

	/* The bodies of both versions of WebGL. */
	memset(&source, 0, sizeof(source));
	for (webgl = 1U; webgl <= 2U; webgl++) {
		for (index = 0U; index < sizeof(bodies) / sizeof(bodies[0]); index++) {
			source.length = 0U;
			append(&source, webgl == 1U ? STRUCT_HEAD1 : STRUCT_HEAD2);
			append(&source, bodies[index].body);
			snprintf(label, sizeof(label), "%s, webgl %u", bodies[index].name, webgl);
			memset(&form, 0, sizeof(form));
			form.name = label;
			form.webgl = webgl;
			form.fragment = source.text;
			form.stage = GLSL_STAGE_FRAGMENT;
			form.lookups = bodies[index].lookups;
			form.present = bodies[index].present;
			form.absent = bodies[index].absent;
			check_struct_case(&form);
		}

		/* What a shader cannot do with a struct that holds a sampler. */
		for (index = 0U; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
			source.length = 0U;
			append(&source, webgl == 1U ? STRUCT_HEAD1 : STRUCT_HEAD2);
			append(&source, material);
			if (webgl == 2U && strcmp(refusals[index].name, "a varying") == 0) {
				append(&source, "in Material v;\nvoid main() { }\n");
			} else {
				append(&source, refusals[index].body);
			}
			snprintf(label, sizeof(label), "struct sampler refused: %s, webgl %u", refusals[index].name, webgl);
			expect_log(label, webgl, GLSL_STAGE_FRAGMENT, 0U, source.text, 0, refusals[index].message);
		}

		/* Sixteen samplers fit, seventeen do not. */
		source.length = 0U;
		append(&source, webgl == 1U ? STRUCT_HEAD1 : STRUCT_HEAD2);
		append(&source, many16);
		snprintf(label, sizeof(label), "sixteen samplers of structs, webgl %u", webgl);
		memset(&form, 0, sizeof(form));
		form.name = label;
		form.webgl = webgl;
		form.fragment = source.text;
		form.stage = GLSL_STAGE_FRAGMENT;
		form.lookups = 1U;
		form.present = "s[3].a";
		form.absent = "s[0].a";
		check_struct_case(&form);
		source.length = 0U;
		append(&source, webgl == 1U ? STRUCT_HEAD1 : STRUCT_HEAD2);
		append(&source, many17);
		snprintf(label, sizeof(label), "seventeen samplers of structs, webgl %u", webgl);
		expect_program(label, webgl, webgl == 1U ? "attribute vec4 p;\nvoid main() { gl_Position = p; }\n" : "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n",
			       webgl, source.text, NULL, 0U, "more than 16 samplers");
	}

	/* The programs of one version. */
	for (index = 0U; index < sizeof(others) / sizeof(others[0]); index++)
		check_struct_case(&others[index]);
	free(source.text);

	/* A block of a web page's WebGL 2.0 shader holds no sampler. */
	expect_log("struct sampler refused: a block member", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision mediump float;\nstruct Material { sampler2D map; };\nuniform B { Material m; };\nvoid main() { }\n",
		   0, "samplers cannot be block members");

	/* A sampler chosen by a computed subscript of a struct array: refused at compile where the language says so, chosen at run time where it does not. */
	expect_log("struct sampler: a computed subscript in ES 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision mediump float;\nstruct Light { sampler2D map; };\nuniform Light lights[2];\nuniform int n;\nout vec4 c;\nvoid main() { c = texture(lights[n].map, vec2(0.5)); }\n",
		   0, "an array of samplers takes a constant index in OpenGL ES 3.00 and 3.10");
	expect_log("struct sampler: a computed element of a member array in ES 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision mediump float;\nstruct S { sampler2D maps[2]; };\nuniform S m;\nuniform int n;\nout vec4 c;\nvoid main() { c = texture(m.maps[n], vec2(0.5)); }\n",
		   0, "an array of samplers takes a constant index in OpenGL ES 3.00 and 3.10");
	expect_version("struct sampler: a computed subscript in GLSL 1.30", 130U,
		       "#version 130\nstruct Light { sampler2D map; };\nuniform Light lights[2];\nuniform int n;\nvoid main() { gl_FragColor = texture(lights[n].map, vec2(0.5)); }\n",
		       "an array of samplers takes a constant index (GLSL 4.00");
	test_struct_choices();
	test_deep_structs();
	expect_version("struct sampler: an image in a struct", 310U,
		       "#version 310 es\nprecision highp float;\nstruct S { highp image2D img; };\nuniform S s;\nvoid main() { }\n",
		       "images in structs are not supported");
}

/*
 * A struct of an array at a computed subscript: the lookup chooses among
 * the samplers the subscript can name, one selection for each.
 */
static void
test_struct_choices(
	void)
{
	static const struct struct_case choices[] = {
		{ "a loop's subscript", 1U, NULL,
		  CHOICE_WEB CHOICE_LOOP "c += texture2D(lights[i].map, vec2(0.5)) * lights[i].k" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].map lights[1].map", "lights[0].maps lights[1].maps" },
		{ "two loops' subscripts", 1U, NULL,
		  FRAGMENT_HEADER CHOICE_ROOMS CHOICE_LOOPS "c += texture2D(rooms[i].lights[j].map, vec2(0.5)) * rooms[i].lights[j].k" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 4U, "rooms[0].lights[0].map rooms[0].lights[1].map rooms[1].lights[0].map rooms[1].lights[1].map", "" },
		{ "an inner loop's subscript", 1U, NULL,
		  FRAGMENT_HEADER CHOICE_ROOMS CHOICE_LOOP "c += texture2D(rooms[1].lights[i].map, vec2(0.5))" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "rooms[1].lights[0].map rooms[1].lights[1].map", "rooms[0].lights[0].map rooms[0].lights[1].map" },
		{ "an outer loop's subscript", 1U, NULL,
		  FRAGMENT_HEADER CHOICE_ROOMS CHOICE_LOOP "c += texture2D(rooms[i].lights[1].map, vec2(0.5))" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "rooms[0].lights[1].map rooms[1].lights[1].map", "rooms[0].lights[0].map rooms[1].lights[0].map" },
		{ "a member array's element", 1U, NULL,
		  CHOICE_WEB CHOICE_LOOP "c += texture2D(lights[i].maps[1], vec2(0.5))" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].maps lights[1].maps", "lights[0].map lights[1].map" },
		{ "a member array's computed element", 1U, NULL,
		  CHOICE_WEB CHOICE_LOOPS "c += texture2D(lights[i].maps[j], vec2(0.5))" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 4U, "lights[0].maps lights[1].maps", "" },
		{ "a constant struct's computed element", 1U, NULL,
		  CHOICE_WEB CHOICE_LOOP "c += texture2D(lights[1].maps[i], vec2(0.5))" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "lights[1].maps", "lights[0].maps" },
		{ "a struct given to a function", 1U, NULL,
		  CHOICE_WEB "vec4 f(Light l) { return texture2D(l.map, vec2(0.5)) * l.k; }\n" CHOICE_LOOP "c += f(lights[i])" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].map lights[1].map", "" },
		{ "a sampler given to a function", 1U, NULL,
		  CHOICE_WEB CHOICE_LOOP "c += one(lights[i].map)" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].map lights[1].map", "" },
		{ "a member array given to a function", 1U, NULL,
		  CHOICE_WEB "vec4 each(sampler2D s[2]) { vec4 r = vec4(0.0); for (int j = 0; j < 2; j++) r += texture2D(s[j], vec2(0.5)); return r; }\n"
		  CHOICE_LOOP "c += each(lights[i].maps)" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 4U, "lights[0].maps lights[1].maps", "" },
		{ "a member array's element given to a function", 1U, NULL,
		  CHOICE_WEB CHOICE_LOOPS "c += one(lights[i].maps[j])" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 4U, "lights[0].maps lights[1].maps", "" },
		{ "a struct passed on through two functions", 1U, NULL,
		  CHOICE_WEB "vec4 again(sampler2D s) { return one(s); }\n"
		  "vec4 f(Light l) { return texture2D(l.map, vec2(0.5)) + again(l.maps[1]); }\n"
		  "vec4 g(Light l) { return f(l); }\n"
		  CHOICE_LOOP "c += g(lights[i])" CHOICE_END,
		  GLSL_STAGE_FRAGMENT, 4U, "lights[0].map lights[1].map lights[0].maps lights[1].maps", "" },
		{ "a GLSL 4.00 subscript", 0U, "#version 400\nvoid main() { gl_Position = vec4(0.0); }\n",
		  "#version 400\n" CHOICE_LIGHT "uniform int n;\nout vec4 c;\nvoid main() { c = texture(lights[n].map, vec2(0.5)); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].map lights[1].map", "" },
		{ "GLSL 4.00's subscripts of a struct and its array", 0U, "#version 400\nvoid main() { gl_Position = vec4(0.0); }\n",
		  "#version 400\n" CHOICE_LIGHT "uniform int n;\nuniform int m;\nout vec4 c;\nvoid main() { c = texture(lights[n].maps[m], vec2(0.5)); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].maps lights[1].maps", "" },
		{ "GLSL 4.00's subscripts of two structs", 0U, "#version 400\nvoid main() { gl_Position = vec4(0.0); }\n",
		  "#version 400\n" CHOICE_ROOMS "uniform int a;\nuniform uint b;\nout vec4 c;\nvoid main() { c = texture(rooms[a].lights[b].map, vec2(0.5)); }\n",
		  GLSL_STAGE_FRAGMENT, 4U, "rooms[0].lights[0].map rooms[1].lights[1].map", "" },
		{ "a GLSL 1.10 subscript with a side effect", 0U, CHOICE_VERTEX,
		  "#version 110\n" CHOICE_LIGHT "uniform int n;\nvoid main() { int i = n; gl_FragColor = texture2D(lights[i++].map, vec2(0.5)) * float(i); }\n",
		  GLSL_STAGE_FRAGMENT, 2U, "lights[0].map lights[1].map", "" },
		{ "a constant struct given to a function in ES 3.00", 2U, NULL,
		  "#version 300 es\nprecision mediump float;\n" CHOICE_LIGHT "vec4 f(Light l) { return texture(l.map, vec2(0.5)); }\n"
		  "out vec4 c;\nvoid main() { c = f(lights[1]); }\n",
		  GLSL_STAGE_FRAGMENT, 1U, "lights[1].map", "lights[0].map" },
	};
	size_t index;

	/* Each choice's lookups and variables. */
	for (index = 0U; index < sizeof(choices) / sizeof(choices[0]); index++)
		check_struct_case(&choices[index]);

	/* A struct given by a computed subscript is refused where its sampler would be. */
	expect_log("struct sampler: a computed struct given to a function in ES 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision mediump float;\n" CHOICE_LIGHT "vec4 f(Light l) { return texture(l.map, vec2(0.5)); }\n"
		   "uniform int n;\nout vec4 c;\nvoid main() { c = f(lights[n]); }\n",
		   0, "an array of samplers takes a constant index in OpenGL ES 3.00 and 3.10");
	expect_log("struct sampler: a computed struct array given to a function in ES 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U,
		   "#version 300 es\nprecision mediump float;\n" CHOICE_ROOMS "vec4 f(Light l[2]) { return texture(l[0].map, vec2(0.5)); }\n"
		   "uniform int n;\nout vec4 c;\nvoid main() { c = f(rooms[n].lights); }\n",
		   0, "an array of samplers takes a constant index in OpenGL ES 3.00 and 3.10");
	expect_version("struct sampler: a computed struct given to a function in GLSL 1.30", 130U,
		       "#version 130\n" CHOICE_LIGHT "vec4 f(Light l) { return texture(l.map, vec2(0.5)); }\n"
		       "uniform int n;\nvoid main() { gl_FragColor = f(lights[n]); }\n",
		       "an array of samplers takes a constant index (GLSL 4.00");
}

/*
 * Structs nested past the 16 levels a member can be reached through (a web
 * page's stop at 4), each with a sampler before its data: the link refuses
 * them rather than read another member.
 */
static void
test_deep_structs(
	void)
{
	static const struct {
		const char *name;
		unsigned depth;
		const char *function;
		const char *value;
		const char *members;
		const char *message;
	} cases[] = {
		{ "a data member 16 levels down", 14U, "", "vec4(u", ".a)", NULL },
		{ "a data member past 16 levels", 18U, "", "vec4(u", ".a)", "more than 16 levels" },
		{ "a sampler past 16 levels", 18U, "", "texture2D(u", ".s, vec2(0.5))", "more than 16 levels" },
		{ "a sampler argument past 16 levels", 18U, "vec4 g(sampler2D s) { return texture2D(s, vec2(0.5)); }\n", "g(u.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.s", ")", "more than 16 levels" },
		{ "a parameter's data member past 16 levels", 18U, "vec4 f(S18 p) { return vec4(p.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.a); }\n", "f(u", ")", "more than 16 levels" },
	};
	struct source source;
	size_t index;
	char label[128];

	/* Each case's program. */
	memset(&source, 0, sizeof(source));
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.length = 0U;
		deep_shader(&source, cases[index].depth, cases[index].function, cases[index].value, cases[index].members);
		snprintf(label, sizeof(label), "struct sampler: %s", cases[index].name);
		expect_program(label, 0U, CHOICE_VERTEX, 0U, source.text, NULL, 0U, cases[index].message);
	}
	free(source.text);
}

/* Writes a fragment shader whose uniform u is depth structs deep, reading value, u's members down, and members. */
static void
deep_shader(
	struct source *source,
	unsigned depth,
	const char *function,
	const char *value,
	const char *members)
{
	char line[128];
	unsigned level;

	/* The structs, each holding the one before it. */
	append(source, "#version 110\nstruct S0 { sampler2D s; float a; };\n");
	for (level = 1U; level <= depth; level++) {
		/* Samplers in the deepest three only, so that the stage's limit of 16 is not passed. */
		snprintf(line, sizeof(line), "struct S%u { %sfloat a; S%u m; };\n", level, level < 3U ? "sampler2D s; " : "", level - 1U);
		append(source, line);
	}

	/* The uniform, the function and main. */
	snprintf(line, sizeof(line), "uniform S%u u;\n", depth);
	append(source, line);
	append(source, function);
	append(source, "void main() { gl_FragColor = ");
	append(source, value);
	if (function[0] == '\0')
		append_times(source, ".m", depth);
	append(source, members);
	append(source, "; }\n");
}


/*
 * A block comment must be closed.  In OpenGL ES's language a backslash at
 * the end of a // comment's line carries the comment on; desktop GLSL's
 * comment ends at the line's end.
 */
static void
test_comments(
	void)
{
	static const char *closed =
		FRAGMENT_HEADER "void main() { gl_FragColor = vec4(1.0); } /* **/ /**/\n";
	static const char *open_end =
		FRAGMENT_HEADER "void main() { gl_FragColor = vec4(1.0); }\n/*";
	static const char *open_star =
		FRAGMENT_HEADER "void main() { gl_FragColor = vec4(1.0); }\n/**";
	static const char *open_skipped =
		"#if 0\n/*\n#endif\n" FRAGMENT_HEADER "void main() { gl_FragColor = vec4(1.0); }\n";
	static const char *es_joined =
		"#version 100\n" FRAGMENT_HEADER "// a \\\n@\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	static const char *es_joined_crlf =
		FRAGMENT_HEADER "// a \\\r\n@\r\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	static const char *es300_joined =
		"#version 300 es\nprecision mediump float;\n// a \\\n@\nout vec4 c;\nvoid main() { c = vec4(1.0); }\n";
	static const char *desktop_joined =
		"#version 110\n// a \\\n@\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	static const char *after_version =
		"/* first */\n#version 100\n// a \\\n@\nprecision mediump float;\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	static const char *counted =
		FRAGMENT_HEADER "// a \\\n@\n#error here\n";

	expect_ok("comments: closed", 1U, GLSL_STAGE_FRAGMENT, 0U, closed);
	expect_log("comments: unterminated", 1U, GLSL_STAGE_FRAGMENT, 0U, open_end, 0, "unterminated comment");
	expect_log("comments: unterminated after a star", 1U, GLSL_STAGE_FRAGMENT, 0U, open_star, 0, "unterminated comment");
	expect_log("comments: unterminated in a skipped group", 1U, GLSL_STAGE_FRAGMENT, 0U, open_skipped, 0, "unterminated comment");
	expect_version("comments: unterminated, desktop", 110U, "void main() {} /* x", "unterminated comment");
	expect_ok("comments: ES 1.00 continued line", 1U, GLSL_STAGE_FRAGMENT, 0U, es_joined);
	expect_ok("comments: ES continued line with CR LF", 1U, GLSL_STAGE_FRAGMENT, 0U, es_joined_crlf);
	expect_ok("comments: ES 3.00 continued line", 2U, GLSL_STAGE_FRAGMENT, 0U, es300_joined);
	expect_version("comments: desktop line ends the comment", 110U, desktop_joined, "0:3: error");
	expect_version("comments: ES #version after a comment", 110U, after_version, NULL);
	expect_log("comments: a continued line is counted", 1U, GLSL_STAGE_FRAGMENT, 0U, counted, 0, "0:4: error: #error here");
}

/* "layout" is an ordinary name in GLSL ES 1.00, and stays a word of the language elsewhere. */
static void
test_layout_name(
	void)
{
	static const char *named =
		FRAGMENT_HEADER "void main() { float layout = 1.0; gl_FragColor = vec4(layout); }\n";
	static const char *named300 =
		"#version 300 es\nprecision mediump float;\nout vec4 c;\nvoid main() { float layout = 1.0; c = vec4(layout); }\n";
	static const char *named110 =
		"#version 110\nvoid main() { float layout = 1.0; gl_FragColor = vec4(layout); }\n";

	expect_ok("layout: a name in WebGL 1", 1U, GLSL_STAGE_FRAGMENT, 0U, named);
	expect_ok("layout: a name in WebGL 2's 1.00", 2U, GLSL_STAGE_FRAGMENT, 0U, named);
	expect_version("layout: a name in ES 1.00", 100U, named, NULL);
	expect_log("layout: a keyword in ES 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U, named300, 0, "error");
	expect_version("layout: reserved in GLSL 1.10", 110U, named110, "error");
}

/* A web page's shader declares no name holding two underscores; a macro's name may. */
static void
test_underscores(
	void)
{
	static const char *const forms[] = {
		"void main() { float a__b = 1.0; gl_Position = vec4(a__b); }\n",
		"void f__() {}\nvoid main() { gl_Position = vec4(0.0); }\n",
		"float f(float __x) { return 1.0; }\nvoid main() { gl_Position = vec4(f(0.0)); }\n",
		"struct __s { float x; };\nvoid main() { gl_Position = vec4(0.0); }\n",
		"struct s { float y__; };\nvoid main() { gl_Position = vec4(0.0); }\n",
		"attribute vec4 a__;\nvoid main() { gl_Position = a__; }\n",
		"#version 300 es\nuniform b__ { float x; };\nvoid main() { gl_Position = vec4(0.0); }\n",
	};
	static const char *macros =
		"#define __A 1\n#define a__b 2\n#ifdef __c\n#endif\n"
		"void main() { gl_Position = vec4(float(__A + a__b)); }\n";
	static const char *prefixed =
		"#define webgl__x 1\nvoid main() { gl_Position = vec4(0.0); }\n";
	char label[128];
	unsigned webgl;
	size_t form;

	/* Every place a name is declared in. */
	for (form = 0U; form < sizeof(forms) / sizeof(forms[0]); form++) {
		webgl = 1U;
		if (strncmp(forms[form], "#version 300", 12U) == 0)
			webgl = 2U;
		snprintf(label, sizeof(label), "underscores: declared, form %u", (unsigned)form);
		expect_log(label, webgl, GLSL_STAGE_VERTEX, 0U, forms[form], 0, "names containing '__' are reserved");
		snprintf(label, sizeof(label), "underscores: declared, form %u, not WebGL", (unsigned)form);
		expect_old_ok(label, GLSL_STAGE_VERTEX, forms[form]);
	}

	expect_ok("underscores: macro names", 1U, GLSL_STAGE_VERTEX, 0U, macros);
	expect_ok("underscores: macro names, WebGL 2", 2U, GLSL_STAGE_VERTEX, 0U, macros);
	expect_log("underscores: a macro keeps WebGL's prefixes", 1U, GLSL_STAGE_VERTEX, 0U, prefixed, 0,
		   "names starting with 'webgl_' are reserved");
}


/* The end of a fragment shader the directive cases start with their header and their lines. */
#define MAIN_END	"void main() { gl_FragColor = vec4(1.0); }\n"

/* A shader whose array subscript is 0 only when the line and source string numbers it computes are right. */
#define INDEXED(lines, index)	FRAGMENT_HEADER "void main() { float c[1];\n" lines "c[" index "] = 0.0; gl_FragColor = vec4(c[0]); }\n"

/*
 * OpenGL ES refuses a token left after #undef's name, #else, #endif,
 * #ifdef's and #ifndef's name, outside skipped groups; desktop GLSL does not.
 */
static void
test_directive_tails(
	void)
{
	static const struct {
		const char *name;
		const char *lines;
	} tails[] = {
		{ "#undef", "#define X 1\n#undef X y\n" },
		{ "#else", "#if 1\n#else x\n#endif\n" },
		{ "#endif", "#if 1\n#endif x\n" },
		{ "#ifdef", "#ifdef X y\n#endif\n" },
		{ "#ifndef", "#ifndef X y\n#endif\n" },
		{ "#else of a group not taken", "#if 0\n#else x\n#endif\n" },
	};
	static const char *skipped =
		"#if 0\n#ifdef X y\n#else z\n#endif w\n#undef X v\n#endif\n" FRAGMENT_HEADER MAIN_END;
	char source[512];
	char label[128];
	size_t index;

	for (index = 0U; index < sizeof(tails) / sizeof(tails[0]); index++) {
		snprintf(source, sizeof(source), "%s%s", tails[index].lines, FRAGMENT_HEADER MAIN_END);
		snprintf(label, sizeof(label), "directive tail: %s", tails[index].name);
		expect_log(label, 1U, GLSL_STAGE_FRAGMENT, 0U, source, 0, "after a directive");
		snprintf(source, sizeof(source), "#version 110\n%s" MAIN_END, tails[index].lines);
		snprintf(label, sizeof(label), "directive tail: %s, desktop", tails[index].name);
		expect_version(label, 110U, source, NULL);
	}
	expect_ok("directive tail: in a skipped group", 1U, GLSL_STAGE_FRAGMENT, 0U, skipped);
}

/*
 * #line numbers the next line (desktop GLSL before 3.30: one more) and the
 * source string, both integer expressions; __LINE__ and __FILE__ say them.
 */
static void
test_line_directive(
	void)
{
	static const struct {
		const char *name;
		const char *source;
	} values[] = {
		{ "the next line", INDEXED("#line 100\n", "__LINE__ - 100") },
		{ "an expression", INDEXED("#line +20\n", "__LINE__ - 20") },
		{ "two expressions", INDEXED("#line (233 +10) (+10)\n", "(__LINE__ - 243) + (__FILE__ - 10) * 100") },
		{ "a macro", INDEXED("#define A 10\n#line 234 A\n", "(__LINE__ - 234) + (__FILE__ - 10) * 100") },
		{ "the source string is kept", INDEXED("#line 5 7\n#line 30\n", "(__LINE__ - 30) + (__FILE__ - 7) * 100") },
		{ "no #line", INDEXED("", "__FILE__ + (__LINE__ - 3)") },
		{ "past the largest int", INDEXED("#line 2147483647\n\n#line 7\n", "__LINE__ - 7") },
		{ "past the largest 64-bit number", INDEXED("#line (1 << 63) - 1\n\n\n#line 7\n", "__LINE__ - 7") },
	};
	static const struct {
		const char *name;
		const char *line;
	} refusals[] = {
		{ "no number", "#line\n" },
		{ "a float", "#line 22 1.234\n" },
		{ "a third number", "#line 233 10 2\n" },
		{ "a string", "#line 42 \"foo.glsl\"\n" },
		{ "an undefined name", "#line foobar\n" },
	};
	char source[512];
	char label[128];
	size_t index;

	for (index = 0U; index < sizeof(values) / sizeof(values[0]); index++) {
		snprintf(label, sizeof(label), "#line: %s", values[index].name);
		expect_ok(label, 1U, GLSL_STAGE_FRAGMENT, 0U, values[index].source);
	}
	for (index = 0U; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
		snprintf(source, sizeof(source), "%s%s", refusals[index].line, FRAGMENT_HEADER MAIN_END);
		snprintf(label, sizeof(label), "#line: %s", refusals[index].name);
		expect_log(label, 1U, GLSL_STAGE_FRAGMENT, 0U, source, 0, "error");
	}

	/* The number reported: ES and GLSL 3.30 number the next line, older desktop GLSL one more. */
	expect_log("#line: ES 1.00", 1U, GLSL_STAGE_FRAGMENT, 0U, "#line 100\n#error x\n" MAIN_END, 0, "0:100: error");
	expect_log("#line: ES 3.00", 2U, GLSL_STAGE_FRAGMENT, 0U, "#version 300 es\n#line 100\n#error x\n", 0, "0:100: error");
	expect_version("#line: GLSL 1.10", 110U, "#version 110\n#line 100\n#error x\n", "0:101: error");
	expect_version("#line: GLSL 3.30", 330U, "#version 330\n#line 100\n#error x\n", "0:100: error");
	expect_log("#line: the largest int", 1U, GLSL_STAGE_FRAGMENT, 0U, "#line 2147483647\n#error x\n" MAIN_END, 0,
		   "0:2147483647: error");
	expect_log("#line: past the largest int", 1U, GLSL_STAGE_FRAGMENT, 0U, "#line 2147483647\n\n#error x\n" MAIN_END, 0,
		   "0:2147483648: error");
	expect_log("#line: text past the largest int", 1U, GLSL_STAGE_FRAGMENT, 0U, "#line 2147483647\n\n?\n" MAIN_END, 0,
		   "0:2147483648: error");
	expect_log("#line: after a comment over lines", 1U, GLSL_STAGE_FRAGMENT, 0U, "#line 100 /*\n*/\n#error x\n" MAIN_END, 0,
		   "0:100: error");
}

/* The numbers of #if are of 64 bits and wrap: a page's shader can name any of them. */
static void
test_if_wraps(
	void)
{
	static const struct {
		const char *name;
		const char *condition;
	} conditions[] = {
		{ "a sum", "((1 << 63) - 1) + 1 == (1 << 63)" },
		{ "a difference", "(1 << 63) - 1 > 0" },
		{ "a product", "(1 << 62) * 4 == 0" },
		{ "a negation", "-(1 << 63) == (1 << 63)" },
		{ "a quotient", "(1 << 63) / -1 == (1 << 63)" },
		{ "a remainder", "(1 << 63) % -1 == 0" },
	};
	char source[512];
	char label[128];
	size_t index;

	/* A condition that does not hold leaves the shader without its main function. */
	for (index = 0U; index < sizeof(conditions) / sizeof(conditions[0]); index++) {
		snprintf(source, sizeof(source), "%s#if %s\n%s\n#endif\n", FRAGMENT_HEADER, conditions[index].condition, MAIN_END);
		snprintf(label, sizeof(label), "#if past 64 bits: %s", conditions[index].name);
		expect_ok(label, 1U, GLSL_STAGE_FRAGMENT, 0U, source);
	}
}

/* The side of || and && the other side decides is read but not evaluated. */
static void
test_skipped_operands(
	void)
{
	static const struct {
		const char *name;
		const char *condition;
		const char *message;
	} cases[] = {
		{ "1 || an undefined name", "1 || UNDEFINED", NULL },
		{ "0 && an undefined name", "!(0 && UNDEFINED)", NULL },
		{ "0 && a division by zero", "!(0 && 1 / 0)", NULL },
		{ "1 || a remainder by zero", "1 || 1 % 0", NULL },
		{ "nested", "1 || (UNDEFINED && 1 / 0)", NULL },
		{ "the levels bind as before", "0 && UNDEFINED || 1", NULL },
		{ "0 || an undefined name", "0 || UNDEFINED", "'UNDEFINED' is not a defined macro" },
		{ "1 && an undefined name", "1 && UNDEFINED", "'UNDEFINED' is not a defined macro" },
		{ "after a skipped side", "0 || (0 && X) || Y", "'Y' is not a defined macro" },
		{ "a division by zero", "1 && 1 / 0", "division by zero" },
		{ "a skipped side's syntax", "1 || (", "ends early" },
		{ "a skipped side's extra token", "0 && 4 4", "unexpected '4'" },
	};
	char source[512];
	char label[128];
	size_t index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(source, sizeof(source), "#if %s\n#else\n#error taken\n#endif\n%s", cases[index].condition,
			 FRAGMENT_HEADER MAIN_END);
		snprintf(label, sizeof(label), "#if: %s", cases[index].name);
		if (cases[index].message == NULL) {
			expect_ok(label, 1U, GLSL_STAGE_FRAGMENT, 0U, source);
		} else {
			expect_log(label, 1U, GLSL_STAGE_FRAGMENT, 0U, source, 0, cases[index].message);
		}
	}
}

/*
 * A function-like macro's replacement is on the line of its closing ); its
 * arguments' __LINE__ stays theirs.  A macro defined again compares its
 * parameters' names and not their spacing.
 */
static void
test_macro_lines(
	void)
{
	static const char *closing =
		FRAGMENT_HEADER
		"#define BOTH(a) ((__LINE__ - 6) * 10 + (a - 4))\n"
		"void main() { float c[1];\n"
		"c[BOTH(__LINE__\n"
		"\n"
		")] = 0.0; gl_FragColor = vec4(c[0]); }\n";
	static const char *nested =
		FRAGMENT_HEADER
		"#define HERE __LINE__\n"
		"#define AT(x) (HERE - 6)\n"
		"void main() { float c[1];\n"
		"c[AT(1\n"
		")] = 0.0; gl_FragColor = vec4(c[0]); }\n";
	static const char *same_parameters =
		"#define F(a,b) a+b\n#define F( a, b) a+b\n" FRAGMENT_HEADER MAIN_END;
	static const char *same_body =
		"#define F(a,b) (a  +b)\n#define F( a, b )(a\t\t+b)\n" FRAGMENT_HEADER MAIN_END;
	static const char *other_name =
		"#define F(a,b) a+b\n#define F(A,b) A+b\n" FRAGMENT_HEADER MAIN_END;
	static const char *other_spacing =
		"#define F(a) a + 1\n#define F(a) a+1\n" FRAGMENT_HEADER MAIN_END;

	expect_ok("macro lines: the closing parenthesis", 1U, GLSL_STAGE_FRAGMENT, 0U, closing);
	expect_ok("macro lines: a macro inside the replacement", 1U, GLSL_STAGE_FRAGMENT, 0U, nested);
	expect_ok("macro again: parameters spaced otherwise", 1U, GLSL_STAGE_FRAGMENT, 0U, same_parameters);
	expect_ok("macro again: the body spaced the same way", 1U, GLSL_STAGE_FRAGMENT, 0U, same_body);
	expect_log("macro again: another parameter name", 1U, GLSL_STAGE_FRAGMENT, 0U, other_name, 0, "redefined differently");
	expect_log("macro again: the body spaced otherwise", 1U, GLSL_STAGE_FRAGMENT, 0U, other_spacing, 0, "redefined differently");
}

/*
 * A shader that must compile (message NULL) or must be refused with the
 * message: a web page's of WebGL 1 or 2, or (webgl 0) a desktop 3.30 one.
 */
static void
expect_rule(
	const char *name,
	unsigned webgl,
	unsigned stage,
	const char *source,
	const char *message)
{
	struct glsl_shader *shader;
	const char *found;
	char *log;
	int passed;

	/* A desktop shader takes the version given. */
	if (webgl == 0U) {
		shader = glsl_compile(stage, source, 330U, &log);
	} else {
		shader = glsl_compile_webgl(stage, source, webgl, 0U, 1U, &log);
	}

	/* Compiled when no message is wanted; refused with it otherwise. */
	passed = shader != NULL;
	if (message != NULL) {
		found = NULL;
		if (log != NULL)
			found = strstr(log, message);
		passed = shader == NULL && found != NULL;
	}
	report(name, passed, log);
	glsl_shader_free(shader);
	free(log);
}

/*
 * OpenGL ES 1.00 compares, assigns, chooses and returns no array and no
 * struct that holds one; 3.00 does.  A const parameter is not written, a
 * prototype's const matches its definition, a prototype is given once and a
 * parameter's array has its size.
 */
static void
test_rules_types(
	void)
{
	static const char *head100 = FRAGMENT_HEADER "struct inner { float a[2]; };\n"
		"struct outer { inner i; };\nstruct plain { vec2 v; };\n";
	static const char *head300 = "#version 300 es\nprecision mediump float;\nstruct inner { float a[2]; };\n"
		"struct outer { inner i; };\nstruct plain { vec2 v; };\n";
	static const struct {
		const char *name;
		const char *body;
		const char *message100;
		const char *message300;
	} cases[] = {
		{ "compare: a struct holding an array",
		  "bool f(outer a, outer b) { return a == b; }\n",
		  "comparing structs that hold arrays needs GLSL ES 3.00", NULL },
		{ "compare: unequal of a struct holding an array",
		  "bool f(inner a, inner b) { return a != b; }\n",
		  "comparing structs that hold arrays needs GLSL ES 3.00", NULL },
		{ "compare: a struct of vectors",
		  "bool f(plain a, plain b) { return a == b; }\n", NULL, NULL },
		{ "assign: a struct holding an array",
		  "void f(outer a) { outer b; b = a; }\n",
		  "assigning structs that hold arrays needs GLSL ES 3.00", NULL },
		{ "assign: a struct of vectors",
		  "void f(plain a) { plain b; b = a; }\n", NULL, NULL },
		{ "choose: a struct holding an array",
		  "void f(bool c, inner a, inner b) { float x = (c ? a : b).a[0]; }\n",
		  "'?:' cannot choose arrays in OpenGL ES", NULL },
		{ "return: a struct holding an array",
		  "outer f(outer a) { return a; }\n",
		  "a function cannot return an array or a struct that holds one", NULL },
		{ "return: a struct of vectors",
		  "plain f(plain a) { return a; }\n", NULL, NULL },
		{ "const parameter: assigned",
		  "void f(const float a) { a = 1.0; }\n",
		  "cannot write 'a', which is a const parameter", "cannot write 'a', which is a const parameter" },
		{ "const parameter: const in, incremented",
		  "void f(const in int a) { a++; }\n",
		  "cannot write 'a', which is a const parameter", "cannot write 'a', which is a const parameter" },
		{ "const parameter: a component",
		  "void f(const vec2 a) { a.x = 1.0; }\n",
		  "cannot write 'a', which is a const parameter", "cannot write 'a', which is a const parameter" },
		{ "const parameter: an element",
		  "void f(const float a[2]) { a[0] = 1.0; }\n",
		  "cannot write 'a', which is a const parameter", "cannot write 'a', which is a const parameter" },
		{ "const parameter: given as out",
		  "void g(out float x) { x = 1.0; }\nvoid f(const float a) { g(a); }\n",
		  "cannot write 'a', which is a const parameter", "cannot write 'a', which is a const parameter" },
		{ "const parameter: read and copied",
		  "float f(const float a) { float b = a; b += 1.0; return b; }\n", NULL, NULL },
		{ "prototype: const differs",
		  "void g(float x);\nvoid g(const float x) { }\n",
		  "redeclared with other parameter qualifiers", "redeclared with other parameter qualifiers" },
		{ "prototype: const alike",
		  "void g(const float x);\nvoid g(const float y) { }\n", NULL, NULL },
		{ "prototype: given twice",
		  "void g(float x);\nvoid g(float x);\nvoid g(float x) { }\n",
		  "function 'g' is already declared", NULL },
		{ "prototype: once, then defined",
		  "void g(float x);\nvoid g(float x) { }\n", NULL, NULL },
		{ "prototype: after the definition",
		  "void g(float x) { }\nvoid g(float x);\n", NULL, NULL },
		{ "parameter: an array without a size",
		  "void g(vec3 v[]);\n",
		  "an array parameter needs a size", "an array parameter needs a size" },
	};
	struct source source;
	char label[128];
	size_t index;

	/* Each case in 1.00, then in 3.00. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		source.length = 0U;
		append(&source, head100);
		append(&source, cases[index].body);
		append(&source, "void main() { gl_FragColor = vec4(0.0); }\n");
		snprintf(label, sizeof(label), "%s, 1.00", cases[index].name);
		expect_rule(label, 1U, GLSL_STAGE_FRAGMENT, source.text, cases[index].message100);
		free(source.text);

		source.text = NULL;
		source.length = 0U;
		append(&source, head300);
		append(&source, cases[index].body);
		append(&source, "out vec4 color;\nvoid main() { color = vec4(0.0); }\n");
		snprintf(label, sizeof(label), "%s, 3.00", cases[index].name);
		expect_rule(label, 2U, GLSL_STAGE_FRAGMENT, source.text, cases[index].message300);
		free(source.text);
	}
}

/*
 * Declarations and scopes: a struct is not defined inside a struct in
 * OpenGL ES, a type alone declares nothing and may go before further
 * names, an initializer names what is around its variable, a variable
 * hides a struct's name, and a 1.00 loop's body does not declare its index
 * again.
 */
static void
test_rules_declarations(
	void)
{
	static const char *embedded100 = FRAGMENT_HEADER "struct a { struct b { float x; } m; };\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *embedded300 = "#version 300 es\nprecision mediump float;\n"
		"struct a { struct b { float x; } m; };\nout vec4 color;\nvoid main() { color = vec4(0.0); }\n";
	static const char *embedded330 = "#version 330\nstruct a { struct b { float x; } m; };\n"
		"out vec4 color;\nvoid main() { a v; v.m.x = 1.0; color = vec4(v.m.x); }\n";
	static const char *empties = FRAGMENT_HEADER "float;\nfloat, first = 1.0;\nstruct s { float x; }, second;\n"
		"const struct t { float x; };\n"
		"void main() { int; int, third = 2; struct u { float y; }, fourth; const struct v { float y; };\n"
		"gl_FragColor = vec4(first + second.x + float(third) + fourth.y); }\n";
	static const char *empty_member = FRAGMENT_HEADER "struct s { float; float x; };\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *empty_member_list = FRAGMENT_HEADER "struct s { float, x; };\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *empty_qualified = FRAGMENT_HEADER "const float;\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *outer_name = FRAGMENT_HEADER "float twice(float x) { return x * 2.0; }\n"
		"void main() { float a = 1.0; { float a = a + 1.0; gl_FragColor = vec4(a); }\n"
		"float twice = twice(a); gl_FragColor.x = twice; }\n";
	static const char *own_name = FRAGMENT_HEADER "void main() { float x = x; gl_FragColor = vec4(x); }\n";
	static const char *own_global = FRAGMENT_HEADER "float x = x;\nvoid main() { gl_FragColor = vec4(x); }\n";
	static const char *hides = FRAGMENT_HEADER "struct S { int val; };\nint f(int S) { return S; }\n"
		"void main() { S S = S(1); int T = S.val; gl_FragColor = vec4(float(f(T))); }\n";
	static const char *hides_int = FRAGMENT_HEADER "struct S { int val; };\n"
		"void main() { int S = S(2).val; S += 1; gl_FragColor = vec4(float(S)); }\n";
	static const char *for100 = FRAGMENT_HEADER
		"void main() { float s = 0.0; for (int i = 0; i < 4; i++) { int i = 1; s += float(i); } gl_FragColor = vec4(s); }\n";
	static const char *for_nested = FRAGMENT_HEADER
		"void main() { float s = 0.0; for (int i = 0; i < 4; i++) { { int i = 1; s += float(i); } } gl_FragColor = vec4(s); }\n";
	static const char *for_outer = FRAGMENT_HEADER
		"void main() { float a = 1.0; for (int i = 0; i < 4; i++) { float a = 2.0; a += float(i); } gl_FragColor = vec4(a); }\n";
	static const char *for300 = "#version 300 es\nprecision mediump float;\nout vec4 color;\n"
		"void main() { float s = 0.0; for (int i = 0; i < 4; i++) { int i = 1; s += float(i); } color = vec4(s); }\n";

	/* A struct inside a struct. */
	expect_rule("embedded struct, 1.00", 1U, GLSL_STAGE_FRAGMENT, embedded100, "a struct cannot be defined inside a struct");
	expect_rule("embedded struct, 3.00", 2U, GLSL_STAGE_FRAGMENT, embedded300, "a struct cannot be defined inside a struct");
	expect_rule("embedded struct, desktop 3.30", 0U, GLSL_STAGE_FRAGMENT, embedded330, NULL);

	/* A type alone, before a comma, and not as a member. */
	expect_rule("empty declarations", 1U, GLSL_STAGE_FRAGMENT, empties, NULL);
	expect_rule("empty declaration in a struct", 1U, GLSL_STAGE_FRAGMENT, empty_member, "expected a member name");
	expect_rule("empty declarator in a struct", 1U, GLSL_STAGE_FRAGMENT, empty_member_list, "expected a member name");
	expect_rule("empty declaration with a qualifier", 1U, GLSL_STAGE_FRAGMENT, empty_qualified, "qualifiers without a variable");

	/* A name in its own initializer. */
	expect_rule("initializer names what is around", 1U, GLSL_STAGE_FRAGMENT, outer_name, NULL);
	expect_rule("initializer names itself", 1U, GLSL_STAGE_FRAGMENT, own_name, "'x' is not declared");
	expect_rule("initializer of a global names itself", 1U, GLSL_STAGE_FRAGMENT, own_global, "'x' is not declared");

	/* A variable or a parameter that takes a struct's name. */
	expect_rule("a variable and a parameter hide a struct's name", 1U, GLSL_STAGE_FRAGMENT, hides, NULL);
	expect_rule("an int hides a struct's name after its initializer", 1U, GLSL_STAGE_FRAGMENT, hides_int, NULL);

	/* A loop's body and its index. */
	expect_rule("for: the body declares the index, 1.00", 1U, GLSL_STAGE_FRAGMENT, for100, "'i' is already declared");
	expect_rule("for: a block in the body declares the index", 1U, GLSL_STAGE_FRAGMENT, for_nested, NULL);
	expect_rule("for: the body hides an outer name", 1U, GLSL_STAGE_FRAGMENT, for_outer, NULL);
	expect_rule("for: the body declares the index, 3.00", 2U, GLSL_STAGE_FRAGMENT, for300, NULL);
}

/*
 * Qualifiers: gl_FragColor and gl_FragData are not both written anywhere,
 * a bool, a struct and void take no precision, OpenGL ES 1.00 keeps the
 * qualifiers' order, and an attribute or a uniform is not invariant.
 */
static void
test_rules_qualifiers(
	void)
{
	static const struct {
		const char *name;
		unsigned stage;
		const char *head;
		const char *body;
		const char *message;
	} cases[] = {
		{ "colors: both written", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "void main() { gl_FragColor = vec4(1.0); gl_FragData[0] = vec4(1.0); }\n",
		  "writes both gl_FragColor and gl_FragData" },
		{ "colors: one in a function nothing calls", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "void unused() { gl_FragData[0] = vec4(1.0); }\nvoid main() { gl_FragColor = vec4(1.0); }\n",
		  "writes both gl_FragColor and gl_FragData" },
		{ "colors: FragColor alone", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "void main() { gl_FragColor = vec4(1.0); }\n", NULL },
		{ "colors: FragData alone", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "void main() { gl_FragData[0] = vec4(1.0); }\n", NULL },
		{ "precision: a bool", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "void main() { lowp bool b = true; gl_FragColor = vec4(b); }\n",
		  "a precision qualifier does not apply to bool" },
		{ "precision: a bool vector global", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "mediump bvec2 b;\nvoid main() { gl_FragColor = vec4(0.0); }\n",
		  "a precision qualifier does not apply to bvec2" },
		{ "precision: a parameter", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "void f(highp bool b) { }\nvoid main() { gl_FragColor = vec4(0.0); }\n",
		  "a precision qualifier does not apply to bool" },
		{ "precision: a member", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "struct s { lowp bool b; };\nvoid main() { gl_FragColor = vec4(0.0); }\n",
		  "a precision qualifier does not apply to bool" },
		{ "precision: a struct", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "struct s { float x; };\nuniform mediump s u;\nvoid main() { gl_FragColor = vec4(u.x); }\n",
		  "a precision qualifier does not apply to s" },
		{ "precision: a return type", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "mediump void f() { }\nvoid main() { gl_FragColor = vec4(0.0); }\n",
		  "a precision qualifier does not apply to void" },
		{ "precision: a sampler and a float", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER,
		  "uniform lowp sampler2D s;\nvoid main() { highp float x = 1.0; gl_FragColor = texture2D(s, vec2(x)); }\n",
		  NULL },
		{ "order: invariant, storage, precision", GLSL_STAGE_VERTEX, "",
		  "invariant varying lowp float x;\nvoid f(const in mediump float a) { }\n"
		  "void g(const mediump float a) { }\nvoid main() { x = 1.0; gl_Position = vec4(0.0); }\n",
		  NULL },
		{ "order: precision before storage", GLSL_STAGE_VERTEX, "",
		  "lowp varying float x;\nvoid main() { x = 1.0; gl_Position = vec4(0.0); }\n",
		  "'varying' is out of order" },
		{ "order: invariant after storage", GLSL_STAGE_VERTEX, "",
		  "varying invariant lowp float x;\nvoid main() { x = 1.0; gl_Position = vec4(0.0); }\n",
		  "'invariant' is out of order" },
		{ "order: precision before in", GLSL_STAGE_VERTEX, "",
		  "void f(lowp in float a) { }\nvoid main() { gl_Position = vec4(0.0); }\n",
		  "'in' is out of order" },
		{ "order: precision before const", GLSL_STAGE_VERTEX, "",
		  "void f(lowp const float a) { }\nvoid main() { gl_Position = vec4(0.0); }\n",
		  "'const' is out of order" },
		{ "invariant: an attribute", GLSL_STAGE_VERTEX, "",
		  "invariant attribute float a;\nvoid main() { gl_Position = vec4(a); }\n",
		  "attributes and uniforms cannot be invariant" },
		{ "invariant: a uniform", GLSL_STAGE_VERTEX, "",
		  "invariant uniform float a;\nvoid main() { gl_Position = vec4(a); }\n",
		  "attributes and uniforms cannot be invariant" },
	};
	static const char *order300 = "#version 300 es\nprecision mediump float;\n"
		"void f(mediump const in float a) { }\nout vec4 color;\nvoid main() { color = vec4(0.0); }\n";
	static const char *invariant300 = "#version 300 es\ninvariant in vec4 a;\n"
		"void main() { gl_Position = a; }\n";
	struct source source;
	size_t index;

	/* Each case in OpenGL ES 1.00. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		source.length = 0U;
		append(&source, cases[index].head);
		append(&source, cases[index].body);
		expect_rule(cases[index].name, 1U, cases[index].stage, source.text, cases[index].message);
		free(source.text);
	}

	/* 3.00 takes the qualifiers in any order, and keeps its attributes from invariance. */
	expect_rule("order: any in 3.00", 2U, GLSL_STAGE_FRAGMENT, order300, NULL);
	expect_rule("invariant: a 3.00 vertex input", 2U, GLSL_STAGE_VERTEX, invariant300, "attributes and uniforms cannot be invariant");
}

/*
 * A constant condition of a 1.00 web fragment shader: the array it sizes is
 * refused unless the condition folds to true.
 */
static void
expect_value(
	const char *name,
	const char *condition,
	const char *message)
{
	struct source source;

	/* The condition sizes an array of 1, or of -1 when it is false. */
	source.text = NULL;
	source.length = 0U;
	append(&source, FRAGMENT_HEADER "void main() { const bool right = (");
	append(&source, condition);
	append(&source, "); float probe[right ? 1 : -1]; probe[0] = 1.0; gl_FragColor = vec4(probe[0]); }\n");
	expect_rule(name, 1U, GLSL_STAGE_FRAGMENT, source.text, message);
	free(source.text);
}

/*
 * The built-ins and the comma that constant expressions may use.  The
 * expected values are the GLSL specification's definitions worked by hand.
 */
static void
test_constants(
	void)
{
	static const struct {
		const char *name;
		const char *condition;
	} cases[] = {
		{ "constant: reflect", "reflect(vec2(1.0, -1.0), vec2(0.0, 1.0)) == vec2(1.0, 1.0)" },
		{ "constant: reflect of floats", "reflect(2.0, 1.0) == -2.0" },
		{ "constant: refract along the normal", "refract(vec2(0.0, -1.0), vec2(0.0, 1.0), 0.5) == vec2(0.0, -1.0)" },
		{ "constant: refract at a right angle", "refract(vec2(1.0, 0.0), vec2(0.0, 1.0), 0.5).x == 0.5" },
		{ "constant: refract sends nothing through", "refract(vec2(1.0, 0.0), vec2(0.0, 1.0), 2.0) == vec2(0.0)" },
		{ "constant: faceforward facing", "faceforward(vec2(1.0, 2.0), vec2(-1.0, 0.0), vec2(1.0, 0.0)) == vec2(1.0, 2.0)" },
		{ "constant: faceforward turned", "faceforward(vec2(1.0, 2.0), vec2(1.0, 0.0), vec2(1.0, 0.0)) == vec2(-1.0, -2.0)" },
		{ "constant: matrixCompMult",
		  "matrixCompMult(mat2(1.0, 2.0, 3.0, 4.0), mat2(5.0, 6.0, 7.0, 8.0)) == mat2(5.0, 12.0, 21.0, 32.0)" },
		{ "constant: lessThan", "lessThan(vec2(1.0, 3.0), vec2(2.0, 2.0)) == bvec2(true, false)" },
		{ "constant: lessThanEqual of ints", "lessThanEqual(ivec2(-1, 2), ivec2(-1, 1)) == bvec2(true, false)" },
		{ "constant: greaterThan", "greaterThan(vec3(1.0, 2.0, 3.0), vec3(2.0)) == bvec3(false, false, true)" },
		{ "constant: greaterThanEqual", "greaterThanEqual(ivec3(1, 2, 3), ivec3(2)) == bvec3(false, true, true)" },
		{ "constant: equal of bools", "equal(bvec2(true, false), bvec2(true, true)) == bvec2(true, false)" },
		{ "constant: equal of floats", "equal(vec2(0.5), vec2(0.5, 1.0)) == bvec2(true, false)" },
		{ "constant: notEqual", "notEqual(ivec2(1, 2), ivec2(1, 3)) == bvec2(false, true)" },
		{ "constant: a comma's right operand", "(vec4(1.0), vec4(5.0)) == vec4(5.0)" }
	};
	static const char *comma_struct = FRAGMENT_HEADER "struct s { float f; };\n"
		"void main() { const s v = (s(1.0), s(2.0)); float probe[v.f == 2.0 ? 1 : -1]; probe[0] = v.f; gl_FragColor = vec4(probe[0]); }\n";
	static const char *comma_size = FRAGMENT_HEADER
		"void main() { float a[(2, 3)]; a[2] = 1.0; gl_FragColor = vec4(a[2]); }\n";
	static const char *comma_300 = "#version 300 es\nprecision mediump float;\nout vec4 color;\n"
		"void main() { const float a = (0.0, 1.0); color = vec4(a); }\n";
	static const char *comma_desktop = "#version 330\nout vec4 color;\n"
		"void main() { const float a = (0.0, 1.0); color = vec4(a); }\n";
	static const char *double_values = "#version 400\nout vec4 color;\n"
		"void main() {\n"
		"	const dvec2 r = reflect(dvec2(1.0lf, -1.0lf), dvec2(0.0lf, 1.0lf));\n"
		"	const dvec2 t = refract(dvec2(0.0lf, -1.0lf), dvec2(0.0lf, 1.0lf), 0.5lf);\n"
		"	const dvec2 f = faceforward(dvec2(1.0lf, 2.0lf), dvec2(1.0lf, 0.0lf), dvec2(1.0lf, 0.0lf));\n"
		"	const dmat2 m = matrixCompMult(dmat2(2.0lf), dmat2(3.0lf));\n"
		"	const bvec2 b = lessThan(dvec2(1.0lf, 3.0lf), dvec2(2.0lf));\n"
		"	const bool right = r == dvec2(1.0lf) && t == dvec2(0.0lf, -1.0lf) && f == dvec2(-1.0lf, -2.0lf) &&\n"
		"		m == dmat2(6.0lf) && b == bvec2(true, false);\n"
		"	float probe[right ? 1 : -1];\n"
		"	probe[0] = 1.0;\n"
		"	color = vec4(probe[0]);\n"
		"}\n";
	size_t index;

	/* A false condition is refused, so the checks below can fail. */
	expect_value("constant: a false condition is refused", "reflect(2.0, 1.0) == 2.0", "an array size must be greater than 0");

	/* Each built-in of constants. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++)
		expect_value(cases[index].name, cases[index].condition, NULL);

	/* A comma of a struct, and as an array's size; not constant in 3.00 or desktop GLSL. */
	expect_rule("constant: a comma of structs", 1U, GLSL_STAGE_FRAGMENT, comma_struct, NULL);
	expect_rule("constant: a comma sizes an array", 1U, GLSL_STAGE_FRAGMENT, comma_size, NULL);
	expect_rule("constant: no comma in 3.00", 2U, GLSL_STAGE_FRAGMENT, comma_300, "must be a constant expression");
	expect_rule("constant: no comma in desktop GLSL", 0U, GLSL_STAGE_FRAGMENT, comma_desktop, "must be a constant expression");

	/* The doubles' built-ins. */
	expect_rule("constant: built-ins of doubles", 0U, GLSL_STAGE_FRAGMENT, double_values, NULL);
}

/* Reports whether a uniform is among a program's active ones, as expected. */
static void
expect_active(
	const char *name,
	const struct glsl_program *program,
	const char *uniform,
	int active)
{
	unsigned index;
	int found;
	int differs;

	/* The active uniforms by name. */
	found = 0;
	for (index = 0U; index < program->uniform_count; index++) {
		differs = strcmp(program->uniforms[index].name, uniform);
		if (differs == 0)
			found = 1;
	}
	report(name, found == active, uniform);
}

/*
 * A web page's 1.00 global may start from other globals and uniforms and
 * from built-in functions, computed where main starts; not from inputs,
 * outputs, texture lookups or the shader's functions, and it writes nothing.
 */
static void
test_initializers(
	void)
{
	static const char *refusal = "can read globals, uniforms and built-in functions other than texture lookups only";
	static const struct {
		const char *name;
		unsigned stage;
		const char *head;
		int refused;
	} cases[] = {
		{ "initializer: a uniform", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "uniform float u;\nfloat f = u;\n", 0 },
		{ "initializer: two steps", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "uniform float u;\nfloat a = u;\nfloat f = a + 1.0;\n", 0 },
		{ "initializer: another global", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = c;\n", 0 },
		{ "initializer: a built-in function", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = sin(c);\n", 0 },
		{ "initializer: a ternary", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "uniform float u;\nfloat g = 1.0;\nfloat f = (u < 0.1) ? g : 0.0;\n", 0 },
		{ "initializer: a constructor", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "uniform float u;\nvec4 v = vec4(u);\nfloat f = v.x;\n", 0 },
		{ "initializer: a uniform struct", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "struct s { float z; int one; };\nuniform s u;\ns g = u;\nfloat f = g.z;\n", 0 },
		{ "initializer: a comma of a global", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = (c, 2.0);\n", 0 },
		{ "initializer: an attribute", GLSL_STAGE_VERTEX, "attribute vec4 p;\nfloat f = p.x;\n", 1 },
		{ "initializer: a varying", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "varying float v;\nfloat f = v;\n", 1 },
		{ "initializer: an output", GLSL_STAGE_VERTEX, "float f = gl_Position.x;\n", 1 },
		{ "initializer: gl_FragCoord", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "vec4 v = gl_FragCoord;\nfloat f = v.x;\n", 1 },
		{ "initializer: gl_FrontFacing", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "bool b = gl_FrontFacing;\nfloat f = float(b);\n", 1 },
		{ "initializer: a texture lookup", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "uniform sampler2D t;\nfloat f = texture2D(t, vec2(0.5)).x;\n", 1 },
		{ "initializer: a vertex texture lookup", GLSL_STAGE_VERTEX,
		  "uniform sampler2D t;\nfloat f = texture2DLod(t, vec2(0.5), 0.0).x;\n", 1 },
		{ "initializer: the shader's function", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float g() { return 1.0; }\nfloat f = g();\n", 1 },
		{ "initializer: a function inside a built-in", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "float g() { return 1.0; }\nfloat f = sin(g());\n", 1 },
		{ "initializer: a function inside a constructor", GLSL_STAGE_FRAGMENT,
		  FRAGMENT_HEADER "float g() { return 1.0; }\nvec2 v = vec2(g());\nfloat f = v.x;\n", 1 },
		{ "initializer: an assignment", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = (c = 0.0);\n", 1 },
		{ "initializer: a compound assignment", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = (c += 1.0);\n", 1 },
		{ "initializer: an increment", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = (c++);\n", 1 },
		{ "initializer: a decrement", GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "float c = 1.0;\nfloat f = --c;\n", 1 }
	};
	static const char *vertex_use = "void main() { gl_Position = vec4(f); }\n";
	static const char *fragment_use = "void main() { gl_FragColor = vec4(f); }\n";
	static const char *plain = "#version 100\nprecision mediump float;\nuniform float u;\nfloat f = u;\n"
		"void main() { gl_FragColor = vec4(f); }\n";
	static const char *es300 = "#version 300 es\nprecision mediump float;\nuniform float u;\nfloat f = u;\nout vec4 color;\n"
		"void main() { color = vec4(f); }\n";
	static const char *desktop = "#version 330\nuniform float u;\nfloat f = u;\nout vec4 color;\n"
		"void main() { color = vec4(f); }\n";
	static const char *constant = FRAGMENT_HEADER "uniform float u;\nconst float c = u;\nvoid main() { gl_FragColor = vec4(c); }\n";
	static const char *draw_vertex =
		"attribute vec4 p;\n"
		"uniform float scale;\n"
		"uniform float shift;\n"
		"float s = scale * 2.0;\n"
		"float t = s + shift;\n"
		"void main() { gl_Position = p * t; }\n";
	static const char *draw_fragment =
		FRAGMENT_HEADER
		"struct s { float zero; int one; };\n"
		"uniform s us;\n"
		"uniform float u_zero;\n"
		"uniform float only_unused;\n"
		"float green = 1.0 + u_zero;\n"
		"float chosen = (u_zero < 0.1) ? green : 0.0;\n"
		"s copy = us;\n"
		"float unused = only_unused;\n"
		"float sine = sin(chosen);\n"
		"int most = gl_MaxFragmentUniformVectors;\n"
		"void main() {\n"
		"	float g = (copy.one == 1 && most > 0) ? chosen : 0.0;\n"
		"	chosen = 0.0;\n"
		"	gl_FragColor = vec4(chosen, g, copy.zero, sine);\n"
		"}\n";
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	const uint32_t *words;
	const char *refused;
	const char *message;
	unsigned stage;
	size_t count;
	size_t index;
	int linked;

	/* Each initializer in a web page's 1.00 shader. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		source.length = 0U;
		append(&source, cases[index].head);
		if (cases[index].stage == GLSL_STAGE_VERTEX)
			append(&source, vertex_use);
		else
			append(&source, fragment_use);
		message = NULL;
		if (cases[index].refused)
			message = refusal;
		expect_rule(cases[index].name, 1U, cases[index].stage, source.text, message);
		free(source.text);
	}

	/* A WebGL 2 context takes a 1.00 shader's too; anything else refuses it as before. */
	expect_rule("initializer: a 1.00 shader of WebGL 2", 2U, GLSL_STAGE_FRAGMENT,
		    FRAGMENT_HEADER "uniform float u;\nfloat f = u;\nvoid main() { gl_FragColor = vec4(f); }\n", NULL);
	expect_rule("initializer: not a web page's", 0U, GLSL_STAGE_FRAGMENT, plain, "must be a constant expression");
	expect_rule("initializer: a 3.00 shader", 2U, GLSL_STAGE_FRAGMENT, es300, "must be a constant expression");
	expect_rule("initializer: desktop GLSL", 0U, GLSL_STAGE_FRAGMENT, desktop, "must be a constant expression");
	expect_rule("initializer: a const global", 1U, GLSL_STAGE_FRAGMENT, constant, "must be a constant expression");

	/* Its subscripts are held as a function's are: a vertex shader's uniforms take any integer, a fragment's constants. */
	expect_rule("initializer: a vertex uniform at a computed subscript", 1U, GLSL_STAGE_VERTEX,
		    "uniform float a[4];\nuniform int i;\nfloat f = a[i];\nvoid main() { gl_Position = vec4(f); }\n", NULL);
	expect_rule("initializer: a fragment uniform at a computed subscript", 1U, GLSL_STAGE_FRAGMENT,
		    FRAGMENT_HEADER "uniform float a[4];\nuniform int i;\nfloat f = a[i];\nvoid main() { gl_FragColor = vec4(f); }\n",
		    "a subscript is built of constants and loop indices only");

	/* A program of them, both modules as spirv-val and a driver read them. */
	memset(&check, 0, sizeof(check));
	check.name = "initializer program";
	check.webgl = 1U;
	check.vertex = draw_vertex;
	check.fragment = draw_fragment;
	linked = link_case(&check, &program);
	if (!linked)
		return;
	for (stage = GLSL_STAGE_VERTEX; stage <= GLSL_STAGE_FRAGMENT; stage += GLSL_STAGE_FRAGMENT - GLSL_STAGE_VERTEX) {
		words = program.code[stage];
		count = program.words[stage];
		write_module(check.name, stage, words, count);
		refused = webgl_front_end(words, count, stage == GLSL_STAGE_FRAGMENT, 0);
		report("initializer program: the drivers' parser takes the module", refused == NULL, refused);
	}

	/* What only a used global's initializer reads is active; what only an unused one reads is not. */
	expect_active("initializer: a uniform only an initializer reads is active", &program, "scale", 1);
	expect_active("initializer: the second of two steps is active", &program, "shift", 1);
	expect_active("initializer: a uniform struct's member is active", &program, "us.one", 1);
	expect_active("initializer: an unused global reads nothing", &program, "only_unused", 0);
	glsl_program_free(&program);
}


/*
 * GLSL ES 1.00's invariance between the two stages of a web page's program:
 * a varying both declare is invariant in both or in neither, the built-ins a
 * fragment shader reads follow gl_Position and gl_PointSize, and "#pragma
 * STDGL invariant(all)" makes every output of the vertex shader invariant.
 */
static void
test_invariance(
	void)
{
	static const char *vertex = "varying vec4 v;\nvoid main() { gl_PointSize = 1.0; gl_Position = v; }\n";
	static const char *declared = "invariant varying vec4 v;\nvoid main() { gl_Position = v; }\n";
	static const char *separate = "varying vec4 v;\ninvariant v;\nvoid main() { gl_Position = v; }\n";
	static const char *everything = "#pragma STDGL invariant(all)\nvarying vec4 v;\nvoid main() { gl_Position = v; }\n";
	static const char *after = "varying vec4 v;\nvoid main() { gl_Position = v; }\n#pragma STDGL invariant ( all )\n";
	static const char *skipped = "#if 0\n#pragma STDGL invariant(all)\n#endif\nvarying vec4 v;\nvoid main() { gl_Position = v; }\n";
	static const char *position = "invariant gl_Position;\nvoid main() { gl_Position = vec4(0.0); }\n";
	static const char *point = "invariant gl_PointSize;\nvoid main() { gl_PointSize = 1.0; gl_Position = vec4(0.0); }\n";
	static const char *read = FRAGMENT_HEADER "varying vec4 v;\nvoid main() { gl_FragColor = v; }\n";
	static const char *read_invariant = FRAGMENT_HEADER "invariant varying vec4 v;\nvoid main() { gl_FragColor = v; }\n";
	static const char *read_separate = FRAGMENT_HEADER "varying vec4 v;\ninvariant v;\nvoid main() { gl_FragColor = v; }\n";
	static const char *read_global = "#pragma STDGL invariant(all)\n" FRAGMENT_HEADER
		"varying vec4 v;\nvoid main() { gl_FragColor = v; }\n";
	static const char *unused = FRAGMENT_HEADER "invariant varying vec4 v;\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	static const char *coord = "invariant gl_FragCoord;\nvoid main() { gl_FragColor = gl_FragCoord; }\n";
	static const char *coord_plain = "void main() { gl_FragColor = gl_FragCoord; }\n";
	static const char *point_coord = "precision mediump float;\ninvariant gl_PointCoord;\n"
		"void main() { gl_FragColor = vec4(gl_PointCoord, 0.0, 0.0); }\n";
	static const char *point_coord_plain = "precision mediump float;\nvoid main() { gl_FragColor = vec4(gl_PointCoord, 0.0, 0.0); }\n";
	static const char *only = "invariant gl_FrontFacing;\nvoid main() { gl_FragColor = vec4(1.0); }\n";
	static const char *attribute = "attribute vec4 a;\ninvariant a;\nvoid main() { gl_Position = a; }\n";
	static const char *varying = "is invariant in one shader only";
	static const char *needs = "is not invariant";
	static const char *refused = "is not an output and cannot be invariant";

	/* The fragment shader may call what it reads invariant; gl_FrontFacing and an attribute may not be. */
	expect_rule("invariance: a fragment varying", 1U, GLSL_STAGE_FRAGMENT, read_separate, NULL);
	expect_rule("invariance: gl_FragCoord", 1U, GLSL_STAGE_FRAGMENT, FRAGMENT_HEADER "invariant gl_FragCoord;\nvoid main() {}\n", NULL);
	expect_rule("invariance: gl_FrontFacing", 1U, GLSL_STAGE_FRAGMENT, only, refused);
	expect_rule("invariance: an attribute", 1U, GLSL_STAGE_VERTEX, attribute, refused);
	expect_rule("invariance: desktop keeps the old rule", 0U, GLSL_STAGE_FRAGMENT,
		    "#version 120\nvarying vec4 v;\ninvariant v;\nvoid main() { gl_FragColor = v; }\n", refused);
	expect_rule("invariance: an undeclared name", 1U, GLSL_STAGE_VERTEX,
		    "invariant v;\nvarying vec4 v;\nvoid main() { gl_Position = v; }\n", "'v' is not declared");

	/* A varying of both is invariant in both or in neither. */
	expect_program("invariance: both, declared", 1U, declared, 1U, read_invariant, NULL, 0U, NULL);
	expect_program("invariance: both, separate", 1U, separate, 1U, read_separate, NULL, 0U, NULL);
	expect_program("invariance: neither", 1U, vertex, 1U, read, NULL, 0U, NULL);
	expect_program("invariance: fragment only", 1U, vertex, 1U, read_invariant, NULL, 0U, varying);
	expect_program("invariance: vertex only", 1U, declared, 1U, read, NULL, 0U, varying);
	expect_program("invariance: an unused fragment varying", 1U, vertex, 1U, unused, NULL, 0U, varying);

	/* The pragma counts in a vertex shader, wherever it is, and not in a fragment shader or a skipped group. */
	expect_program("invariance: the pragma and a plain fragment shader", 1U, everything, 1U, read, NULL, 0U, varying);
	expect_program("invariance: the pragma and an invariant fragment shader", 1U, everything, 1U, read_invariant, NULL, 0U, NULL);
	expect_program("invariance: the pragma after the declarations", 1U, after, 1U, read_invariant, NULL, 0U, NULL);
	expect_program("invariance: the pragma in a skipped group", 1U, skipped, 1U, read_invariant, NULL, 0U, varying);
	expect_program("invariance: the fragment shader's pragma does nothing", 1U, vertex, 1U, read_global, NULL, 0U, NULL);
	expect_program("invariance: the pragma and the fragment shader's", 1U, declared, 1U, read_global, NULL, 0U, varying);
	expect_program("invariance: the pragma makes gl_Position invariant", 1U, everything, 1U, coord, NULL, 0U, NULL);

	/* The built-ins a fragment shader reads. */
	expect_program("invariance: gl_FragCoord of an invariant gl_Position", 1U, position, 1U, coord, NULL, 0U, NULL);
	expect_program("invariance: gl_FragCoord of a plain gl_Position", 1U, vertex, 1U, coord, NULL, 0U, needs);
	expect_program("invariance: a plain gl_FragCoord", 1U, position, 1U, coord_plain, NULL, 0U, NULL);
	expect_program("invariance: gl_PointCoord of an invariant gl_PointSize", 1U, point, 1U, point_coord, NULL, 0U, NULL);
	expect_program("invariance: gl_PointCoord of a plain gl_PointSize", 1U, vertex, 1U, point_coord, NULL, 0U, needs);
	expect_program("invariance: a plain gl_PointCoord", 1U, point, 1U, point_coord_plain, NULL, 0U, NULL);
}

/*
 * A uniform struct of a web page's 1.00 program has members of the same
 * precisions in both stages, nested structs and arrays too; a member
 * without a qualifier takes the default where its struct is declared.
 */
static void
test_member_precision(
	void)
{
	static const char *vertex = "struct s { float a; };\nuniform s u;\nvoid main() { gl_Position = vec4(u.a); }\n";
	static const char *vertex_medium = "struct s { mediump float a; };\nuniform s u;\nvoid main() { gl_Position = vec4(u.a); }\n";
	static const char *fragment = FRAGMENT_HEADER "struct s { float a; };\nuniform s u;\nvoid main() { gl_FragColor = vec4(u.a); }\n";
	static const char *fragment_low = FRAGMENT_HEADER "struct s { lowp float a; };\nuniform s u;\nvoid main() { gl_FragColor = vec4(u.a); }\n";
	static const char *fragment_high = FRAGMENT_HEADER "struct s { highp float a; };\nuniform s u;\nvoid main() { gl_FragColor = vec4(u.a); }\n";
	static const char *whole = "struct s { int a; };\nuniform s u;\nvoid main() { gl_Position = vec4(u.a); }\n";
	static const char *whole_fragment = FRAGMENT_HEADER "struct s { int a; };\nuniform s u;\nvoid main() { gl_FragColor = vec4(u.a); }\n";
	static const char *nested = "struct i { highp vec2 v; };\nstruct s { i inner[2]; };\nuniform s u;\n"
		"void main() { gl_Position = vec4(u.inner[1].v, 0.0, 1.0); }\n";
	static const char *nested_fragment = FRAGMENT_HEADER "struct i { mediump vec2 v; };\nstruct s { i inner[2]; };\nuniform s u;\n"
		"void main() { gl_FragColor = vec4(u.inner[1].v, 0.0, 1.0); }\n";
	static const char *boolean = "struct s { bool b; };\nuniform s u;\nvoid main() { gl_Position = vec4(u.b ? 1.0 : 0.0); }\n";
	static const char *boolean_fragment = FRAGMENT_HEADER "struct s { bool b; };\nuniform s u;\n"
		"void main() { gl_FragColor = vec4(u.b ? 1.0 : 0.0); }\n";
	static const char *members = "has members of different precisions";

	/* The default of each stage, or a qualifier. */
	expect_program("member precision: highp and the fragment shader's mediump", 1U, vertex, 1U, fragment, NULL, 0U, members);
	expect_program("member precision: both mediump", 1U, vertex_medium, 1U, fragment, NULL, 0U, NULL);
	expect_program("member precision: mediump and lowp", 1U, vertex_medium, 1U, fragment_low, NULL, 0U, members);
	expect_program("member precision: both highp", 1U, vertex, 1U, fragment_high, NULL, 0U, NULL);
	expect_program("member precision: an int's default", 1U, whole, 1U, whole_fragment, NULL, 0U, members);
	expect_program("member precision: a nested array of structs", 1U, nested, 1U, nested_fragment, NULL, 0U, members);
	expect_program("member precision: a bool has none", 1U, boolean, 1U, boolean_fragment, NULL, 0U, NULL);
}

/*
 * A web page's 1.00 program fits its uniforms, stage by stage, and its
 * varyings into the vectors libGLESv2 reports, packed as GLSL ES 1.00
 * packs them; an array counts whole however much of it is read.
 */
static void
test_packing(
	void)
{
	static const char *vertex_no = "the vertex shader's uniforms do not fit in 256 vectors";
	static const char *fragment_no = "the fragment shader's uniforms do not fit in 256 vectors";
	static const char *varyings_no = "the varyings do not fit in 15 vectors";
	static const struct {
		const char *name;
		const char *vertex;
		const char *fragment;
		unsigned refusal;
	} cases[] = {
		{ "uniforms: 256 vec4s",
		  "uniform vec4 a[256];\n" "void main() { gl_Position = a[0]; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  0U },
		{ "uniforms: 257 vec4s",
		  "uniform vec4 a[257];\n" "void main() { gl_Position = a[0]; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  1U },
		{ "uniforms: 257 vec4s of a fragment shader",
		  "void main() { gl_Position = vec4(0.0); }\n",
		  FRAGMENT_HEADER "uniform vec4 a[257];\n" "void main() { gl_FragColor = a[0]; }\n",
		  2U },
		{ "uniforms: an unused array",
		  "uniform vec4 a[300];\n" "void main() { gl_Position = vec4(0.0); }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  0U },
		{ "uniforms: 64 mat4s",
		  "uniform mat4 a[64];\n" "void main() { gl_Position = a[0][0]; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  0U },
		{ "uniforms: 65 mat4s",
		  "uniform mat4 a[65];\n" "void main() { gl_Position = a[0][0]; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  1U },
		{ "uniforms: a float beside 256 vec3s",
		  "uniform vec3 a[256];\nuniform float b;\n" "void main() { gl_Position = vec4(a[0], b); }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  0U },
		{ "uniforms: a vec2 beside 256 vec3s",
		  "uniform vec3 a[256];\nuniform vec2 b;\n" "void main() { gl_Position = vec4(a[0], b.x); }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  1U },
		{ "uniforms: two vec2s share the last row",
		  "uniform vec4 a[255];\nuniform vec2 b;\nuniform vec2 c;\n" "void main() { gl_Position = a[0] + vec4(b, c); }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  0U },
		{ "uniforms: a float past a full table",
		  "uniform vec4 a[255];\nuniform vec2 b;\nuniform vec2 c;\nuniform float d;\n" "void main() { gl_Position = a[0] + vec4(b, c) * d; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  1U },
		{ "uniforms: a struct array's members",
		  "struct s { vec4 a; float b; };\nuniform s c[200];\n" "void main() { gl_Position = c[0].a * c[0].b; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  0U },
		{ "uniforms: a struct array's members past the table",
		  "struct s { vec4 a; float b; };\nuniform s c[210];\n" "void main() { gl_Position = c[0].a * c[0].b; }\n",
		  FRAGMENT_HEADER "void main() { gl_FragColor = vec4(0.0); }\n",
		  1U },
		{ "uniforms: a sampler takes a component",
		  "void main() { gl_Position = vec4(0.0); }\n",
		  FRAGMENT_HEADER "uniform vec4 a[256];\nuniform sampler2D s;\n" "void main() { gl_FragColor = a[0] * texture2D(s, vec2(0.5)); }\n",
		  2U },
		{ "varyings: 15 vec4s",
		  "varying vec4 v[15];\n" "void main() { gl_Position = vec4(0.0); v[0] = vec4(0.0); }\n",
		  FRAGMENT_HEADER "varying vec4 v[15];\n" "void main() { gl_FragColor = v[0]; }\n",
		  0U },
		{ "varyings: a float past 15 vec4s",
		  "varying vec4 v[15];\nvarying float w;\n" "void main() { gl_Position = vec4(0.0); v[0] = vec4(0.0); w = 0.0; }\n",
		  FRAGMENT_HEADER "varying vec4 v[15];\nvarying float w;\n" "void main() { gl_FragColor = v[0] * w; }\n",
		  3U },
		{ "varyings: 7 mat2s",
		  "varying mat2 m[7];\n" "void main() { gl_Position = vec4(0.0); m[0] = mat2(0.0); }\n",
		  FRAGMENT_HEADER "varying mat2 m[7];\n" "void main() { gl_FragColor = vec4(m[0][0], m[0][1]); }\n",
		  0U },
		{ "varyings: 8 mat2s",
		  "varying mat2 m[8];\n" "void main() { gl_Position = vec4(0.0); m[0] = mat2(0.0); }\n",
		  FRAGMENT_HEADER "varying mat2 m[8];\n" "void main() { gl_FragColor = vec4(m[0][0], m[0][1]); }\n",
		  3U },
		{ "varyings: a float array beside 8 vec3s",
		  "varying vec3 a[8];\nvarying float b[8];\n" "void main() { gl_Position = vec4(0.0); a[0] = vec3(0.0); b[0] = 0.0; }\n",
		  FRAGMENT_HEADER "varying vec3 a[8];\nvarying float b[8];\n" "void main() { gl_FragColor = vec4(a[0], b[0]); }\n",
		  0U },
		{ "varyings: a vec2 array beside 8 vec3s",
		  "varying vec3 a[8];\nvarying vec2 b[8];\n" "void main() { gl_Position = vec4(0.0); a[0] = vec3(0.0); b[0] = vec2(0.0); }\n",
		  FRAGMENT_HEADER "varying vec3 a[8];\nvarying vec2 b[8];\n" "void main() { gl_FragColor = vec4(a[0], b[0].x); }\n",
		  3U },
		{ "varyings: two vec2 arrays side by side",
		  "varying vec2 a[8];\nvarying vec2 b[8];\n" "void main() { gl_Position = vec4(0.0); a[0] = vec2(0.0); b[0] = vec2(0.0); }\n",
		  FRAGMENT_HEADER "varying vec2 a[8];\nvarying vec2 b[8];\n" "void main() { gl_FragColor = vec4(a[0], b[0]); }\n",
		  0U },
	};
	const char *messages[4];
	unsigned index;

	/* The message each refusal gives, by its number. */
	messages[0] = NULL;
	messages[1] = vertex_no;
	messages[2] = fragment_no;
	messages[3] = varyings_no;

	/* Each program in a web page's 1.00 link. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		expect_program(cases[index].name, 1U, cases[index].vertex, 1U, cases[index].fragment, NULL, 0U,
			       messages[cases[index].refusal]);
	}

	/* A desktop link keeps to its locations only. */
	expect_program("packing: a desktop program", 0U, "uniform vec4 a[300];\nvoid main() { gl_Position = a[0]; }\n",
		       0U, "void main() { gl_FragColor = vec4(0.0); }\n", NULL, 0U, NULL);
}

/*
 * One shader of a page's extensions, compiled with four draw buffers: taken
 * when message is NULL, refused with message in the log otherwise.
 */
static void
expect_extension(
	const char *name,
	unsigned webgl,
	unsigned stage,
	unsigned extensions,
	const char *source,
	const char *message)
{
	struct glsl_shader *shader;
	const char *found;
	char *log;
	int passed;

	/* Compiled, as expected. */
	shader = glsl_compile_webgl(stage, source, webgl, extensions, 4U, &log);
	passed = shader != NULL;
	if (message != NULL) {
		found = NULL;
		if (log != NULL)
			found = strstr(log, message);
		passed = shader == NULL && found != NULL;
	}
	report(name, passed, log);
	glsl_shader_free(shader);
	free(log);
}

/*
 * Links a WebGL 1 fragment shader of a page's extensions with a plain
 * vertex shader, writes its module for spirv-val and has a driver's parser
 * read it.  Returns whether *program holds the link.
 */
static int
link_extension(
	const char *label,
	unsigned extensions,
	unsigned draw_buffers,
	const char *fragment,
	struct glsl_program *program)
{
	static const char *vertex = "attribute vec4 p;\nvarying vec2 uv;\nvoid main() { uv = p.xy; gl_Position = p; }\n";
	struct glsl_shader *first;
	struct glsl_shader *second;
	const char *refused;
	const uint32_t *words;
	size_t count;
	char *log;
	int status;

	/* Both shaders. */
	first = glsl_compile_webgl(GLSL_STAGE_VERTEX, vertex, 1U, extensions, draw_buffers, &log);
	if (first == NULL) {
		report(label, 0, log);
		free(log);
		return 0;
	}
	free(log);
	second = glsl_compile_webgl(GLSL_STAGE_FRAGMENT, fragment, 1U, extensions, draw_buffers, &log);
	if (second == NULL) {
		report(label, 0, log);
		free(log);
		glsl_shader_free(first);
		return 0;
	}
	free(log);

	/* The link. */
	status = glsl_link(first, second, NULL, 0U, program, &log);
	glsl_shader_free(first);
	glsl_shader_free(second);
	if (status != 0) {
		report(label, 0, log);
		free(log);
		return 0;
	}
	free(log);

	/* The fragment module, as spirv-val and a driver read it. */
	words = program->code[GLSL_STAGE_FRAGMENT];
	count = program->words[GLSL_STAGE_FRAGMENT];
	write_module(label, GLSL_STAGE_FRAGMENT, words, count);
	refused = webgl_front_end(words, count, 1, 0);
	report(label, refused == NULL, refused);

	/* Succeeded: linked. */
	return 1;
}

/* The OpExecutionMode instructions of a module that give a mode. */
static unsigned
execution_modes(
	const uint32_t *words,
	size_t count,
	unsigned mode)
{
	unsigned found;
	size_t at;

	/* Each instruction after the header. */
	found = 0U;
	for (at = 5U; at < count && words[at] >> 16 != 0U; at += words[at] >> 16) {
		if ((words[at] & 0xffffU) == OP_EXECUTION_MODE && words[at + 2U] == mode)
			found++;
	}

	/* Succeeded: how many. */
	return found;
}

/* EXT_shader_texture_lod: its macro and its lookups, only for a WebGL 1 fragment shader that the page and #extension turned on. */
static void
test_texture_lod(
	void)
{
	static const char *every =
		"#extension GL_EXT_shader_texture_lod : require\n"
		FRAGMENT_HEADER
		"uniform sampler2D t; uniform samplerCube c; uniform float level; varying vec2 uv;\n"
		"void main() {\n"
		"	vec3 d = vec3(uv, 1.0); vec4 e = vec4(uv, 0.0, 1.0); vec2 g = uv * 0.5; vec3 h = d * 0.5;\n"
		"	vec4 colour = texture2DLodEXT(t, uv, level) + texture2DProjLodEXT(t, d, level);\n"
		"	colour += texture2DProjLodEXT(t, e, level) + textureCubeLodEXT(c, d, level);\n"
		"	colour += texture2DGradEXT(t, uv, g, g) + texture2DProjGradEXT(t, d, g, g);\n"
		"	colour += texture2DProjGradEXT(t, e, g, g) + textureCubeGradEXT(c, d, h, h);\n"
		"	gl_FragColor = colour;\n"
		"}\n";
	static const char *unenabled =
		FRAGMENT_HEADER
		"uniform sampler2D t;\n"
		"void main() { gl_FragColor = texture2DLodEXT(t, vec2(0.5), 0.0); }\n";
	static const char *enabled =
		"#extension GL_EXT_shader_texture_lod : enable\n"
		FRAGMENT_HEADER
		"uniform sampler2D t;\n"
		"void main() { gl_FragColor = texture2DLodEXT(t, vec2(0.5), 0.0); }\n";
	static const char *required =
		"#extension GL_EXT_shader_texture_lod : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *warned =
		"#extension GL_EXT_shader_texture_lod : enable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *vertex =
		"#extension GL_EXT_shader_texture_lod : enable\n"
		"uniform sampler2D t;\n"
		"void main() { gl_Position = texture2DLodEXT(t, vec2(0.5), 0.0); }\n";
	static const char *macro =
		FRAGMENT_HEADER
		"#ifndef GL_EXT_shader_texture_lod\n#error no macro\n#endif\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *own =
		FRAGMENT_HEADER
		"uniform sampler2D t;\n"
		"vec4 texture2DLodEXT(sampler2D s, vec2 uv, float level) { return texture2D(s, uv, level); }\n"
		"void main() { gl_FragColor = texture2DLodEXT(t, vec2(0.5), 0.0); }\n";
	struct glsl_program program;
	const uint32_t *words;
	size_t count;
	unsigned explicit;
	unsigned implicit;
	unsigned bit;
	int linked;

	bit = GLSL_WEBGL_TEXTURE_LOD;

	/* The page's enabling gives the macro; #extension gives the names. */
	expect_extension("texture lod: macro", 1U, GLSL_STAGE_FRAGMENT, bit, macro, NULL);
	expect_extension("texture lod: no macro without the page", 1U, GLSL_STAGE_FRAGMENT, 0U, macro, "no macro");
	expect_extension("texture lod: enabled", 1U, GLSL_STAGE_FRAGMENT, bit, enabled, NULL);
	expect_extension("texture lod: not enabled by the shader", 1U, GLSL_STAGE_FRAGMENT, bit, unenabled, "texture2DLodEXT");
	expect_extension("texture lod: not given by the page", 1U, GLSL_STAGE_FRAGMENT, 0U, enabled, "texture2DLodEXT");
	expect_extension("texture lod: require without", 1U, GLSL_STAGE_FRAGMENT, 0U, required,
			 "extension 'GL_EXT_shader_texture_lod' is not supported");
	expect_extension("texture lod: enable without warns", 1U, GLSL_STAGE_FRAGMENT, 0U, warned, NULL);
	expect_extension("texture lod: not in webgl2 100", 2U, GLSL_STAGE_FRAGMENT, bit, required,
			 "extension 'GL_EXT_shader_texture_lod' is not supported");
	expect_extension("texture lod: not in a vertex shader", 1U, GLSL_STAGE_VERTEX, bit, vertex, "texture2DLodEXT");
	expect_extension("texture lod: a name of the page's own without it", 1U, GLSL_STAGE_FRAGMENT, bit, own, NULL);

	/* Every lookup names its level or gradients, so none is implicit. */
	linked = link_extension("texture lod: every lookup", bit, 1U, every, &program);
	if (!linked)
		return;
	words = program.code[GLSL_STAGE_FRAGMENT];
	count = program.words[GLSL_STAGE_FRAGMENT];
	explicit = instructions(words, count, OP_IMAGE_SAMPLE_EXPLICIT);
	implicit = instructions(words, count, OP_IMAGE_SAMPLE_FIRST);
	report("texture lod: eight explicit lookups", explicit == 8U && implicit == 0U, NULL);
	glsl_program_free(&program);
}

/* EXT_frag_depth: gl_FragDepthEXT, which replaces the depth, only for a WebGL 1 fragment shader that the page and #extension turned on. */
static void
test_frag_depth(
	void)
{
	static const char *written =
		"#extension GL_EXT_frag_depth : enable\n"
		FRAGMENT_HEADER
		"uniform float depth;\n"
		"void main() { gl_FragColor = vec4(1.0); gl_FragDepthEXT = depth; }\n";
	static const char *unused =
		"#extension GL_EXT_frag_depth : enable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(1.0); }\n";
	static const char *unenabled =
		FRAGMENT_HEADER
		"void main() { gl_FragDepthEXT = 1.0; }\n";
	static const char *plain =
		"#extension GL_EXT_frag_depth : enable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragDepth = 1.0; }\n";
	static const char *required =
		"#extension GL_EXT_frag_depth : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *macro =
		FRAGMENT_HEADER
		"#ifndef GL_EXT_frag_depth\n#error no macro\n#endif\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	struct glsl_program program;
	const uint32_t *words;
	unsigned modes;
	unsigned bit;
	int linked;

	bit = GLSL_WEBGL_FRAG_DEPTH;

	/* The page's enabling gives the macro; #extension gives the name, and only the name of the extension. */
	expect_extension("frag depth: macro", 1U, GLSL_STAGE_FRAGMENT, bit, macro, NULL);
	expect_extension("frag depth: no macro without the page", 1U, GLSL_STAGE_FRAGMENT, 0U, macro, "no macro");
	expect_extension("frag depth: not enabled by the shader", 1U, GLSL_STAGE_FRAGMENT, bit, unenabled, "gl_FragDepthEXT");
	expect_extension("frag depth: not given by the page", 1U, GLSL_STAGE_FRAGMENT, 0U, written, "gl_FragDepthEXT");
	expect_extension("frag depth: gl_FragDepth is not in 1.00", 1U, GLSL_STAGE_FRAGMENT, bit, plain, "gl_FragDepth");
	expect_extension("frag depth: require without", 1U, GLSL_STAGE_FRAGMENT, 0U, required,
			 "extension 'GL_EXT_frag_depth' is not supported");
	expect_extension("frag depth: not in webgl2 100", 2U, GLSL_STAGE_FRAGMENT, bit, required,
			 "extension 'GL_EXT_frag_depth' is not supported");

	/* The written depth replaces the rasterizer's; an unwritten one does not. */
	linked = link_extension("frag depth: written", bit, 1U, written, &program);
	if (linked) {
		words = program.code[GLSL_STAGE_FRAGMENT];
		modes = execution_modes(words, program.words[GLSL_STAGE_FRAGMENT], MODE_DEPTH_REPLACING);
		report("frag depth: the depth is replaced", modes == 1U, NULL);
		glsl_program_free(&program);
	}
	linked = link_extension("frag depth: unwritten", bit, 1U, unused, &program);
	if (linked) {
		words = program.code[GLSL_STAGE_FRAGMENT];
		modes = execution_modes(words, program.words[GLSL_STAGE_FRAGMENT], MODE_DEPTH_REPLACING);
		report("frag depth: the depth is left", modes == 0U, NULL);
		glsl_program_free(&program);
	}
}
/*
 * Links a WebGL 1 fragment shader of the draw buffers extension with four
 * draw buffers, and checks which of them it writes (bit i draw buffer i).
 */
static void
expect_draw_outputs(
	const char *label,
	const char *fragment,
	unsigned outputs)
{
	struct glsl_program program;
	char found[64];
	int linked;

	linked = link_extension(label, GLSL_WEBGL_DRAW_BUFFERS, 4U, fragment, &program);
	if (!linked)
		return;
	snprintf(found, sizeof(found), "writes 0x%x, not 0x%x", program.draw_outputs, outputs);
	report(label, program.draw_outputs == outputs, found);
	glsl_program_free(&program);
}

/*
 * EXT_draw_buffers for a WebGL 1 fragment shader: as many draw buffers as
 * the context counts, and, with #extension, gl_FragColor to every one of
 * them where main ends.
 */
static void
test_shader_draw_buffers(
	void)
{
	static const char *macro =
		FRAGMENT_HEADER
		"#ifndef GL_EXT_draw_buffers\n#error no macro\n#endif\n"
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *required =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(0.0); }\n";
	static const char *count =
		FRAGMENT_HEADER
		"void main() { float a[gl_MaxDrawBuffers]; a[3] = 1.0; gl_FragData[3] = vec4(a[3]); }\n";
	static const char *past =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragData[4] = vec4(0.0); }\n";
	static const char *past_constant =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragData[gl_MaxDrawBuffers] = vec4(0.0); }\n";
	static const char *second =
		FRAGMENT_HEADER
		"void main() { gl_FragData[1] = vec4(0.0); }\n";
	static const char *loop =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"uniform vec4 colors[gl_MaxDrawBuffers];\n"
		"void main() { for (int i = 0; i < gl_MaxDrawBuffers; ++i) gl_FragData[i] = colors[i]; }\n";
	static const char *broadcast =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"varying vec2 uv;\n"
		"void main() {\n"
		"	gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);\n"
		"	if (uv.x > 0.75) discard;\n"
		"	if (uv.x > 0.5) return;\n"
		"	gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0);\n"
		"}\n";
	static const char *unenabled =
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(1.0); }\n";
	static const char *disabled =
		"#extension GL_EXT_draw_buffers : require\n"
		"#extension GL_EXT_draw_buffers : disable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(1.0); }\n";
	static const char *elements =
		FRAGMENT_HEADER
		"void unused() { gl_FragData[1] = vec4(1.0); }\n"
		"void main() { gl_FragData[0] = vec4(0.0); gl_FragData[2].xy = vec2(1.0); }\n";
	static const char *argument =
		FRAGMENT_HEADER
		"void paint(out vec4 colour) { colour = vec4(1.0); }\n"
		"void main() { paint(gl_FragData[2]); }\n";
	static const char *nothing =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"void main() {}\n";
	static const char *both =
		"#extension GL_EXT_draw_buffers : require\n"
		FRAGMENT_HEADER
		"void main() { gl_FragColor = vec4(1.0); gl_FragData[1] = vec4(1.0); }\n";
	static const char *all_disabled =
		"#extension GL_EXT_frag_depth : enable\n"
		FRAGMENT_HEADER
		"void main() { gl_FragDepthEXT = 1.0; }\n"
		"#extension all : disable\n";
	static const char *vertex = "#version 300 es\nin vec4 p;\nvoid main() { gl_Position = p; }\n";
	static const char *located =
		"#version 300 es\nprecision mediump float;\n"
		"layout(location = 0) out vec4 near;\nlayout(location = 2) out vec4 far;\n"
		"void main() { near = vec4(1.0); far = vec4(1.0); }\n";
	struct glsl_program program;
	struct glsl_shader *first;
	struct glsl_shader *other;
	const uint32_t *words;
	size_t length;
	unsigned chains;
	unsigned bit;
	char *log;
	int status;
	int linked;

	bit = GLSL_WEBGL_DRAW_BUFFERS;

	/* "all : disable", wherever it is, turns off what #extension turned on. */
	expect_extension("extensions: all disabled", 1U, GLSL_STAGE_FRAGMENT, GLSL_WEBGL_FRAG_DEPTH, all_disabled,
			 "gl_FragDepthEXT");

	/* The page's enabling gives the macro and the count, #extension or not. */
	expect_extension("shader draw buffers: macro", 1U, GLSL_STAGE_FRAGMENT, bit, macro, NULL);
	expect_extension("shader draw buffers: no macro without the page", 1U, GLSL_STAGE_FRAGMENT, 0U, macro, "no macro");
	expect_extension("shader draw buffers: required", 1U, GLSL_STAGE_FRAGMENT, bit, required, NULL);
	expect_extension("shader draw buffers: require without", 1U, GLSL_STAGE_FRAGMENT, 0U, required,
			 "extension 'GL_EXT_draw_buffers' is not supported");
	expect_extension("shader draw buffers: not in webgl2 100", 2U, GLSL_STAGE_FRAGMENT, bit, required,
			 "extension 'GL_EXT_draw_buffers' is not supported");
	expect_extension("shader draw buffers: four without #extension", 1U, GLSL_STAGE_FRAGMENT, bit, count, NULL);
	expect_extension("shader draw buffers: one without the page", 1U, GLSL_STAGE_FRAGMENT, 0U, second,
			 "index 1 is outside the 1 elements");
	expect_extension("shader draw buffers: no fifth", 1U, GLSL_STAGE_FRAGMENT, bit, past,
			 "index 4 is outside the 4 elements");
	expect_extension("shader draw buffers: no gl_MaxDrawBuffers'th", 1U, GLSL_STAGE_FRAGMENT, bit, past_constant,
			 "index 4 is outside the 4 elements");

	/* The draw buffers a program writes. */
	expect_draw_outputs("shader draw buffers: a loop", loop, 0xfU);
	expect_draw_outputs("shader draw buffers: gl_FragColor without #extension", unenabled, 0x1U);
	expect_draw_outputs("shader draw buffers: gl_FragColor disabled again", disabled, 0x1U);
	expect_draw_outputs("shader draw buffers: the elements main writes", elements, 0x5U);
	expect_draw_outputs("shader draw buffers: an out argument", argument, 0x4U);
	expect_draw_outputs("shader draw buffers: nothing", nothing, 0x0U);

	/* gl_FragColor broadcasts where main ends and where it returns: four stores at each. */
	linked = link_extension("shader draw buffers: broadcast", bit, 4U, broadcast, &program);
	if (linked) {
		words = program.code[GLSL_STAGE_FRAGMENT];
		length = program.words[GLSL_STAGE_FRAGMENT];
		chains = instructions(words, length, OP_ACCESS_CHAIN);
		report("shader draw buffers: broadcast to four at both ends of main", chains == 8U, NULL);
		report("shader draw buffers: broadcast writes all four", program.draw_outputs == 0xfU, NULL);
		glsl_program_free(&program);
	}

	/* The two kinds of built-in output do not go together. */
	expect_extension("shader draw buffers: not gl_FragColor and gl_FragData", 1U, GLSL_STAGE_FRAGMENT, bit, both,
			 "writes both gl_FragColor and gl_FragData");

	/* A 3.00 shader's own outputs are written at their locations. */
	first = glsl_compile_webgl(GLSL_STAGE_VERTEX, vertex, 2U, 0U, 1U, &log);
	free(log);
	other = glsl_compile_webgl(GLSL_STAGE_FRAGMENT, located, 2U, 0U, 1U, &log);
	free(log);
	status = -1;
	log = NULL;
	if (first != NULL && other != NULL)
		status = glsl_link(first, other, NULL, 0U, &program, &log);
	report("shader draw buffers: a 3.00 shader's locations", status == 0 && program.draw_outputs == 0x5U, log);
	if (status == 0)
		glsl_program_free(&program);
	free(log);
	glsl_shader_free(first);
	glsl_shader_free(other);
}

#endif
