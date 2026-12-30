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
 * test so that the modules made are read as a driver reads them.
 *
 * usage: glsl-webgl-host-test [DIR]   One line per check, PASS or FAIL; the
 * modules of the subscript and size checks are written into DIR for spirv-val.
 * Nothing here is evidence about any GPU.
 */

const char *webgl_front_end(const unsigned int *words, unsigned long count, int fragment);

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
 * Parses a module as the GPU drivers do (with the GHCI profile): NULL when
 * it is taken, the reason when it is refused.
 */
const char *
webgl_front_end(
	const unsigned int *words,
	unsigned long count,
	int fragment)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	unsigned stage;
	int error;

	/* The module's stage. */
	stage = DRV_GPU_STAGE_VERTEX;
	if (fragment)
		stage = DRV_GPU_STAGE_FRAGMENT;

	/* Parsed, and what it made released. */
	ir = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(words, (uint32_t)count, stage, DRV_GPU_SPIRV_FEATURES_GHCI, &ir, &diagnostic);
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);
	if (error == 0)
		return NULL;

	/* Succeeded: why it was refused. */
	if (diagnostic.reason == NULL)
		return "refused";
	return diagnostic.reason;
}

#else

#include "userland/desktop/libglesv2/glsl/glsl.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes one generated source takes. */
#define SOURCE_ROOM	(4U * 1024U * 1024U)

/* What the log says of a loop that leaves Appendix A. */
#define LOG_CONDITION	"a loop's condition compares its index with a constant expression"
#define LOG_STEP	"a loop's expression steps its index by"
#define LOG_DECLARED	"a for loop declares one int or float index"
#define LOG_WRITTEN	"the index of a loop cannot be written in the loop"

/* The stack of the thread the long chains compile and link on: a small thread's. */
#define SMALL_STACK	(512U * 1024U)

/* The fragment shader header most cases start with. */
#define FRAGMENT_HEADER	"precision mediump float;\n"

/* The SPIR-V instructions the checks read. */
#define OP_EXT_INST			12U
#define OP_CONSTANT			43U
#define OP_LOOP_MERGE			246U
#define OP_ACCESS_CHAIN			65U
#define OP_VECTOR_EXTRACT_DYNAMIC	77U
#define OP_I_ADD			128U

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
static void expect_link(const char *name, unsigned webgl, const char *vertex, const char *fragment, size_t stack);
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
static void expect_limit(const char *name, unsigned stage, const char *source, const char *message);
static void test_loops(void);
static void test_indices(void);
static void test_long_chains(void);
static void expect_program(const char *name, unsigned vertex_webgl, const char *vertex, unsigned fragment_webgl, const char *fragment, const struct glsl_binding *bindings, unsigned binding_count, const char *message);
static void test_program_rules(void);
static void test_early_returns(void);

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
	test_loops();
	test_indices();
	test_long_chains();
	test_program_rules();
	test_early_returns();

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
	shader = glsl_compile_webgl(stage, source, webgl, extensions, &log);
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
	shader = glsl_compile_webgl(stage, source, webgl, extensions, &log);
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
	vertex = glsl_compile_webgl(GLSL_STAGE_VERTEX, job->vertex, job->webgl, GLSL_WEBGL_STANDARD_DERIVATIVES, &job->log);
	if (vertex == NULL)
		return;
	free(job->log);
	fragment = glsl_compile_webgl(GLSL_STAGE_FRAGMENT, job->fragment, job->webgl, GLSL_WEBGL_STANDARD_DERIVATIVES, &job->log);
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

/* A web page's program that compiles and links, on a thread of the given stack (0: this one). */
static void
expect_link(
	const char *name,
	unsigned webgl,
	const char *vertex,
	const char *fragment,
	size_t stack)
{
	pthread_attr_t attributes;
	pthread_t thread;
	struct job job;
	int status;

	memset(&job, 0, sizeof(job));
	job.webgl = webgl;
	job.vertex = vertex;
	job.fragment = fragment;

	/* Here, or on a small thread. */
	if (stack == 0U) {
		build_link(&job);
	} else {
		status = pthread_attr_init(&attributes);
		if (status == 0)
			status = pthread_attr_setstacksize(&attributes, stack);
		if (status == 0)
			status = pthread_create(&thread, &attributes, run_link, &job);
		if (status == 0)
			status = pthread_join(thread, NULL);
		(void)pthread_attr_destroy(&attributes);
		if (status != 0)
			job.linked = 0;
	}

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
	expect_nesting("macro arguments", 120U, "#version 300 es\n#define G(x) x\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(",
		       "G(", "1.0", ")", "); }\n");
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
			expect_link("nesting: struct types 120 levels", 2U, "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n",
				    source.text, 0U);
		} else {
			expect_log("nesting: struct types 2000 levels", 2U, GLSL_STAGE_FRAGMENT, 0U, source.text, 0,
				   "the shader nests deeper than 128 levels");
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
 * the UMins.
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
	shader = glsl_compile_webgl(stage, source, webgl, 0U, log);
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
		refused = webgl_front_end(words, count, stage == GLSL_STAGE_FRAGMENT);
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
		  (1U << 4) | (1U << 2), 0 },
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
		  "void main() { color = vec4(b.v[n], b.h[n][n], 0.0, 1.0); }\n", (1U << 3) | (1U << 1) | (1U << 2), 0 },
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
		  1U << 2, 0 },
		{ "attribute matrix", 2U,
		  "#version 300 es\nin mat3 a;\nuniform int n;\nvoid main() { gl_Position = vec4(a[n], 1.0); }\n",
		  "#version 300 es\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(0.0); }\n",
		  1U << 2, 0 },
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
	};
	struct subscripts check;
	struct glsl_program program;
	struct source source;
	char label[128];
	unsigned additions;
	size_t index;
	int linked;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		source.text = NULL;
		append(&source, head);
		append(&source, cases[index].body);
		check.name = cases[index].name;
		check.webgl = 2U;
		check.vertex = vertex;
		check.fragment = source.text;
		linked = link_case(&check, &program);
		if (linked) {
			additions = instructions(program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT], OP_I_ADD);
			snprintf(label, sizeof(label), "once: %s (%u additions)", cases[index].name, additions);
			report(label, additions == cases[index].additions, NULL);
			write_module(cases[index].name, GLSL_STAGE_FRAGMENT, program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT]);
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
	refused = webgl_front_end(words, count, 1);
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

#endif
