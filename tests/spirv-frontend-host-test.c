/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the SPIR-V parser's handling of malformed and hostile
 * modules (src/drivers/gpu/compiler/spirv.c and its .inc files): every
 * module here comes from a user of the device node, and the parser runs in
 * the kernel, so each must be refused or parsed without reading or writing
 * past a table, without recursing past a bounded depth, without taking much
 * memory and without taking long.  Build it with AddressSanitizer
 * (tests/spirv-frontend-host-test.sh) to see the memory checks.
 *
 * usage: spirv-frontend-host-test [N]   One line per check (only the Nth), PASS or FAIL.
 * Nothing here is evidence about any GPU.
 */

#include "src/drivers/gpu/compiler/spirv.c"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A module being built: its words, the next free id. */
struct module {
	uint32_t *word;
	uint32_t count;
	uint32_t capacity;
	uint32_t next_id;
};

/* The ids every fragment module here starts with. */
struct fragment {
	uint32_t main_id;
	uint32_t out;
	uint32_t vd;
	uint32_t fn;
	uint32_t fl;
	uint32_t v4;
};

/* What one parse took. */
struct outcome {
	int error;
	double seconds;
	size_t peak;
	const char *reason;
};

/* Header of every block the counting allocator hands out. */
struct block_header {
	size_t size;
	size_t pad;
};

/* The bytes the parser holds now, at most, and may hold before an allocation fails. */
static size_t live_bytes;
static size_t peak_bytes;
static size_t limit_bytes;

void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *pointer);

static void module_init(struct module *m);
static void module_push(struct module *m, const uint32_t *words, uint32_t count);
static void module_ins(struct module *m, uint32_t opcode, uint32_t operands, ...);
static uint32_t module_id(struct module *m);
static void module_header(struct module *m, uint32_t model, uint32_t entry, uint32_t interface);
static void module_finish(struct module *m);
static void fragment_start(struct module *m, struct fragment *f);
static void fragment_body(struct module *m, const struct fragment *f);
static void fragment_epilogue(struct module *m);
static struct outcome parse(struct module *m, uint32_t features);
static int report(const char *name, int passed, const struct outcome *outcome);
static int test_wrap(int insert);
static int test_self_composite(void);
static int test_deep_composite(void);
static int test_uniform_redeclared(void);
static int test_uniform_full(void);
static int test_cyclic_type(void);
static int test_deep_type(void);
static int test_shared_members(int empty);
static int test_member_decorations(void);
static int test_nops(void);
static int test_inline_doubling(void);
static int test_valid_composites(void);
static int test_switch_outside_loop(void);
static int test_implicit_level(int compute, int bias);
static int test_image_formats(void);

/* The opcodes the modules here use. */
#define T_OP_EXT_INST_IMPORT 11U
#define T_OP_MEMORY_MODEL 14U
#define T_OP_ENTRY_POINT 15U
#define T_OP_EXECUTION_MODE 16U
#define T_OP_CAPABILITY 17U
#define T_OP_TYPE_VOID 19U
#define T_OP_TYPE_INT 21U
#define T_OP_TYPE_FLOAT 22U
#define T_OP_TYPE_VECTOR 23U
#define T_OP_TYPE_IMAGE 25U
#define T_OP_TYPE_SAMPLED_IMAGE 27U
#define T_OP_TYPE_ARRAY 28U
#define T_OP_TYPE_STRUCT 30U
#define T_OP_TYPE_POINTER 32U
#define T_OP_TYPE_FUNCTION 33U
#define T_OP_CONSTANT 43U
#define T_OP_CONSTANT_COMPOSITE 44U
#define T_OP_CONSTANT_NULL 46U
#define T_OP_FUNCTION 54U
#define T_OP_FUNCTION_END 56U
#define T_OP_FUNCTION_CALL 57U
#define T_OP_VARIABLE 59U
#define T_OP_LOAD 61U
#define T_OP_STORE 62U
#define T_OP_DECORATE 71U
#define T_OP_MEMBER_DECORATE 72U
#define T_OP_COMPOSITE_CONSTRUCT 80U
#define T_OP_COMPOSITE_EXTRACT 81U
#define T_OP_COMPOSITE_INSERT 82U
#define T_OP_COPY_OBJECT 83U
#define T_OP_FADD 129U
#define T_OP_IMAGE_SAMPLE_IMPLICIT_LOD 87U
#define T_OP_IMAGE_READ 98U
#define T_OP_SELECTION_MERGE 247U
#define T_OP_LABEL 248U
#define T_OP_SWITCH 251U
#define T_OP_RETURN 253U
#define T_OP_NOP 0U

/* The words of the entry point's name, "main". */
#define T_MAIN_NAME 0x6E69616DU

/* The memory the parser may hold before an allocation fails, and what a modest parse stays below. */
#define T_LIMIT_BYTES (512U << 20)
#define T_MODEST_BYTES (64U << 20)

/* The longest a parse may take, in seconds. */
#define T_MODEST_SECONDS 2.0

void *
kern_malloc(
	size_t size)
{
	struct block_header *header;

	/* Fails past the limit, as a kernel allocation would fail. */
	if (size > limit_bytes - live_bytes)
		return NULL;
	header = malloc(size + sizeof(*header));
	if (header == NULL)
		return NULL;

	/* Counts the block. */
	header->size = size;
	live_bytes += size;
	if (live_bytes > peak_bytes)
		peak_bytes = live_bytes;

	/* Succeeded: the block after its header. */
	return header + 1;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	/* Refuses a size that does not fit. */
	if (size != 0U && count > (size_t)-1 / size)
		return NULL;
	pointer = kern_malloc(count * size);
	if (pointer == NULL)
		return NULL;

	/* Succeeded: the zeroed block. */
	memset(pointer, 0, count * size);
	return pointer;
}

