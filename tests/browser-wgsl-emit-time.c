/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The time and memory large modules take to be read, checked, validated and
 * translated (tests/browser-wgsl-emit-host-test.sh builds this without the
 * sanitizers).  Five kinds of source of about 1 MiB and a shader of about
 * 1,000 lines each go through the four steps in a child process of their own,
 * which must end within 2 seconds; a large one may be refused as too large,
 * the shader of 1,000 lines must be translated.  The modules made are written
 * to the directory named.
 */

#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "wgsl/emit.h"
#include "wgsl/emit-internal.h"

/*
 * The bytes a large source is filled to (below the reader's limit of 1 MiB,
 * the tail and the last statement taking the rest), the room past them in the
 * buffer, and the seconds a source may take.
 */
#define TIME_BYTES		(1024U * 1024U - 4096U)
#define TIME_ROOM		(64U * 1024U)
#define TIME_SECONDS		2.0

/* The structure types of a source, below the check's limit of 16,384 types. */
#define TIME_STRUCTURES		8000U

/* The functions of the shader of 1,000 lines. */
#define TIME_FUNCTIONS		62U

/* The nesting of the deep expression. */
#define TIME_NESTING		100U

static char time_text[TIME_BYTES + TIME_ROOM];
static size_t time_length;

static void time_append(const char *format, ...);
static void time_long_function(void);
static void time_constants(void);
static void time_functions(void);
static void time_deep(void);
static void time_structures(void);
static void time_typical(void);
static double time_now(void);
static int time_translate(const char *directory, const char *name, int whole);
static int time_run(const char *directory, const char *name, void (*generate)(void), int whole);

/* Runs each kind of source in a child of its own, and reports its time and memory. */
int
main(
	int argc,
	char **argv)
{
	int failures;

	/* The directory the modules go to. */
	if (argc != 2) {
		fprintf(stderr, "usage: browser-wgsl-emit-time directory\n");
		return 1;
	}

	/* Each kind. */
	failures = 0;
	failures += time_run(argv[1], "time-long-function", time_long_function, 0);
	failures += time_run(argv[1], "time-constants", time_constants, 0);
	failures += time_run(argv[1], "time-functions", time_functions, 0);
	failures += time_run(argv[1], "time-deep", time_deep, 0);
	failures += time_run(argv[1], "time-structures", time_structures, 0);
	failures += time_run(argv[1], "time-typical", time_typical, 1);
	if (failures != 0)
		return 1;

	/* Succeeded: every source in time. */
	return 0;
}

/* Adds text to the source. */
static void
time_append(
	const char *format,
	...)
{
	va_list arguments;
	int written;

	va_start(arguments, format);
	written = vsnprintf(time_text + time_length, sizeof(time_text) - time_length, format, arguments);
	va_end(arguments);
	if (written < 0 || (size_t)written >= sizeof(time_text) - time_length) {
		fprintf(stderr, "the source does not fit\n");
		exit(1);
	}
	time_length += (size_t)written;
}

