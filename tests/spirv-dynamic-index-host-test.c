/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the indices known only at run time that a shader puts into a
 * uniform block: the GLSL compiler makes the SPIR-V, the GPU drivers' parser
 * (src/drivers/gpu/compiler/spirv.c) lowers it, and the IR it makes is run
 * here with the block's words in memory.  What each invocation stores to its
 * colour is compared with what std140 says the indices select, for every
 * index in range, with and without a backend that reads blocks from memory
 * (DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS).  Indices out of range must only
 * not read outside the block.
 *
 * Built with DYNAMIC_TEST_FRONT_END defined, this file is the parser and the
 * interpreter of its IR; without it, the shaders and what they must store.
 * Build and run it with tests/spirv-dynamic-index-host-test.sh.
 */

/* The instructions of an IR counted by dynamic_counts(). */
struct dynamic_counts {
	unsigned indirect;	/* LOAD_UBO_INDIRECT */
	unsigned loads;		/* LOAD_UBO past the indices' words */
	unsigned selects;	/* SELECT */
	unsigned compares;	/* IEQ */
	unsigned others;	/* all but LOAD_UBO, LOAD_UBO_INDIRECT and STORE_OUTPUT */
};

const char *dynamic_parse(const unsigned int *words, unsigned long count, int compute, int indirect, void **ir);
const char *dynamic_run(const void *ir, unsigned int *block, unsigned long block_bytes, unsigned int *color);
void dynamic_counts(const void *ir, unsigned long first_byte, struct dynamic_counts *counts);
void dynamic_free(void *ir);

#ifdef DYNAMIC_TEST_FRONT_END

#include "src/drivers/gpu/compiler/spirv.c"

#include <stdio.h>
#include <stdlib.h>

/* What a refused or a failed run says, kept until the next one. */
static char front_end_message[256];

static int load_in_block(const struct drv_gpu_shader_ir *ir, const struct drv_gpu_shader_ir_inst *inst, uint64_t address, unsigned long block_bytes);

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
 * Parses a fragment or compute module as a GPU driver does: NULL with the IR
 * in *ir when it is taken, the reason when it is refused.
 */
const char *
dynamic_parse(
	const unsigned int *words,
	unsigned long count,
	int compute,
	int indirect,
	void **ir)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *parsed;
	uint32_t features;
	unsigned stage;
	int error;

	/* The module's stage and the profile. */
	stage = DRV_GPU_STAGE_FRAGMENT;
	if (compute)
		stage = DRV_GPU_STAGE_COMPUTE;
	features = DRV_GPU_SPIRV_FEATURES_GHCI;
	if (indirect)
		features |= DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS;

	/* Parsed. */
	*ir = NULL;
	parsed = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_shader_parse_features(words, (uint32_t)count, stage, features, &parsed, &diagnostic);
	if (error == 0) {
		*ir = parsed;
		return NULL;
	}

	/* Why it was refused. */
	if (diagnostic.reason != NULL) {
		snprintf(front_end_message, sizeof(front_end_message), "%s", diagnostic.reason);
	} else {
		snprintf(front_end_message, sizeof(front_end_message), "error %d", error);
	}
	return front_end_message;
}

/* Releases what dynamic_parse() made. */
void
dynamic_free(
	void *ir)
{
	/* The IR, when there is one. */
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);
}

/* Counts the instructions of an IR; loads are those of words at first_byte or later. */
void
dynamic_counts(
	const void *ir,
	unsigned long first_byte,
	struct dynamic_counts *counts)
{
	const struct drv_gpu_shader_ir *shader;
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;

	/* Each instruction, by its operation. */
	shader = ir;
	memset(counts, 0, sizeof(*counts));
	for (index = 0U; index < shader->instruction_count; index++) {
		inst = &shader->instructions[index];
		if (inst->op == DRV_GPU_IR_LOAD_UBO_INDIRECT) {
			counts->indirect++;
		} else if (inst->op == DRV_GPU_IR_LOAD_UBO) {
			if (inst->immediate >= first_byte)
				counts->loads++;
		} else if (inst->op != DRV_GPU_IR_STORE_OUTPUT) {
			counts->others++;
			if (inst->op == DRV_GPU_IR_SELECT)
				counts->selects++;
			if (inst->op == DRV_GPU_IR_IEQ)
				counts->compares++;
		}
	}
}