void
kern_free(
	void *pointer)
{
	struct block_header *header;

	/* Nothing to release. */
	if (pointer == NULL)
		return;

	/* Releases the block and stops counting it. */
	header = (struct block_header *)pointer - 1;
	live_bytes -= header->size;
	free(header);
}

int
main(
	int argc,
	char **argv)
{
	int only;
	int failed;

	/* Runs every check, or only the one numbered from 1 on the command line. */
	only = 0;
	if (argc > 1)
		only = atoi(argv[1]);
	failed = 0;
	if (only == 0 || only == 1)
		failed |= test_wrap(0);
	if (only == 0 || only == 2)
		failed |= test_wrap(1);
	if (only == 0 || only == 3)
		failed |= test_self_composite();
	if (only == 0 || only == 4)
		failed |= test_deep_composite();
	if (only == 0 || only == 5)
		failed |= test_uniform_redeclared();
	if (only == 0 || only == 6)
		failed |= test_uniform_full();
	if (only == 0 || only == 7)
		failed |= test_cyclic_type();
	if (only == 0 || only == 8)
		failed |= test_deep_type();
	if (only == 0 || only == 9)
		failed |= test_shared_members(0);
	if (only == 0 || only == 10)
		failed |= test_shared_members(1);
	if (only == 0 || only == 11)
		failed |= test_member_decorations();
	if (only == 0 || only == 12)
		failed |= test_nops();
	if (only == 0 || only == 13)
		failed |= test_inline_doubling();
	if (only == 0 || only == 14)
		failed |= test_valid_composites();
	if (only == 0 || only == 15)
		failed |= test_switch_outside_loop();
	if (only == 0 || only == 16)
		failed |= test_implicit_level(1, 0);
	if (only == 0 || only == 17)
		failed |= test_implicit_level(1, 1);
	if (only == 0 || only == 18)
		failed |= test_implicit_level(0, 0);
	if (only == 0 || only == 19)
		failed |= test_implicit_level(0, 1);
	if (only == 0 || only == 20)
		failed |= test_image_formats();

	/* Any failure fails the test. */
	if (failed != 0) {
		printf("spirv-frontend-host-test: FAIL\n");
		return 1;
	}
	printf("spirv-frontend-host-test: PASS\n");
	return 0;
}

/* Starts an empty module whose ids start at 1. */
static void
module_init(
	struct module *m)
{
	memset(m, 0, sizeof(*m));
	m->next_id = 1U;
	module_push(m, (const uint32_t[]){ 0x07230203U, 0x00010000U, 0U, 0U, 0U }, 5U);
}

/* Appends words to the module. */
static void
module_push(
	struct module *m,
	const uint32_t *words,
	uint32_t count)
{
	uint32_t *grown;

	/* Grows the module as needed. */
	if (m->count + count > m->capacity) {
		m->capacity = m->capacity * 2U + count + 64U;
		grown = realloc(m->word, m->capacity * sizeof(*grown));
		if (grown == NULL) {
			fprintf(stderr, "out of memory\n");
			exit(2);
		}
		m->word = grown;
	}
	memcpy(m->word + m->count, words, count * sizeof(*words));
	m->count += count;
}

/* Appends one instruction of `operands` operand words. */
static void
module_ins(
	struct module *m,
	uint32_t opcode,
	uint32_t operands,
	...)
{
	va_list list;
	uint32_t word;
	uint32_t index;

	/* The first word, then each operand. */
	word = ((operands + 1U) << 16) | opcode;
	module_push(m, &word, 1U);
	va_start(list, operands);
	for (index = 0U; index < operands; index++) {
		word = va_arg(list, uint32_t);
		module_push(m, &word, 1U);
	}
	va_end(list);
}

/* Returns a fresh id. */
static uint32_t
module_id(
	struct module *m)
{
	uint32_t id;

	id = m->next_id;
	m->next_id++;
	return id;
}

/* Appends the capability, the memory model and the entry point (with one interface id, or none for 0). */
static void
module_header(
	struct module *m,
	uint32_t model,
	uint32_t entry,
	uint32_t interface)
{
	module_ins(m, T_OP_CAPABILITY, 1U, 1U);
	module_ins(m, T_OP_MEMORY_MODEL, 2U, 0U, 1U);
	if (interface != 0U) {
		module_ins(m, T_OP_ENTRY_POINT, 5U, model, entry, T_MAIN_NAME, 0U, interface);
	} else {
		module_ins(m, T_OP_ENTRY_POINT, 4U, model, entry, T_MAIN_NAME, 0U);
	}
}

/* Writes the id bound into the header. */
static void
module_finish(
	struct module *m)
{
	m->word[3] = m->next_id;
}

/* Parses a module with the GHCI profile and `features`, counting time and memory. */
static struct outcome
parse(
	struct module *m,
	uint32_t features)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	struct timespec start;
	struct timespec end;
	struct outcome outcome;

	/* Parses under the memory limit. */
	ir = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	live_bytes = 0U;
	peak_bytes = 0U;
	limit_bytes = T_LIMIT_BYTES;
	clock_gettime(CLOCK_MONOTONIC, &start);
	outcome.error = drv_gpu_shader_parse_features(m->word,
						      m->count,
						      DRV_GPU_STAGE_FRAGMENT,
						      DRV_GPU_SPIRV_FEATURES_GHCI | features,
						      &ir,
						      &diagnostic);
	clock_gettime(CLOCK_MONOTONIC, &end);
	outcome.seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) / 1e9;
	outcome.peak = peak_bytes;
	outcome.reason = diagnostic.reason;
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);
	free(m->word);
	m->word = NULL;
	return outcome;
}

