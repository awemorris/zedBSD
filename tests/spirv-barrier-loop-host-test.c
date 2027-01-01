/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the SPIR-V parser's workgroup barriers in loops
 * (src/drivers/gpu/compiler/spirv.c and spirv-barrier.inc): the modules of
 * tests/spirv-barrier-loop/ are parsed, and each accepted one is run as a
 * workgroup of 64 invocations split into threads of every width the
 * hardware has.  A thread runs until its next BARRIER; the test fails when
 * some threads of the group finish while others still wait at one, which is
 * a hang of the hardware.  The words the group leaves in its storage buffer
 * are compared with the same computation written directly in C.  A module
 * the parser must refuse is checked for the refusal it reports, and every
 * allocation of every parse is failed once.
 *
 * usage: spirv-barrier-loop-host-test MODULE.spv...
 * Nothing here is evidence about any GPU.
 */

#include "src/drivers/gpu/compiler/spirv.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The invocations of the workgroup every module here declares. */
#define T_GROUP 64U

/* The workgroups each accepted module runs as: the numbers 0 and 1 along x. */
#define T_GROUPS 2U

/* The words of the workgroup's memory, and of each storage buffer. */
#define T_SHARED_WORDS 1024U
#define T_BUFFER_WORDS 64U

/* The instructions one run may execute before it is taken for endless. */
#define T_STEP_LIMIT 20000000ULL

/* The loops a thread may be inside at once. */
#define T_DEPTH 16U

/* The longest one parse may take, in seconds. */
#define T_PARSE_SECONDS 2.0

/* The words of a module the test reads. */
#define T_MODULE_WORDS (1U << 18)

/* The refusal the parser gives a barrier it cannot prove is reached alike. */
#define T_REASON "workgroup barrier in a loop not every invocation enters"

/* How one stretch of a thread's run ended. */
enum t_stretch {
	T_FINISHED,
	T_WAITING,
	T_BROKEN
};

/* Header of every block the counting allocator hands out. */
struct t_header {
	size_t size;
	size_t pad;
};

/* One thread of the group: its lanes, the loops it is in and their values. */
struct t_thread {
	uint32_t pc;
	uint32_t depth;
	uint32_t first;
	uint32_t width;
	int finished;
	uint32_t begin[T_DEPTH];
	uint8_t running[T_DEPTH + 1U][T_GROUP];
	uint32_t *values;
};

/* The memory a workgroup sees: its two storage buffers, its uniform block and its shared memory. */
struct t_memory {
	uint32_t out[T_BUFFER_WORDS];
	uint32_t in[T_BUFFER_WORDS];
	uint32_t uniform[3];
	uint32_t shared[T_SHARED_WORDS];
	uint32_t group;
};

/* One module of the test: its name, and what it leaves in its buffer (NULL when the parser must refuse it). */
struct t_module {
	const char *name;
	void (*expected)(uint32_t group, uint32_t *out);
};

/* The bytes and allocations the parser holds and made, and the allocation that fails (0: none). */
static size_t t_live_bytes;
static unsigned long t_allocations;
static unsigned long t_fail_at;

/* The instructions the current run has executed. */
static unsigned long long t_steps;

void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *pointer);

static uint32_t t_initial(uint32_t index);
static void t_rotate_add(uint32_t *shared, const uint32_t *add, uint32_t offset);
static void t_fill(uint32_t *add, uint32_t value);
static void t_identity(uint32_t *shared);
static void expected_bitonic(uint32_t group, uint32_t *out);
static void expected_three(uint32_t group, uint32_t *out);
static void expected_if_uniform(uint32_t group, uint32_t *out);
static void expected_if_false(uint32_t group, uint32_t *out);
static void expected_zero_inner(uint32_t group, uint32_t *out);
static void expected_group(uint32_t group, uint32_t *out);
static void expected_inner_varying(uint32_t group, uint32_t *out);
static void expected_break_uniform(uint32_t group, uint32_t *out);
static void expected_budget(uint32_t group, uint32_t *out);
static void expected_dowhile(uint32_t group, uint32_t *out);
static void expected_length(uint32_t group, uint32_t *out);
static void expected_frame(uint32_t group, uint32_t *out);
static void expected_frame_in_loop(uint32_t group, uint32_t *out);
static void expected_call_early_return(uint32_t group, uint32_t *out);
static void expected_single(uint32_t group, uint32_t *out);
static void expected_own_in_if(uint32_t group, uint32_t *out);
static int t_lane(const struct drv_gpu_shader_ir *ir, const struct drv_gpu_shader_ir_inst *inst, struct t_thread *thread, struct t_memory *memory, uint32_t lane);
static enum t_stretch t_stretch_run(const struct drv_gpu_shader_ir *ir, struct t_thread *thread, struct t_memory *memory);
static const char *t_run(const struct drv_gpu_shader_ir *ir, uint32_t width, uint32_t group, uint32_t *out);
static int t_parse(const uint32_t *words, size_t count, struct drv_gpu_shader_ir **ir, struct drv_gpu_compile_diagnostic *diagnostic);
static int t_check_loop_values(const struct t_module *module, const struct drv_gpu_shader_ir *ir);
static int t_check_accepted(const struct t_module *module, const struct drv_gpu_shader_ir *ir);
static int t_check_refused(const uint32_t *words, size_t count, const struct drv_gpu_compile_diagnostic *diagnostic);
static int t_check_allocations(const struct t_module *module, const uint32_t *words, size_t count);
static int t_check_module(const struct t_module *module, const char *path);
static const struct t_module *t_find(const char *path, unsigned char *seen);