/*
 * Runs an IR without branches over one block of memory, the uniform block or
 * the storage buffer the module names: NULL with the colour of location 0
 * filled in, or what went wrong.  A load outside the block, or outside the
 * range the IR says the shader reads of a uniform block, is a failure.
 */
const char *
dynamic_run(
	const void *ir,
	unsigned int *block,
	unsigned long block_bytes,
	unsigned int *color)
{
	const struct drv_gpu_shader_ir *shader;
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t *values;
	uint32_t index;
	uint64_t address;
	uint32_t a;
	uint32_t b;
	int inside;

	/* A value for each SSA name. */
	shader = ir;
	values = calloc(shader->value_count + 1U, sizeof(*values));
	if (values == NULL)
		return "no memory";

	/* Each instruction in order. */
	front_end_message[0] = '\0';
	for (index = 0U; index < shader->instruction_count; index++) {
		inst = &shader->instructions[index];
		a = 0U;
		b = 0U;
		if (inst->src[0] < shader->value_count + 1U)
			a = values[inst->src[0]];
		if (inst->src[1] < shader->value_count + 1U)
			b = values[inst->src[1]];

		/* What the operation computes. */
		switch (inst->op) {
		case DRV_GPU_IR_NOP:
			break;
		case DRV_GPU_IR_CONST:
		case DRV_GPU_IR_ICONST:
			values[inst->dst] = inst->immediate;
			break;
		case DRV_GPU_IR_LOAD_UBO:
		case DRV_GPU_IR_LOAD_UBO_INDIRECT:
			address = inst->immediate;
			if (inst->op == DRV_GPU_IR_LOAD_UBO_INDIRECT)
				address += a;
			inside = load_in_block(shader, inst, address, block_bytes);
			if (!inside)
				break;
			values[inst->dst] = block[address / 4U];
			break;
		case DRV_GPU_IR_LOAD_STORAGE:
			if ((uint64_t)a + 4ULL > block_bytes || (a & 3U) != 0U) {
				snprintf(front_end_message, sizeof(front_end_message), "storage read at %u of %lu", a, block_bytes);
				break;
			}
			values[inst->dst] = block[a / 4U];
			break;
		case DRV_GPU_IR_STORE_STORAGE:
			if ((uint64_t)a + 4ULL > block_bytes || (a & 3U) != 0U) {
				snprintf(front_end_message, sizeof(front_end_message), "storage write at %u of %lu", a, block_bytes);
				break;
			}
			block[a / 4U] = b;
			break;
		case DRV_GPU_IR_IEQ:
			values[inst->dst] = 0U;
			if (a == b)
				values[inst->dst] = 0xFFFFFFFFU;
			break;
		case DRV_GPU_IR_ULT:
			values[inst->dst] = 0U;
			if (a < b)
				values[inst->dst] = 0xFFFFFFFFU;
			break;
		case DRV_GPU_IR_SELECT:
			values[inst->dst] = values[inst->src[2]];
			if (a != 0U)
				values[inst->dst] = b;
			break;
		case DRV_GPU_IR_IMUL:
			values[inst->dst] = a * b;
			break;
		case DRV_GPU_IR_IADD:
			values[inst->dst] = a + b;
			break;
		case DRV_GPU_IR_STORE_OUTPUT:
			if (inst->location == 0U && inst->component < 4U)
				color[inst->component] = a;
			break;
		default:
			snprintf(front_end_message, sizeof(front_end_message), "instruction %d is not run by the test", (int)inst->op);
			break;
		}

		/* The first failure ends the run. */
		if (front_end_message[0] != '\0')
			break;
	}

	/* Succeeded, or what stopped the run. */
	free(values);
	if (front_end_message[0] != '\0')
		return front_end_message;
	return NULL;
}