/* Prints one check's line; returns 1 when it failed. */
static int
report(
	const char *name,
	int passed,
	const struct outcome *outcome)
{
	printf("%s %s: error %d, %.3f s, peak %zu bytes\n",
	       passed ? "PASS" : "FAIL",
	       name,
	       outcome->error,
	       outcome->seconds,
	       outcome->peak);
	if (passed)
		return 0;
	return 1;
}

/*
 * An array constant of one element whose type claims 1431655766 elements
 * of three floats: an extract or an insert at the last element wrapped the
 * scalar offset to 2 and read or wrote far past the composite's table.
 */
static int
test_wrap(
	int insert)
{
	struct module m;
	struct outcome outcome;
	uint32_t vd, fn, fl, ui, v4, ptr, out, c3, ch, a3, ah, f1, c, main_id, l, e, v, i;

	module_init(&m);
	vd = module_id(&m); fn = module_id(&m); fl = module_id(&m); ui = module_id(&m);
	v4 = module_id(&m); ptr = module_id(&m); out = module_id(&m); c3 = module_id(&m);
	ch = module_id(&m); a3 = module_id(&m); ah = module_id(&m); f1 = module_id(&m);
	c = module_id(&m); main_id = module_id(&m); l = module_id(&m); e = module_id(&m);
	v = module_id(&m); i = module_id(&m);
	module_header(&m, 4U, main_id, out);
	module_ins(&m, T_OP_EXECUTION_MODE, 2U, main_id, 7U);
	module_ins(&m, T_OP_DECORATE, 3U, out, 30U, 0U);
	module_ins(&m, T_OP_TYPE_VOID, 1U, vd);
	module_ins(&m, T_OP_TYPE_FUNCTION, 2U, fn, vd);
	module_ins(&m, T_OP_TYPE_FLOAT, 2U, fl, 32U);
	module_ins(&m, T_OP_TYPE_INT, 3U, ui, 32U, 0U);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, v4, fl, 4U);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, ptr, 3U, v4);
	module_ins(&m, T_OP_VARIABLE, 3U, ptr, out, 3U);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, c3, 3U);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, ch, 1431655766U);
	module_ins(&m, T_OP_TYPE_ARRAY, 3U, a3, fl, c3);
	module_ins(&m, T_OP_TYPE_ARRAY, 3U, ah, a3, ch);
	module_ins(&m, T_OP_CONSTANT, 3U, fl, f1, 0x3F800000U);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 3U, ah, c, f1);
	module_ins(&m, T_OP_FUNCTION, 4U, vd, main_id, 0U, fn);
	module_ins(&m, T_OP_LABEL, 1U, l);
	if (insert != 0) {
		module_ins(&m, T_OP_COMPOSITE_INSERT, 6U, ah, i, f1, c, 1431655765U, 0U);
		module_ins(&m, T_OP_COPY_OBJECT, 3U, fl, e, f1);
	} else {
		module_ins(&m, T_OP_COMPOSITE_EXTRACT, 5U, fl, e, c, 1431655765U, 0U);
	}
	module_ins(&m, T_OP_COMPOSITE_CONSTRUCT, 6U, v4, v, e, e, e, e);
	module_ins(&m, T_OP_STORE, 2U, out, v);
	module_ins(&m, T_OP_RETURN, 0U);
	module_ins(&m, T_OP_FUNCTION_END, 0U);
	module_finish(&m);
	outcome = parse(&m, 0U);
	if (insert != 0)
		return report("insert at a wrapped offset is refused", outcome.error != 0, &outcome);
	return report("extract at a wrapped offset is refused", outcome.error != 0, &outcome);
}

/*
 * Starts a fragment module: header, origin mode, an output vec4 at location
 * 0, the void function type and a float; the caller appends declarations,
 * then fragment_body() and fragment_epilogue().
 */
static void
fragment_start(
	struct module *m,
	struct fragment *f)
{
	uint32_t ptr;

	module_init(m);
	f->main_id = module_id(m);
	f->out = module_id(m);
	f->vd = module_id(m);
	f->fn = module_id(m);
	f->fl = module_id(m);
	f->v4 = module_id(m);
	ptr = module_id(m);
	module_header(m, 4U, f->main_id, f->out);
	module_ins(m, T_OP_EXECUTION_MODE, 2U, f->main_id, 7U);
	module_ins(m, T_OP_DECORATE, 3U, f->out, 30U, 0U);
	module_ins(m, T_OP_TYPE_VOID, 1U, f->vd);
	module_ins(m, T_OP_TYPE_FUNCTION, 2U, f->fn, f->vd);
	module_ins(m, T_OP_TYPE_FLOAT, 2U, f->fl, 32U);
	module_ins(m, T_OP_TYPE_VECTOR, 3U, f->v4, f->fl, 4U);
	module_ins(m, T_OP_TYPE_POINTER, 3U, ptr, 3U, f->v4);
	module_ins(m, T_OP_VARIABLE, 3U, ptr, f->out, 3U);
}

/* Opens the entry function and its first block. */
static void
fragment_body(
	struct module *m,
	const struct fragment *f)
{
	module_ins(m, T_OP_FUNCTION, 4U, f->vd, f->main_id, 0U, f->fn);
	module_ins(m, T_OP_LABEL, 1U, module_id(m));
}

