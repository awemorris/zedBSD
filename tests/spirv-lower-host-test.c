/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the SPIR-V rewrites a parse runs before it reads a module
 * (src/drivers/gpu/compiler/spirv-lower-image.inc, spirv-lower-input.inc
 * and spirv-inline.inc) on modules a client may hand the driver: each is
 * built here, word by word, and is not valid SPIR-V where the case says
 * so.  Build it with the address sanitizer, which turns a read or a write
 * outside a table or a module into a failure.
 *
 *   image-type-id         an OpTypeImage whose result id is past the bound is refused as malformed
 *   image-variable-id     an OpVariable whose result id is past the bound is refused as malformed
 *   image-redefined       a storage image type declared again as a shorter type is refused as malformed
 *   image-operand-id      an OpImageRead whose coordinate id is past the bound is read without leaving the tables
 *   image-nop-end         a module of no function whose last instruction is one word is read without leaving it
 *   image-atomic-short    an OpAtomicStore of two words at the end of a module is refused without leaving it
 *   input-read-first      reads of an input attachment before the load they name are all rewritten, in room
 *   inline-nested         a function of one block that calls one of several blocks splits its caller's block, and
 *                         the phi after the call names the block it is reached from
 *   inline-deep           a chain of calls as deep as the inlining takes uses no more stack than a shallow one
 *
 * usage: spirv-lower-host-test [CASE...]   Every case, or the named ones; one line per check, PASS or FAIL; the
 * status is 1 after a FAIL.
 * Nothing here is evidence about any GPU.
 */

#include "src/drivers/gpu/compiler/spirv.c"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The opcodes the built modules use. */
#define T_OP_NOP 0U
#define T_OP_CAPABILITY 17U
#define T_OP_MEMORY_MODEL 14U
#define T_OP_ENTRY_POINT 15U
#define T_OP_EXECUTION_MODE 16U
#define T_OP_DECORATE 71U
#define T_OP_TYPE_VOID 19U
#define T_OP_TYPE_BOOL 20U
#define T_OP_TYPE_INT 21U
#define T_OP_TYPE_FLOAT 22U
#define T_OP_TYPE_VECTOR 23U
#define T_OP_TYPE_IMAGE 25U
#define T_OP_TYPE_POINTER 32U
#define T_OP_TYPE_FUNCTION 33U
#define T_OP_CONSTANT_FALSE 42U
#define T_OP_CONSTANT 43U
#define T_OP_CONSTANT_COMPOSITE 44U
#define T_OP_FUNCTION 54U
#define T_OP_FUNCTION_END 56U
#define T_OP_FUNCTION_CALL 57U
#define T_OP_VARIABLE 59U
#define T_OP_LOAD 61U
#define T_OP_IMAGE_FETCH 95U
#define T_OP_IMAGE_TEXEL_POINTER 60U
#define T_OP_IMAGE_READ 98U
#define T_OP_ATOMIC_STORE 228U
#define T_OP_F_ADD 129U
#define T_OP_F_ORD_GREATER_THAN 186U
#define T_OP_PHI 245U
#define T_OP_SELECTION_MERGE 247U
#define T_OP_LABEL 248U
#define T_OP_BRANCH 249U
#define T_OP_BRANCH_CONDITIONAL 250U
#define T_OP_SWITCH 251U
#define T_OP_RETURN 253U
#define T_OP_RETURN_VALUE 254U

/* The most words a built module has. */
#define T_MAX_WORDS 4096U

/* The most blocks the check of a rewritten module's phis follows. */
#define T_MAX_BLOCKS 256U

/* A module being built: its words and their count. */
struct t_module {
	uint32_t word[T_MAX_WORDS];
	uint32_t count;
};

void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *pointer);
static void t_header(struct t_module *module, uint32_t bound);
static void t_op(struct t_module *module, uint32_t opcode, uint32_t operands, ...);
static void t_entry(struct t_module *module, uint32_t model, uint32_t function);
static uint32_t *t_copy(const struct t_module *module);
static int t_phis_follow_branches(const uint32_t *words, size_t count);
static int test_image_type_id(void);
static int test_image_variable_id(void);
static int test_image_redefined(void);
static int test_image_operand_id(void);
static int test_image_nop_end(void);
static int test_image_atomic_short(void);
static int test_input_read_first(void);
static void t_nested_module(struct t_module *module);
static int test_inline_nested(void);
static void t_chain_module(struct t_module *module, uint32_t depth);
static size_t t_chain_stack(uint32_t depth, int *error);
static int test_inline_deep(void);