/* Every module of tests/spirv-barrier-loop/. */
static const struct t_module t_modules[] = {
	{ "bitonic", expected_bitonic },
	{ "bitonic_ubo", expected_bitonic },
	{ "three", expected_three },
	{ "if_uniform", expected_if_uniform },
	{ "if_false", expected_if_false },
	{ "zero_inner", expected_zero_inner },
	{ "group", expected_group },
	{ "inner_varying", expected_inner_varying },
	{ "break_uniform", expected_break_uniform },
	{ "budget", expected_budget },
	{ "dowhile", expected_dowhile },
	{ "length", expected_length },
	{ "frame", expected_frame },
	{ "frame_in_loop", expected_frame_in_loop },
	{ "call_early_return", expected_call_early_return },
	{ "OK_single_varying_today", expected_single },
	{ "own_in_if", expected_own_in_if },
	{ "NO_loopbar", NULL },
	{ "NO_inner_varying_trip", NULL },
	{ "NO_outer_varying", NULL },
	{ "NO_shared_flag", NULL },
	{ "NO_shift_chain", NULL },
	{ "NO_long_chain", NULL },
	{ "NO_storage_bound", NULL },
	{ "NO_varying_through", NULL },
	{ "NO_dowhile_false", NULL },
	{ "numgroups", NULL },
	{ "varying_continue_after", NULL }
};

#define T_MODULES (sizeof(t_modules) / sizeof(t_modules[0]))

/* The parser's allocator, counting what it holds and failing the allocation asked for. */
void *
kern_malloc(
	size_t size)
{
	struct t_header *header;

	/* Fails the one allocation the test asks to fail. */
	t_allocations++;
	if (t_allocations == t_fail_at)
		return NULL;

	/* Allocates the block with its size in front of it. */
	header = malloc(size + sizeof(*header));
	if (header == NULL)
		return NULL;
	header->size = size;
	t_live_bytes += size;

	/* Succeeded: the block after its header. */
	return header + 1;
}

/* The parser's zeroed allocation. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	/* Refuses a size that does not fit. */
	if (size != 0U && count > (size_t)-1 / size)
		return NULL;

	/* Allocates and zeroes the block. */
	pointer = kern_malloc(count * size);
	if (pointer == NULL)
		return NULL;
	memset(pointer, 0, count * size);

	/* Succeeded: the zeroed block. */
	return pointer;
}

/* The parser's release, which stops counting the block. */
void
kern_free(
	void *pointer)
{
	struct t_header *header;

	/* Nothing to release. */
	if (pointer == NULL)
		return;

	/* Releases the block. */
	header = (struct t_header *)pointer - 1;
	t_live_bytes -= header->size;
	free(header);
}

/* Runs every module named on the command line, and requires every module of the table among them. */
int
main(
	int argc,
	char **argv)
{
	const struct t_module *module;
	unsigned char seen[T_MODULES];
	size_t index;
	int failed;
	int argument;
	int result;

	memset(seen, 0, sizeof(seen));
	failed = 0;

	/* Checks each module given. */
	for (argument = 1; argument < argc; argument++) {
		module = t_find(argv[argument], seen);
		if (module == NULL) {
			printf("%s: FAIL not in the table\n", argv[argument]);
			failed = 1;
			continue;
		}
		result = t_check_module(module, argv[argument]);
		if (result != 0)
			failed = 1;
	}

	/* A module of the table that was not given is a failure too. */
	for (index = 0; index < T_MODULES; index++) {
		if (seen[index] == 0U) {
			printf("%s: FAIL not given\n", t_modules[index].name);
			failed = 1;
		}
	}

	/* Reports whether every check passed. */
	return failed;
}

/* The word a module's storage buffer holds before it runs. */
static uint32_t
t_initial(
	uint32_t index)
{
	uint32_t word;

	word = (index * 2654435761U) >> 20;

	/* The initial word of the output buffer. */
	return word;
}