/* Closes the entry function and writes the id bound. */
static void
fragment_epilogue(
	struct module *m)
{
	module_ins(m, T_OP_RETURN, 0U);
	module_ins(m, T_OP_FUNCTION_END, 0U);
	module_finish(m);
}

/* A constant redeclared as a composite of itself recursed without end. */
static int
test_self_composite(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t c0, v;

	fragment_start(&m, &f);
	c0 = module_id(&m);
	module_ins(&m, T_OP_CONSTANT, 3U, f.fl, c0, 0x3F800000U);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 3U, f.fl, c0, c0);
	fragment_body(&m, &f);
	v = module_id(&m);
	module_ins(&m, T_OP_COMPOSITE_CONSTRUCT, 6U, f.v4, v, c0, c0, c0, c0);
	module_ins(&m, T_OP_STORE, 2U, f.out, v);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	return report("a constant redeclared as a composite of itself is refused", outcome.error != 0, &outcome);
}

/* A chain of 2000 composites of a float, each of the one before, recursed 2000 deep. */
static int
test_deep_composite(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t c, n, v;
	uint32_t index;

	fragment_start(&m, &f);
	c = module_id(&m);
	module_ins(&m, T_OP_CONSTANT, 3U, f.fl, c, 0x3F800000U);
	for (index = 0U; index < 2000U; index++) {
		n = module_id(&m);
		module_ins(&m, T_OP_CONSTANT_COMPOSITE, 3U, f.fl, n, c);
		c = n;
	}
	fragment_body(&m, &f);
	v = module_id(&m);
	module_ins(&m, T_OP_COMPOSITE_CONSTRUCT, 6U, f.v4, v, c, c, c, c);
	module_ins(&m, T_OP_STORE, 2U, f.out, v);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	return report("a chain of composites of a scalar type is refused", outcome.error != 0, &outcome);
}

/* One sampler variable declared 2000 times took a uniform each, past the list. */
static int
test_uniform_redeclared(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t img, si, p, var;
	uint32_t index;

	fragment_start(&m, &f);
	img = module_id(&m); si = module_id(&m); p = module_id(&m); var = module_id(&m);
	module_ins(&m, T_OP_TYPE_IMAGE, 8U, img, f.fl, 1U, 0U, 0U, 0U, 1U, 0U);
	module_ins(&m, T_OP_TYPE_SAMPLED_IMAGE, 2U, si, img);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, p, 0U, si);
	for (index = 0U; index < 2000U; index++)
		module_ins(&m, T_OP_VARIABLE, 3U, p, var, 0U);
	fragment_body(&m, &f);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	return report("a variable declared twice is refused", outcome.error != 0, &outcome);
}

/*
 * Arrays of uniform blocks that fill the uniform list exactly, then a read
 * of gl_NumWorkGroups, whose system buffer took one more uniform past it.
 */
static int
test_uniform_full(void)
{
	struct module m;
	struct outcome outcome;
	uint32_t main_id, vd, fn, ui, v3, pin, nwg, s, c32, a32, p32, cn, an, pn, l, ld;
	uint32_t capacity;
	uint32_t blocks;
	uint32_t rest;
	uint32_t index;

	/* The ids before the variables, then as many variables as fill the list. */
	module_init(&m);
	main_id = module_id(&m); vd = module_id(&m); fn = module_id(&m); ui = module_id(&m);
	v3 = module_id(&m); pin = module_id(&m); nwg = module_id(&m); s = module_id(&m);
	c32 = module_id(&m); a32 = module_id(&m); p32 = module_id(&m); cn = module_id(&m);
	an = module_id(&m); pn = module_id(&m); l = module_id(&m); ld = module_id(&m);

	/* 32 to an array: blocks arrays and one of `rest`, the list's capacity in all. */
	blocks = 0U;
	rest = 0U;
	for (index = 1U; index < 8192U; index++) {
		capacity = m.next_id + index + 1U + MAX_USER_LOCATION + MAX_DESCRIPTOR_ELEMENTS;
		if (32U * index + 1U <= capacity && 32U * index + 32U >= capacity) {
			blocks = index;
			rest = capacity - 32U * index;
			break;
		}
	}
	module_header(&m, 5U, main_id, nwg);
	module_ins(&m, T_OP_EXECUTION_MODE, 5U, main_id, 17U, 1U, 1U, 1U);
	module_ins(&m, T_OP_DECORATE, 3U, nwg, 11U, 24U);
	module_ins(&m, T_OP_DECORATE, 2U, s, 2U);
	module_ins(&m, T_OP_MEMBER_DECORATE, 4U, s, 0U, 35U, 0U);
	module_ins(&m, T_OP_TYPE_VOID, 1U, vd);
	module_ins(&m, T_OP_TYPE_FUNCTION, 2U, fn, vd);
	module_ins(&m, T_OP_TYPE_INT, 3U, ui, 32U, 0U);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, v3, ui, 3U);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, pin, 1U, v3);
	module_ins(&m, T_OP_VARIABLE, 3U, pin, nwg, 1U);
	module_ins(&m, T_OP_TYPE_STRUCT, 2U, s, ui);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, c32, 32U);
	module_ins(&m, T_OP_TYPE_ARRAY, 3U, a32, s, c32);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, p32, 2U, a32);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, cn, rest);
	module_ins(&m, T_OP_TYPE_ARRAY, 3U, an, s, cn);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, pn, 2U, an);
	for (index = 0U; index < blocks; index++)
		module_ins(&m, T_OP_VARIABLE, 3U, p32, module_id(&m), 2U);
	module_ins(&m, T_OP_VARIABLE, 3U, pn, module_id(&m), 2U);
	module_ins(&m, T_OP_FUNCTION, 4U, vd, main_id, 0U, fn);
	module_ins(&m, T_OP_LABEL, 1U, l);
	module_ins(&m, T_OP_LOAD, 3U, v3, ld, nwg);
	module_ins(&m, T_OP_RETURN, 0U);
	module_ins(&m, T_OP_FUNCTION_END, 0U);
	module_finish(&m);
	outcome = parse(&m, DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS);
	return report("the system buffer past a full uniform list is refused", blocks != 0U && outcome.error != 0, &outcome);
}