/* Returns whether a uniform block load stays in the block and in the range the IR reads of it; says why not. */
static int
load_in_block(
	const struct drv_gpu_shader_ir *ir,
	const struct drv_gpu_shader_ir_inst *inst,
	uint64_t address,
	unsigned long block_bytes)
{
	const struct drv_gpu_shader_ir_uniform *uniform;

	/* In the block. */
	if ((address & 3U) != 0U || address + 4U > block_bytes) {
		snprintf(front_end_message, sizeof(front_end_message), "read at %llu of a block of %lu bytes", (unsigned long long)address, block_bytes);
		return 0;
	}

	/* In the range the uniform says the shader reads. */
	uniform = &ir->uniforms[inst->location];
	if (address < uniform->offset || address + 4U > (uint64_t)uniform->offset + uniform->size) {
		snprintf(front_end_message, sizeof(front_end_message), "read at %llu outside the range %u + %u", (unsigned long long)address, uniform->offset, uniform->size);
		return 0;
	}

	/* Succeeded: the word may be read. */
	return 1;
}

#else

#include "userland/desktop/libglesv2/glsl/glsl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The place of a component that is the constant one rather than a word of the block. */
#define ONE	(-1)

/* The most words a test block holds, and the bytes of a source. */
#define BLOCK_WORDS	4096U
#define SOURCE_ROOM	4096U

/*
 * One shader of a run-time index: the block's members after the integers n, k
 * and j (words 0, 1 and 2 of the block; word w of the rest holds the float
 * w + 1), the statement of main, the std140 bytes of the block, the range of
 * n, k and j that is in range (1 for an index not used), the byte of the
 * block each component of the colour must come from, and why a backend that
 * does not read blocks from memory refuses it (NULL when it takes it).
 */
struct form {
	const char *name;
	const char *members;
	const char *body;
	unsigned bytes;
	unsigned lengths[3];
	void (*places)(int n, int k, int j, int *at);
	const char *select_refuses;
};

static void places_element(int n, int k, int j, int *at);
static void places_matrix_column(int n, int k, int j, int *at);
static void places_array_matrix(int n, int k, int j, int *at);
static void places_member(int n, int k, int j, int *at);
static void places_row_major_element(int n, int k, int j, int *at);
static int check_form(const struct form *form, int indirect);
static int check_counts(int indirect, const struct dynamic_counts *expected);
static int compile_fragment(const char *members, const char *body, struct glsl_program *program);
static void fill_block(unsigned int *block, int n, int k, int j);
static int run_indices(const struct form *form, const void *ir, int n, int k, int j, int compare);

/* The forms. */
static const struct form forms[] = {
	{ "a[n]", "vec4 a[8];", "color = a[n];", 144U, { 8U, 1U, 1U }, places_element, NULL },
	{ "a[n] matrix", "mat4 a[4];", "mat4 t = a[n]; color = t[3];", 272U, { 4U, 1U, 1U }, places_matrix_column, NULL },
	{ "mat3x2 h[n]", "mat3x2 h[3];", "color = vec4(h[n][1], h[n][2]);", 160U, { 3U, 1U, 1U }, places_array_matrix, NULL },
	{ "s[n].x", "struct S { float x; vec2 y[3]; } s[2];", "color = vec4(s[n].x);", 144U, { 2U, 1U, 1U }, places_member, NULL },
	{ "row_major a[n]", "layout(row_major) mat4 a[3];", "color = a[n][2];", 208U, { 3U, 1U, 1U }, places_row_major_element, NULL }
};

/* The bytes of the block's vec4, scalar and matrix layouts below are std140's. */

/* a[n] of vec4: 16 bytes to an element, after the integers' 16. */
static void
places_element(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Component c of element n. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * n + 4 * c;
}

/* The fourth column of element n of a mat4 array: 64 bytes to an element. */
static void
places_matrix_column(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Row c of column 3 of element n. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 64 * n + 16 * 3 + 4 * c;
}

/* Columns 1 and 2 of element n of a mat3x2 array: a column 16 bytes, an element 48. */
static void
places_array_matrix(
	int n,
	int k,
	int j,
	int *at)
{
	/* Two components of each column. */
	(void)k;
	(void)j;
	at[0] = 16 + 48 * n + 16;
	at[1] = 16 + 48 * n + 16 + 4;
	at[2] = 16 + 48 * n + 32;
	at[3] = 16 + 48 * n + 32 + 4;
}

/* s[n].x of a structure of 64 bytes: a float, then three vec2 of 16 bytes each. */
static void
places_member(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 64 * n;
}

/* Column 2 of element n of a row-major mat4 array: a row 16 bytes apart, an element 64. */
static void
places_row_major_element(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Row c of column 2. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 64 * n + 16 * c + 4 * 2;
}