/* One step of every module here: each invocation takes the word at `offset` past its own and adds its own term. */
static void
t_rotate_add(
	uint32_t *shared,
	const uint32_t *add,
	uint32_t offset)
{
	uint32_t next[T_GROUP];
	uint32_t index;

	/* Reads every word before any is written, as the barriers order it. */
	for (index = 0U; index < T_GROUP; index++)
		next[index] = shared[(index + offset) % T_GROUP] + add[index];
	memcpy(shared, next, sizeof(next));
}

/* Gives every invocation the same term. */
static void
t_fill(
	uint32_t *add,
	uint32_t value)
{
	uint32_t index;

	/* Writes the term of each invocation. */
	for (index = 0U; index < T_GROUP; index++)
		add[index] = value;
}

/* Starts the shared words as each invocation's own number. */
static void
t_identity(
	uint32_t *shared)
{
	uint32_t index;

	/* Writes each invocation's number to its word. */
	for (index = 0U; index < T_GROUP; index++)
		shared[index] = index;
}

/* The bitonic sorts leave the initial words in ascending order. */
static void
expected_bitonic(
	uint32_t group,
	uint32_t *out)
{
	uint32_t index;
	uint32_t place;
	uint32_t word;

	(void)group;

	/* Inserts each initial word into its place among the ones before. */
	for (index = 0U; index < T_GROUP; index++) {
		word = t_initial(index);
		for (place = index; place > 0U && out[place - 1U] > word; place--)
			out[place] = out[place - 1U];
		out[place] = word;
	}
}

/* Three nested loops: the offset follows the innermost counter, the term the outer two. */
static void
expected_three(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;
	uint32_t b;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the loops as the shader does, the inner bound being the uniform's 2. */
	for (a = 0U; a < 3U; a++) {
		for (b = 0U; b <= a; b++) {
			for (c = 0U; c < 2U; c++) {
				t_fill(add, a * b);
				t_rotate_add(out, add, 1U + c);
			}
		}
	}
}

/* Four passes inside the condition, which the uniform's 2 makes true. */
static void
expected_if_uniform(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t k;

	(void)group;

	t_identity(out);

	/* Runs the four passes. */
	for (k = 0U; k < 4U; k++) {
		t_fill(add, k);
		t_rotate_add(out, add, 1U);
	}
}

/* The condition is false for every invocation: the words stay as they began. */
static void
expected_if_false(
	uint32_t group,
	uint32_t *out)
{
	(void)group;

	t_identity(out);
}

/* The inner loop runs no pass, the uniform's z being 0. */
static void
expected_zero_inner(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;

	(void)group;

	t_identity(out);

	/* Runs the outer loop's three passes. */
	for (a = 0U; a < 3U; a++) {
		t_fill(add, a);
		t_rotate_add(out, add, 1U);
	}
}

/* The outer loop runs once more for an odd workgroup. */
static void
expected_group(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;
	uint32_t c;

	t_identity(out);

	/* Runs the loops with the workgroup's own outer bound. */
	for (a = 0U; a <= (group & 1U); a++) {
		for (c = 0U; c < 3U; c++) {
			t_fill(add, a);
			t_rotate_add(out, add, 1U);
		}
	}
}

/* Each invocation adds the sum of the numbers below the low three bits of its own. */
static void
expected_inner_varying(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t index;
	uint32_t count;
	uint32_t x;
	uint32_t a;
	uint32_t c;

	(void)group;

	/* Sums each invocation's own term. */
	for (index = 0U; index < T_GROUP; index++) {
		count = index & 7U;
		add[index] = 0U;
		for (x = 0U; x < count; x++)
			add[index] += x;
	}

	t_identity(out);

	/* Runs the nine passes. */
	for (a = 0U; a < 3U; a++) {
		for (c = 0U; c < 3U; c++)
			t_rotate_add(out, add, 1U);
	}
}

/* The break at the uniform's 2 ends each inner loop, the continue skips the passes past the third. */
static void
expected_break_uniform(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the loops with their break and continue. */
	for (a = 0U; a < 9U; a++) {
		for (c = 0U; c < 9U; c++) {
			if (c == 2U)
				break;
			if (a > 2U)
				continue;
			t_fill(add, c);
			t_rotate_add(out, add, 1U);
		}
	}
}

/* The budgets never run out: three passes of three. */
static void
expected_budget(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the nine passes. */
	for (a = 0U; a < 3U; a++) {
		for (c = 0U; c < 3U; c++) {
			t_fill(add, c);
			t_rotate_add(out, add, 1U);
		}
	}
}

/* Three passes of the outer do-while, the uniform's 2 of the inner. */
static void
expected_dowhile(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the six passes. */
	for (a = 0U; a < 3U; a++) {
		for (c = 0U; c < 2U; c++) {
			t_fill(add, c);
			t_rotate_add(out, add, 1U);
		}
	}
}