/* A vector of itself, the type of a workgroup variable, was measured without end. */
static int
test_cyclic_type(void)
{
	struct module m;
	struct outcome outcome;
	uint32_t main_id, vd, fn, cyc, ptr, var, l;

	module_init(&m);
	main_id = module_id(&m); vd = module_id(&m); fn = module_id(&m); cyc = module_id(&m);
	ptr = module_id(&m); var = module_id(&m); l = module_id(&m);
	module_header(&m, 5U, main_id, 0U);
	module_ins(&m, T_OP_EXECUTION_MODE, 5U, main_id, 17U, 1U, 1U, 1U);
	module_ins(&m, T_OP_TYPE_VOID, 1U, vd);
	module_ins(&m, T_OP_TYPE_FUNCTION, 2U, fn, vd);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, cyc, cyc, 4U);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, ptr, 4U, cyc);
	module_ins(&m, T_OP_VARIABLE, 3U, ptr, var, 4U);
	module_ins(&m, T_OP_FUNCTION, 4U, vd, main_id, 0U, fn);
	module_ins(&m, T_OP_LABEL, 1U, l);
	module_ins(&m, T_OP_RETURN, 0U);
	module_ins(&m, T_OP_FUNCTION_END, 0U);
	module_finish(&m);
	outcome = parse(&m, 0U);
	return report("a type made of itself is refused", outcome.error != 0, &outcome);
}

/* 5000 arrays each of the one before, the type of a workgroup variable. */
static int
test_deep_type(void)
{
	struct module m;
	struct outcome outcome;
	uint32_t main_id, vd, fn, ui, one, t, n, ptr, var, l;
	uint32_t index;

	module_init(&m);
	main_id = module_id(&m); vd = module_id(&m); fn = module_id(&m); ui = module_id(&m);
	one = module_id(&m);
	module_header(&m, 5U, main_id, 0U);
	module_ins(&m, T_OP_EXECUTION_MODE, 5U, main_id, 17U, 1U, 1U, 1U);
	module_ins(&m, T_OP_TYPE_VOID, 1U, vd);
	module_ins(&m, T_OP_TYPE_FUNCTION, 2U, fn, vd);
	module_ins(&m, T_OP_TYPE_INT, 3U, ui, 32U, 0U);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, one, 1U);
	t = ui;
	for (index = 0U; index < 5000U; index++) {
		n = module_id(&m);
		module_ins(&m, T_OP_TYPE_ARRAY, 3U, n, t, one);
		t = n;
	}
	ptr = module_id(&m); var = module_id(&m); l = module_id(&m);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, ptr, 4U, t);
	module_ins(&m, T_OP_VARIABLE, 3U, ptr, var, 4U);
	module_ins(&m, T_OP_FUNCTION, 4U, vd, main_id, 0U, fn);
	module_ins(&m, T_OP_LABEL, 1U, l);
	module_ins(&m, T_OP_RETURN, 0U);
	module_ins(&m, T_OP_FUNCTION_END, 0U);
	module_finish(&m);
	outcome = parse(&m, 0U);
	return report("a type nested 5000 deep is refused", outcome.error != 0, &outcome);
}

/*
 * Structures of 64 members each the structure before, five deep: a walk
 * of the type visited the innermost one 64^5 times.  Over a float, as a
 * uniform block (the 16-bit integer search); over an empty structure, as a
 * null constant (the measure).
 */
static int
test_shared_members(
	int empty)
{
	struct module m;
	struct outcome outcome;
	uint32_t members[64];
	struct fragment f;
	uint32_t s, n, ptr, var;
	uint32_t level;
	uint32_t index;

	fragment_start(&m, &f);
	s = f.fl;
	if (empty != 0) {
		s = module_id(&m);
		module_ins(&m, T_OP_TYPE_STRUCT, 1U, s);
	}
	for (level = 0U; level < 5U; level++) {
		n = module_id(&m);
		for (index = 0U; index < 64U; index++)
			members[index] = s;
		module_push(&m, (const uint32_t[]){ (66U << 16) | T_OP_TYPE_STRUCT, n }, 2U);
		module_push(&m, members, 64U);
		s = n;
	}
	var = module_id(&m);
	if (empty != 0) {
		module_ins(&m, T_OP_CONSTANT_NULL, 2U, s, var);
	} else {
		ptr = module_id(&m);
		module_ins(&m, T_OP_TYPE_POINTER, 3U, ptr, 2U, s);
		module_ins(&m, T_OP_VARIABLE, 3U, ptr, var, 2U);
	}
	fragment_body(&m, &f);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	if (empty != 0)
		return report("a null constant of shared empty members is quick", outcome.seconds < T_MODEST_SECONDS, &outcome);
	return report("a block of shared members is quick", outcome.seconds < T_MODEST_SECONDS, &outcome);
}

