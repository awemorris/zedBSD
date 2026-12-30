/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the indices known only at run time that a shader puts into a
 * uniform block, a storage buffer or a local variable: the GLSL compiler
 * makes the SPIR-V, the GPU drivers' parser (src/drivers/gpu/compiler/spirv.c)
 * lowers it, and the IR it makes is run here with the block's words in
 * memory.  What each invocation stores to its colour is compared with what
 * std140 says the indices select, for every index in range, with and without
 * a backend that reads blocks from memory
 * (DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS).  Indices out of range must only
 * not read outside the block.  A local is read and written through indices
 * in and out of range, and every scalar of it is compared after.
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

/* The stage a module is parsed for; a compute shader's is 1. */
#define STAGE_FRAGMENT	0
#define STAGE_COMPUTE	1
#define STAGE_VERTEX	2

/* The interface locations a run keeps (a fragment shader's gl_FragCoord is at 67). */
#define RUN_LOCATIONS	80U

/* What a run reads of its inputs, and what it has stored to its outputs. */
struct dynamic_io {
	unsigned int input[RUN_LOCATIONS][4];
	unsigned int output[RUN_LOCATIONS][4];
	unsigned char written[RUN_LOCATIONS][4];
	unsigned int position[4];
	unsigned char position_written[4];
};

const char *dynamic_parse(const unsigned int *words, unsigned long count, int stage, int indirect, void **ir);
const char *dynamic_run(const void *ir, unsigned int *block, unsigned long block_bytes, unsigned int *color);
const char *dynamic_run_io(const void *ir, unsigned int *block, unsigned long block_bytes, struct dynamic_io *io);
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
 * Parses a module of a stage as a GPU driver does: NULL with the IR in *ir
 * when it is taken, the reason when it is refused.
 */