/* The buffer's 64 words give the inner loop two passes. */
static void
expected_length(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t a;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the four passes. */
	for (a = 0U; a < 2U; a++) {
		for (c = 0U; c * 32U < T_BUFFER_WORDS; c++) {
			t_fill(add, c);
			t_rotate_add(out, add, 1U);
		}
	}
}

/* Six passes, then a term each invocation chose by its own number. */
static void
expected_frame(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t index;
	uint32_t a;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the six passes. */
	for (a = 0U; a < 3U; a++) {
		for (c = 0U; c < 2U; c++) {
			t_fill(add, c);
			t_rotate_add(out, add, 1U);
		}
	}

	/* The break taken gives each invocation 1 past the third, 2 up to it. */
	for (index = 0U; index < T_GROUP; index++) {
		if (index > 3U) {
			out[index] += 1U;
		} else {
			out[index] += 2U;
		}
	}
}

/* Three passes, each adding the term of the break taken. */
static void
expected_frame_in_loop(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t index;
	uint32_t a;

	(void)group;

	t_identity(out);

	/* Runs the three passes. */
	for (a = 0U; a < 3U; a++) {
		t_fill(add, a);
		t_rotate_add(out, add, 1U);
	}

	/* Every pass added 1 past the third invocation, 2 up to it. */
	for (index = 0U; index < T_GROUP; index++) {
		if (index > 3U) {
			out[index] += 3U;
		} else {
			out[index] += 6U;
		}
	}
}

/* Six calls, each returning 1 past the third invocation and 2 up to it. */
static void
expected_call_early_return(
	uint32_t group,
	uint32_t *out)
{
	uint32_t add[T_GROUP];
	uint32_t index;
	uint32_t a;
	uint32_t c;

	(void)group;

	t_identity(out);

	/* Runs the six calls' steps. */
	for (a = 0U; a < 3U; a++) {
		for (c = 0U; c < 2U; c++) {
			t_fill(add, a);
			t_rotate_add(out, add, 1U);
		}
	}

	/* Adds what the six calls returned. */
	for (index = 0U; index < T_GROUP; index++) {
		if (index > 3U) {
			out[index] += 6U;
		} else {
			out[index] += 12U;
		}
	}
}

/* The read-only buffer holds 3: each invocation adds 1 three times. */
static void
expected_single(
	uint32_t group,
	uint32_t *out)
{
	uint32_t index;

	(void)group;

	/* Each word is the invocation's number plus three. */
	for (index = 0U; index < T_GROUP; index++)
		out[index] = index + 3U;
}

/* Three of four invocations run the loop, each leaving it at the low three bits of its number. */
static void
expected_own_in_if(
	uint32_t group,
	uint32_t *out)
{
	uint32_t index;
	uint32_t sum;
	uint32_t last;
	uint32_t own;
	uint32_t i;
	uint32_t p;

	(void)group;

	/* The shader's statements for each invocation by itself. */
	for (index = 0U; index < T_GROUP; index++) {
		sum = 1U;
		last = 2U;
		if ((index & 3U) != 1U) {
			for (i = 0U; i < 6U && i != (index & 7U); i++) {
				own = index * 3U + i;
				for (p = 0U; p < index >> 4; p++)
					sum += own * 2U + p;
				last = own + sum;
			}
			sum += last;
		}
		out[index] = sum * 5U + last;
	}
}