/* 60000 member decorations of member 4095, each of another id, took 114 KiB each. */
static int
test_member_decorations(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t first;
	uint32_t index;

	fragment_start(&m, &f);
	first = m.next_id;
	m.next_id += 60000U;
	for (index = 0U; index < 60000U; index++)
		module_ins(&m, T_OP_MEMBER_DECORATE, 3U, first + index, 4095U, 0U);
	fragment_body(&m, &f);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	return report("member decorations take memory only as the module has words",
		      outcome.error != ENOMEM && outcome.peak < T_MODEST_BYTES,
		      &outcome);
}

/* A million OpNop in the body sized the IR stream at 8 instructions each. */
static int
test_nops(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t nop;
	uint32_t index;

	fragment_start(&m, &f);
	fragment_body(&m, &f);
	nop = (1U << 16) | T_OP_NOP;
	for (index = 0U; index < 1000000U; index++)
		module_push(&m, &nop, 1U);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	return report("a body of no-ops starts a modest IR stream",
		      outcome.error == 0 && outcome.peak < T_MODEST_BYTES,
		      &outcome);
}

/* 24 functions, each calling the next twice: inlining doubled the body 23 times. */
static int
test_inline_doubling(void)
{
	struct module m;
	struct outcome outcome;
	uint32_t functions[24];
	uint32_t vd, fn, fl, pf, var, c1;
	uint32_t index;

	module_init(&m);
	vd = module_id(&m); fn = module_id(&m); fl = module_id(&m); pf = module_id(&m);
	var = module_id(&m); c1 = module_id(&m);
	for (index = 0U; index < 24U; index++)
		functions[index] = module_id(&m);
	module_header(&m, 4U, functions[0], 0U);
	module_ins(&m, T_OP_EXECUTION_MODE, 2U, functions[0], 7U);
	module_ins(&m, T_OP_TYPE_VOID, 1U, vd);
	module_ins(&m, T_OP_TYPE_FUNCTION, 2U, fn, vd);
	module_ins(&m, T_OP_TYPE_FLOAT, 2U, fl, 32U);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, pf, 6U, fl);
	module_ins(&m, T_OP_VARIABLE, 3U, pf, var, 6U);
	module_ins(&m, T_OP_CONSTANT, 3U, fl, c1, 0x3F800000U);
	for (index = 24U; index > 0U; index--) {
		module_ins(&m, T_OP_FUNCTION, 4U, vd, functions[index - 1U], 0U, fn);
		module_ins(&m, T_OP_LABEL, 1U, module_id(&m));
		module_ins(&m, T_OP_STORE, 2U, var, c1);
		if (index < 24U) {
			module_ins(&m, T_OP_FUNCTION_CALL, 3U, vd, module_id(&m), functions[index]);
			module_ins(&m, T_OP_FUNCTION_CALL, 3U, vd, module_id(&m), functions[index]);
		}
		module_ins(&m, T_OP_RETURN, 0U);
		module_ins(&m, T_OP_FUNCTION_END, 0U);
	}
	module_finish(&m);
	outcome = parse(&m, DRV_GPU_SPIRV_FEATURE_INLINE_CALLS);
	return report("inlining stops at a modest module",
		      outcome.error != ENOMEM && outcome.peak < T_MODEST_BYTES && outcome.seconds < T_MODEST_SECONDS,
		      &outcome);
}

/*
 * Composite constants the module may well have -- a vector, an array of
 * vectors, a structure of a float and a vector -- still parse and extract.
 */
static int
test_valid_composites(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t ui, v2, c2, a2, st;
	uint32_t f0, f1, cv4, cv2a, cv2b, ca, cs, x0, x1, x2, x3, v;

	fragment_start(&m, &f);
	ui = module_id(&m); v2 = module_id(&m); c2 = module_id(&m); a2 = module_id(&m);
	st = module_id(&m); f0 = module_id(&m); f1 = module_id(&m); cv4 = module_id(&m);
	cv2a = module_id(&m); cv2b = module_id(&m); ca = module_id(&m); cs = module_id(&m);
	module_ins(&m, T_OP_TYPE_INT, 3U, ui, 32U, 0U);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, v2, f.fl, 2U);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, c2, 2U);
	module_ins(&m, T_OP_TYPE_ARRAY, 3U, a2, v2, c2);
	module_ins(&m, T_OP_TYPE_STRUCT, 3U, st, f.fl, v2);
	module_ins(&m, T_OP_CONSTANT, 3U, f.fl, f0, 0x00000000U);
	module_ins(&m, T_OP_CONSTANT, 3U, f.fl, f1, 0x3F800000U);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 6U, f.v4, cv4, f0, f1, f0, f1);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 4U, v2, cv2a, f0, f1);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 4U, v2, cv2b, f1, f1);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 4U, a2, ca, cv2a, cv2b);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 4U, st, cs, f1, cv2a);
	fragment_body(&m, &f);
	x0 = module_id(&m); x1 = module_id(&m); x2 = module_id(&m); x3 = module_id(&m);
	v = module_id(&m);
	module_ins(&m, T_OP_COMPOSITE_EXTRACT, 4U, f.fl, x0, cv4, 3U);
	module_ins(&m, T_OP_COMPOSITE_EXTRACT, 5U, f.fl, x1, ca, 1U, 0U);
	module_ins(&m, T_OP_COMPOSITE_EXTRACT, 4U, f.fl, x2, cs, 0U);
	module_ins(&m, T_OP_COMPOSITE_EXTRACT, 5U, f.fl, x3, cs, 1U, 1U);
	module_ins(&m, T_OP_COMPOSITE_CONSTRUCT, 6U, f.v4, v, x0, x1, x2, x3);
	module_ins(&m, T_OP_STORE, 2U, f.out, v);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);
	return report("valid composite constants parse", outcome.error == 0, &outcome);
}

