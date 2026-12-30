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
 * usage: glsl-webgl-host-test   One line per check, PASS or FAIL.
 */

#include "userland/desktop/libglesv2/glsl/glsl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes one generated source takes. */
#define SOURCE_ROOM	(4U * 1024U * 1024U)

/* The fragment shader header most cases start with. */
#define FRAGMENT_HEADER	"precision mediump float;\n"

/* The checks that failed. */
static unsigned failures;

static void report(const char *name, int passed, const char *log);
static void expect_ok(const char *name, unsigned webgl, unsigned stage, unsigned extensions, const char *source);
static void expect_log(const char *name, unsigned webgl, unsigned stage, unsigned extensions, const char *source, int compiles, const char *text);
static void expect_old_ok(const char *name, unsigned stage, const char *source);
static void test_versions(void);
static void test_extensions(void);
static void test_source_length(void);
static void test_names(void);
static void test_name_lengths(void);

int
main(
	void)
{
	/* Each group of checks. */
	test_versions();
	test_extensions();
	test_source_length();
	test_names();
	test_name_lengths();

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