/* Runs one instruction for one lane of a thread; fails on an operation these modules should not have. */
static int
t_lane(
	const struct drv_gpu_shader_ir *ir,
	const struct drv_gpu_shader_ir_inst *inst,
	struct t_thread *thread,
	struct t_memory *memory,
	uint32_t lane)
{
	uint32_t *v;
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t result;
	uint32_t binding;
	uint32_t *buffer;
	int writes;

	v = thread->values + (size_t)lane * ir->value_count;
	a = 0U;
	b = 0U;
	c = 0U;
	result = 0U;
	writes = 1;

	/* Reads the sources that name a value. */
	if (inst->src[0] < ir->value_count)
		a = v[inst->src[0]];
	if (inst->src[1] < ir->value_count)
		b = v[inst->src[1]];
	if (inst->src[2] < ir->value_count)
		c = v[inst->src[2]];

	/* Computes the lane's result, or does its memory access. */
	switch (inst->op) {
	case DRV_GPU_IR_NOP:
	case DRV_GPU_IR_SKIP_BEGIN:
	case DRV_GPU_IR_SKIP_END:
	case DRV_GPU_IR_FENCE:
		writes = 0;
		break;
	case DRV_GPU_IR_CONST:
	case DRV_GPU_IR_ICONST:
	case DRV_GPU_IR_BOOL:
		result = inst->immediate;
		break;
	case DRV_GPU_IR_LOAD_UBO:
		if (inst->immediate / 4U >= 3U)
			return 1;
		result = memory->uniform[inst->immediate / 4U];
		break;
	case DRV_GPU_IR_STORAGE_SIZE:
		result = T_BUFFER_WORDS * 4U;
		break;
	case DRV_GPU_IR_LOAD_SYSTEM:
		if (inst->component == DRV_GPU_IR_SYSTEM_LOCAL_ID_X ||
		    inst->component == DRV_GPU_IR_SYSTEM_LOCAL_INDEX) {
			result = thread->first + lane;
		} else if (inst->component == DRV_GPU_IR_SYSTEM_GROUP_ID_X) {
			result = memory->group;
		}
		break;
	case DRV_GPU_IR_LOAD_STORAGE:
	case DRV_GPU_IR_STORE_STORAGE:
		/* A predicated access that this lane does not run touches nothing. */
		if (inst->component == 1U) {
			if (inst->op == DRV_GPU_IR_LOAD_STORAGE && b == 0U) {
				writes = 0;
				break;
			}
			if (inst->op == DRV_GPU_IR_STORE_STORAGE && c == 0U) {
				writes = 0;
				break;
			}
		}
		binding = ir->uniforms[inst->location].binding;
		buffer = memory->out;
		if (binding == 2U)
			buffer = memory->in;
		if (a / 4U >= T_BUFFER_WORDS)
			return 1;
		if (inst->op == DRV_GPU_IR_LOAD_STORAGE) {
			result = buffer[a / 4U];
		} else {
			buffer[a / 4U] = b;
			writes = 0;
		}
		break;
	case DRV_GPU_IR_LOAD_SHARED:
		if (inst->component == 1U && b == 0U) {
			writes = 0;
			break;
		}
		if (a / 4U >= T_SHARED_WORDS)
			return 1;
		result = memory->shared[a / 4U];
		break;
	case DRV_GPU_IR_STORE_SHARED:
		writes = 0;
		if (inst->component == 1U && c == 0U)
			break;
		if (a / 4U >= T_SHARED_WORDS)
			return 1;
		memory->shared[a / 4U] = b;
		break;
	case DRV_GPU_IR_MOVE:
		result = a;
		break;
	case DRV_GPU_IR_SELECT:
		result = c;
		if (a != 0U)
			result = b;
		break;
	case DRV_GPU_IR_AND:
	case DRV_GPU_IR_IAND:
		result = a & b;
		break;
	case DRV_GPU_IR_OR:
	case DRV_GPU_IR_IOR:
		result = a | b;
		break;
	case DRV_GPU_IR_IXOR:
		result = a ^ b;
		break;
	case DRV_GPU_IR_NOT:
	case DRV_GPU_IR_INOT:
		result = ~a;
		break;
	case DRV_GPU_IR_IADD:
		result = a + b;
		break;
	case DRV_GPU_IR_ISUB:
		result = a - b;
		break;
	case DRV_GPU_IR_IMUL:
		result = a * b;
		break;
	case DRV_GPU_IR_INEG:
		result = 0U - a;
		break;
	case DRV_GPU_IR_UDIV:
		if (b != 0U)
			result = a / b;
		break;
	case DRV_GPU_IR_UMOD:
		if (b != 0U)
			result = a % b;
		break;
	case DRV_GPU_IR_SHL:
		result = a << (b & 31U);
		break;
	case DRV_GPU_IR_SHR:
		result = a >> (b & 31U);
		break;
	case DRV_GPU_IR_ASR:
		result = (uint32_t)((int32_t)a >> (b & 31U));
		break;
	case DRV_GPU_IR_ILT:
		if ((int32_t)a < (int32_t)b)
			result = ~0U;
		break;
	case DRV_GPU_IR_IGE:
		if ((int32_t)a >= (int32_t)b)
			result = ~0U;
		break;
	case DRV_GPU_IR_ULT:
		if (a < b)
			result = ~0U;
		break;
	case DRV_GPU_IR_UGE:
		if (a >= b)
			result = ~0U;
		break;
	case DRV_GPU_IR_IEQ:
		if (a == b)
			result = ~0U;
		break;
	case DRV_GPU_IR_INE:
		if (a != b)
			result = ~0U;
		break;
	default:
		printf("operation %d is not run by the test\n", (int)inst->op);
		return 1;
	}

	/* Publishes the result. */
	if (writes != 0)
		v[inst->dst] = result;

	/* Succeeded: the lane ran the instruction. */
	return 0;
}