/*
 * A switch outside every loop whose default is the id 0xFFFFFFFF, which
 * the parser keeps for "no loop header": the module is refused, but not
 * as a branch back to a loop's header.
 */
static int
test_switch_outside_loop(void)
{
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t ui;
	uint32_t selector;
	uint32_t merge;
	int back_edge;

	/* A switch on a constant, with no case. */
	fragment_start(&m, &f);
	ui = module_id(&m);
	selector = module_id(&m);
	module_ins(&m, T_OP_TYPE_INT, 3U, ui, 32U, 0U);
	module_ins(&m, T_OP_CONSTANT, 3U, ui, selector, 0U);
	fragment_body(&m, &f);
	merge = module_id(&m);
	module_ins(&m, T_OP_SELECTION_MERGE, 2U, merge, 0U);
	module_ins(&m, T_OP_SWITCH, 2U, selector, 0xFFFFFFFFU);
	module_ins(&m, T_OP_LABEL, 1U, merge);
	fragment_epilogue(&m);
	outcome = parse(&m, 0U);

	/* The reason, where there is one, names no loop. */
	back_edge = outcome.reason != NULL && strstr(outcome.reason, "loop's header") != NULL;
	return report("a switch outside a loop is not taken for a back edge", outcome.error != 0 && !back_edge, &outcome);
}

/*
 * A 2D sample with an implicit level, with a Bias or not.  In a fragment
 * shader the derivatives choose the level; in a compute shader, which has
 * none, the sample is at level 0 and a bias is dropped.
 */
static int
test_implicit_level(
	int compute,
	int bias)
{
	struct module m;
	struct outcome outcome;
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	const struct drv_gpu_shader_ir_inst *inst;
	const struct drv_gpu_shader_ir_inst *other;
	enum drv_gpu_shader_stage stage;
	uint32_t main_id, vd, fn, fl, v2, v4, img, si, p, var, f0, coord, l, sampled, result;
	uint32_t index;
	uint32_t search;
	uint32_t plain;
	uint32_t biased;
	uint32_t at_level;
	uint32_t at_zero;
	int passed;
	const char *name;

	/* The entry point, its sampler and the constant coordinate. */
	module_init(&m);
	main_id = module_id(&m); vd = module_id(&m); fn = module_id(&m); fl = module_id(&m);
	v2 = module_id(&m); v4 = module_id(&m); img = module_id(&m); si = module_id(&m);
	p = module_id(&m); var = module_id(&m); f0 = module_id(&m); coord = module_id(&m);
	l = module_id(&m); sampled = module_id(&m); result = module_id(&m);
	if (compute != 0) {
		module_header(&m, 5U, main_id, 0U);
		module_ins(&m, T_OP_EXECUTION_MODE, 5U, main_id, 17U, 1U, 1U, 1U);
	} else {
		module_header(&m, 4U, main_id, 0U);
		module_ins(&m, T_OP_EXECUTION_MODE, 2U, main_id, 7U);
	}
	module_ins(&m, T_OP_DECORATE, 3U, var, 34U, 0U);
	module_ins(&m, T_OP_DECORATE, 3U, var, 33U, 0U);
	module_ins(&m, T_OP_TYPE_VOID, 1U, vd);
	module_ins(&m, T_OP_TYPE_FUNCTION, 2U, fn, vd);
	module_ins(&m, T_OP_TYPE_FLOAT, 2U, fl, 32U);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, v2, fl, 2U);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, v4, fl, 4U);
	module_ins(&m, T_OP_TYPE_IMAGE, 8U, img, fl, 1U, 0U, 0U, 0U, 1U, 0U);
	module_ins(&m, T_OP_TYPE_SAMPLED_IMAGE, 2U, si, img);
	module_ins(&m, T_OP_TYPE_POINTER, 3U, p, 0U, si);
	module_ins(&m, T_OP_VARIABLE, 3U, p, var, 0U);
	module_ins(&m, T_OP_CONSTANT, 3U, fl, f0, 0x3F800000U);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 4U, v2, coord, f0, f0);

	/* One implicit-level sample, the bias being the constant 1. */
	module_ins(&m, T_OP_FUNCTION, 4U, vd, main_id, 0U, fn);
	module_ins(&m, T_OP_LABEL, 1U, l);
	module_ins(&m, T_OP_LOAD, 3U, si, sampled, var);
	if (bias != 0) {
		module_ins(&m, T_OP_IMAGE_SAMPLE_IMPLICIT_LOD, 6U, v4, result, sampled, coord, 0x1U, f0);
	} else {
		module_ins(&m, T_OP_IMAGE_SAMPLE_IMPLICIT_LOD, 4U, v4, result, sampled, coord);
	}
	fragment_epilogue(&m);

	/* Parses for the module's stage and keeps the IR. */
	stage = DRV_GPU_STAGE_FRAGMENT;
	if (compute != 0)
		stage = DRV_GPU_STAGE_COMPUTE;
	ir = NULL;
	memset(&diagnostic, 0, sizeof(diagnostic));
	memset(&outcome, 0, sizeof(outcome));
	live_bytes = 0U;
	peak_bytes = 0U;
	limit_bytes = T_LIMIT_BYTES;
	outcome.error = drv_gpu_shader_parse_features(m.word,
						      m.count,
						      stage,
						      DRV_GPU_SPIRV_FEATURES_GHCI,
						      &ir,
						      &diagnostic);
	outcome.peak = peak_bytes;
	free(m.word);
	m.word = NULL;

	/* Counts the sample messages, and those whose level is the constant 0. */
	plain = 0U;
	biased = 0U;
	at_level = 0U;
	at_zero = 0U;
	for (index = 0U; ir != NULL && index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];
		if (inst->op == DRV_GPU_IR_SAMPLE)
			plain++;
		if (inst->op == DRV_GPU_IR_SAMPLE_BIAS)
			biased++;
		if (inst->op != DRV_GPU_IR_SAMPLE_LOD)
			continue;
		at_level++;
		for (search = 0U; search < index; search++) {
			other = &ir->instructions[search];
			if (other->op == DRV_GPU_IR_CONST &&
			    other->dst == inst->src[2] &&
			    other->immediate == 0U)
				at_zero++;
		}
	}
	if (ir != NULL)
		drv_gpu_shader_ir_free(ir);

	/* Compute takes level 0; a fragment shader keeps the implicit message. */
	if (compute != 0) {
		passed = at_level == 1U && at_zero == 1U && plain == 0U && biased == 0U;
		name = "a compute sample with an implicit level is at level 0";
		if (bias != 0)
			name = "a compute sample with a bias is at level 0";
	} else if (bias != 0) {
		passed = biased == 1U && plain == 0U && at_level == 0U;
		name = "a fragment sample keeps its bias";
	} else {
		passed = plain == 1U && biased == 0U && at_level == 0U;
		name = "a fragment sample keeps its implicit level";
	}
	return report(name, outcome.error == 0 && passed, &outcome);
}