/* One function of as many statements as fit. */
static void
time_long_function(void)
{
	uint32_t line;

	time_append("@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		    "@compute @workgroup_size(1) fn main() {\n  var x = o[0];\n");
	for (line = 0U; time_length < TIME_BYTES; line++)
		time_append("  x = x * 3u + %uu;\n", line % 1000U);
	time_append("  o[1] = x;\n}\n");
}

/* As many constants as fit, each added once. */
static void
time_constants(void)
{
	uint32_t count;
	uint32_t index;

	for (count = 0U; time_length < TIME_BYTES / 2U; count++)
		time_append("const c%u = %uu;\n", count, count);
	time_append("@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		    "@compute @workgroup_size(1) fn main() {\n  var x = 0u;\n");
	for (index = 0U; index < count; index++)
		time_append("  x += c%u;\n", index);
	time_append("  o[0] = x;\n}\n");
}

/* As many functions as fit, each called once. */
static void
time_functions(void)
{
	uint32_t count;
	uint32_t index;

	for (count = 0U; time_length < TIME_BYTES * 2U / 3U; count++)
		time_append("fn f%u(x: u32) -> u32 { return x ^ %uu; }\n", count, count);
	time_append("@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		    "@compute @workgroup_size(1) fn main() {\n  var x = o[0];\n");
	for (index = 0U; index < count; index++)
		time_append("  x = f%u(x);\n", index);
	time_append("  o[1] = x;\n}\n");
}

/* Statements of one deeply nested expression each. */
static void
time_deep(void)
{
	uint32_t level;

	time_append("@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		    "@compute @workgroup_size(1) fn main() {\n  var x = o[0];\n");
	while (time_length < TIME_BYTES) {
		time_append("  x = ");
		for (level = 0U; level < TIME_NESTING; level++)
			time_append("(");
		time_append("x");
		for (level = 0U; level < TIME_NESTING; level++)
			time_append(" + %uu)", level);
		time_append(";\n");
	}
	time_append("  o[1] = x;\n}\n");
}

/* As many structure types as fit, a value of each (variables of them would be over the bytes one function may hold). */
static void
time_structures(void)
{
	uint32_t count;
	uint32_t index;

	for (count = 0U; time_length < TIME_BYTES / 2U && count < TIME_STRUCTURES; count++)
		time_append("struct S%u { a: u32, b: vec4f, c: array<f32, 3> }\n", count);
	time_append("@group(0) @binding(0) var<storage, read_write> o: array<u32>;\n"
		    "@compute @workgroup_size(1) fn main() {\n  var x = 0u;\n");
	for (index = 0U; index < count && time_length < TIME_BYTES; index++)
		time_append("  let v%u = S%u(); x += v%u.a;\n", index, index, index);
	time_append("  o[0] = x;\n}\n");
}

/* A shader of about 1,000 lines: functions of loops, vectors and matrices, each called once. */
static void
time_typical(void)
{
	uint32_t index;

	time_append("struct Light { position: vec3f, power: f32, colour: vec4f }\n"
		    "@group(0) @binding(0) var<uniform> light: Light;\n"
		    "@group(0) @binding(1) var<storage, read_write> o: array<vec4f>;\n");
	for (index = 0U; index < TIME_FUNCTIONS; index++) {
		time_append("fn part%u(p: vec3f, k: u32) -> vec4f {\n", index);
		time_append("  var total = vec4f(0.0);\n"
			    "  let m = mat3x3f(1.0, 0.0, 0.0, 0.0, 0.5, 0.0, 0.0, 0.0, 2.0);\n"
			    "  var q = m * p;\n"
			    "  for (var i = 0u; i < 4u; i++) {\n"
			    "    let d = light.position - q;\n"
			    "    let n = normalize(d + vec3f(0.1));\n"
			    "    let s = max(dot(n, vec3f(0.0, 1.0, 0.0)), 0.0);\n"
			    "    total += light.colour * s * light.power / (1.0 + length(d));\n"
			    "    q = q * 1.1;\n"
			    "  }\n"
			    "  if k > 2u { total *= 0.5; } else { total += vec4f(0.1); }\n"
			    "  switch k %% 3u { case 0u: { total.x += 1.0; } case 1u: { total.y += 1.0; } default: { total.z += 1.0; } }\n"
			    "  return clamp(total, vec4f(0.0), vec4f(8.0));\n"
			    "}\n");
	}
	time_append("@compute @workgroup_size(8) fn main(@builtin(global_invocation_id) g: vec3u) {\n"
		    "  var sum = vec4f(0.0);\n"
		    "  let at = vec3f(f32(g.x), 1.0, 2.0);\n");
	for (index = 0U; index < TIME_FUNCTIONS; index++)
		time_append("  sum += part%u(at, g.x + %uu);\n", index, index);
	time_append("  o[g.x] = sum;\n}\n");
}

/* The seconds since some fixed point. */
static double
time_now(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* Reads, checks, validates and translates the source: 0 when it ended as it may. */
static int
time_translate(
	const char *directory,
	const char *name,
	int whole)
{
	const struct wgsl_entry *entries;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_emit_request request;
	struct wgsl_emitted emitted;
	struct wgsl_error error;
	struct wb_vector bindings;
	const char *why;
	char path[1024];
	double start;
	double seconds;
	FILE *file;
	int status;

	/* The three steps before the translation, then the translation. */
	module = NULL;
	checked = NULL;
	validated = NULL;
	why = NULL;
	memset(&error, 0, sizeof(error));
	memset(&emitted, 0, sizeof(emitted));
	wb_vector_init(&bindings, sizeof(struct wgsl_binding));
	start = time_now();
	status = wgsl_module_read(time_text, time_length, &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &error);
	if (status != 0) {
		printf("%s: %zu bytes, the source was refused: %d %s\n", name, time_length, status, error.text);
		return 1;
	}
	entries = validated->entries.items;
	status = wgsl_emit_bindings(validated, &entries[0], &bindings);
	if (status == 0) {
		memset(&request, 0, sizeof(request));
		request.validated = validated;
		request.entry = &entries[0];
		request.bindings = bindings.items;
		request.binding_count = (uint32_t)bindings.count;
		status = wgsl_emit(&request, &emitted, &why);
	}
	seconds = time_now() - start;

	/* What came out of it. */
	printf("%s: %zu bytes, %.3f s, status %d %s, %zu words, id bound %u\n", name, time_length, seconds, status,
	       status == 0 ? "" : (why != NULL ? why : ""), emitted.count, emitted.count > 3U ? emitted.words[3] : 0U);
	if (status == 0) {
		(void)snprintf(path, sizeof(path), "%s/%s.spv", directory, name);
		file = fopen(path, "wb");
		if (file == NULL || fwrite(emitted.words, sizeof(uint32_t), emitted.count, file) != emitted.count) {
			printf("%s: the module was not written\n", name);
			return 1;
		}
		(void)fclose(file);
	}

	/* A large source may only be refused as too large. */
	if (status != 0 && (whole || status != ENOTSUP || why == NULL || strcmp(why, WGSL_EMIT_LARGE) != 0))
		return 1;
	if (seconds >= TIME_SECONDS) {
		printf("%s: too slow\n", name);
		return 1;
	}

	/* Succeeded: the source went through in time. */
	return 0;
}

/* Runs one kind in a child, whose peak memory it reports: 1 when it failed. */
static int
time_run(
	const char *directory,
	const char *name,
	void (*generate)(void),
	int whole)
{
	struct rusage usage;
	pid_t child;
	int status;

	/* The child makes the source and takes it through. */
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		generate();
		status = time_translate(directory, name, whole);
		(void)fflush(stdout);
		_exit(status);
	}

	/* The parent waits and reads its memory. */
	memset(&usage, 0, sizeof(usage));
	if (child < 0 || wait4(child, &status, 0, &usage) != child) {
		printf("FAIL %s: not run\n", name);
		return 1;
	}
	printf("%s: peak memory %ld KiB\n", name, usage.ru_maxrss);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL %s\n", name);
		return 1;
	}

	/* Succeeded. */
	return 0;
}