/* Runs a thread until it waits at a barrier or finishes. */
static enum t_stretch
t_stretch_run(
	const struct drv_gpu_shader_ir *ir,
	struct t_thread *thread,
	struct t_memory *memory)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t lane;
	int again;
	int failed;

	/* Executes instruction by instruction, all running lanes at once. */
	while (thread->pc < ir->instruction_count) {
		inst = &ir->instructions[thread->pc];
		t_steps++;
		if (t_steps > T_STEP_LIMIT)
			return T_BROKEN;

		/* The thread stops at a barrier until the others reach one. */
		if (inst->op == DRV_GPU_IR_BARRIER) {
			thread->pc++;
			return T_WAITING;
		}

		/* A loop starts with the lanes that enter it. */
		if (inst->op == DRV_GPU_IR_LOOP_BEGIN) {
			if (thread->depth >= T_DEPTH)
				return T_BROKEN;
			thread->begin[thread->depth] = thread->pc;
			memcpy(thread->running[thread->depth + 1U], thread->running[thread->depth], T_GROUP);
			thread->depth++;
			thread->pc++;
			continue;
		}

		/* The lanes whose condition holds run the body again. */
		if (inst->op == DRV_GPU_IR_LOOP_END) {
			again = 0;
			for (lane = 0U; lane < thread->width; lane++) {
				if (thread->running[thread->depth][lane] == 0U)
					continue;
				if (thread->values[(size_t)lane * ir->value_count + inst->src[0]] != 0U) {
					again = 1;
				} else {
					thread->running[thread->depth][lane] = 0U;
				}
			}
			if (again != 0) {
				thread->pc = thread->begin[thread->depth - 1U] + 1U;
			} else {
				thread->depth--;
				thread->pc++;
			}
			continue;
		}

		/* Every other instruction runs lane by lane. */
		for (lane = 0U; lane < thread->width; lane++) {
			if (thread->running[thread->depth][lane] == 0U)
				continue;
			failed = t_lane(ir, inst, thread, memory, lane);
			if (failed != 0)
				return T_BROKEN;
		}
		thread->pc++;
	}

	/* The thread ran to the end of the shader. */
	return T_FINISHED;
}

/* Runs one workgroup split into threads of one width, and gives the output buffer it leaves. */
static const char *
t_run(
	const struct drv_gpu_shader_ir *ir,
	uint32_t width,
	uint32_t group,
	uint32_t *out)
{
	static struct t_memory memory;
	struct t_thread *threads;
	enum t_stretch stretch;
	const char *verdict;
	uint32_t count;
	uint32_t index;
	uint32_t waiting;
	uint32_t finished;

	/* Sets the memory the group starts with. */
	memset(&memory, 0, sizeof(memory));
	for (index = 0U; index < T_BUFFER_WORDS; index++) {
		memory.out[index] = t_initial(index);
		memory.in[index] = 3U;
	}
	memory.uniform[0] = 64U;
	memory.uniform[1] = 2U;
	memory.uniform[2] = 0U;
	memory.group = group;
	t_steps = 0ULL;
	verdict = "ok";

	/* Makes the threads of the group. */
	count = T_GROUP / width;
	threads = calloc(count, sizeof(*threads));
	if (threads == NULL)
		return "no memory";
	for (index = 0U; index < count; index++) {
		threads[index].first = index * width;
		threads[index].width = width;
		memset(threads[index].running[0], 1, T_GROUP);
		threads[index].values = calloc((size_t)width * ir->value_count, sizeof(uint32_t));
		if (threads[index].values == NULL)
			verdict = "no memory";
	}

	/* Runs every thread to its next barrier until all are done. */
	while (strcmp(verdict, "ok") == 0) {
		waiting = 0U;
		finished = 0U;
		for (index = 0U; index < count; index++) {
			if (threads[index].finished != 0) {
				finished++;
				continue;
			}
			stretch = t_stretch_run(ir, &threads[index], &memory);
			if (stretch == T_BROKEN) {
				verdict = "broken";
				break;
			}
			if (stretch == T_WAITING) {
				waiting++;
			} else {
				threads[index].finished = 1;
				finished++;
			}
		}

		/* The group is done, or a thread that finished left others waiting for it. */
		if (waiting == 0U)
			break;
		if (finished != 0U)
			verdict = "hang";
	}

	memcpy(out, memory.out, sizeof(memory.out));

	/* Releases the threads. */
	for (index = 0U; index < count; index++)
		free(threads[index].values);
	free(threads);

	/* The verdict of the run. */
	return verdict;
}

/* Parses one compute module with the calls inlined. */
static int
t_parse(
	const uint32_t *words,
	size_t count,
	struct drv_gpu_shader_ir **ir,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	int error;

	*ir = NULL;
	error = drv_gpu_shader_parse_features(words,
					      count,
					      DRV_GPU_STAGE_COMPUTE,
					      DRV_GPU_SPIRV_FEATURE_INLINE_CALLS,
					      ir,
					      diagnostic);

	/* What the parser answered. */
	return error;
}