const char *
dynamic_parse(
	const unsigned int *words,
	unsigned long count,
	int stage_wanted,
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
	if (stage_wanted == STAGE_COMPUTE)
		stage = DRV_GPU_STAGE_COMPUTE;
	if (stage_wanted == STAGE_VERTEX)
		stage = DRV_GPU_STAGE_VERTEX;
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

/* Runs an IR as dynamic_run_io() does, with no inputs: NULL with the colour of location 0 filled in, or what went wrong. */
const char *
dynamic_run(
	const void *ir,
	unsigned int *block,
	unsigned long block_bytes,
	unsigned int *color)
{
	static struct dynamic_io io;
	const char *failure;
	unsigned component;

	/* The run. */
	memset(&io, 0, sizeof(io));
	failure = dynamic_run_io(ir, block, block_bytes, &io);
	if (failure != NULL)
		return failure;

	/* Succeeded: the components of location 0 that were stored. */
	for (component = 0U; component < 4U; component++) {
		if (io.written[0][component])
			color[component] = io.output[0][component];
	}
	return NULL;
}

/*
 * Runs an IR without branches over one block of memory, the uniform block or
 * the storage buffer the module names, and the inputs: NULL with the outputs
 * filled in, or what went wrong.  A load outside the block, or outside the
 * range the IR says the shader reads of a uniform block, is a failure.
 */
const char *
dynamic_run_io(
	const void *ir,
	unsigned int *block,
	unsigned long block_bytes,
	struct dynamic_io *io)
{
	const struct drv_gpu_shader_ir *shader;
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t *values;
	uint32_t index;
	uint64_t address;
	uint32_t a;
	uint32_t b;
	float x;
	float y;
	float sum;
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
			if (inst->location == DRV_GPU_IR_LOCATION_POSITION && inst->component < 4U) {
				io->position[inst->component] = a;
				io->position_written[inst->component] = 1U;
			} else if (inst->location < RUN_LOCATIONS && inst->component < 4U) {
				io->output[inst->location][inst->component] = a;
				io->written[inst->location][inst->component] = 1U;
			} else {
				snprintf(front_end_message, sizeof(front_end_message), "store at location %u", inst->location);
			}
			break;
		case DRV_GPU_IR_LOAD_INPUT:
			if (inst->location >= RUN_LOCATIONS || inst->component >= 4U) {
				snprintf(front_end_message, sizeof(front_end_message), "input at location %u", inst->location);
				break;
			}
			values[inst->dst] = io->input[inst->location][inst->component];
			break;
		case DRV_GPU_IR_MOVE:
			values[inst->dst] = a;
			break;
		case DRV_GPU_IR_AND:
		case DRV_GPU_IR_IAND:
			values[inst->dst] = a & b;
			break;
		case DRV_GPU_IR_ILT:
			values[inst->dst] = 0U;
			if ((int32_t)a < (int32_t)b)
				values[inst->dst] = 0xFFFFFFFFU;
			break;
		case DRV_GPU_IR_FADD:
		case DRV_GPU_IR_FMUL:
			memcpy(&x, &a, sizeof(x));
			memcpy(&y, &b, sizeof(y));
			sum = x + y;
			if (inst->op == DRV_GPU_IR_FMUL)
				sum = x * y;
			memcpy(&values[inst->dst], &sum, sizeof(sum));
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

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The place of a component that is the constant one rather than a word of the block. */
#define ONE	(-1)

/* The most words a test block holds, and the bytes of a source. */
#define BLOCK_WORDS	4096U
#define MODULE_WORDS	512U
#define SOURCE_ROOM	4096U

/* The most bytes a built shader of locals takes, and the words a storage buffer of its results holds past n, k and j. */
#define TEXT_ROOM	32768U
#define RESULT_WORDS	256U

/*
 * One shader of a run-time index: the version of the language, the
 * block's members after the integers n, k and j (words 0, 1 and 2 of the
 * block; word w of the rest holds the float w + 1), the statement of main,
 * the std140 (a storage buffer's std430) bytes of the block, the range of n,
 * k and j that is in range (1 for an index not used), the byte of the block
 * each component of the result must come from, why a backend that does not
 * read blocks from memory and why one that does refuse it (NULL when they
 * take it), whether it is a compute shader of a storage buffer, the byte of
 * that buffer its result is stored at, and, for a shader the language cannot
 * say (arrays of arrays), the dimensions of the mat2 array of the module the
 * test assembles itself (0 for a shader compiled from the statement).
 */
struct form {
	const char *name;
	const char *version;
	const char *members;
	const char *body;
	unsigned bytes;
	unsigned lengths[3];
	void (*places)(int n, int k, int j, int *at);
	const char *select_refuses;
	const char *indirect_refuses;
	int compute;
	unsigned output;
	unsigned arrays;
};

/* A shader's statements, built a line at a time. */
struct text {
	char bytes[TEXT_ROOM];
	size_t used;
};

/*
 * One shader of locals read and written through run-time indices, a compute
 * shader that writes what it finds to r[]: its name, the range of n, k and j
 * that is in range (1 for an index not used), the statements before main and
 * of main, and what they leave in the words of the buffer.
 */
struct locals_form {
	const char *name;
	int lengths[3];
	void (*source)(struct text *head, struct text *body);
	void (*model)(int n, int k, int j, unsigned int *words);
};

/* A SPIR-V module being assembled. */
struct module {
	uint32_t words[MODULE_WORDS];
	unsigned count;
};

static void places_vector(int n, int k, int j, int *at);
static void places_column(int n, int k, int j, int *at);
static void places_scalar_of_matrix(int n, int k, int j, int *at);
static void places_element(int n, int k, int j, int *at);
static void places_scalar_of_element(int n, int k, int j, int *at);
static void places_matrix_column(int n, int k, int j, int *at);
static void places_column_of_array(int n, int k, int j, int *at);
static void places_scalar_of_array(int n, int k, int j, int *at);
static void places_scalar_of_third(int n, int k, int j, int *at);
static void places_struct_array(int n, int k, int j, int *at);
static void places_array_matrix(int n, int k, int j, int *at);
static void places_array_matrix_column(int n, int k, int j, int *at);
static void places_member(int n, int k, int j, int *at);
static void places_row_major_column(int n, int k, int j, int *at);
static void places_row_major_scalar(int n, int k, int j, int *at);
static void places_row_major_element(int n, int k, int j, int *at);
static void places_big(int n, int k, int j, int *at);
static void places_nested(int n, int k, int j, int *at);
static void places_storage_vector(int n, int k, int j, int *at);
static void places_storage_column(int n, int k, int j, int *at);
static void places_storage_scalar(int n, int k, int j, int *at);
static void places_storage_element(int n, int k, int j, int *at);
static int check_form(const struct form *form, int indirect);
static int check_counts(int indirect, const struct dynamic_counts *expected);
static int compile_module(const struct form *form, uint32_t **words, size_t *count);
static int compile_glsl(const struct form *form, struct glsl_program *program);
static int assemble_nested(unsigned arrays, uint32_t **words, size_t *count);
static void instruction(struct module *module, unsigned opcode, unsigned operands, ...);
static void fill_block(unsigned int *block, int n, int k, int j);
static int run_indices(const struct form *form, const void *ir, int n, int k, int j, int compare);

static void text_add(struct text *text, const char *format, ...);
static int check_locals(const struct locals_form *form);
static int index_values(int length, int *values);
static int in_range(int index, int length);
static int picked(int index, int length);
static void put_result(unsigned int *words, unsigned at, float value);
static void source_array(struct text *head, struct text *body);
static void model_array(int n, int k, int j, unsigned int *words);
static void source_vectors(struct text *head, struct text *body);
static void model_vectors(int n, int k, int j, unsigned int *words);
static void source_matrix(struct text *head, struct text *body);
static void model_matrix(int n, int k, int j, unsigned int *words);
static void source_matrices(struct text *head, struct text *body);
static void model_matrices(int n, int k, int j, unsigned int *words);
static void source_members(struct text *head, struct text *body);
static void model_members(int n, int k, int j, unsigned int *words);
static void source_wide(struct text *head, struct text *body);
static void model_wide(int n, int k, int j, unsigned int *words);

/* What a backend says of a shader it cannot lower. */
#define TOO_LONG	"dynamic index into an array longer than supported"

/* The forms. */
static const struct form forms[] = {
	{ "v[n]", "300 es", "vec4 v;", "color = vec4(v[n]);", 32U, { 4U, 1U, 1U }, places_vector, NULL, NULL, 0, 0U, 0U },
	{ "m[n]", "300 es", "mat4 m;", "color = m[n];", 80U, { 4U, 1U, 1U }, places_column, NULL, NULL, 0, 0U, 0U },
	{ "m[n][k]", "300 es", "mat4 m;", "color = vec4(m[n][k]);", 80U, { 4U, 4U, 1U }, places_scalar_of_matrix, NULL, NULL, 0, 0U, 0U },
	{ "a[n]", "300 es", "vec4 a[8];", "color = a[n];", 144U, { 8U, 1U, 1U }, places_element, NULL, NULL, 0, 0U, 0U },
	{ "a[n][k]", "300 es", "vec4 a[8];", "color = vec4(a[n][k]);", 144U, { 8U, 4U, 1U }, places_scalar_of_element, NULL, NULL, 0, 0U, 0U },
	{ "a[n] matrix", "300 es", "mat4 a[4];", "mat4 t = a[n]; color = t[3];", 272U, { 4U, 1U, 1U }, places_matrix_column, NULL, NULL, 0, 0U, 0U },
	{ "b[n][k]", "300 es", "mat4 b[4];", "color = b[n][k];", 272U, { 4U, 4U, 1U }, places_column_of_array, NULL, NULL, 0, 0U, 0U },
	{ "b[n][k][j]", "300 es", "mat4 b[4];", "color = vec4(b[n][k][j]);", 272U, { 4U, 4U, 4U }, places_scalar_of_array, NULL, NULL, 0, 0U, 0U },
	{ "b[2][k][j]", "300 es", "mat4 b[4];", "color = vec4(b[2][k][j]);", 272U, { 1U, 4U, 4U }, places_scalar_of_third, NULL, NULL, 0, 0U, 0U },
	{ "struct arrays", "300 es", "struct S { float x; vec2 y[3]; } s[2];", "color = vec4(s[n].y[k][j], s[n].y[k], s[n].x);", 144U, { 2U, 3U, 2U }, places_struct_array, NULL, NULL, 0, 0U, 0U },
	{ "mat3x2 h[n]", "300 es", "mat3x2 h[3];", "color = vec4(h[n][1], h[n][2]);", 160U, { 3U, 1U, 1U }, places_array_matrix, NULL, NULL, 0, 0U, 0U },
	{ "mat3x2 h[n][k]", "300 es", "mat3x2 h[3];", "color = vec4(h[n][k], h[n][2]);", 160U, { 3U, 3U, 1U }, places_array_matrix_column, NULL, NULL, 0, 0U, 0U },
	{ "s[n].x", "300 es", "struct S { float x; vec2 y[3]; } s[2];", "color = vec4(s[n].x);", 144U, { 2U, 1U, 1U }, places_member, NULL, NULL, 0, 0U, 0U },
	{ "row_major m[n]", "300 es", "layout(row_major) mat4 r;", "color = r[n];", 80U, { 4U, 1U, 1U }, places_row_major_column, NULL, NULL, 0, 0U, 0U },
	{ "row_major m[n][k]", "300 es", "layout(row_major) mat4 r;", "color = vec4(r[n][k]);", 80U, { 4U, 4U, 1U }, places_row_major_scalar, NULL, NULL, 0, 0U, 0U },
	{ "row_major a[n]", "300 es", "layout(row_major) mat4 a[3];", "color = a[n][2];", 208U, { 3U, 1U, 1U }, places_row_major_element, NULL, NULL, 0, 0U, 0U },
	{ "big[n]", "300 es", "vec4 big[300];", "color = big[n];", 4816U, { 300U, 1U, 1U }, places_big, TOO_LONG, NULL, 0, 0U, 0U },
	{ "b[n][k][j] of 320 parts", "300 es", "mat4 b[20];", "color = vec4(b[n][k][j]);", 1296U, { 20U, 4U, 4U }, places_scalar_of_array, TOO_LONG, NULL, 0, 0U, 0U },
	{ "7 indices", NULL, NULL, NULL, 1040U, { 2U, 2U, 2U }, places_nested, NULL, NULL, 0, 0U, 5U },
	{ "storage v[n]", "310 es", "vec4 v; mat4 m;", "o = vec4(v[n]);", 112U, { 4U, 1U, 1U }, places_storage_vector, NULL, NULL, 1, 96U, 0U },
	{ "storage m[n]", "310 es", "vec4 v; mat4 m;", "o = m[n];", 112U, { 4U, 1U, 1U }, places_storage_column, NULL, NULL, 1, 96U, 0U },
	{ "storage m[n][k]", "310 es", "vec4 v; mat4 m;", "o = vec4(m[n][k]);", 112U, { 4U, 4U, 1U }, places_storage_scalar, NULL, NULL, 1, 96U, 0U },
	{ "storage a[n][k]", "310 es", "vec4 a[3];", "o = vec4(a[n][k]);", 80U, { 3U, 4U, 1U }, places_storage_element, NULL, NULL, 1, 64U, 0U }
};

/* The shaders of locals. */
static const struct locals_form locals_forms[] = {
	{ "local float a[7]", { 7, 1, 1 }, source_array, model_array },
	{ "local vec4 a[32][k]", { 32, 4, 1 }, source_vectors, model_vectors },
	{ "local mat3 m[n][k]", { 3, 3, 1 }, source_matrix, model_matrix },
	{ "local mat4 m[n][k][j]", { 4, 4, 4 }, source_matrices, model_matrices },
	{ "local struct array members", { 3, 3, 1 }, source_members, model_members },
	{ "local struct of 20 scalars", { 3, 3, 1 }, source_wide, model_wide }
};

/* Adds a formatted line to a shader's text; a full text stays as it is, and the shader then fails to compile. */
static void
text_add(
	struct text *text,
	const char *format,
	...)
{
	va_list list;
	int length;

	/* The line, in the room left. */
	va_start(list, format);
	length = vsnprintf(text->bytes + text->used, sizeof(text->bytes) - text->used, format, list);
	va_end(list);
	if (length > 0 && (size_t)length < sizeof(text->bytes) - text->used)
		text->used += (size_t)length;
}

/* The values an index takes: each in range, then -1, the length and the largest integer. */
static int
index_values(
	int length,
	int *values)
{
	int count;

	/* An index not used has one value. */
	if (length <= 1) {
		values[0] = 0;
		return 1;
	}

	/* Every part, then past them on both sides. */
	for (count = 0; count < length; count++)
		values[count] = count;
	values[count++] = -1;
	values[count++] = length;
	values[count++] = 0x7FFFFFFF;
	return count;
}

/* Whether an index names a part. */
static int
in_range(
	int index,
	int length)
{
	/* Inside the parts. */
	if (index >= 0 && index < length)
		return 1;
	return 0;
}

/* The part a read through an index gives: the first where it names none. */
static int
picked(
	int index,
	int length)
{
	/* The named part, or the first. */
	if (in_range(index, length))
		return index;
	return 0;
}

/* Puts a float into result r[at] of the buffer's words. */
static void
put_result(
	unsigned int *words,
	unsigned at,
	float value)
{
	/* The result's bits, after n, k and j. */
	memcpy(&words[3U + at], &value, sizeof(value));
}

/* a[n] read and written, then every element. */
static void
source_array(
	struct text *head,
	struct text *body)
{
	int i;

	/* The array, filled. */
	(void)head;
	text_add(body, "float a[7];\n");
	for (i = 0; i < 7; i++)
		text_add(body, "a[%d] = %d.0;\n", i, i + 1);

	/* Read, written, and every element. */
	text_add(body, "r[0] = a[n];\na[n] = 50.0;\n");
	for (i = 0; i < 7; i++)
		text_add(body, "r[%d] = a[%d];\n", i + 1, i);
}

/* What source_array() leaves. */
static void
model_array(
	int n,
	int k,
	int j,
	unsigned int *words)
{
	float a[7];
	int i;

	/* The same statements on the host. */
	(void)k;
	(void)j;
	for (i = 0; i < 7; i++)
		a[i] = (float)(i + 1);
	put_result(words, 0U, a[picked(n, 7)]);
	if (in_range(n, 7))
		a[n] = 50.0f;
	for (i = 0; i < 7; i++)
		put_result(words, (unsigned)(i + 1), a[i]);
}

/* a[n][k] of 32 vec4: read, written, added to, then every scalar. */
static void
source_vectors(
	struct text *head,
	struct text *body)
{
	int i;

	/* The array, each scalar its own number. */
	(void)head;
	text_add(body, "vec4 a[32];\n");
	for (i = 0; i < 32; i++)
		text_add(body, "a[%d] = vec4(%d.0, %d.0, %d.0, %d.0);\n", i, 4 * i + 1, 4 * i + 2, 4 * i + 3, 4 * i + 4);

	/* Read, written, added to, and every scalar. */
	text_add(body, "r[0] = a[n][k];\na[n][k] = 1000.0;\nr[1] = a[n][k];\na[n][k] += 5.0;\n");
	for (i = 0; i < 128; i++)
		text_add(body, "r[%d] = a[%d][%d];\n", i + 2, i / 4, i % 4);
}

/* What source_vectors() leaves. */
static void
model_vectors(
	int n,
	int k,
	int j,
	unsigned int *words)
{
	float a[32][4];
	float read;
	int i;

	/* The same statements on the host. */
	(void)j;
	for (i = 0; i < 128; i++)
		a[i / 4][i % 4] = (float)(i + 1);
	put_result(words, 0U, a[picked(n, 32)][picked(k, 4)]);
	if (in_range(n, 32) && in_range(k, 4))
		a[n][k] = 1000.0f;
	put_result(words, 1U, a[picked(n, 32)][picked(k, 4)]);
	read = a[picked(n, 32)][picked(k, 4)];
	if (in_range(n, 32) && in_range(k, 4))
		a[n][k] = read + 5.0f;
	for (i = 0; i < 128; i++)
		put_result(words, (unsigned)(i + 2), a[i / 4][i % 4]);
}

/* A mat3: a scalar and then a column written at run time. */
static void
source_matrix(
	struct text *head,
	struct text *body)
{
	int i;

	/* The matrix, then a scalar and a column through the indices. */
	(void)head;
	text_add(body, "mat3 m = mat3(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0);\n");
	text_add(body, "r[0] = m[n][k];\nm[n][k] = 70.0;\n");
	for (i = 0; i < 9; i++)
		text_add(body, "r[%d] = m[%d][%d];\n", i + 1, i / 3, i % 3);
	text_add(body, "m[n] = vec3(80.0, 81.0, 82.0);\n");
	for (i = 0; i < 9; i++)
		text_add(body, "r[%d] = m[%d][%d];\n", i + 10, i / 3, i % 3);
}

/* What source_matrix() leaves. */
static void
model_matrix(
	int n,
	int k,
	int j,
	unsigned int *words)
{
	float m[3][3];
	int i;

	/* The same statements on the host. */
	(void)j;
	for (i = 0; i < 9; i++)
		m[i / 3][i % 3] = (float)(i + 1);
	put_result(words, 0U, m[picked(n, 3)][picked(k, 3)]);
	if (in_range(n, 3) && in_range(k, 3))
		m[n][k] = 70.0f;
	for (i = 0; i < 9; i++)
		put_result(words, (unsigned)(i + 1), m[i / 3][i % 3]);
	for (i = 0; i < 3 && in_range(n, 3); i++)
		m[n][i] = (float)(80 + i);
	for (i = 0; i < 9; i++)
		put_result(words, (unsigned)(i + 10), m[i / 3][i % 3]);
}

/* m[n][k][j] of four mat4: three indices. */
static void
source_matrices(
	struct text *head,
	struct text *body)
{
	int i;
	int s;

	/* The matrices, each scalar its own number. */
	(void)head;
	text_add(body, "mat4 m[4];\n");
	for (i = 0; i < 4; i++) {
		text_add(body, "m[%d] = mat4(", i);
		for (s = 0; s < 16; s++)
			text_add(body, "%s%d.0", s != 0 ? ", " : "", 16 * i + s + 1);
		text_add(body, ");\n");
	}

	/* Read, written, and every scalar. */
	text_add(body, "r[0] = m[n][k][j];\nm[n][k][j] = 999.0;\n");
	for (i = 0; i < 64; i++)
		text_add(body, "r[%d] = m[%d][%d][%d];\n", i + 1, i / 16, i / 4 % 4, i % 4);
}

/* What source_matrices() leaves. */
static void
model_matrices(
	int n,
	int k,
	int j,
	unsigned int *words)
{
	float m[4][4][4];
	int i;

	/* The same statements on the host. */
	for (i = 0; i < 64; i++)
		m[i / 16][i / 4 % 4][i % 4] = (float)(i + 1);
	put_result(words, 0U, m[picked(n, 4)][picked(k, 4)][picked(j, 4)]);
	if (in_range(n, 4) && in_range(k, 4) && in_range(j, 4))
		m[n][k][j] = 999.0f;
	for (i = 0; i < 64; i++)
		put_result(words, (unsigned)(i + 1), m[i / 16][i / 4 % 4][i % 4]);
}

/* A vector inside an array of structures, and the other member. */
static void
source_members(
	struct text *head,
	struct text *body)
{
	int i;

	/* The structures, each scalar its own number. */
	text_add(head, "struct S { float x; vec3 v; };\n");
	text_add(body, "S s[3];\n");
	for (i = 0; i < 3; i++)
		text_add(body, "s[%d] = S(%d.0, vec3(%d.0, %d.0, %d.0));\n", i, 4 * i + 1, 4 * i + 2, 4 * i + 3, 4 * i + 4);

	/* Members read and written through the indices, then every scalar. */
	text_add(body, "r[0] = s[n].v[k];\ns[n].v[k] = 90.0;\nr[1] = s[n].x;\ns[n].x = 91.0;\ns[k].v = vec3(92.0, 93.0, 94.0);\n");
	for (i = 0; i < 3; i++)
		text_add(body, "r[%d] = s[%d].x;\nr[%d] = s[%d].v.x;\nr[%d] = s[%d].v.y;\nr[%d] = s[%d].v.z;\n",
			 4 * i + 2, i, 4 * i + 3, i, 4 * i + 4, i, 4 * i + 5, i);
}

/* What source_members() leaves. */
static void
model_members(
	int n,
	int k,
	int j,
	unsigned int *words)
{
	float s[3][4];
	int i;

	/* The same statements on the host: a row is x, then v. */
	(void)j;
	for (i = 0; i < 12; i++)
		s[i / 4][i % 4] = (float)(i + 1);
	put_result(words, 0U, s[picked(n, 3)][1 + picked(k, 3)]);
	if (in_range(n, 3) && in_range(k, 3))
		s[n][1 + k] = 90.0f;
	put_result(words, 1U, s[picked(n, 3)][0]);
	if (in_range(n, 3))
		s[n][0] = 91.0f;
	for (i = 0; i < 3 && in_range(k, 3); i++)
		s[k][1 + i] = (float)(92 + i);
	for (i = 0; i < 12; i++)
		put_result(words, (unsigned)(i + 2), s[i / 4][i % 4]);
}

/* A structure of 20 scalars, more than a value of computation holds, stored and loaded through an index. */
static void
source_wide(
	struct text *head,
	struct text *body)
{
	int i;

	/* The array of structures, and a structure to store. */
	text_add(head, "struct W { vec4 a[5]; };\n");
	text_add(body, "W w[3];\nW t;\n");
	for (i = 0; i < 15; i++)
		text_add(body, "w[%d].a[%d] = vec4(%d.0, %d.0, %d.0, %d.0);\n", i / 5, i % 5, 4 * i + 1, 4 * i + 2, 4 * i + 3, 4 * i + 4);
	for (i = 0; i < 5; i++)
		text_add(body, "t.a[%d] = vec4(%d.0, %d.0, %d.0, %d.0);\n", i, 200 + 4 * i, 201 + 4 * i, 202 + 4 * i, 203 + 4 * i);

	/* Stored through n, loaded through k. */
	text_add(body, "w[n] = t;\nW u = w[k];\n");
	for (i = 0; i < 60; i++)
		text_add(body, "r[%d] = w[%d].a[%d][%d];\n", i, i / 20, i / 4 % 5, i % 4);
	for (i = 0; i < 20; i++)
		text_add(body, "r[%d] = u.a[%d][%d];\n", 60 + i, i / 4, i % 4);
}

/* What source_wide() leaves. */
static void
model_wide(
	int n,
	int k,
	int j,
	unsigned int *words)
{
	float w[3][20];
	int i;

	/* The same statements on the host. */
	(void)j;
	for (i = 0; i < 60; i++)
		w[i / 20][i % 20] = (float)(i + 1);
	for (i = 0; i < 20 && in_range(n, 3); i++)
		w[n][i] = (float)(200 + i);
	for (i = 0; i < 60; i++)
		put_result(words, (unsigned)i, w[i / 20][i % 20]);
	for (i = 0; i < 20; i++)
		put_result(words, (unsigned)(60 + i), w[picked(k, 3)][i]);
}

/* A shader of locals at every value of its indices; returns whether it passed. */
static int
check_locals(
	const struct locals_form *form)
{
	static struct text head;
	static struct text body;
	static char source[2U * TEXT_ROOM + 512U];
	static unsigned int block[BLOCK_WORDS];
	static unsigned int expected[BLOCK_WORDS];
	struct glsl_program program;
	struct glsl_shader *shader;
	const char *refused;
	const char *failure;
	unsigned int color[4];
	int values[3][40];
	int counts[3];
	void *ir;
	char *log;
	int status;
	int passed;
	int n;
	int k;
	int j;
	unsigned w;

	/* The shader. */
	head.used = 0U;
	head.bytes[0] = '\0';
	body.used = 0U;
	body.bytes[0] = '\0';
	form->source(&head, &body);
	snprintf(source, sizeof(source),
		 "#version 310 es\nlayout(local_size_x = 1) in;\n"
		 "layout(std430, binding = 0) buffer B { int n; int k; int j; float r[%u]; };\n%svoid main() {\n%s}\n",
		 RESULT_WORDS, head.bytes, body.bytes);

	/* Compiled, linked and lowered. */
	log = NULL;
	shader = glsl_compile(GLSL_STAGE_COMPUTE, source, 310U, &log);
	if (shader == NULL) {
		printf("FAIL %s: compile: %s\n", form->name, log != NULL ? log : "");
		free(log);
		return 0;
	}
	free(log);
	log = NULL;
	status = glsl_link_compute(shader, &program, &log);
	glsl_shader_free(shader);
	if (status != 0) {
		printf("FAIL %s: link: %s\n", form->name, log != NULL ? log : "");
		free(log);
		return 0;
	}
	free(log);
	ir = NULL;
	refused = dynamic_parse(program.code[GLSL_STAGE_COMPUTE], program.words[GLSL_STAGE_COMPUTE], STAGE_COMPUTE, 0, &ir);
	glsl_program_free(&program);
	if (refused != NULL) {
		printf("FAIL %s: refused: %s\n", form->name, refused);
		return 0;
	}

	/* Every value of the indices: the whole buffer is as the host computes it. */
	for (n = 0; n < 3; n++)
		counts[n] = index_values(form->lengths[n], values[n]);
	passed = 1;
	for (n = 0; n < counts[0] && passed; n++) {
		for (k = 0; k < counts[1] && passed; k++) {
			for (j = 0; j < counts[2] && passed; j++) {
				fill_block(block, values[0][n], values[1][k], values[2][j]);
				memcpy(expected, block, sizeof(expected));
				form->model(values[0][n], values[1][k], values[2][j], expected);
				failure = dynamic_run(ir, block, 4UL * (3UL + RESULT_WORDS), color);
				if (failure != NULL) {
					printf("FAIL %s at n=%d k=%d j=%d: %s\n", form->name, values[0][n], values[1][k], values[2][j], failure);
					passed = 0;
					break;
				}
				for (w = 0U; w < 3U + RESULT_WORDS && passed; w++) {
					if (block[w] == expected[w])
						continue;
					printf("FAIL %s at n=%d k=%d j=%d: r[%d] is %08x, not %08x\n", form->name,
					       values[0][n], values[1][k], values[2][j], (int)w - 3, block[w], expected[w]);
					passed = 0;
				}
			}
		}
	}

	/* The line of the form. */
	if (passed)
		printf("PASS %s\n", form->name);
	dynamic_free(ir);
	return passed;
}

/*
 * Where each component of a result lies in its block, by the std140 rules (a
 * storage buffer's by std430): the integers take the first 16 bytes, a vector
 * or a column of a matrix 16 bytes, and an array element or a structure is
 * rounded up to 16 bytes.
 */

/* v[n]: component n of the vec4 at byte 16. */
static void
places_vector(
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
		at[c] = 16 + 4 * n;
}

/* m[n]: column n of the mat4 at byte 16. */
static void
places_column(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Row c of column n. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * n + 4 * c;
}

/* m[n][k]: row k of column n. */
static void
places_scalar_of_matrix(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * n + 4 * k;
}

/* a[n] of vec4: 16 bytes to an element. */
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

/* a[n][k]: component k of element n. */
static void
places_scalar_of_element(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * n + 4 * k;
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

/* b[n][k]: column k of element n. */
static void
places_column_of_array(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Row c of the column. */
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 64 * n + 16 * k + 4 * c;
}

/* b[n][k][j]: row j of column k of element n. */
static void
places_scalar_of_array(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	for (c = 0; c < 4; c++)
		at[c] = 16 + 64 * n + 16 * k + 4 * j;
}

/* b[2][k][j]: row j of column k of element 2. */
static void
places_scalar_of_third(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)n;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 64 * 2 + 16 * k + 4 * j;
}

/* s[n].y[k][j], s[n].y[k] and s[n].x of a structure of 64 bytes: a float, then three vec2 of 16 bytes each. */
static void
places_struct_array(
	int n,
	int k,
	int j,
	int *at)
{
	/* The member y starts 16 bytes into the structure. */
	at[0] = 16 + 64 * n + 16 + 16 * k + 4 * j;
	at[1] = 16 + 64 * n + 16 + 16 * k;
	at[2] = 16 + 64 * n + 16 + 16 * k + 4;
	at[3] = 16 + 64 * n;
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

/* Columns k and 2 of element n of a mat3x2 array. */
static void
places_array_matrix_column(
	int n,
	int k,
	int j,
	int *at)
{
	/* Two components of each column. */
	(void)j;
	at[0] = 16 + 48 * n + 16 * k;
	at[1] = 16 + 48 * n + 16 * k + 4;
	at[2] = 16 + 48 * n + 32;
	at[3] = 16 + 48 * n + 32 + 4;
}

/* s[n].x of a structure of 64 bytes. */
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

/* Column n of a row-major mat4: its rows 16 bytes apart. */
static void
places_row_major_column(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Row c of column n. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * c + 4 * n;
}

/* Row k of column n of a row-major mat4. */
static void
places_row_major_scalar(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * k + 4 * n;
}

/* Column 2 of element n of a row-major mat4 array: an element 64 bytes. */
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

/* big[n] of vec4. */
static void
places_big(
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

/*
 * Seven indices, the most a block's types nest deeply enough for: a mat2
 * array of five dimensions of two, a column 16 bytes apart, so a mat2 32
 * bytes and the dimensions 512 bytes outermost, halved inward;
 * a[n][k][j][n][k], then column j and row n.
 */
static void
places_nested(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	for (c = 0; c < 4; c++)
		at[c] = 16 + (512 + 64 + 4) * n + (256 + 32) * k + (128 + 16) * j;
}

/* Component n of the storage vec4 at byte 16. */
static void
places_storage_vector(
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
		at[c] = 16 + 4 * n;
}

/* Column n of the storage mat4 at byte 32. */
static void
places_storage_column(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* Row c of column n. */
	(void)k;
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 32 + 16 * n + 4 * c;
}

/* Row k of column n of the storage mat4. */
static void
places_storage_scalar(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 32 + 16 * n + 4 * k;
}

/* Component k of element n of the storage vec4 array at byte 16. */
static void
places_storage_element(
	int n,
	int k,
	int j,
	int *at)
{
	int c;

	/* The same word for each component. */
	(void)j;
	for (c = 0; c < 4; c++)
		at[c] = 16 + 16 * n + 4 * k;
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

	/* Every shader of locals. */
	for (index = 0U; index < sizeof(locals_forms) / sizeof(locals_forms[0]); index++) {
		passed = check_locals(&locals_forms[index]);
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

/* Makes a form's module, the words allocated for the caller; returns whether it did. */
static int
compile_module(
	const struct form *form,
	uint32_t **words,
	size_t *count)
{
	struct glsl_program program;
	unsigned stage;
	int made;

	/* A shader the language cannot say is assembled. */
	if (form->arrays != 0U) {
		made = assemble_nested(form->arrays, words, count);
		return made;
	}

	/* Compiled and linked. */
	made = compile_glsl(form, &program);
	if (!made)
		return 0;

	/* The stage's words, copied out of the program. */
	stage = GLSL_STAGE_FRAGMENT;
	if (form->compute)
		stage = GLSL_STAGE_COMPUTE;
	*count = program.words[stage];
	*words = malloc(*count * sizeof(**words));
	if (*words != NULL)
		memcpy(*words, program.code[stage], *count * sizeof(**words));
	glsl_program_free(&program);
	return *words != NULL;
}

/* Compiles and links a form's shader: a fragment shader of a uniform block, or a compute shader of a storage buffer. */
static int
compile_glsl(
	const struct form *form,
	struct glsl_program *program)
{
	struct glsl_shader *vertex_shader;
	struct glsl_shader *shader;
	char vertex[SOURCE_ROOM];
	char source[SOURCE_ROOM];
	char *log;
	int status;

	/* The source around the block and main's statement. */
	if (form->compute) {
		snprintf(source, sizeof(source),
			 "#version %s\nlayout(local_size_x = 1) in;\n"
			 "layout(std430, binding = 0) buffer S { int n; int k; %s vec4 o; };\nvoid main() { %s }\n",
			 form->version, form->members, form->body);
	} else {
		snprintf(source, sizeof(source),
			 "#version %s\nprecision highp float;\nprecision highp int;\n"
			 "layout(std140) uniform B { int n; int k; int j; %s };\nout vec4 color;\nvoid main() { %s }\n",
			 form->version, form->members, form->body);
	}

	/* The shader, and a fragment shader's vertex shader, of its version. */
	snprintf(vertex, sizeof(vertex), "#version %s\nvoid main() { gl_Position = vec4(0.0); }\n", form->version);
	vertex_shader = NULL;
	log = NULL;
	if (!form->compute) {
		vertex_shader = glsl_compile(GLSL_STAGE_VERTEX, vertex, 300U, &log);
		free(log);
		log = NULL;
		shader = glsl_compile(GLSL_STAGE_FRAGMENT, source, 300U, &log);
	} else {
		shader = glsl_compile(GLSL_STAGE_COMPUTE, source, 310U, &log);
	}
	if (shader == NULL || (vertex_shader == NULL && !form->compute)) {
		printf("FAIL compile: %s\n%s\n", log != NULL ? log : "", source);
		free(log);
		glsl_shader_free(vertex_shader);
		glsl_shader_free(shader);
		return 0;
	}
	free(log);

	/* The program. */
	log = NULL;
	if (form->compute) {
		status = glsl_link_compute(shader, program, &log);
	} else {
		status = glsl_link(vertex_shader, shader, NULL, 0U, program, &log);
	}
	if (status != 0)
		printf("FAIL link: %s\n", log != NULL ? log : "");
	free(log);
	glsl_shader_free(vertex_shader);
	glsl_shader_free(shader);
	return status == 0;
}

/* Appends an instruction of the given operands to a module. */
static void
instruction(
	struct module *module,
	unsigned opcode,
	unsigned operands,
	...)
{
	va_list list;
	unsigned index;

	/* The instruction's first word, then its operands. */
	module->words[module->count++] = (operands + 1U) << 16 | opcode;
	va_start(list, operands);
	for (index = 0U; index < operands; index++)
		module->words[module->count++] = va_arg(list, uint32_t);
	va_end(list);
}

/*
 * Assembles the fragment module of the nested forms: a uniform block of the
 * integers n, k and j and, at byte 16, a mat2 array of as many dimensions of
 * two as arrays says; the output is the float a[n][k][j][n]... names, the
 * indices going round n, k and j, with one more for the column and one for
 * the row.
 */
static int
assemble_nested(
	unsigned arrays,
	uint32_t **words,
	size_t *count)
{
	static struct module module;
	uint32_t chain[24];
	uint32_t type;
	uint32_t stride;
	unsigned length;
	unsigned level;
	unsigned index;

	/* The header: magic, version, generator, bound, schema. */
	module.count = 0U;
	module.words[module.count++] = 0x07230203U;
	module.words[module.count++] = 0x00010000U;
	module.words[module.count++] = 0U;
	module.words[module.count++] = 128U;
	module.words[module.count++] = 0U;

	/* Capability Shader, the memory model, a fragment entry "main" with its output. */
	instruction(&module, 17U, 1U, 1U);
	instruction(&module, 14U, 2U, 0U, 1U);
	instruction(&module, 15U, 5U, 4U, 1U, 0x6E69616DU, 0U, 2U);
	instruction(&module, 16U, 2U, 1U, 7U);

	/* The output's location and the block's layout: offsets, ColMajor and MatrixStride 16, ArrayStrides. */
	instruction(&module, 71U, 3U, 2U, 30U, 0U);
	instruction(&module, 71U, 2U, 40U, 2U);
	for (index = 0U; index < 3U; index++)
		instruction(&module, 72U, 4U, 40U, index, 35U, 4U * index);
	instruction(&module, 72U, 4U, 40U, 3U, 35U, 16U);
	instruction(&module, 72U, 3U, 40U, 3U, 5U);
	instruction(&module, 72U, 4U, 40U, 3U, 7U, 16U);
	stride = 32U;
	for (level = 0U; level < arrays; level++) {
		instruction(&module, 71U, 3U, 20U + level, 6U, stride);
		stride *= 2U;
	}
	instruction(&module, 71U, 3U, 42U, 34U, 0U);
	instruction(&module, 71U, 3U, 42U, 33U, 32U);

	/* The types: void, the function, float, int, vec2, mat2, vec4. */
	instruction(&module, 19U, 1U, 3U);
	instruction(&module, 33U, 2U, 4U, 3U);
	instruction(&module, 22U, 2U, 5U, 32U);
	instruction(&module, 21U, 3U, 6U, 32U, 1U);
	instruction(&module, 23U, 3U, 8U, 5U, 2U);
	instruction(&module, 24U, 3U, 9U, 8U, 2U);
	instruction(&module, 23U, 3U, 7U, 5U, 4U);

	/* The integer constants 0 to 3; 2 is the arrays' length. */
	for (index = 0U; index < 4U; index++)
		instruction(&module, 43U, 3U, 6U, 11U + index, index);

	/* The arrays, the innermost of mat2; the block, the pointers and the variables. */
	type = 9U;
	for (level = 0U; level < arrays; level++) {
		instruction(&module, 28U, 3U, 20U + level, type, 13U);
		type = 20U + level;
	}
	instruction(&module, 30U, 5U, 40U, 6U, 6U, 6U, type);
	instruction(&module, 32U, 3U, 41U, 2U, 40U);
	instruction(&module, 32U, 3U, 43U, 2U, 6U);
	instruction(&module, 32U, 3U, 44U, 2U, 5U);
	instruction(&module, 32U, 3U, 45U, 3U, 7U);
	instruction(&module, 59U, 3U, 41U, 42U, 2U);
	instruction(&module, 59U, 3U, 45U, 2U, 3U);

	/* main: n, k and j loaded from the block. */
	instruction(&module, 54U, 4U, 3U, 1U, 0U, 4U);
	instruction(&module, 248U, 1U, 46U);
	for (index = 0U; index < 3U; index++) {
		instruction(&module, 65U, 4U, 43U, 50U + index, 42U, 11U + index);
		instruction(&module, 61U, 3U, 6U, 60U + index, 50U + index);
	}

	/* The chain to the float: the member, then an index for each dimension, the column and the row. */
	length = 0U;
	chain[length++] = 44U;
	chain[length++] = 70U;
	chain[length++] = 42U;
	chain[length++] = 14U;
	for (index = 0U; index < arrays + 2U; index++)
		chain[length++] = 60U + index % 3U;
	module.words[module.count++] = (length + 1U) << 16 | 65U;
	for (index = 0U; index < length; index++)
		module.words[module.count++] = chain[index];

	/* The float spread over the output. */
	instruction(&module, 61U, 3U, 5U, 71U, 70U);
	instruction(&module, 80U, 6U, 7U, 72U, 71U, 71U, 71U, 71U);
	instruction(&module, 62U, 2U, 2U, 72U);
	instruction(&module, 253U, 0U);
	instruction(&module, 56U, 0U);

	/* The words, copied out. */
	*count = module.count;
	*words = malloc(module.count * sizeof(**words));
	if (*words != NULL)
		memcpy(*words, module.words, module.count * sizeof(**words));
	return *words != NULL;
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

	/* A compute shader's result is in its buffer. */
	if (form->compute)
		memcpy(color, &block[form->output / 4U], sizeof(color));

	/* What the layout says each component holds. */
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
	uint32_t *words;
	size_t length;
	const char *profile;
	const char *refused;
	const char *reason;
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
	compiled = compile_module(form, &words, &length);
	if (!compiled) {
		printf("FAIL %s (%s): not compiled\n", form->name, profile);
		return 0;
	}
	ir = NULL;
	refused = dynamic_parse(words, length, form->compute, indirect, &ir);
	free(words);

	/* A form this kind of backend refuses says why. */
	reason = form->select_refuses;
	if (indirect)
		reason = form->indirect_refuses;
	if (reason != NULL) {
		passed = refused != NULL && strcmp(refused, reason) == 0;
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

	/*
	 * Each index past the range, or negative, reads nothing outside the
	 * uniform block; a storage buffer's indices are not checked.
	 */
	for (which = 0U; which < 3U && passed && !form->compute; which++) {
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
	static const struct form form = { "counts", "300 es", "mat4 c[24];", "mat4 t = c[n]; color = t[0];", 1552U, { 24U, 1U, 1U }, NULL, NULL, NULL, 0, 0U, 0U };
	struct dynamic_counts counts;
	uint32_t *words;
	size_t length;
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
	compiled = compile_module(&form, &words, &length);
	if (!compiled)
		return 0;
	ir = NULL;
	refused = dynamic_parse(words, length, 0, indirect, &ir);
	free(words);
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