/* The deepest stack address a kern_calloc() saw, for the stack a rewrite uses (0 when not measured). */
static uintptr_t t_stack_low;

void *
kern_malloc(
	size_t size)
{
	return malloc(size);
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	volatile char probe;
	uintptr_t at;

	/* Notes how deep the stack is where the rewrite allocates. */
	at = (uintptr_t)&probe;
	if (t_stack_low != 0U && at < t_stack_low)
		t_stack_low = at;
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* The cases, by name. */
static const struct {
	const char *name;
	int (*run)(void);
} t_cases[] = {
	{ "image-type-id", test_image_type_id },
	{ "image-variable-id", test_image_variable_id },
	{ "image-redefined", test_image_redefined },
	{ "image-operand-id", test_image_operand_id },
	{ "image-nop-end", test_image_nop_end },
	{ "image-atomic-short", test_image_atomic_short },
	{ "input-read-first", test_input_read_first },
	{ "inline-nested", test_inline_nested },
	{ "inline-deep", test_inline_deep },
};

int
main(
	int argc,
	char **argv)
{
	size_t index;
	int argument;
	int chosen;
	int failed;

	/* Each case in turn, or each named one. */
	failed = 0;
	for (index = 0U; index < sizeof(t_cases) / sizeof(t_cases[0]); index++) {
		chosen = argc < 2;
		for (argument = 1; argument < argc; argument++) {
			if (strcmp(argv[argument], t_cases[index].name) == 0)
				chosen = 1;
		}
		if (chosen != 0)
			failed |= t_cases[index].run();
	}

	/* Reports the cases. */
	if (failed != 0) {
		printf("FAIL spirv-lower-host-test\n");
		return 1;
	}
	printf("PASS spirv-lower-host-test\n");
	return 0;
}

/* Starts a module of SPIR-V 1.0 with a bound. */
static void
t_header(
	struct t_module *module,
	uint32_t bound)
{
	module->count = 0U;
	module->word[module->count++] = 0x07230203U;
	module->word[module->count++] = 0x00010000U;
	module->word[module->count++] = 0U;
	module->word[module->count++] = bound;
	module->word[module->count++] = 0U;
}

/* Appends one instruction of the given operand words. */
static void
t_op(
	struct t_module *module,
	uint32_t opcode,
	uint32_t operands,
	...)
{
	va_list list;
	uint32_t index;

	/* The opcode word, then the operands. */
	module->word[module->count++] = ((operands + 1U) << 16) | opcode;
	va_start(list, operands);
	for (index = 0U; index < operands; index++)
		module->word[module->count++] = va_arg(list, uint32_t);
	va_end(list);
}

/* Appends the capability, the memory model and an entry point named main of a model with its execution mode. */
static void
t_entry(
	struct t_module *module,
	uint32_t model,
	uint32_t function)
{
	/* "main" with its terminating zero, in two words. */
	t_op(module, T_OP_CAPABILITY, 1U, 1U);
	t_op(module, T_OP_MEMORY_MODEL, 2U, 0U, 1U);
	t_op(module, T_OP_ENTRY_POINT, 4U, model, function, 0x6e69616dU, 0U);
	if (model == 5U)
		t_op(module, T_OP_EXECUTION_MODE, 5U, function, 17U, 1U, 1U, 1U);
	else
		t_op(module, T_OP_EXECUTION_MODE, 2U, function, 7U);
}

/* Returns the module's words in an allocation of exactly their size, so that the sanitizer sees a read past them. */
static uint32_t *
t_copy(
	const struct t_module *module)
{
	uint32_t *words;

	words = malloc(module->count * sizeof(*words));
	if (words == NULL)
		return NULL;
	memcpy(words, module->word, module->count * sizeof(*words));
	return words;
}

/*
 * Checks that every phi of a module names, as each parent, a block whose
 * terminator branches to the phi's block.  Returns 0 when they all do.
 */
static int
t_phis_follow_branches(
	const uint32_t *words,
	size_t count)
{
	uint32_t label[T_MAX_BLOCKS];
	uint32_t target[T_MAX_BLOCKS][4];
	uint32_t targets[T_MAX_BLOCKS];
	uint32_t blocks;
	uint32_t block;
	uint32_t current;
	uint32_t opcode;
	uint32_t length;
	uint32_t offset;
	uint32_t index;
	uint32_t pair;
	int found;

	/* The blocks and where each one's terminator goes. */
	blocks = 0U;
	for (offset = 5U; offset < count; offset += length) {
		length = words[offset] >> 16;
		opcode = words[offset] & 0xFFFFU;
		if (length == 0U || offset + length > count)
			return 1;
		if (opcode == T_OP_LABEL && blocks < T_MAX_BLOCKS) {
			label[blocks] = words[offset + 1U];
			targets[blocks] = 0U;
			blocks++;
		}
		if (blocks == 0U)
			continue;
		block = blocks - 1U;
		if (opcode == T_OP_BRANCH) {
			target[block][0] = words[offset + 1U];
			targets[block] = 1U;
		}
		if (opcode == T_OP_BRANCH_CONDITIONAL) {
			target[block][0] = words[offset + 2U];
			target[block][1] = words[offset + 3U];
			targets[block] = 2U;
		}
		if (opcode == T_OP_SWITCH) {
			target[block][0] = words[offset + 2U];
			targets[block] = 1U;
			for (index = 4U; index < length && targets[block] < 4U; index += 2U)
				target[block][targets[block]++] = words[offset + index];
		}
	}

	/* Each phi's parents, against those terminators. */
	current = 0U;
	for (offset = 5U; offset < count; offset += length) {
		length = words[offset] >> 16;
		opcode = words[offset] & 0xFFFFU;
		if (opcode == T_OP_LABEL)
			current = words[offset + 1U];
		if (opcode != T_OP_PHI)
			continue;
		for (pair = 4U; pair + 1U <= length; pair += 2U) {
			found = 0;
			for (block = 0U; block < blocks; block++) {
				if (label[block] != words[offset + pair])
					continue;
				for (index = 0U; index < targets[block]; index++) {
					if (target[block][index] == current)
						found = 1;
				}
			}
			if (found == 0) {
				printf("  the phi %u of block %u names block %u, which does not branch to it\n",
				       words[offset + 2U], current, words[offset + pair]);
				return 1;
			}
		}
	}

	/* Succeeded: every phi follows the branches. */
	return 0;
}

/* An OpTypeImage whose result id is past the bound is refused as malformed. */
static int
test_image_type_id(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* OpTypeImage %0x00200000 %2 2D 0 0 0 2 Rgba8, in a module whose bound is 100. */
	t_header(&module, 100U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 0x00200000U, 2U, 1U, 0U, 0U, 0U, 2U, 4U);
	words = t_copy(&module);
	out = NULL;
	error = drv_gpu_spirv_lower_storage_images(words, module.count, &out, &out_count, NULL);
	free(out);
	free(words);
	if (error != EINVAL) {
		printf("FAIL image-type-id: the lowering gives %d\n", error);
		return 1;
	}
	printf("PASS image-type-id\n");
	return 0;
}

/* An OpVariable whose result id is past the bound is refused as malformed. */
static int
test_image_variable_id(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* A storage image type and its pointer, then OpVariable %0x00400000 of it. */
	t_header(&module, 100U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 10U, 2U, 1U, 0U, 0U, 0U, 2U, 4U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 11U, 0U, 10U);
	t_op(&module, T_OP_VARIABLE, 3U, 11U, 0x00400000U, 0U);
	words = t_copy(&module);
	out = NULL;
	error = drv_gpu_spirv_lower_storage_images(words, module.count, &out, &out_count, NULL);
	free(out);
	free(words);
	if (error != EINVAL) {
		printf("FAIL image-variable-id: the lowering gives %d\n", error);
		return 1;
	}
	printf("PASS image-variable-id\n");
	return 0;
}

/* A storage image type declared again as a shorter type is refused as malformed. */
static int
test_image_redefined(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* %10 is a storage image type, then OpTypeVoid %10; the variable of a pointer to %10 would read the void as the image. */
	t_header(&module, 100U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 34U, 0U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 33U, 0U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 10U, 2U, 1U, 0U, 0U, 0U, 2U, 4U);
	t_op(&module, T_OP_TYPE_VOID, 1U, 10U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 11U, 0U, 10U);
	t_op(&module, T_OP_VARIABLE, 3U, 11U, 12U, 0U);
	words = t_copy(&module);
	out = NULL;
	error = drv_gpu_spirv_lower_storage_images(words, module.count, &out, &out_count, NULL);
	free(out);
	free(words);
	if (error != EINVAL) {
		printf("FAIL image-redefined: the lowering gives %d\n", error);
		return 1;
	}
	printf("PASS image-redefined\n");
	return 0;
}

/* An OpImageRead whose coordinate id is past the bound is read without leaving the lowering's tables. */
static int
test_image_operand_id(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* A compute shader reading a storage image at the coordinate %0x7ffffff0. */
	t_header(&module, 40U);
	t_entry(&module, 5U, 20U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 34U, 0U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 33U, 0U);
	t_op(&module, T_OP_TYPE_VOID, 1U, 1U);
	t_op(&module, T_OP_TYPE_FUNCTION, 2U, 2U, 1U);
	t_op(&module, T_OP_TYPE_FLOAT, 2U, 3U, 32U);
	t_op(&module, T_OP_TYPE_VECTOR, 3U, 4U, 3U, 4U);
	t_op(&module, T_OP_TYPE_INT, 3U, 5U, 32U, 1U);
	t_op(&module, T_OP_TYPE_VECTOR, 3U, 6U, 5U, 2U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 10U, 3U, 1U, 0U, 0U, 0U, 2U, 4U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 11U, 0U, 10U);
	t_op(&module, T_OP_VARIABLE, 3U, 11U, 12U, 0U);
	t_op(&module, T_OP_FUNCTION, 4U, 1U, 20U, 0U, 2U);
	t_op(&module, T_OP_LABEL, 1U, 21U);
	t_op(&module, T_OP_LOAD, 3U, 10U, 22U, 12U);
	t_op(&module, T_OP_IMAGE_READ, 4U, 4U, 23U, 22U, 0x7ffffff0U);
	t_op(&module, T_OP_RETURN, 0U);
	t_op(&module, T_OP_FUNCTION_END, 0U);
	words = t_copy(&module);
	out = NULL;
	error = drv_gpu_spirv_lower_storage_images(words, module.count, &out, &out_count, NULL);
	free(out);
	free(words);

	/* Any answer but a crash (the sanitizer stops at the read past a table) passes. */
	printf("PASS image-operand-id (the lowering gives %d)\n", error);
	return 0;
}

/* A module of no function whose last instruction is one word is read without leaving it. */
static int
test_image_nop_end(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* A storage image of R32ui and its variable, then an OpNop of one word and no function. */
	t_header(&module, 40U);
	t_entry(&module, 5U, 20U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 34U, 0U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 33U, 0U);
	t_op(&module, T_OP_TYPE_INT, 3U, 5U, 32U, 0U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 10U, 5U, 1U, 0U, 0U, 0U, 2U, 33U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 11U, 0U, 10U);
	t_op(&module, T_OP_VARIABLE, 3U, 11U, 12U, 0U);
	t_op(&module, T_OP_NOP, 0U);
	words = t_copy(&module);
	out = NULL;
	error = drv_gpu_spirv_lower_storage_images(words, module.count, &out, &out_count, NULL);
	free(out);
	free(words);

	/* Any answer but a crash (the sanitizer stops at the read past the module) passes. */
	printf("PASS image-nop-end (the lowering gives %d)\n", error);
	return 0;
}

/* An OpAtomicStore of two words to a texel pointer, at the end of a module, is refused without leaving it. */
static int
test_image_atomic_short(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* A compute shader taking a texel pointer of an R32ui image, then an OpAtomicStore of only the pointer. */
	t_header(&module, 40U);
	t_entry(&module, 5U, 20U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 34U, 0U);
	t_op(&module, T_OP_DECORATE, 3U, 12U, 33U, 0U);
	t_op(&module, T_OP_TYPE_VOID, 1U, 1U);
	t_op(&module, T_OP_TYPE_FUNCTION, 2U, 2U, 1U);
	t_op(&module, T_OP_TYPE_INT, 3U, 5U, 32U, 0U);
	t_op(&module, T_OP_TYPE_INT, 3U, 6U, 32U, 1U);
	t_op(&module, T_OP_TYPE_VECTOR, 3U, 7U, 6U, 2U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 10U, 5U, 1U, 0U, 0U, 0U, 2U, 33U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 11U, 0U, 10U);
	t_op(&module, T_OP_VARIABLE, 3U, 11U, 12U, 0U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 13U, 11U, 5U);
	t_op(&module, T_OP_CONSTANT, 3U, 6U, 14U, 0U);
	t_op(&module, T_OP_CONSTANT_COMPOSITE, 4U, 7U, 15U, 14U, 14U);
	t_op(&module, T_OP_CONSTANT, 3U, 5U, 16U, 0U);
	t_op(&module, T_OP_FUNCTION, 4U, 1U, 20U, 0U, 2U);
	t_op(&module, T_OP_LABEL, 1U, 21U);
	t_op(&module, T_OP_IMAGE_TEXEL_POINTER, 5U, 13U, 22U, 12U, 15U, 16U);
	t_op(&module, T_OP_ATOMIC_STORE, 1U, 22U);
	words = t_copy(&module);
	out = NULL;
	error = drv_gpu_spirv_lower_storage_images(words, module.count, &out, &out_count, NULL);
	free(out);
	free(words);
	if (error != EINVAL) {
		printf("FAIL image-atomic-short: the lowering gives %d\n", error);
		return 1;
	}
	printf("PASS image-atomic-short\n");
	return 0;
}

/* Reads of an input attachment before the load they name are all rewritten, in the room the rewrite takes. */
static int
test_input_read_first(void)
{
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	uint32_t offset;
	uint32_t length;
	uint32_t opcode;
	uint32_t reads;
	uint32_t fetches;
	uint32_t index;
	int error;

	/* A fragment shader whose eight subpassLoads come before the load of the attachment they read. */
	t_header(&module, 30U);
	t_op(&module, T_OP_CAPABILITY, 1U, 1U);
	t_op(&module, T_OP_CAPABILITY, 1U, 40U);
	t_op(&module, T_OP_MEMORY_MODEL, 2U, 0U, 1U);
	t_op(&module, T_OP_ENTRY_POINT, 4U, 4U, 3U, 0x6e69616dU, 0U);
	t_op(&module, T_OP_EXECUTION_MODE, 2U, 3U, 7U);
	t_op(&module, T_OP_TYPE_VOID, 1U, 1U);
	t_op(&module, T_OP_TYPE_FUNCTION, 2U, 2U, 1U);
	t_op(&module, T_OP_TYPE_FLOAT, 2U, 4U, 32U);
	t_op(&module, T_OP_TYPE_VECTOR, 3U, 5U, 4U, 4U);
	t_op(&module, T_OP_TYPE_INT, 3U, 6U, 32U, 1U);
	t_op(&module, T_OP_TYPE_VECTOR, 3U, 7U, 6U, 2U);
	t_op(&module, T_OP_TYPE_IMAGE, 8U, 8U, 4U, 6U, 0U, 0U, 0U, 2U, 0U);
	t_op(&module, T_OP_TYPE_POINTER, 3U, 9U, 0U, 8U);
	t_op(&module, T_OP_VARIABLE, 3U, 9U, 10U, 0U);
	t_op(&module, T_OP_CONSTANT, 3U, 6U, 13U, 0U);
	t_op(&module, T_OP_CONSTANT_COMPOSITE, 4U, 7U, 14U, 13U, 13U);
	t_op(&module, T_OP_FUNCTION, 4U, 1U, 3U, 0U, 2U);
	t_op(&module, T_OP_LABEL, 1U, 11U);
	for (index = 0U; index < 8U; index++)
		t_op(&module, T_OP_IMAGE_READ, 4U, 5U, 15U + index, 12U, 14U);
	t_op(&module, T_OP_LOAD, 3U, 8U, 12U, 10U);
	t_op(&module, T_OP_RETURN, 0U);
	t_op(&module, T_OP_FUNCTION_END, 0U);
	words = t_copy(&module);
	out = NULL;
	out_count = 0U;
	error = drv_gpu_spirv_lower_input_attachments(words, module.count, &out, &out_count, NULL);
	free(words);
	if (error != 0 || out == NULL) {
		printf("FAIL input-read-first: the rewrite gives %d\n", error);
		free(out);
		return 1;
	}

	/* Every read is a fetch now, and every result is below the rewritten bound. */
	reads = 0U;
	fetches = 0U;
	for (offset = 5U; offset < out_count; offset += length) {
		length = out[offset] >> 16;
		opcode = out[offset] & 0xFFFFU;
		if (length == 0U || offset + length > out_count)
			break;
		if (opcode == T_OP_IMAGE_READ)
			reads++;
		if (opcode == T_OP_IMAGE_FETCH)
			fetches++;
		if (opcode == T_OP_IMAGE_FETCH && out[offset + 2U] >= out[3]) {
			printf("FAIL input-read-first: the fetch %u is past the bound %u\n", out[offset + 2U], out[3]);
			free(out);
			return 1;
		}
	}
	free(out);
	if (reads != 0U || fetches != 8U) {
		printf("FAIL input-read-first: %u reads left and %u fetches\n", reads, fetches);
		return 1;
	}
	printf("PASS input-read-first\n");
	return 0;
}

/*
 * Builds main, which calls g (one block) on one side of a selection whose
 * merge block has a phi; g calls h, of three blocks.
 */
static void
t_nested_module(
	struct t_module *module)
{
	/* The types and constants. */
	t_header(module, 50U);
	t_entry(module, 5U, 10U);
	t_op(module, T_OP_TYPE_VOID, 1U, 1U);
	t_op(module, T_OP_TYPE_FUNCTION, 2U, 2U, 1U);
	t_op(module, T_OP_TYPE_BOOL, 1U, 3U);
	t_op(module, T_OP_TYPE_FLOAT, 2U, 4U, 32U);
	t_op(module, T_OP_TYPE_FUNCTION, 2U, 5U, 4U);
	t_op(module, T_OP_CONSTANT, 3U, 4U, 6U, 0x3f000000U);
	t_op(module, T_OP_CONSTANT_FALSE, 2U, 3U, 7U);

	/* main: c = 0.5 > 0.5 && g() > 0.5. */
	t_op(module, T_OP_FUNCTION, 4U, 1U, 10U, 0U, 2U);
	t_op(module, T_OP_LABEL, 1U, 11U);
	t_op(module, T_OP_F_ORD_GREATER_THAN, 4U, 3U, 20U, 6U, 6U);
	t_op(module, T_OP_SELECTION_MERGE, 2U, 13U, 0U);
	t_op(module, T_OP_BRANCH_CONDITIONAL, 3U, 20U, 12U, 13U);
	t_op(module, T_OP_LABEL, 1U, 12U);
	t_op(module, T_OP_FUNCTION_CALL, 3U, 4U, 21U, 30U);
	t_op(module, T_OP_F_ORD_GREATER_THAN, 4U, 3U, 22U, 21U, 6U);
	t_op(module, T_OP_BRANCH, 1U, 13U);
	t_op(module, T_OP_LABEL, 1U, 13U);
	t_op(module, T_OP_PHI, 6U, 3U, 23U, 7U, 11U, 22U, 12U);
	t_op(module, T_OP_RETURN, 0U);
	t_op(module, T_OP_FUNCTION_END, 0U);

	/* g: h() + 0.5, in one block. */
	t_op(module, T_OP_FUNCTION, 4U, 4U, 30U, 0U, 5U);
	t_op(module, T_OP_LABEL, 1U, 31U);
	t_op(module, T_OP_FUNCTION_CALL, 3U, 4U, 32U, 40U);
	t_op(module, T_OP_F_ADD, 4U, 4U, 33U, 32U, 6U);
	t_op(module, T_OP_RETURN_VALUE, 1U, 33U);
	t_op(module, T_OP_FUNCTION_END, 0U);

	/* h: a selection of three blocks, returning once at its end. */
	t_op(module, T_OP_FUNCTION, 4U, 4U, 40U, 0U, 5U);
	t_op(module, T_OP_LABEL, 1U, 41U);
	t_op(module, T_OP_F_ORD_GREATER_THAN, 4U, 3U, 42U, 6U, 6U);
	t_op(module, T_OP_SELECTION_MERGE, 2U, 44U, 0U);
	t_op(module, T_OP_BRANCH_CONDITIONAL, 3U, 42U, 43U, 44U);
	t_op(module, T_OP_LABEL, 1U, 43U);
	t_op(module, T_OP_BRANCH, 1U, 44U);
	t_op(module, T_OP_LABEL, 1U, 44U);
	t_op(module, T_OP_F_ADD, 4U, 4U, 45U, 6U, 6U);
	t_op(module, T_OP_RETURN_VALUE, 1U, 45U);
	t_op(module, T_OP_FUNCTION_END, 0U);
}

/* A function of one block that calls one of several blocks splits its caller's block like that one. */
static int
test_inline_nested(void)
{
	struct drv_gpu_compile_diagnostic diagnostic;
	struct t_module module;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	int error;

	/* The rewritten module's phi must name the block that branches to the merge block. */
	t_nested_module(&module);
	words = t_copy(&module);
	out = NULL;
	out_count = 0U;
	kern_memset(&diagnostic, 0, sizeof(diagnostic));
	error = drv_gpu_spirv_inline(words, module.count, &out, &out_count, &diagnostic);
	free(words);
	if (error != 0 || out == NULL) {
		printf("FAIL inline-nested: the inlining gives %d (%s)\n", error, diagnostic.reason != NULL ? diagnostic.reason : "");
		free(out);
		return 1;
	}
	error = t_phis_follow_branches(out, out_count);
	free(out);
	if (error != 0) {
		printf("FAIL inline-nested: a phi names a block that does not branch to it\n");
		return 1;
	}
	printf("PASS inline-nested\n");
	return 0;
}

/* Builds main calling f1, f1 calling f2, and so on to f(depth), each of one block. */
static void
t_chain_module(
	struct t_module *module,
	uint32_t depth)
{
	uint32_t level;
	uint32_t function;

	/* The types. */
	t_header(module, 1000U);
	t_entry(module, 5U, 100U);
	t_op(module, T_OP_TYPE_VOID, 1U, 1U);
	t_op(module, T_OP_TYPE_FUNCTION, 2U, 2U, 1U);

	/* Function 100 + 4 * level calls the next level's, the last calls none. */
	for (level = 0U; level <= depth; level++) {
		function = 100U + 4U * level;
		t_op(module, T_OP_FUNCTION, 4U, 1U, function, 0U, 2U);
		t_op(module, T_OP_LABEL, 1U, function + 1U);
		if (level < depth)
			t_op(module, T_OP_FUNCTION_CALL, 3U, 1U, function + 2U, function + 4U);
		t_op(module, T_OP_RETURN, 0U);
		t_op(module, T_OP_FUNCTION_END, 0U);
	}
}

/* Inlines a chain of calls of a depth; returns the stack the inlining used below this function. */
static size_t
t_chain_stack(
	uint32_t depth,
	int *error)
{
	static struct t_module module;
	volatile char probe;
	uint32_t *words;
	uint32_t *out;
	size_t out_count;
	uintptr_t top;

	/* The stack below this frame, as kern_calloc() sees it. */
	t_chain_module(&module, depth);
	words = t_copy(&module);
	out = NULL;
	top = (uintptr_t)&probe;
	t_stack_low = top;
	*error = drv_gpu_spirv_inline(words, module.count, &out, &out_count, NULL);
	free(words);
	free(out);
	if (*error == 0 && out == NULL)
		*error = -1;
	return top - t_stack_low;
}

/* A chain of calls as deep as the inlining takes uses no more stack than a shallow one. */
static int
test_inline_deep(void)
{
	size_t shallow;
	size_t deep;
	int error;

	/* Two levels, then the 63 the most functions allow under main. */
	shallow = t_chain_stack(2U, &error);
	if (error != 0) {
		printf("FAIL inline-deep: the shallow chain gives %d\n", error);
		return 1;
	}
	deep = t_chain_stack(INLINE_MAX_FUNCTIONS - 1U, &error);
	t_stack_low = 0U;
	if (error != 0) {
		printf("FAIL inline-deep: the deep chain gives %d\n", error);
		return 1;
	}
	if (deep > shallow + 1024U) {
		printf("FAIL inline-deep: %zu bytes of stack for 63 levels, %zu for 2\n", deep, shallow);
		return 1;
	}
	printf("PASS inline-deep (%zu bytes of stack for 63 levels, %zu for 2)\n", deep, shallow);
	return 0;
}