/* Runs an accepted module at every width and compares what it leaves with C's answer. */
static int
t_check_accepted(
	const struct t_module *module,
	const struct drv_gpu_shader_ir *ir)
{
	static const uint32_t widths[] = { 1U, 8U, 16U, 32U, 64U };
	uint32_t expected[T_BUFFER_WORDS];
	uint32_t out[T_BUFFER_WORDS];
	const char *verdict;
	uint32_t barriers;
	uint32_t index;
	uint32_t group;
	size_t width;
	int differs;
	int failed;

	failed = 0;
	barriers = 0U;

	/* The barriers reach the backends with no location left on them. */
	for (index = 0U; index < ir->instruction_count; index++) {
		if (ir->instructions[index].op != DRV_GPU_IR_BARRIER)
			continue;
		barriers++;
		if (ir->instructions[index].location != 0U) {
			printf("%s: FAIL a barrier keeps the location %u\n", module->name, ir->instructions[index].location);
			failed = 1;
		}
	}
	if (barriers == 0U) {
		printf("%s: FAIL no barrier in the IR\n", module->name);
		failed = 1;
	}

	/* No loop's own value is read after the loop. */
	differs = t_check_loop_values(module, ir);
	if (differs != 0)
		failed = 1;

	/* Every workgroup and every width give the answer of the C computation. */
	for (group = 0U; group < T_GROUPS; group++) {
		module->expected(group, expected);
		for (width = 0; width < sizeof(widths) / sizeof(widths[0]); width++) {
			verdict = t_run(ir, widths[width], group, out);
			differs = memcmp(out, expected, sizeof(expected));
			if (strcmp(verdict, "ok") != 0 || differs != 0) {
				printf("%s: FAIL workgroup %u width %u: %s%s\n",
				       module->name,
				       group,
				       widths[width],
				       verdict,
				       differs != 0 ? ", other words" : "");
				failed = 1;
			}
		}
	}

	/* Whether the module ran right. */
	return failed;
}

/*
 * Checks that no instruction after a loop reads a value first made in it: a
 * backend may give such a value's register away at the loop's end.
 */
static int
t_check_loop_values(
	const struct t_module *module,
	const struct drv_gpu_shader_ir *ir)
{
	const struct drv_gpu_shader_ir_inst *inst;
	uint32_t begin[T_DEPTH];
	uint32_t *made;
	uint32_t depth;
	uint32_t index;
	uint32_t source;
	uint32_t value;

	/* The place after each value's first instruction: 0 for none yet, NO_VALUE once its loop has ended. */
	made = calloc((size_t)ir->value_count + 1U, sizeof(*made));
	if (made == NULL)
		return 1;

	/* Takes the instructions in order. */
	depth = 0U;
	for (index = 0U; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];

		/* No source is of an ended loop (one the operation does not have is 0, a value made before every loop). */
		for (source = 0U; source < 3U; source++) {
			if (inst->src[source] < ir->value_count && made[inst->src[source]] == NO_VALUE) {
				printf("%s: FAIL instruction %u reads a value of an ended loop\n", module->name, index);
				free(made);
				return 1;
			}
		}

		/* Notes the value's first instruction. */
		if (inst->dst < ir->value_count && made[inst->dst] == 0U)
			made[inst->dst] = index + 1U;

		/* A loop's own values end with it. */
		if (inst->op == DRV_GPU_IR_LOOP_BEGIN && depth < T_DEPTH) {
			begin[depth] = index;
			depth++;
		}
		if (inst->op == DRV_GPU_IR_LOOP_END && depth != 0U) {
			depth--;
			for (value = 0U; value < ir->value_count; value++) {
				if (made[value] > begin[depth])
					made[value] = NO_VALUE;
			}
		}
	}

	/* Succeeded: every loop's values stay in it. */
	free(made);
	return 0;
}

/* Checks that a refusal names the barrier, the reason and the error of the existing refusal. */
static int
t_check_refused(
	const uint32_t *words,
	size_t count,
	const struct drv_gpu_compile_diagnostic *diagnostic)
{
	uint32_t *inlined;
	size_t inlined_count;
	const uint32_t *module;
	size_t module_count;
	struct drv_gpu_compile_diagnostic ignored;
	int error;
	int failed;

	failed = 0;

	/* The offset is one in the module the parser lowered, which has the calls inlined. */
	error = drv_gpu_spirv_inline(words, count, &inlined, &inlined_count, &ignored);
	if (error != 0)
		return 1;
	module = words;
	module_count = count;
	if (inlined != NULL) {
		module = inlined;
		module_count = inlined_count;
	}

	/* The refusal is the one the parser gives, at an OpControlBarrier. */
	if (diagnostic->reason == NULL || strcmp(diagnostic->reason, T_REASON) != 0)
		failed = 1;
	if (diagnostic->opcode != OP_CONTROL_BARRIER)
		failed = 1;
	if (diagnostic->word_offset >= module_count ||
	    (module[diagnostic->word_offset] & 0xFFFFU) != OP_CONTROL_BARRIER)
		failed = 1;

	if (inlined != NULL)
		kern_free(inlined);

	/* Whether the report is right. */
	return failed;
}