/* Each form, on both kinds of backend, then the number of instructions. */
int
main(void)
{
	static const struct dynamic_counts indirect = { 16U, 0U, 1U, 0U, 6U };
	static const struct dynamic_counts selected = { 0U, 384U, 368U, 23U, 0U };
	unsigned failures;
	size_t index;
	int passed;

	/* Every form, read from memory and selected. */
	failures = 0U;
	for (index = 0U; index < sizeof(forms) / sizeof(forms[0]); index++) {
		passed = check_form(&forms[index], 1);
		if (!passed)
			failures++;
		passed = check_form(&forms[index], 0);
		if (!passed)
			failures++;
	}

	/* The instructions of a matrix of an array. */
	passed = check_counts(1, &indirect);
	if (!passed)
		failures++;
	passed = check_counts(0, &selected);
	if (!passed)
		failures++;

	/* Succeeded when nothing failed. */
	printf("%u failures\n", failures);
	return failures != 0U;
}

/* Compiles and links a fragment shader of one uniform block; returns whether it did. */
static int
compile_fragment(
	const char *members,
	const char *body,
	struct glsl_program *program)
{
	static const char *vertex = "#version 300 es\nvoid main() { gl_Position = vec4(0.0); }\n";
	struct glsl_shader *vertex_shader;
	struct glsl_shader *fragment_shader;
	char source[SOURCE_ROOM];
	char *log;
	int status;

	/* The fragment source around the block and main's statement. */
	snprintf(source, sizeof(source),
		 "#version 300 es\nprecision highp float;\nprecision highp int;\n"
		 "layout(std140) uniform B { int n; int k; int j; %s };\nout vec4 color;\nvoid main() { %s }\n",
		 members, body);

	/* Both shaders. */
	log = NULL;
	vertex_shader = glsl_compile(GLSL_STAGE_VERTEX, vertex, 300U, &log);
	free(log);
	log = NULL;
	fragment_shader = glsl_compile(GLSL_STAGE_FRAGMENT, source, 300U, &log);
	if (vertex_shader == NULL || fragment_shader == NULL) {
		printf("FAIL compile: %s\n%s\n", log != NULL ? log : "", source);
		free(log);
		glsl_shader_free(vertex_shader);
		glsl_shader_free(fragment_shader);
		return 0;
	}
	free(log);

	/* The program. */
	log = NULL;
	status = glsl_link(vertex_shader, fragment_shader, NULL, 0U, program, &log);
	if (status != 0)
		printf("FAIL link: %s\n", log != NULL ? log : "");
	free(log);
	glsl_shader_free(vertex_shader);
	glsl_shader_free(fragment_shader);
	return status == 0;
}

/* Fills the block: word w holds the float w + 1, words 0 to 2 the indices. */
static void
fill_block(
	unsigned int *block,
	int n,
	int k,
	int j)
{
	float value;
	unsigned w;

	/* The floats. */
	for (w = 0U; w < BLOCK_WORDS; w++) {
		value = (float)(w + 1U);
		memcpy(&block[w], &value, sizeof(value));
	}

	/* The integers. */
	block[0] = (unsigned int)n;
	block[1] = (unsigned int)k;
	block[2] = (unsigned int)j;
}

/*
 * Runs a form at one triple of indices; compares the colour with what the
 * places say when compare is set.  Returns whether it passed.
 */
static int
run_indices(
	const struct form *form,
	const void *ir,
	int n,
	int k,
	int j,
	int compare)
{
	static unsigned int block[BLOCK_WORDS];
	unsigned int color[4];
	float found;
	float expected;
	int at[4];
	const char *failure;
	int c;

	/* The run. */
	fill_block(block, n, k, j);
	memset(color, 0, sizeof(color));
	failure = dynamic_run(ir, block, form->bytes, color);
	if (failure != NULL) {
		printf("FAIL %s at n=%d k=%d j=%d: %s\n", form->name, n, k, j, failure);
		return 0;
	}
	if (!compare)
		return 1;

	/* What std140 says each component holds. */
	form->places(n, k, j, at);
	for (c = 0; c < 4; c++) {
		expected = 1.0f;
		if (at[c] != ONE)
			expected = (float)(at[c] / 4 + 1);
		memcpy(&found, &color[c], sizeof(found));
		if (found == expected)
			continue;
		printf("FAIL %s at n=%d k=%d j=%d: component %d is %g, not %g\n", form->name, n, k, j, c, (double)found, (double)expected);
		return 0;
	}
	return 1;
}