/*
 * Two storage images of one binding, RGBA8 (not read) and R32F (read): the
 * read took the first one's uniform and so its format.
 */
static int
test_image_formats(void)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct drv_gpu_shader_ir *ir;
	struct module m;
	struct outcome outcome;
	struct fragment f;
	uint32_t image[2];
	uint32_t pointer[2];
	uint32_t variable[2];
	uint32_t si;
	uint32_t iv2;
	uint32_t c0;
	uint32_t at;
	uint32_t loaded;
	uint32_t texel;
	uint32_t format;
	uint32_t index;

	/* The ids, then the decorations: both variables at set 0, binding 3. */
	fragment_start(&m, &f);
	for (index = 0U; index < 2U; index++) {
		image[index] = module_id(&m);
		pointer[index] = module_id(&m);
		variable[index] = module_id(&m);
		module_ins(&m, T_OP_DECORATE, 3U, variable[index], 34U, 0U);
		module_ins(&m, T_OP_DECORATE, 3U, variable[index], 33U, 3U);
	}

	/* The two images (SPIR-V formats Rgba8 and R32f) and the texel's place. */
	si = module_id(&m);
	iv2 = module_id(&m);
	c0 = module_id(&m);
	at = module_id(&m);
	module_ins(&m, T_OP_TYPE_INT, 3U, si, 32U, 1U);
	module_ins(&m, T_OP_TYPE_VECTOR, 3U, iv2, si, 2U);
	module_ins(&m, T_OP_CONSTANT, 3U, si, c0, 0U);
	module_ins(&m, T_OP_CONSTANT_COMPOSITE, 4U, iv2, at, c0, c0);
	module_ins(&m, T_OP_TYPE_IMAGE, 8U, image[0], f.fl, 1U, 0U, 0U, 0U, 2U, 4U);
	module_ins(&m, T_OP_TYPE_IMAGE, 8U, image[1], f.fl, 1U, 0U, 0U, 0U, 2U, 3U);
	for (index = 0U; index < 2U; index++) {
		module_ins(&m, T_OP_TYPE_POINTER, 3U, pointer[index], 0U, image[index]);
		module_ins(&m, T_OP_VARIABLE, 3U, pointer[index], variable[index], 0U);
	}

	/* Reads the second image. */
	fragment_body(&m, &f);
	loaded = module_id(&m);
	texel = module_id(&m);
	module_ins(&m, T_OP_LOAD, 3U, image[1], loaded, variable[1]);
	module_ins(&m, T_OP_IMAGE_READ, 4U, f.v4, texel, loaded, at);
	module_ins(&m, T_OP_STORE, 2U, f.out, texel);
	fragment_epilogue(&m);

	/* The format of the uniform the read names: VK_FORMAT_R32_SFLOAT is 100. */
	ir = NULL;
	format = 0U;
	memset(&diagnostic, 0, sizeof(diagnostic));
	memset(&outcome, 0, sizeof(outcome));
	live_bytes = 0U;
	limit_bytes = T_LIMIT_BYTES;
	outcome.error = drv_gpu_shader_parse_features(m.word,
						      m.count,
						      DRV_GPU_STAGE_FRAGMENT,
						      DRV_GPU_SPIRV_FEATURES_GHCI,
						      &ir,
						      &diagnostic);
	outcome.reason = diagnostic.reason;
	if (ir != NULL) {
		for (index = 0U; index < ir->instruction_count; index++) {
			if (ir->instructions[index].op == DRV_GPU_IR_IMAGE_READ)
				format = ir->uniforms[ir->instructions[index].location].format;
		}
		drv_gpu_shader_ir_free(ir);
	}
	free(m.word);
	return report("an image read uses its own declaration's format", outcome.error == 0 && format == 100U, &outcome);
}