/* Fails each allocation of a parse in turn: the parse reports ENOMEM and holds nothing. */
static int
t_check_allocations(
	const struct t_module *module,
	const uint32_t *words,
	size_t count)
{
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_compile_diagnostic diagnostic;
	unsigned long fail_at;
	int reached;
	int error;
	int failed;

	failed = 0;

	/* Fails allocation 1, 2, ... until a parse makes fewer than that. */
	for (fail_at = 1UL; failed == 0; fail_at++) {
		t_allocations = 0UL;
		t_fail_at = fail_at;
		error = t_parse(words, count, &ir, &diagnostic);
		t_fail_at = 0UL;
		reached = 0;
		if (t_allocations >= fail_at)
			reached = 1;
		if (error == 0)
			drv_gpu_shader_ir_free(ir);
		if (t_live_bytes != 0U) {
			printf("%s: FAIL %zu bytes held after failing allocation %lu\n", module->name, t_live_bytes, fail_at);
			failed = 1;
		}
		if (reached == 0)
			break;
		if (error != ENOMEM) {
			printf("%s: FAIL error %d, not ENOMEM, failing allocation %lu\n", module->name, error, fail_at);
			failed = 1;
		}
	}

	/* Whether every failure was reported. */
	return failed;
}

/* Reads one module, parses it, and checks what the table asks of it. */
static int
t_check_module(
	const struct t_module *module,
	const char *path)
{
	static uint32_t words[T_MODULE_WORDS];
	struct drv_gpu_shader_ir *ir;
	struct drv_gpu_compile_diagnostic diagnostic;
	struct timespec start;
	struct timespec end;
	double seconds;
	size_t count;
	FILE *file;
	int error;
	int wrong;
	int failed;

	/* Reads the module's words. */
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("%s: FAIL cannot open %s\n", module->name, path);
		return 1;
	}
	count = fread(words, sizeof(words[0]), T_MODULE_WORDS, file);
	fclose(file);

	/* Parses it, measuring the time. */
	memset(&diagnostic, 0, sizeof(diagnostic));
	clock_gettime(CLOCK_MONOTONIC, &start);
	error = t_parse(words, count, &ir, &diagnostic);
	clock_gettime(CLOCK_MONOTONIC, &end);
	seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) / 1e9;
	failed = 0;
	if (seconds > T_PARSE_SECONDS) {
		printf("%s: FAIL the parse took %.2f s\n", module->name, seconds);
		failed = 1;
	}

	/* Checks the outcome against the table. */
	if (module->expected != NULL) {
		if (error != 0) {
			printf("%s: FAIL refused (%d, %s)\n", module->name, error, diagnostic.reason != NULL ? diagnostic.reason : "no reason");
			failed = 1;
		} else {
			failed |= t_check_accepted(module, ir);
		}
	} else {
		if (error != ENOTSUP) {
			printf("%s: FAIL error %d, expected ENOTSUP\n", module->name, error);
			failed = 1;
		} else {
			wrong = t_check_refused(words, count, &diagnostic);
			if (wrong != 0) {
				printf("%s: FAIL refusal %u at %u (%s)\n",
				       module->name,
				       diagnostic.opcode,
				       diagnostic.word_offset,
				       diagnostic.reason != NULL ? diagnostic.reason : "no reason");
				failed = 1;
			}
		}
	}
	if (error == 0)
		drv_gpu_shader_ir_free(ir);
	if (t_live_bytes != 0U) {
		printf("%s: FAIL %zu bytes held\n", module->name, t_live_bytes);
		failed = 1;
	}

	/* Fails every allocation of this module's parse. */
	failed |= t_check_allocations(module, words, count);

	/* One line for the module. */
	printf("%s: %s\n", module->name, failed != 0 ? "FAIL" : "PASS");
	return failed;
}

/* Finds the table entry a module's path names, and marks it seen. */
static const struct t_module *
t_find(
	const char *path,
	unsigned char *seen)
{
	const char *base;
	size_t index;
	size_t length;
	int same;

	/* The name is the file's, without its directory and its .spv. */
	base = strrchr(path, '/');
	base = base != NULL ? base + 1 : path;
	length = strcspn(base, ".");

	/* Looks the name up. */
	for (index = 0; index < T_MODULES; index++) {
		same = strncmp(t_modules[index].name, base, length);
		if (same == 0 && t_modules[index].name[length] == '\0') {
			seen[index] = 1U;
			return &t_modules[index];
		}
	}

	/* No module of the table has this name. */
	return NULL;
}