/* One form on one kind of backend: every index in range, then the indices past it; returns whether it passed. */
static int
check_form(
	const struct form *form,
	int indirect)
{
	struct glsl_program program;
	const char *profile;
	const char *refused;
	void *ir;
	int outside[3];
	int at[3];
	int limits[3];
	int passed;
	int n;
	int k;
	int j;
	unsigned which;
	unsigned value;
	int compiled;

	/* The kind of backend. */
	profile = "select";
	if (indirect)
		profile = "indirect";

	/* The module. */
	compiled = compile_fragment(form->members, form->body, &program);
	if (!compiled) {
		printf("FAIL %s (%s): not compiled\n", form->name, profile);
		return 0;
	}
	ir = NULL;
	refused = dynamic_parse(program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT], 0, indirect, &ir);
	glsl_program_free(&program);

	/* A form this kind of backend refuses says why. */
	if (!indirect && form->select_refuses != NULL) {
		passed = refused != NULL && strcmp(refused, form->select_refuses) == 0;
		printf("%s %s (%s): refused: %s\n", passed ? "PASS" : "FAIL", form->name, profile, refused != NULL ? refused : "taken");
		dynamic_free(ir);
		return passed;
	}
	if (refused != NULL) {
		printf("FAIL %s (%s): refused: %s\n", form->name, profile, refused);
		return 0;
	}

	/* Every index in range, and what it must give. */
	passed = 1;
	limits[0] = (int)form->lengths[0];
	limits[1] = (int)form->lengths[1];
	limits[2] = (int)form->lengths[2];
	for (n = 0; n < limits[0] && passed; n++) {
		for (k = 0; k < limits[1] && passed; k++) {
			for (j = 0; j < limits[2] && passed; j++)
				passed = run_indices(form, ir, n, k, j, 1);
		}
	}

	/* Each index past the range, or negative, reads nothing outside the block. */
	for (which = 0U; which < 3U && passed; which++) {
		if (limits[which] <= 1)
			continue;
		outside[0] = limits[which];
		outside[1] = -1;
		outside[2] = 0x7FFFFFFF;
		for (value = 0U; value < 3U && passed; value++) {
			at[0] = 0;
			at[1] = 0;
			at[2] = 0;
			at[which] = outside[value];
			passed = run_indices(form, ir, at[0], at[1], at[2], 0);
		}
	}

	/* The line of the form. */
	if (passed)
		printf("PASS %s (%s)\n", form->name, profile);
	dynamic_free(ir);
	return passed;
}

/* The instructions that read one matrix of an array of 24 at a run-time index. */
static int
check_counts(
	int indirect,
	const struct dynamic_counts *expected)
{
	struct glsl_program program;
	struct dynamic_counts counts;
	const char *profile;
	const char *refused;
	void *ir;
	int compiled;
	int passed;

	/* The kind of backend. */
	profile = "select";
	if (indirect)
		profile = "indirect";

	/* The module, lowered. */
	compiled = compile_fragment("mat4 c[24];", "mat4 t = c[n]; color = t[0];", &program);
	if (!compiled)
		return 0;
	ir = NULL;
	refused = dynamic_parse(program.code[GLSL_STAGE_FRAGMENT], program.words[GLSL_STAGE_FRAGMENT], 0, indirect, &ir);
	glsl_program_free(&program);
	if (refused != NULL) {
		printf("FAIL counts (%s): refused: %s\n", profile, refused);
		return 0;
	}

	/* The counts, past the block's first 16 bytes of indices. */
	dynamic_counts(ir, 16U, &counts);
	dynamic_free(ir);
	passed = counts.indirect == expected->indirect && counts.loads == expected->loads &&
		 counts.compares == expected->compares;
	if (indirect) {
		passed = passed && counts.others == expected->others;
	} else {
		passed = passed && counts.selects == expected->selects;
	}
	printf("%s counts (%s): %u indirect, %u loads, %u selects, %u compares, %u others\n", passed ? "PASS" : "FAIL", profile,
	       counts.indirect, counts.loads, counts.selects, counts.compares, counts.others);
	return passed;
}

#endif
