/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code units of raw numbers and references that WebAssembly's functions
 * are made of (vm/raw.h, vm/raw.c), assembled by hand: the check of a unit
 * against its instance, the two kinds of registers, calls and results of
 * numbers and references, stubs compiled by their first call, the host's
 * instructions, a memory two instances share, a stack that runs out, the
 * arithmetic at the edges of 32 and 64 bits (against answers worked out here
 * with 128-bit numbers and bit by bit), throws and traps through several
 * frames, a request to end, and the collector keeping and following what a
 * reference register holds.
 */

#include "vm/vm.h"
#include "vm/bytecode.h"
#include "vm/raw.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if !VM_HEAP_NEW
#error "this test is for the heap of vm/cell.h"
#endif

/* The functions and globals one test instance has; global TEST_REFERENCE_GLOBAL is of references. */
#define TEST_FUNCTIONS		16U
#define TEST_GLOBALS		5U
#define TEST_REFERENCE_GLOBAL	4U

/* The bytes of each of the two buffers the memory may be. */
#define TEST_MEMORY_BYTES	(2U * 65536U)

/* The words one assembled unit may have. */
#define TEST_WORDS		8192U

/* The host's functions of CALL_HOST (its second word). */
#define TEST_HOST_SUM		1U
#define TEST_HOST_COLLECT	2U
#define TEST_HOST_THROW		3U
#define TEST_HOST_KEEP		4U
#define TEST_HOST_COMPARE	5U
#define TEST_HOST_STOP		6U

/* The units a lazy function may be compiled from. */
#define TEST_LAZY_MODELS	8U

/* The most seconds a case may take before the alarm ends the program. */
#define TEST_CASE_SECONDS	60

/* The shape of a function of numbers only. */
#define TEST_NUMBERS(parameters, results)	VM_RAW_SHAPE((parameters), (results), 0, 0)

/* An instance of this test: the loop's part, then the tables and the globals it owns. */
struct test_instance {
	struct vm_raw_instance raw;
	vm_value functions[TEST_FUNCTIONS];
	uint64_t *globals[TEST_GLOBALS];
	uint64_t values[TEST_GLOBALS];
};

/* What the requesting thread needs. */
struct test_request {
	struct vm_heap *heap;
	uint32_t task;
	unsigned delay_ms;
};

static struct vm_heap *test_heap;
static struct vm_realm *test_realm;
static unsigned test_checks;
static unsigned test_failures;
static unsigned test_row_failures;

/* The instances, their values kept, and the memory both may show. */
static struct test_instance *test_instance;
static vm_value test_instance_slot;
static struct test_instance *test_other;
static vm_value test_other_slot;
static struct vm_raw_memory test_memory_object;
static unsigned char test_memory[TEST_MEMORY_BYTES];
static unsigned char test_memory_grown[TEST_MEMORY_BYTES];

/* The values of the functions the test calls from C, and the references it passes and receives, pinned. */
static vm_value test_slots[64];
static unsigned test_slot_count;
static vm_value test_arguments[4];
static vm_value test_results[4];

/* What the host saw: the last trap's reason, the counts of its calls and the comparisons that failed. */
static int test_last_trap;
static unsigned test_function_calls;
static unsigned test_ready_calls;
static unsigned test_operation_calls;
static unsigned test_compare_failures;
static unsigned test_compares;

/* The function the host fills a lazy entry with, or the empty value for a stub that ready compiles. */
static vm_value test_lazy_value;

/* The units ready compiles stubs from, by the stub's index, and whether it collects first. */
static struct vm_code test_lazy_models[TEST_LAZY_MODELS];
static uint32_t *test_lazy_words[TEST_LAZY_MODELS];
static int test_ready_collects;

/* The task of the running call, which a host function may ask to end. */
static uint32_t test_task;

/* The unit being assembled. */
static uint32_t test_words[TEST_WORDS];
static uint32_t test_length;

/* The source positions of the unit being assembled, one an instruction, when asked for. */
static struct vm_position test_positions[TEST_WORDS];
static uint32_t test_position_count;
static int test_position_line;

/* The valid units made for the first instance, whose words and counts the mutation pass changes. */
static struct vm_code test_models[256];
static uint32_t *test_model_words[256];
static unsigned test_model_count;

static void test_check(int condition, const char *name, const char *what);
static void test_row(const char *row, const char *what);
static int test_trap(struct vm_realm *realm, enum vm_raw_trap reason);
static int test_function(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
static int test_ready(struct vm_realm *realm, const vm_value *function);
static int test_operation(struct vm_realm *realm, struct vm_raw_instance *instance, const struct vm_code *code, const uint32_t *words, uint64_t *registers);
static void test_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static struct test_instance *test_instance_new(vm_value *slot);
static void test_begin(void);
static uint32_t test_op(uint32_t op, uint32_t a);
static void test_emit(uint32_t word);
static void test_one(uint32_t op, uint32_t a);
static void test_two(uint32_t op, uint32_t a, uint32_t second);
static void test_three(uint32_t op, uint32_t a, uint32_t second, uint32_t third);
static void test_binary(uint32_t op, uint32_t d, uint32_t left, uint32_t right);
static void test_unary(uint32_t op, uint32_t d, uint32_t value);
static void test_return(uint32_t first);
static void test_return_wide(uint32_t first, uint32_t reference_first);
static void test_call(uint32_t first, uint32_t parameters, uint32_t results, uint32_t index);
static void test_call_wide(uint32_t first, uint32_t numbers, uint32_t references, uint32_t reference_first, uint32_t index);
static void test_host_call(uint32_t host);
static void test_patch(uint32_t branch, uint32_t target);
static void test_model(struct vm_code *model, uint32_t registers, uint32_t numbers, uint64_t shape);
static vm_value *test_make_in(const vm_value *instance, uint32_t registers, uint32_t numbers, uint64_t shape, int keep);
static vm_value *test_make(uint32_t registers, uint32_t numbers, uint64_t shape);
static vm_value *test_make_numbers(uint32_t registers, uint32_t parameters, uint32_t results);
static void test_save_lazy(uint32_t index, uint32_t registers, uint32_t numbers, uint64_t shape);
static void test_set_function(uint32_t index, vm_value function);
static int test_call_values(vm_value function, uint64_t shape, const uint64_t *args, uint64_t *results);
static int test_run(vm_value function, const uint64_t *args, uint32_t count, uint64_t *results, uint32_t result_count);
static vm_value test_evaluate(const char *script);
static int test_script_true(const char *script);
static int test_is_object(vm_value value, const char *tag);
static void test_clear_exception(void);
static void test_put_exception(void);
static void test_refused_in(const char *name, const struct test_instance *instance, uint32_t registers, uint32_t numbers, uint64_t shape, uint32_t expected_offset);
static void test_refused(const char *name, uint32_t registers, uint32_t numbers, uint64_t shape, uint32_t expected_offset);
static uint64_t test_expect(uint32_t op, uint32_t width, uint64_t left, uint64_t right, int *traps, int *reason);
static uint64_t test_expect_unary(uint32_t op, uint64_t value);
static void test_stop_case(const char *name, vm_value function);
static void test_checking(void);
static void test_kinds(void);
static void test_making(void);
static void test_calls(void);
static void test_references(void);
static void test_stubs(void);
static void test_depth(void);
static void test_arithmetic(void);
static void test_values(void);
static void test_memory_case(void);
static void test_host_calls(void);
static void test_throwing(void);
static void test_stopping(void);
static void test_young_object(struct vm_weak *weak, const char *tag);
static void test_collecting(void);
static void test_recursion(void);
static void test_exits(void);
static void test_mutant(const struct vm_code *model, unsigned *made, unsigned *other);
static void test_mutations(void);
static void *test_requester(void *context);

/* The host of this test's instances. */
static const struct vm_raw_host test_host = { test_trap, test_function, test_ready, test_operation };

/* The class of the instance's body: it traces the functions. */
static const struct vm_native_class test_class = {
	{ "wasm-raw-test-instance", test_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/*
 * Makes a heap, a realm and two instances, then runs every group of cases.
 */
int
main(
	void)
{
	unsigned index;
	int status;

	/* A line at a time, so that what was said stays when the alarm ends the program. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The heap and the realm, with the builtins the errors need. */
	status = vm_heap_create(&test_heap, 0);
	if (status != 0)
		return 2;
	vm_heap_set_stack_base(test_heap, __builtin_frame_address(0));
	status = vm_realm_create(test_heap, &test_realm);
	if (status != 0)
		return 2;
	status = js_install_builtins(test_realm);
	if (status != 0)
		return 2;

	/* The two instances, which share one memory. */
	test_memory_object.bytes = test_memory;
	test_memory_object.size = 64U;
	test_instance = test_instance_new(&test_instance_slot);
	test_other = test_instance_new(&test_other_slot);

	/* The lazy entry's, the function values' and the references' slots. */
	test_lazy_value = VM_VALUE_EMPTY;
	status = vm_pin_global(test_heap, &test_lazy_value);
	if (status != 0)
		return 2;
	for (index = 0; index < sizeof(test_slots) / sizeof(test_slots[0]); index++) {
		status = vm_pin_global(test_heap, &test_slots[index]);
		if (status != 0)
			return 2;
	}
	for (index = 0; index < 4U; index++) {
		test_arguments[index] = VM_VALUE_NULL;
		test_results[index] = VM_VALUE_NULL;
		status = vm_pin_global(test_heap, &test_arguments[index]);
		if (status != 0)
			return 2;
		status = vm_pin_global(test_heap, &test_results[index]);
		if (status != 0)
			return 2;
	}

	/* Every group, each under an alarm. */
	alarm(TEST_CASE_SECONDS);
	test_checking();
	alarm(TEST_CASE_SECONDS);
	test_kinds();
	alarm(TEST_CASE_SECONDS);
	test_making();
	alarm(TEST_CASE_SECONDS);
	test_calls();
	alarm(TEST_CASE_SECONDS);
	test_references();
	alarm(TEST_CASE_SECONDS);
	test_stubs();
	alarm(TEST_CASE_SECONDS);
	test_depth();
	alarm(TEST_CASE_SECONDS);
	test_arithmetic();
	alarm(TEST_CASE_SECONDS);
	test_values();
	alarm(TEST_CASE_SECONDS);
	test_memory_case();
	alarm(TEST_CASE_SECONDS);
	test_host_calls();
	alarm(TEST_CASE_SECONDS);
	test_throwing();
	alarm(TEST_CASE_SECONDS);
	test_stopping();
	alarm(TEST_CASE_SECONDS);
	test_collecting();
	alarm(TEST_CASE_SECONDS);
	test_recursion();
	alarm(TEST_CASE_SECONDS);
	test_exits();
	alarm(TEST_CASE_SECONDS);
	test_mutations();
	alarm(0);

	/* Everything the realm and the heap hold. */
	vm_realm_destroy(test_realm);
	vm_heap_destroy(test_heap);

	/* The result. */
	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Counts one check and says which failed. */
static void
test_check(
	int condition,
	const char *name,
	const char *what)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL %s: %s\n", name, what);
}

/* Says whether the checks since the last row passed. */
static void
test_row(
	const char *row,
	const char *what)
{
	const char *answer;

	answer = "ok";
	if (test_failures != test_row_failures)
		answer = "FAILED";
	test_row_failures = test_failures;
	printf("%s: %s: %s\n", row, what, answer);
}

/* The host's trap: notes the reason and throws a TypeError. */
static int
test_trap(
	struct vm_realm *realm,
	enum vm_raw_trap reason)
{
	int status;

	test_last_trap = (int)reason;
	status = vm_throw_type_error(realm, "trap");
	return status;
}

/* The host's filling of an empty entry: the value set for it, or a stub that ready compiles. */
static int
test_function(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	uint32_t index)
{
	const vm_value *slot;
	int status;

	test_function_calls++;
	if (test_lazy_value != VM_VALUE_EMPTY) {
		vm_native_write(test_heap, &instance->native, &instance->functions[index], test_lazy_value);
		return 0;
	}

	/* A stub of the instance's, made into a pinned slot first. */
	slot = &test_instance_slot;
	if (instance == &test_other->raw)
		slot = &test_other_slot;
	status = vm_raw_function_new(realm, slot, index, index, &test_slots[63]);
	if (status != 0)
		return status;
	vm_native_write(test_heap, &instance->native, &instance->functions[index], test_slots[63]);
	return 0;
}

/* The host's compiling of a stub: the unit saved for the stub's index, after a collection when asked. */
static int
test_ready(
	struct vm_realm *realm,
	const vm_value *function)
{
	const struct vm_code *stub;
	uint32_t bad;
	int status;

	UNUSED_PARAMETER(realm);

	test_ready_calls++;
	stub = vm_function_fixed_part(*function)->code;
	if (stub->lazy_state >= TEST_LAZY_MODELS || test_lazy_words[stub->lazy_state] == NULL)
		return EINVAL;
	if (test_ready_collects)
		vm_heap_collect(test_heap);
	status = vm_raw_function_fill(test_heap, *function, &test_lazy_models[stub->lazy_state], &bad);
	return status;
}

/* The host's instructions: MEMORY_GROW and the host functions of CALL_HOST. */
static int
test_operation(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	const struct vm_code *code,
	const uint32_t *words,
	uint64_t *registers)
{
	uint32_t parameters;
	uint32_t index;
	uint32_t first;
	uint64_t sum;
	uint64_t old;
	int status;

	test_operation_calls++;

	/* The memory moves to the other buffer, which is longer: the old size in pages. */
	if ((words[0] & 0xFFFFU) == VM_RAW_MEMORY_GROW) {
		old = instance->memory->size / VM_RAW_PAGE_BYTES;
		instance->memory->bytes = test_memory_grown;
		instance->memory->size = TEST_MEMORY_BYTES;
		registers[words[0] >> 16] = old;
		return 0;
	}

	/* A call of a host function, with the unit's own arguments. */
	first = code->raw_numbers;
	switch (words[1]) {
	case TEST_HOST_SUM:
		parameters = (uint32_t)code->raw_shape & 0xFFFFU;
		sum = 0;
		for (index = 0; index < parameters; index++)
			sum += registers[index];
		registers[0] = sum;
		return 0;
	case TEST_HOST_COLLECT:
		vm_heap_collect(test_heap);
		return 0;
	case TEST_HOST_THROW:
		status = vm_throw_range_error(realm, "host threw");
		return status;
	case TEST_HOST_KEEP:
		/* The two reference parameters into the two locals after them, then a young and a full collection. */
		registers[first + 2U] = registers[first];
		registers[first + 3U] = registers[first + 1U];
		vm_heap_minor_collect(test_heap);
		vm_heap_collect(test_heap);
		return 0;
	case TEST_HOST_COMPARE:
		/* After a young and a full collection, the parameters and the locals still name one object each, and the numbers are as passed. */
		vm_heap_minor_collect(test_heap);
		vm_heap_collect(test_heap);
		test_compares++;
		if (registers[first] != registers[first + 2U] || registers[first + 1U] != registers[first + 3U])
			test_compare_failures++;
		/* r3 holds what the callee returned, x, and r4 the argument it was passed, x. */
		if (registers[3] != registers[1] || registers[4] != registers[1])
			test_compare_failures++;
		return 0;
	case TEST_HOST_STOP:
		vm_heap_request_termination(test_heap, test_task);
		return 0;
	default:
		return EINVAL;
	}
}

/* Traces the functions of an instance's body. */
static void
test_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct test_instance *instance;

	instance = (struct test_instance *)(void *)cell;
	vm_visit_values(visitor, instance->functions, TEST_FUNCTIONS);
}

/* Makes an instance's body, kept by a pinned slot, with the shared memory. */
static struct test_instance *
test_instance_new(
	vm_value *slot)
{
	struct vm_native *native;
	struct test_instance *instance;
	unsigned index;
	int status;

	native = vm_native_new(test_heap, &test_class, sizeof(struct test_instance));
	if (native == NULL)
		exit(2);
	instance = (struct test_instance *)(void *)native;
	*slot = vm_value_cell(native);
	status = vm_pin_global(test_heap, slot);
	if (status != 0)
		exit(2);
	instance->raw.host = &test_host;
	instance->raw.memory = &test_memory_object;
	instance->raw.functions = instance->functions;
	instance->raw.function_count = TEST_FUNCTIONS;
	instance->raw.globals = instance->globals;
	instance->raw.global_count = TEST_GLOBALS;
	for (index = 0; index < TEST_GLOBALS; index++)
		instance->globals[index] = &instance->values[index];
	instance->globals[TEST_REFERENCE_GLOBAL] = NULL;
	return instance;
}

/* Starts a unit, with no words and no positions. */
static void
test_begin(
	void)
{
	test_length = 0;
	test_position_count = 0;
}

/* The first word of an instruction. */
static uint32_t
test_op(
	uint32_t op,
	uint32_t a)
{
	return VM_RAW_WORD(op, a);
}

/* Appends a word. */
static void
test_emit(
	uint32_t word)
{
	if (test_length < TEST_WORDS)
		test_words[test_length] = word;
	test_length++;
}

/* Appends an instruction of one word; when positions are asked for, each instruction has one. */
static void
test_one(
	uint32_t op,
	uint32_t a)
{
	if (test_position_line != 0) {
		test_positions[test_position_count].offset = test_length;
		test_positions[test_position_count].line = (uint32_t)test_position_line;
		test_positions[test_position_count].column = test_length + 1U;
		test_position_count++;
	}
	test_emit(test_op(op, a));
}

/* Appends an instruction of two words. */
static void
test_two(
	uint32_t op,
	uint32_t a,
	uint32_t second)
{
	test_one(op, a);
	test_emit(second);
}

/* Appends an instruction of three words. */
static void
test_three(
	uint32_t op,
	uint32_t a,
	uint32_t second,
	uint32_t third)
{
	test_one(op, a);
	test_emit(second);
	test_emit(third);
}

/* Appends a binary operation. */
static void
test_binary(
	uint32_t op,
	uint32_t d,
	uint32_t left,
	uint32_t right)
{
	test_two(op, d, VM_RAW_WORD(left, right));
}

/* Appends a unary operation. */
static void
test_unary(
	uint32_t op,
	uint32_t d,
	uint32_t value)
{
	test_two(op, d, VM_RAW_WORD(value, 0));
}

/* Appends a return whose number results begin at first (the shape says how many there are). */
static void
test_return(
	uint32_t first)
{
	test_two(VM_RAW_RETURN, first, 0);
}

/* Appends a return with references too. */
static void
test_return_wide(
	uint32_t first,
	uint32_t reference_first)
{
	test_two(VM_RAW_RETURN, first, VM_RAW_WORD(reference_first, 0));
}

/* Appends a call of numbers. */
static void
test_call(
	uint32_t first,
	uint32_t parameters,
	uint32_t results,
	uint32_t index)
{
	test_three(VM_RAW_CALL, first, VM_RAW_WORD(parameters, results), index);
}

/* Appends a call with references: numbers and references are the two words of counts. */
static void
test_call_wide(
	uint32_t first,
	uint32_t numbers,
	uint32_t references,
	uint32_t reference_first,
	uint32_t index)
{
	test_three(VM_RAW_CALL_WIDE, first, numbers, references);
	test_emit(VM_RAW_WORD(reference_first, 0));
	test_emit(index);
}

/* Appends a call of a host function. */
static void
test_host_call(
	uint32_t host)
{
	test_two(VM_RAW_CALL_HOST, 0, host);
}

/* Puts in a branch at word offset branch the difference to target. */
static void
test_patch(
	uint32_t branch,
	uint32_t target)
{
	test_words[branch + 1U] = target - branch;
}

/* Fills a model with the assembled unit. */
static void
test_model(
	struct vm_code *model,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape)
{
	memset(model, 0, sizeof(*model));
	model->words = test_words;
	model->word_count = test_length;
	model->register_count = registers;
	model->raw_numbers = numbers;
	model->raw_shape = shape;
	model->raw_type = 1U;
	model->flags = VM_CODE_WASM;
	if (test_position_count != 0) {
		model->positions = test_positions;
		model->position_count = test_position_count;
	}
}

/* Makes a function of the assembled unit for an instance, pinned in a slot of the test's, which must pass; keeps the unit for the mutations when asked. */
static vm_value *
test_make_in(
	const vm_value *instance,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape,
	int keep)
{
	struct vm_code model;
	vm_value *slot;
	uint32_t bad;
	int status;

	slot = &test_slots[test_slot_count++];
	status = vm_raw_function_new(test_realm, instance, 1U, 0U, slot);
	if (status != 0)
		exit(2);
	test_model(&model, registers, numbers, shape);
	status = vm_raw_function_fill(test_heap, *slot, &model, &bad);
	if (status != 0) {
		printf("unit refused at %u (error %d)\n", (unsigned)bad, status);
		test_check(0, "unit", "a unit of the test passes the check");
		exit(1);
	}

	/* A copy of the words, for the mutation pass. */
	if (keep && instance == &test_instance_slot && test_model_count < sizeof(test_models) / sizeof(test_models[0])) {
		test_model_words[test_model_count] = malloc((size_t)test_length * sizeof(uint32_t));
		if (test_model_words[test_model_count] == NULL)
			exit(2);
		memcpy(test_model_words[test_model_count], test_words, (size_t)test_length * sizeof(uint32_t));
		test_models[test_model_count] = model;
		test_models[test_model_count].words = test_model_words[test_model_count];
		test_models[test_model_count].positions = NULL;
		test_models[test_model_count].position_count = 0;
		test_model_count++;
	}
	return slot;
}

/* Makes a function of the assembled unit for the first instance. */
static vm_value *
test_make(
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape)
{
	return test_make_in(&test_instance_slot, registers, numbers, shape, 1);
}

/* Makes a function of numbers only, every register a number. */
static vm_value *
test_make_numbers(
	uint32_t registers,
	uint32_t parameters,
	uint32_t results)
{
	return test_make(registers, registers, TEST_NUMBERS(parameters, results));
}

/* Saves the assembled unit for ready to compile a stub of index from. */
static void
test_save_lazy(
	uint32_t index,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape)
{
	free(test_lazy_words[index]);
	test_lazy_words[index] = malloc((size_t)test_length * sizeof(uint32_t));
	if (test_lazy_words[index] == NULL)
		exit(2);
	memcpy(test_lazy_words[index], test_words, (size_t)test_length * sizeof(uint32_t));
	test_model(&test_lazy_models[index], registers, numbers, shape);
	test_lazy_models[index].words = test_lazy_words[index];
	test_lazy_models[index].raw_type = index;
}

/* Puts a function in the first instance's table. */
static void
test_set_function(
	uint32_t index,
	vm_value function)
{
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[index], function);
}

/* Calls a function of a shape as one task, with the test's reference slots. */
static int
test_call_values(
	vm_value function,
	uint64_t shape,
	const uint64_t *args,
	uint64_t *results)
{
	struct vm_raw_values arguments;
	struct vm_raw_values returned;
	int status;

	arguments.numbers = (uint64_t *)args;
	arguments.references = test_arguments;
	returned.numbers = results;
	returned.references = test_results;
	test_task = vm_heap_task_begin(test_heap);
	status = vm_raw_call(test_realm, function, shape, arguments, returned);
	vm_heap_task_end(test_heap);
	return status;
}

/* Calls a function of numbers only as one task. */
static int
test_run(
	vm_value function,
	const uint64_t *args,
	uint32_t count,
	uint64_t *results,
	uint32_t result_count)
{
	return test_call_values(function, TEST_NUMBERS(count, result_count), args, results);
}

/* Runs a script and gives its value. */
static vm_value
test_evaluate(
	const char *script)
{
	struct js_syntax_error error;
	uint16_t units[512];
	vm_value result;
	size_t length;
	size_t index;
	int status;

	length = strlen(script);
	if (length >= sizeof(units) / sizeof(units[0]))
		exit(2);
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)script[index];
	result = VM_VALUE_UNDEFINED;
	(void)vm_heap_task_begin(test_heap);
	status = js_run_script(test_realm, units, length, 0, &result, &error);
	vm_heap_task_end(test_heap);
	if (status != 0)
		return VM_VALUE_UNDEFINED;
	return result;
}

/* Runs a script and tells whether its value is true. */
static int
test_script_true(
	const char *script)
{
	vm_value result;

	result = test_evaluate(script);
	return result == VM_VALUE_TRUE;
}

/* Tells whether a value is the object made with a tag. */
static int
test_is_object(
	vm_value value,
	const char *tag)
{
	char script[64];
	vm_value key;
	int status;

	key = vm_key_from_ascii(test_heap, "o");
	status = vm_put_global(test_realm, key, value, 0);
	if (status != 0)
		exit(2);
	snprintf(script, sizeof(script), "o !== null && o.tag === '%s'", tag);
	return test_script_true(script);
}

/* Puts the realm's exception in the global e. */
static void
test_put_exception(
	void)
{
	vm_value key;
	int status;

	key = vm_key_from_ascii(test_heap, "e");
	status = vm_put_global(test_realm, key, test_realm->exception, 0);
	if (status != 0)
		exit(2);
}

/* Drops the realm's exception. */
static void
test_clear_exception(
	void)
{
	test_realm->exception = VM_VALUE_UNDEFINED;
}

/* Checks that the assembled unit is refused with EINVAL at an offset, and leaves a stub of the instance's as it was. */
static void
test_refused_in(
	const char *name,
	const struct test_instance *instance,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape,
	uint32_t expected_offset)
{
	struct vm_code model;
	const vm_value *instance_slot;
	const struct vm_code *stub;
	vm_value *slot;
	uint32_t bad;
	int error;

	test_model(&model, registers, numbers, shape);
	bad = 0xFFFFFFFFU;
	error = vm_raw_check(&model, &instance->raw, &bad);
	test_check(error == EINVAL, name, "the unit is refused with EINVAL");
	test_check(error != EINVAL || bad == expected_offset, name, "the position of the fault is told");

	/* The fill refuses it too. */
	instance_slot = &test_instance_slot;
	if (instance == test_other)
		instance_slot = &test_other_slot;
	slot = &test_slots[62];
	error = vm_raw_function_new(test_realm, instance_slot, 1U, 0U, slot);
	if (error != 0)
		exit(2);
	error = vm_raw_function_fill(test_heap, *slot, &model, &bad);
	stub = vm_function_fixed_part(*slot)->code;
	test_check(error == EINVAL && (stub->flags & VM_CODE_LAZY) != 0U, name, "the function stays a stub");
}

/* Checks that the assembled unit is refused for the first instance. */
static void
test_refused(
	const char *name,
	uint32_t registers,
	uint32_t numbers,
	uint64_t shape,
	uint32_t expected_offset)
{
	test_refused_in(name, test_instance, registers, numbers, shape, expected_offset);
}

/* The check of a unit refuses what would break the memory, and says where. */
static void
test_checking(
	void)
{
	struct vm_code *code;
	struct vm_code model;
	struct wb_buffer out;
	struct vm_handler handler;
	const vm_value *made;
	uint32_t bad;
	int error;

	/* A register past the frame: the move's destination. */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 0);
	test_return(0);
	test_refused("check register write", 2, 2, TEST_NUMBERS(1, 1), 0);

	/* A register read past the frame. */
	test_begin();
	test_unary(VM_RAW_MOVE, 0, 2);
	test_return(0);
	test_refused("check register read", 2, 2, TEST_NUMBERS(1, 1), 0);

	/* A branch into the middle of an instruction. */
	test_begin();
	test_two(VM_RAW_JUMP, 0, 1U);
	test_return(0);
	test_refused("check jump middle", 1, 1, TEST_NUMBERS(1, 1), 0);

	/* A branch past the end. */
	test_begin();
	test_two(VM_RAW_JUMP, 0, 100U);
	test_return(0);
	test_refused("check jump past", 1, 1, TEST_NUMBERS(1, 1), 0);

	/* An instruction cut off by the end. */
	test_begin();
	test_return(0);
	test_emit(test_op(VM_RAW_CONST64, 0));
	test_emit(1);
	test_refused("check truncated", 1, 1, TEST_NUMBERS(1, 1), 2);

	/* An operation there is none of. */
	test_begin();
	test_emit(test_op(VM_RAW_OP_COUNT, 0));
	test_return(0);
	test_refused("check unknown", 1, 1, TEST_NUMBERS(1, 1), 0);

	/* A BR_TABLE whose count does not fit the unit. */
	test_begin();
	test_two(VM_RAW_BR_TABLE, 0, 0x7FFFFFFFU);
	test_emit(0);
	test_return(0);
	test_refused("check br_table count", 1, 1, TEST_NUMBERS(1, 1), 0);

	/* A unit that runs off its end. */
	test_begin();
	test_unary(VM_RAW_MOVE, 0, 0);
	test_refused("check falls off", 1, 1, TEST_NUMBERS(1, 1), 2);
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_refused("check falls off host", 1, 1, TEST_NUMBERS(0, 0), 2);

	/* The frame's kinds and the shape: more number registers than registers, more parameters of a kind than registers, too many. */
	test_begin();
	test_return(0);
	test_refused("check numbers past", 2, 3, TEST_NUMBERS(1, 1), 0);
	test_refused("check number parameters", 3, 1, TEST_NUMBERS(2, 0), 0);
	test_refused("check reference parameters", 3, 2, VM_RAW_SHAPE(0, 0, 2, 0), 0);
	test_refused("check shape count", 3, 3, TEST_NUMBERS(0, 1001), 0);
	test_refused("check shape of a stub", 3, 3, VM_RAW_SHAPE_NONE, 0);

	/* A count of parameters as a script's function has. */
	test_model(&model, 1, 1, TEST_NUMBERS(0, 0));
	model.parameter_count = 1;
	bad = 0;
	error = vm_raw_check(&model, &test_instance->raw, &bad);
	test_check(error == EINVAL, "check parameters", "a unit with a parameter count is refused");

	/* An exception handler, which the loop does not have yet. */
	test_begin();
	test_return(0);
	memset(&handler, 0, sizeof(handler));
	handler.end = test_length;
	test_model(&model, 1, 1, TEST_NUMBERS(0, 0));
	model.handlers = &handler;
	model.handler_count = 1;
	bad = 0;
	error = vm_raw_check(&model, &test_instance->raw, &bad);
	test_check(error == EINVAL, "check handler", "a unit with a handler is refused");

	/* A good unit is made raw, and is written out by the dump. */
	test_begin();
	test_binary(VM_RAW_I32_ADD, 2, 0, 1);
	test_return(2);
	made = test_make_numbers(3, 2, 1);
	code = vm_function_fixed_part(*made)->code;
	test_check((code->flags & VM_CODE_RAW) != 0U && (code->flags & VM_CODE_LAZY) == 0U, "check good", "a unit of WebAssembly's is raw and compiled");
	wb_buffer_init(&out);
	error = vm_code_dump(code, &out);
	test_check(error == 0, "check dump", "the dump is written");
	test_check(out.length != 0 && memmem(out.data, out.length, "I32_ADD", 7) != NULL, "check dump", "the dump names the operation");
	wb_buffer_release(&out);

	/* The dump of a unit with every shape of instruction. */
	test_begin();
	test_call_wide(0, VM_RAW_WORD(1, 1), VM_RAW_WORD(1, 1), 2, 1);
	test_host_call(TEST_HOST_COLLECT);
	test_return_wide(0, 2);
	made = test_make(3, 2, VM_RAW_SHAPE(1, 1, 1, 1));
	wb_buffer_init(&out);
	error = vm_code_dump(vm_function_fixed_part(*made)->code, &out);
	test_check(error == 0 && memmem(out.data, out.length, "CALL_WIDE", 9) != NULL && memmem(out.data, out.length, "CALL_HOST", 9) != NULL,
	    "check dump", "the dump names the wide call and the host call");
	wb_buffer_release(&out);
}

/* Rows 9 and 10: each operation reads and writes registers of its own kind only, and names what the instance has. */
static void
test_kinds(
	void)
{
	/*
	 * A frame of 2 numbers (r0, r1) and 2 references (r2, r3): a number
	 * instruction that reads or writes a reference register is refused.
	 */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 0);
	test_return(0);
	test_refused("row 9 move write", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_unary(VM_RAW_MOVE, 0, 2);
	test_return(0);
	test_refused("row 9 move read", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 1, 3);
	test_return(0);
	test_refused("row 9 add read", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_CONST32, 3, 1U);
	test_return(0);
	test_refused("row 9 constant write", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_SELECT, 0, VM_RAW_WORD(1, 1), VM_RAW_WORD(2, 0));
	test_return(0);
	test_refused("row 9 select condition", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_BR_IF, 2, 2U);
	test_return(0);
	test_refused("row 9 br_if", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_one(VM_RAW_BR_TABLE, 3);
	test_emit(0);
	test_emit(3);
	test_return(0);
	test_refused("row 9 br_table", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_I32_LOAD, 0, VM_RAW_WORD(2, 0), 0);
	test_return(0);
	test_refused("row 9 load address", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_I32_LOAD, 0, VM_RAW_WORD(0, 2), 0);
	test_return(0);
	test_refused("row 9 load value", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_STORE64, 0, VM_RAW_WORD(0, 3), 0);
	test_return(0);
	test_refused("row 9 store value", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_GLOBAL_SET, 2, 0);
	test_return(0);
	test_refused("row 9 global set", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_ENTER, 1, 2U);
	test_return(0);
	test_refused("row 9 enter", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_MEMORY_GROW, 0, VM_RAW_WORD(2, 0));
	test_return(0);
	test_refused("row 9 grow", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_return(2);
	test_refused("row 9 return number", 4, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_return_wide(0, 1);
	test_refused("row 9 return reference", 4, 2, VM_RAW_SHAPE(0, 0, 0, 1), 0);
	test_begin();
	test_return_wide(0, 3);
	test_refused("row 9 return past", 4, 2, VM_RAW_SHAPE(0, 0, 0, 2), 0);
	test_begin();
	test_two(VM_RAW_RETURN, 0, VM_RAW_WORD(2, 1));
	test_refused("row 9 return high half", 4, 2, VM_RAW_SHAPE(0, 0, 0, 1), 0);
	test_begin();
	test_call(1, 2, 0, 0);
	test_return(0);
	test_refused("row 9 call arguments", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_call(1, 0, 2, 0);
	test_return(0);
	test_refused("row 9 call results", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(1, 0), 1, 0);
	test_return(0);
	test_refused("row 9 wide below", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(0, 2), 3, 0);
	test_return(0);
	test_refused("row 9 wide past", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_three(VM_RAW_CALL_WIDE, 0, 0, 0);
	test_emit(VM_RAW_WORD(2, 1));
	test_emit(0);
	test_return(0);
	test_refused("row 9 wide high half", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(1001, 0), 2, 0);
	test_return(0);
	test_refused("row 9 wide count", 2000, 2, TEST_NUMBERS(0, 0), 0);

	/* CALL_HOST takes the unit's own shape: a zero register, and registers of both kinds for the larger of the two counts. */
	test_begin();
	test_two(VM_RAW_CALL_HOST, 1, TEST_HOST_COLLECT);
	test_return(0);
	test_refused("row 9 host register", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return(0);
	test_refused("row 9 host numbers", 4, 2, TEST_NUMBERS(1, 3), 0);
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return_wide(0, 2);
	test_refused("row 9 host references", 4, 2, VM_RAW_SHAPE(0, 0, 0, 3), 0);
	test_row("row 9", "numbers read and write number registers, references reference registers");

	/* Row 10: a function past the instance's, a global past them, a global of the other kind. */
	test_begin();
	test_call(0, 1, 1, TEST_FUNCTIONS);
	test_return(0);
	test_refused("row 10 function", 1, 1, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_GLOBAL_GET, 0, TEST_GLOBALS);
	test_return(0);
	test_refused("row 10 global", 1, 1, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_GLOBAL_GET, 0, TEST_REFERENCE_GLOBAL);
	test_return(0);
	test_refused("row 10 global kind", 1, 1, TEST_NUMBERS(1, 1), 0);

	/* The counts are those of the instance the function is of: the other one has one function, the first has 16. */
	test_other->raw.function_count = 1;
	test_begin();
	test_call(0, 1, 1, 1);
	test_return(0);
	(void)test_make_numbers(1, 1, 1);
	test_refused_in("row 10 other instance", test_other, 1, 1, TEST_NUMBERS(1, 1), 0);
	test_other->raw.function_count = TEST_FUNCTIONS;
	test_row("row 10", "function and global numbers are checked against the function's instance");
}

/* Row 6's and the creation path's refusals: a unit is made only by filling a function's stub of the same type. */
static void
test_making(
	void)
{
	struct vm_code model;
	struct vm_code *code;
	const struct vm_code *stub;
	vm_value *slot;
	uint32_t bad;
	int error;

	test_begin();
	test_return(0);
	test_model(&model, 1, 1, TEST_NUMBERS(0, 0));

	/* The general makers refuse WebAssembly's units. */
	error = vm_code_create(test_heap, &model, &code, &bad);
	test_check(error == EINVAL, "making create", "vm_code_create refuses it");

	/* A stub is a function's, with the shape no call matches. */
	slot = &test_slots[test_slot_count++];
	error = vm_raw_function_new(test_realm, &test_instance_slot, 7U, 3U, slot);
	test_check(error == 0, "making new", "a function is made");
	stub = vm_function_fixed_part(*slot)->code;
	test_check((stub->flags & VM_CODE_LAZY) != 0U && stub->raw_shape == VM_RAW_SHAPE_NONE, "making new", "its code is a stub that no call matches");
	test_check(stub->raw_type == 7U && stub->lazy_state == 3U, "making new", "the stub keeps the type and the index");

	/* The model's type must be the stub's. */
	error = vm_raw_function_fill(test_heap, *slot, &model, &bad);
	test_check(error == EINVAL, "making type", "a model of another type is EINVAL");
	error = vm_code_fill(test_heap, (struct vm_code *)stub, &model, &bad);
	test_check(error == EINVAL, "making fill", "vm_code_fill refuses WebAssembly's");
	model.raw_type = 7U;
	error = vm_raw_function_fill(test_heap, *slot, &model, &bad);
	test_check(error == 0, "making fill", "the model of the type fills it");
	error = vm_raw_function_fill(test_heap, *slot, &model, &bad);
	test_check(error == EINVAL, "making twice", "a filled function is not filled again");

	/* What is no function of WebAssembly's is EINVAL, and so is an instance that is no cell. */
	error = vm_raw_function_fill(test_heap, VM_VALUE_NULL, &model, &bad);
	test_check(error == EINVAL, "making value", "null is no function");
	test_slots[61] = VM_VALUE_NULL;
	error = vm_raw_function_new(test_realm, &test_slots[61], 1U, 0U, &test_slots[60]);
	test_check(error == EINVAL, "making instance", "an instance that is no cell is EINVAL");
}

/* Rows 3 and 6: calls of numbers and their results, and calls whose shape is not the callee's. */
static void
test_calls(
	void)
{
	uint64_t args[4];
	uint64_t results[1024];
	uint32_t base;
	uint32_t index;
	uint32_t branch;
	vm_value *fact;
	vm_value *swap;
	vm_value *caller;
	vm_value *many;
	vm_value *nothing;
	int status;
	int same;

	/*
	 * fact(n) = n == 0 ? 1 : n * fact(n - 1), in i64: r0 n, r1 the
	 * test, r2 the one, r3 the call.
	 */
	test_begin();
	test_unary(VM_RAW_I64_EQZ, 1, 0);
	branch = test_length;
	test_two(VM_RAW_BR_IF, 1, 0);
	test_three(VM_RAW_CONST64, 2, 1, 0);
	test_binary(VM_RAW_I64_SUB, 3, 0, 2);
	test_call(3, 1, 1, 0);
	test_binary(VM_RAW_I64_MUL, 0, 0, 3);
	test_return(0);
	base = test_length;
	test_three(VM_RAW_CONST64, 1, 1, 0);
	test_return(1);
	test_patch(branch, base);
	fact = test_make_numbers(4, 1, 1);
	test_set_function(0, *fact);

	/* 20! is 2432902008176640000 (by hand: 20 * 19 * ... * 1), and 0! is 1. */
	args[0] = 20;
	results[0] = 0;
	status = test_run(*fact, args, 1, results, 1);
	test_check(status == 0, "factorial", "the call returns");
	test_check(results[0] == 2432902008176640000ULL, "factorial", "20! is 2432902008176640000");
	args[0] = 0;
	status = test_run(*fact, args, 1, results, 1);
	test_check(status == 0 && results[0] == 1, "factorial", "0! is 1");

	/* swap(a, b) returns b, a: two results. */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 1);
	test_unary(VM_RAW_MOVE, 3, 0);
	test_return(2);
	swap = test_make_numbers(4, 2, 2);
	test_set_function(1, *swap);
	args[0] = 10;
	args[1] = 3;
	status = test_run(*swap, args, 2, results, 2);
	test_check(status == 0 && results[0] == 3 && results[1] == 10, "two results", "swap(10, 3) is 3, 10");

	/* A caller takes both results: swap(10, 3) then 3 - 10 = -7, an i32. */
	test_begin();
	test_call(0, 2, 2, 1);
	test_binary(VM_RAW_I32_SUB, 2, 0, 1);
	test_return(2);
	caller = test_make_numbers(3, 2, 1);
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 0xFFFFFFF9ULL, "two results called", "3 - 10 is -7 with the high bits zero");

	/* A call that returns into registers above its arguments keeps the ones below. */
	test_begin();
	test_two(VM_RAW_ENTER, 2, 2U);
	test_unary(VM_RAW_MOVE, 2, 0);
	test_unary(VM_RAW_MOVE, 3, 1);
	test_call(2, 2, 2, 1);
	test_binary(VM_RAW_I64_ADD, 0, 0, 2);
	test_binary(VM_RAW_I64_ADD, 0, 0, 3);
	test_return(0);
	caller = test_make_numbers(4, 2, 1);
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 23, "call above", "10 + 3 + 10 is 23");

	/* No result. */
	test_begin();
	test_return(0);
	nothing = test_make_numbers(1, 0, 0);
	results[0] = 77;
	status = test_run(*nothing, args, 0, results, 0);
	test_check(status == 0 && results[0] == 77, "no result", "nothing is written");

	/* 1000 results, the numbers from 0 to 999, taken by C and by a caller. */
	test_begin();
	for (index = 0; index < 1000U; index++)
		test_two(VM_RAW_CONST32, index, index);
	test_return(0);
	many = test_make_numbers(1000, 0, 1000);
	test_set_function(2, *many);
	status = test_run(*many, args, 0, results, 1000);
	same = status == 0;
	for (index = 0; index < 1000U; index++)
		same = same && results[index] == index;
	test_check(same, "1000 results", "each result is its number");
	test_begin();
	test_call(0, 0, 1000, 2);
	test_return(0);
	caller = test_make_numbers(1000, 0, 1000);
	memset(results, 0, sizeof(results));
	status = test_run(*caller, args, 0, results, 1000);
	same = status == 0;
	for (index = 0; index < 1000U; index++)
		same = same && results[index] == index;
	test_check(same, "1000 results called", "each result is its number");

	/* Counts that are not the function's, and a function that is none, are EINVAL with nothing written. */
	results[0] = 77;
	status = test_run(*swap, args, 1, results, 2);
	test_check(status == EINVAL, "row 3 counts", "too few arguments are EINVAL");
	status = test_run(*swap, args, 2, results, 1);
	test_check(status == EINVAL && results[0] == 77, "row 3 counts", "another count of results is EINVAL and writes nothing");
	status = test_run(VM_VALUE_UNDEFINED, args, 0, results, 0);
	test_check(status == EINVAL, "row 3 counts", "a value that is no function is EINVAL");
	test_check(test_realm->stack_top == 0, "row 3 counts", "no frame is left");

	/* A callee whose shape is not as the call says. */
	test_begin();
	test_call(0, 1, 2, 1);
	test_return(0);
	caller = test_make_numbers(2, 1, 1);
	status = test_run(*caller, args, 1, results, 1);
	test_check(status == EINVAL, "row 3 call counts", "a call with another count of arguments is EINVAL");
	test_begin();
	test_call(0, 2, 1, 1);
	test_return(0);
	caller = test_make_numbers(2, 2, 1);
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == EINVAL, "row 3 call counts", "a callee with another count of results is EINVAL");
	test_begin();
	test_call_wide(0, VM_RAW_WORD(2, 2), 0, 2, 1);
	test_return(0);
	caller = test_make(2, 2, TEST_NUMBERS(2, 2));
	status = test_run(*caller, args, 2, results, 2);
	test_check(status == 0 && results[0] == 3 && results[1] == 10, "row 3 wide numbers", "a wide call of numbers only runs the same callee");
	test_check(test_realm->stack_top == 0, "row 3 call counts", "no frame is left");
	test_row("row 3", "a call compares one shape of the callee");
}

/* Rows 1, 2, 4, 7: the frame's two kinds, references passed and returned apart, results into the registers the call names. */
static void
test_references(
	void)
{
	uint64_t args[2];
	uint64_t results[2];
	vm_value *begins;
	vm_value *example;
	vm_value *pick;
	vm_value *caller;
	uint32_t index;
	int status;

	/*
	 * A frame begins: r0 the number argument, r3 the reference argument,
	 * r4 and r5 reference locals, which begin null.
	 */
	test_begin();
	test_return_wide(0, 3);
	begins = test_make(6, 3, VM_RAW_SHAPE(1, 1, 1, 3));
	args[0] = 41;
	test_arguments[0] = test_evaluate("({ tag: 'frame' })");
	results[0] = 0;
	for (index = 0; index < 3U; index++)
		test_results[index] = VM_VALUE_UNDEFINED;
	status = test_call_values(*begins, VM_RAW_SHAPE(1, 1, 1, 3), args, results);
	test_check(status == 0 && results[0] == 41, "row 1 frame", "the number is in register 0");
	test_check(test_results[0] == test_arguments[0] && test_is_object(test_results[0], "frame"), "row 2 frame", "the reference is after the numbers");
	test_check(test_results[1] == VM_VALUE_NULL && test_results[2] == VM_VALUE_NULL, "row 2 locals", "reference locals begin null");
	test_row("rows 1 and 2", "a frame's number and reference registers and how it begins");

	/*
	 * (i32 externref i64 externref) -> (externref i32 externref): two
	 * numbers, one number result, two references, two reference results.
	 */
	test_begin();
	test_binary(VM_RAW_I32_ADD, 2, 0, 0);
	test_return_wide(2, 3);
	example = test_make(5, 3, VM_RAW_SHAPE(2, 1, 2, 2));
	test_set_function(8, *example);
	args[0] = 7;
	args[1] = 0x1122334455667788ULL;
	test_arguments[0] = test_evaluate("({ tag: 'a' })");
	test_arguments[1] = test_evaluate("({ tag: 'b' })");
	status = test_call_values(*example, VM_RAW_SHAPE(2, 1, 2, 2), args, results);
	test_check(status == 0 && results[0] == 14, "row 4 example", "the number result is 14");
	test_check(test_results[0] == test_arguments[0] && test_results[1] == test_arguments[1], "row 4 example", "the reference results are the arguments");

	/* A caller of it, with other registers: r2 the result, r3 and r4 spare, r5 and r6 its references. */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 0);
	test_unary(VM_RAW_MOVE, 3, 1);
	test_call_wide(2, VM_RAW_WORD(2, 1), VM_RAW_WORD(2, 2), 5, 8);
	test_return_wide(2, 5);
	caller = test_make(9, 5, VM_RAW_SHAPE(2, 2, 2, 2));
	test_results[0] = VM_VALUE_UNDEFINED;
	test_results[1] = VM_VALUE_UNDEFINED;
	status = test_call_values(*caller, VM_RAW_SHAPE(2, 2, 2, 2), args, results);
	test_check(status == 0 && results[0] == 14 && results[1] == args[1], "row 4 wide", "the result is at the call's first register, the next one kept");
	test_check(test_results[0] == test_arguments[0] && test_results[1] == test_arguments[1], "row 4 wide", "the references come back");

	/* pick(a, b) returns b. */
	test_begin();
	test_return_wide(0, 1);
	pick = test_make(2, 0, VM_RAW_SHAPE(0, 0, 2, 1));
	test_set_function(9, *pick);

	/* Its result goes to the first register the call names, here the first parameter's. */
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(2, 1), 1, 9);
	test_return_wide(0, 1);
	caller = test_make(5, 1, VM_RAW_SHAPE(0, 0, 2, 2));
	status = test_call_values(*caller, VM_RAW_SHAPE(0, 0, 2, 2), args, results);
	test_check(status == 0 && test_results[0] == test_arguments[1] && test_results[1] == test_arguments[1], "row 7 result", "the result replaces the first");

	/* With the call's references in the locals, which are null, the parameters stay. */
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(2, 1), 3, 9);
	test_return_wide(0, 1);
	caller = test_make(5, 1, VM_RAW_SHAPE(0, 0, 2, 2));
	test_results[0] = VM_VALUE_UNDEFINED;
	test_results[1] = VM_VALUE_UNDEFINED;
	status = test_call_values(*caller, VM_RAW_SHAPE(0, 0, 2, 2), args, results);
	test_check(status == 0 && test_results[0] == test_arguments[0] && test_results[1] == test_arguments[1], "row 7 elsewhere", "the parameters are as passed");

	/* A wide call of a callee of another shape is EINVAL. */
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(1, 1), 0, 9);
	test_return(0);
	caller = test_make(2, 0, VM_RAW_SHAPE(0, 0, 1, 0));
	status = test_call_values(*caller, VM_RAW_SHAPE(0, 0, 1, 0), args, results);
	test_check(status == EINVAL, "row 3 wide shape", "a wide call of another shape is EINVAL");

	/* Arrays the shape needs and does not have are EINVAL. */
	{
		struct vm_raw_values none;

		none.numbers = NULL;
		none.references = NULL;
		(void)vm_heap_task_begin(test_heap);
		status = vm_raw_call(test_realm, *example, VM_RAW_SHAPE(2, 1, 2, 2), none, none);
		vm_heap_task_end(test_heap);
		test_check(status == EINVAL, "row 4 no arrays", "arguments that are missing are EINVAL");
	}
	test_check(test_realm->stack_top == 0, "row 4", "no frame is left");
	test_row("rows 4 and 7", "references are passed and returned in their own run");

	test_arguments[0] = VM_VALUE_NULL;
	test_arguments[1] = VM_VALUE_NULL;
}

/* Rows 5 and 6: a function not there or a stub is made and compiled by the host, once; another shape after that is EINVAL. */
static void
test_stubs(
	void)
{
	uint64_t args[2];
	uint64_t results[1];
	vm_value *caller;
	vm_value *lazy;
	vm_value *stub;
	int status;

	/* x + x, compiled from the unit of index 5, 6 and 1. */
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 0, 0);
	test_return(0);
	test_save_lazy(5, 1, 1, TEST_NUMBERS(1, 1));
	test_save_lazy(6, 1, 1, TEST_NUMBERS(1, 1));
	test_save_lazy(1, 1, 1, TEST_NUMBERS(1, 1));

	/* An empty entry: the host fills it and compiles it, once. */
	test_instance->functions[5] = VM_VALUE_EMPTY;
	test_lazy_value = VM_VALUE_EMPTY;
	test_begin();
	test_call(0, 1, 1, 5);
	test_return(0);
	caller = test_make_numbers(1, 1, 1);
	test_function_calls = 0;
	test_ready_calls = 0;
	args[0] = 21;
	status = test_run(*caller, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42, "row 5 empty", "the filled function runs");
	status = test_run(*caller, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42 && test_function_calls == 1U && test_ready_calls == 1U, "row 5 empty", "filled and compiled once");

	/* A stub already there is compiled only. */
	stub = &test_slots[test_slot_count++];
	status = vm_raw_function_new(test_realm, &test_instance_slot, 6U, 6U, stub);
	if (status != 0)
		exit(2);
	test_set_function(6, *stub);
	test_begin();
	test_call(0, 1, 1, 6);
	test_return(0);
	caller = test_make_numbers(1, 1, 1);
	test_function_calls = 0;
	test_ready_calls = 0;
	status = test_run(*caller, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42 && test_function_calls == 0U && test_ready_calls == 1U, "row 5 stub", "the stub is compiled");

	/* A call from C compiles a stub too. */
	stub = &test_slots[test_slot_count++];
	status = vm_raw_function_new(test_realm, &test_instance_slot, 1U, 1U, stub);
	if (status != 0)
		exit(2);
	test_ready_calls = 0;
	status = test_run(*stub, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42 && test_ready_calls == 1U, "row 5 from C", "a stub called from C is compiled");

	/* The host's compiling may collect, which moves the function and the arguments. */
	test_begin();
	test_return_wide(0, 0);
	test_save_lazy(7, 1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_instance->functions[7] = VM_VALUE_EMPTY;
	test_begin();
	test_call_wide(0, 0, VM_RAW_WORD(1, 1), 0, 7);
	test_return_wide(0, 0);
	caller = test_make(1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_ready_collects = 1;
	test_arguments[0] = test_evaluate("({ tag: 'moved' })");
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*caller, VM_RAW_SHAPE(0, 0, 1, 1), args, results);
	test_check(status == 0 && test_results[0] == test_arguments[0] && test_is_object(test_results[0], "moved"), "row 5 collect", "the reference followed");
	test_ready_collects = 0;

	/* A stub whose code takes another shape than the call's. */
	test_begin();
	test_return(0);
	test_save_lazy(2, 1, 1, TEST_NUMBERS(1, 1));
	test_instance->functions[2] = VM_VALUE_EMPTY;
	test_begin();
	test_call(0, 2, 1, 2);
	test_return(0);
	caller = test_make_numbers(2, 2, 1);
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == EINVAL, "row 6 call", "another shape after compiling is EINVAL");
	stub = &test_slots[test_slot_count++];
	status = vm_raw_function_new(test_realm, &test_instance_slot, 2U, 2U, stub);
	if (status != 0)
		exit(2);
	status = test_run(*stub, args, 2, results, 1);
	test_check(status == EINVAL, "row 6 from C", "another shape from C is EINVAL");

	/* The host's failure ends the run. */
	stub = &test_slots[test_slot_count++];
	status = vm_raw_function_new(test_realm, &test_instance_slot, 3U, 3U, stub);
	if (status != 0)
		exit(2);
	status = test_run(*stub, args, 1, results, 1);
	test_check(status == EINVAL, "row 6 ready", "the host's failure is the call's");

	/* A function the host has a ready value for is put in the table as it is. */
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 0, 0);
	test_return(0);
	lazy = test_make_numbers(1, 1, 1);
	test_lazy_value = *lazy;
	test_instance->functions[5] = VM_VALUE_EMPTY;
	test_begin();
	test_call(0, 1, 1, 5);
	test_return(0);
	caller = test_make_numbers(1, 1, 1);
	test_function_calls = 0;
	test_ready_calls = 0;
	args[0] = 21;
	status = test_run(*caller, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42 && test_function_calls == 1U && test_ready_calls == 0U, "row 5 value", "a ready function is taken");
	test_lazy_value = VM_VALUE_EMPTY;
	test_check(test_realm->stack_top == 0, "row 5", "no frame is left");
	test_arguments[0] = VM_VALUE_NULL;
	test_row("rows 5 and 6", "stubs are compiled once and checked against the call's shape");
}

/* A stack that runs out is a RangeError, and the realm goes on. */
static void
test_depth(
	void)
{
	uint64_t args[1];
	uint64_t results[1];
	vm_value *again;
	int status;

	/* f(n) = f(n), with no end. */
	test_begin();
	test_call(0, 1, 1, 3);
	test_return(0);
	again = test_make_numbers(1, 1, 1);
	test_set_function(3, *again);

	args[0] = 1;
	status = test_run(*again, args, 1, results, 1);
	test_check(status == VM_THROWN, "depth", "the recursion throws");
	test_put_exception();
	test_clear_exception();
	test_check(test_script_true("e instanceof RangeError && e.message === 'Maximum call stack size exceeded'"),
	    "depth", "it is the RangeError of the stack");
	test_check(test_realm->stack_top == 0, "depth", "every frame is popped");

	/* A function with many registers runs out too, and the realm calls again afterwards. */
	test_begin();
	test_two(VM_RAW_ENTER, 1, 4000U);
	test_call(0, 1, 1, 3);
	test_return(0);
	again = test_make_numbers(4001, 1, 1);
	test_set_function(3, *again);
	status = test_run(*again, args, 1, results, 1);
	test_check(status == VM_THROWN, "depth wide", "the recursion throws");
	test_clear_exception();
	args[0] = 5;
	status = test_run(test_instance->functions[0], args, 1, results, 1);
	test_check(status == 0 && results[0] == 120, "depth after", "5! is 120 after it");
}

/* The answer of one operation worked out another way; *traps says it traps, and why. */
static uint64_t
test_expect(
	uint32_t op,
	uint32_t width,
	uint64_t left,
	uint64_t right,
	int *traps,
	int *reason)
{
	__int128 signed_left;
	__int128 signed_right;
	unsigned __int128 wide_left;
	unsigned __int128 wide_right;
	uint64_t mask;
	uint64_t result;
	uint32_t shift;
	uint32_t index;
	uint32_t from;
	__int128 quotient;
	__int128 lowest;
	__int128 highest;
	int bit;
	uint32_t kind;

	*traps = 0;
	*reason = 0;
	mask = width == 64U ? 0xFFFFFFFFFFFFFFFFULL : 0xFFFFFFFFULL;
	left &= mask;
	right &= mask;
	signed_left = width == 64U ? (__int128)(int64_t)left : (__int128)(int32_t)(uint32_t)left;
	signed_right = width == 64U ? (__int128)(int64_t)right : (__int128)(int32_t)(uint32_t)right;
	wide_left = left;
	wide_right = right;
	lowest = -((__int128)1 << (width - 1U));
	highest = ((__int128)1 << (width - 1U)) - 1;
	shift = (uint32_t)(right % width);
	result = 0;

	/* The kind of the operation, the same for the two widths. */
	kind = op >= VM_RAW_I64_ADD ? op - VM_RAW_I64_ADD : op - VM_RAW_I32_ADD;
	switch (kind) {
	case VM_RAW_I32_ADD - VM_RAW_I32_ADD:
		return (uint64_t)(wide_left + wide_right) & mask;
	case VM_RAW_I32_SUB - VM_RAW_I32_ADD:
		return (uint64_t)(wide_left - wide_right) & mask;
	case VM_RAW_I32_MUL - VM_RAW_I32_ADD:
		return (uint64_t)(wide_left * wide_right) & mask;
	case VM_RAW_I32_DIV_S - VM_RAW_I32_ADD:
	case VM_RAW_I32_REM_S - VM_RAW_I32_ADD:
		if (signed_right == 0) {
			*traps = 1;
			*reason = VM_RAW_TRAP_DIVIDE;
			return 0;
		}
		quotient = signed_left / signed_right;
		if (kind == VM_RAW_I32_DIV_S - VM_RAW_I32_ADD) {
			if (quotient < lowest || quotient > highest) {
				*traps = 1;
				*reason = VM_RAW_TRAP_OVERFLOW;
				return 0;
			}
			return (uint64_t)quotient & mask;
		}
		return (uint64_t)(signed_left - quotient * signed_right) & mask;
	case VM_RAW_I32_DIV_U - VM_RAW_I32_ADD:
	case VM_RAW_I32_REM_U - VM_RAW_I32_ADD:
		if (right == 0) {
			*traps = 1;
			*reason = VM_RAW_TRAP_DIVIDE;
			return 0;
		}
		if (kind == VM_RAW_I32_DIV_U - VM_RAW_I32_ADD)
			return (uint64_t)(wide_left / wide_right) & mask;
		return (uint64_t)(wide_left % wide_right) & mask;
	case VM_RAW_I32_AND - VM_RAW_I32_ADD:
	case VM_RAW_I32_OR - VM_RAW_I32_ADD:
	case VM_RAW_I32_XOR - VM_RAW_I32_ADD:
		for (index = 0; index < width; index++) {
			bit = (int)((left >> index) & 1U);
			from = (uint32_t)((right >> index) & 1U);
			if (kind == VM_RAW_I32_AND - VM_RAW_I32_ADD)
				bit = bit && from != 0U;
			else if (kind == VM_RAW_I32_OR - VM_RAW_I32_ADD)
				bit = bit || from != 0U;
			else
				bit = bit != (int)from;
			result |= (uint64_t)bit << index;
		}
		return result;
	case VM_RAW_I32_SHL - VM_RAW_I32_ADD:
	case VM_RAW_I32_SHR_S - VM_RAW_I32_ADD:
	case VM_RAW_I32_SHR_U - VM_RAW_I32_ADD:
	case VM_RAW_I32_ROTL - VM_RAW_I32_ADD:
	case VM_RAW_I32_ROTR - VM_RAW_I32_ADD:
		/* Bit by bit: which bit of the value each bit of the result is. */
		for (index = 0; index < width; index++) {
			bit = 0;
			if (kind == VM_RAW_I32_SHL - VM_RAW_I32_ADD) {
				if (index >= shift)
					bit = (int)((left >> (index - shift)) & 1U);
			} else if (kind == VM_RAW_I32_SHR_S - VM_RAW_I32_ADD) {
				from = index + shift;
				if (from >= width)
					from = width - 1U;
				bit = (int)((left >> from) & 1U);
			} else if (kind == VM_RAW_I32_SHR_U - VM_RAW_I32_ADD) {
				if (index + shift < width)
					bit = (int)((left >> (index + shift)) & 1U);
			} else if (kind == VM_RAW_I32_ROTL - VM_RAW_I32_ADD) {
				bit = (int)((left >> ((index + width - shift) % width)) & 1U);
			} else {
				bit = (int)((left >> ((index + shift) % width)) & 1U);
			}
			result |= (uint64_t)bit << index;
		}
		return result;
	case VM_RAW_I32_EQ - VM_RAW_I32_ADD:
		return wide_left == wide_right;
	case VM_RAW_I32_NE - VM_RAW_I32_ADD:
		return wide_left != wide_right;
	case VM_RAW_I32_LT_S - VM_RAW_I32_ADD:
		return signed_left < signed_right;
	case VM_RAW_I32_LT_U - VM_RAW_I32_ADD:
		return wide_left < wide_right;
	case VM_RAW_I32_GT_S - VM_RAW_I32_ADD:
		return signed_left > signed_right;
	case VM_RAW_I32_GT_U - VM_RAW_I32_ADD:
		return wide_left > wide_right;
	case VM_RAW_I32_LE_S - VM_RAW_I32_ADD:
		return signed_left <= signed_right;
	case VM_RAW_I32_LE_U - VM_RAW_I32_ADD:
		return wide_left <= wide_right;
	case VM_RAW_I32_GE_S - VM_RAW_I32_ADD:
		return signed_left >= signed_right;
	case VM_RAW_I32_GE_U - VM_RAW_I32_ADD:
		return wide_left >= wide_right;
	default:
		break;
	}
	return 0;
}

/* The answer of one unary operation worked out bit by bit. */
static uint64_t
test_expect_unary(
	uint32_t op,
	uint64_t value)
{
	uint32_t width;
	uint32_t index;
	uint32_t count;
	uint32_t from;
	uint64_t result;
	uint64_t mask;

	width = 32U;
	if (op >= VM_RAW_I64_ADD && op <= VM_RAW_I64_EXTEND32_S)
		width = 64U;
	mask = width == 64U ? 0xFFFFFFFFFFFFFFFFULL : 0xFFFFFFFFULL;
	count = 0;
	result = 0;
	switch (op) {
	case VM_RAW_I32_EQZ:
	case VM_RAW_I64_EQZ:
		return (value & mask) == 0U;
	case VM_RAW_I32_CLZ:
	case VM_RAW_I64_CLZ:
		for (index = width; index > 0U; index--) {
			if (((value >> (index - 1U)) & 1U) != 0U)
				break;
			count++;
		}
		return count;
	case VM_RAW_I32_CTZ:
	case VM_RAW_I64_CTZ:
		for (index = 0; index < width; index++) {
			if (((value >> index) & 1U) != 0U)
				break;
			count++;
		}
		return count;
	case VM_RAW_I32_POPCNT:
	case VM_RAW_I64_POPCNT:
		for (index = 0; index < width; index++)
			count += (uint32_t)((value >> index) & 1U);
		return count;
	case VM_RAW_I32_EXTEND8_S:
	case VM_RAW_I64_EXTEND8_S:
	case VM_RAW_I32_EXTEND16_S:
	case VM_RAW_I64_EXTEND16_S:
	case VM_RAW_I64_EXTEND32_S:
	case VM_RAW_I64_EXTEND_I32_S:
		from = 8U;
		if (op == VM_RAW_I32_EXTEND16_S || op == VM_RAW_I64_EXTEND16_S)
			from = 16U;
		else if (op == VM_RAW_I64_EXTEND32_S || op == VM_RAW_I64_EXTEND_I32_S)
			from = 32U;
		if (op == VM_RAW_I64_EXTEND_I32_S) {
			width = 64U;
			mask = 0xFFFFFFFFFFFFFFFFULL;
		}
		for (index = 0; index < width; index++) {
			count = index < from ? index : from - 1U;
			result |= ((value >> count) & 1U) << index;
		}
		return result & mask;
	case VM_RAW_I32_WRAP_I64:
	case VM_RAW_I64_EXTEND_I32_U:
		return value & 0xFFFFFFFFULL;
	default:
		break;
	}
	return 0;
}

/* Rows 4 to 6: every binary operation over every pair of edge values, and every unary one over each. */
static void
test_arithmetic(
	void)
{
	static const uint64_t edges32[] = {
		0, 1, 0xFFFFFFFFULL, 0x80000000ULL, 0x7FFFFFFFULL, 32, 33, 31, 63, 0x12345678ULL, 0x80000001ULL, 0x8000ULL, 0x80ULL
	};
	static const uint64_t edges64[] = {
		0, 1, 0xFFFFFFFFFFFFFFFFULL, 0x8000000000000000ULL, 0x7FFFFFFFFFFFFFFFULL, 64, 65, 63, 0x123456789ABCDEF0ULL,
		0x80000000ULL, 0xFFFFFFFFULL, 0x8000000000000001ULL, 0x8000ULL, 0x80ULL
	};
	static const uint32_t unary32[] = {
		VM_RAW_I32_EQZ, VM_RAW_I32_CLZ, VM_RAW_I32_CTZ, VM_RAW_I32_POPCNT, VM_RAW_I32_EXTEND8_S, VM_RAW_I32_EXTEND16_S,
		VM_RAW_I64_EXTEND_I32_S, VM_RAW_I64_EXTEND_I32_U
	};
	static const uint32_t unary64[] = {
		VM_RAW_I64_EQZ, VM_RAW_I64_CLZ, VM_RAW_I64_CTZ, VM_RAW_I64_POPCNT, VM_RAW_I64_EXTEND8_S, VM_RAW_I64_EXTEND16_S,
		VM_RAW_I64_EXTEND32_S, VM_RAW_I32_WRAP_I64
	};
	const uint64_t *edges;
	const uint32_t *unary;
	uint64_t args[2];
	uint64_t results[1];
	uint64_t expected;
	uint32_t edge_count;
	uint32_t unary_count;
	uint32_t width;
	uint32_t op;
	uint32_t first;
	uint32_t last;
	uint32_t index;
	uint32_t other;
	vm_value *function;
	char what[128];
	int traps;
	int reason;
	int status;
	unsigned wrong;
	unsigned slot_mark;

	/* The two widths. */
	for (width = 32U; width <= 64U; width += 32U) {
		edges = width == 32U ? edges32 : edges64;
		edge_count = width == 32U ? sizeof(edges32) / sizeof(edges32[0]) : sizeof(edges64) / sizeof(edges64[0]);
		first = width == 32U ? VM_RAW_I32_ADD : VM_RAW_I64_ADD;
		last = width == 32U ? VM_RAW_I32_GE_U : VM_RAW_I64_GE_U;

		/* Each binary operation: a unit r2 = r0 op r1. */
		for (op = first; op <= last; op++) {
			slot_mark = test_slot_count;
			test_begin();
			test_binary(op, 2, 0, 1);
			test_return(2);
			function = test_make_numbers(3, 2, 1);
			wrong = 0;
			for (index = 0; index < edge_count; index++) {
				for (other = 0; other < edge_count; other++) {
					args[0] = edges[index];
					args[1] = edges[other];
					results[0] = 0xABABABABABABABABULL;
					expected = test_expect(op, width, args[0], args[1], &traps, &reason);
					test_last_trap = -1;
					status = test_run(*function, args, 2, results, 1);
					if (traps) {
						if (status != VM_THROWN || test_last_trap != reason || results[0] != 0xABABABABABABABABULL)
							wrong++;
						test_clear_exception();
					} else if (status != 0 || results[0] != expected) {
						if (wrong == 0)
							printf("op %u: %llx %llx gave %llx (%d), not %llx\n", (unsigned)op, (unsigned long long)args[0],
							    (unsigned long long)args[1], (unsigned long long)results[0], status, (unsigned long long)expected);
						wrong++;
					}
				}
			}
			snprintf(what, sizeof(what), "%s over every pair of edges", vm_raw_ops[op].name);
			test_check(wrong == 0, "arithmetic", what);
			test_slot_count = slot_mark;
		}

		/* Each unary operation: a unit r1 = op r0. */
		unary = width == 32U ? unary32 : unary64;
		unary_count = width == 32U ? sizeof(unary32) / sizeof(unary32[0]) : sizeof(unary64) / sizeof(unary64[0]);
		for (op = 0; op < unary_count; op++) {
			slot_mark = test_slot_count;
			test_begin();
			test_unary(unary[op], 1, 0);
			test_return(1);
			function = test_make_numbers(2, 1, 1);
			wrong = 0;
			for (index = 0; index < edge_count; index++) {
				args[0] = edges[index];
				expected = test_expect_unary(unary[op], args[0]);
				status = test_run(*function, args, 1, results, 1);
				if (status != 0 || results[0] != expected) {
					if (wrong == 0)
						printf("op %u: %llx gave %llx (%d), not %llx\n", (unsigned)unary[op], (unsigned long long)args[0],
						    (unsigned long long)results[0], status, (unsigned long long)expected);
					wrong++;
				}
			}
			snprintf(what, sizeof(what), "%s over every edge", vm_raw_ops[unary[op]].name);
			test_check(wrong == 0, "unary", what);
			test_slot_count = slot_mark;
		}
	}
}

/* Constants, select, globals, branches and the table. */
static void
test_values(
	void)
{
	uint64_t args[3];
	uint64_t results[1];
	uint32_t branch;
	uint32_t table;
	uint32_t loop;
	uint32_t done;
	uint32_t index;
	vm_value *function;
	int status;
	unsigned wrong;

	/* select(a, b, c): a when c is not zero. */
	test_begin();
	test_three(VM_RAW_SELECT, 3, VM_RAW_WORD(0, 1), VM_RAW_WORD(2, 0));
	test_return(3);
	function = test_make_numbers(4, 3, 1);
	args[0] = 7;
	args[1] = 9;
	args[2] = 0x100000000ULL;
	status = test_run(*function, args, 3, results, 1);
	test_check(status == 0 && results[0] == 9, "select", "a condition whose low 32 bits are zero takes the second");
	args[2] = 2;
	status = test_run(*function, args, 3, results, 1);
	test_check(status == 0 && results[0] == 7, "select", "a condition that is not zero takes the first");

	/* Constants and globals: global 1 = constant, then read it back. */
	test_begin();
	test_three(VM_RAW_CONST64, 0, 0x89ABCDEFU, 0x01234567U);
	test_two(VM_RAW_GLOBAL_SET, 0, 1);
	test_two(VM_RAW_CONST32, 0, 0xFFFFFFFFU);
	test_two(VM_RAW_GLOBAL_GET, 1, 1);
	test_binary(VM_RAW_I64_ADD, 0, 0, 1);
	test_return(0);
	function = test_make_numbers(2, 0, 1);
	test_instance->values[1] = 0;
	status = test_run(*function, args, 0, results, 1);
	test_check(status == 0 && test_instance->values[1] == 0x0123456789ABCDEFULL, "global", "a global is written");
	test_check(results[0] == 0x0123456789ABCDEFULL + 0xFFFFFFFFULL, "global", "a CONST32 is zero-extended and a global is read back");

	/* The sum of 1 to n with a loop: r0 n, r1 the sum, r2 one. */
	test_begin();
	test_two(VM_RAW_ENTER, 1, 2);
	test_two(VM_RAW_CONST32, 2, 1);
	loop = test_length;
	branch = test_length;
	test_two(VM_RAW_BR_UNLESS, 0, 0);
	test_binary(VM_RAW_I64_ADD, 1, 1, 0);
	test_binary(VM_RAW_I64_SUB, 0, 0, 2);
	test_two(VM_RAW_JUMP, 0, loop - test_length);
	done = test_length;
	test_return(1);
	test_patch(branch, done);
	function = test_make_numbers(3, 1, 1);
	args[0] = 100000;
	status = test_run(*function, args, 1, results, 1);
	test_check(status == 0 && results[0] == 5000050000ULL, "loop", "the sum of 1 to 100000 is 5000050000");

	/* A switch on the index: 0 gives 10, 1 gives 20, 2 and more gives 30. */
	test_begin();
	table = test_length;
	test_one(VM_RAW_BR_TABLE, 0);
	test_emit(2);
	test_emit(0);
	test_emit(0);
	test_emit(0);
	for (index = 0; index < 3U; index++) {
		test_words[table + 2U + index] = test_length - table;
		test_two(VM_RAW_CONST32, 1, 10U * (index + 1U));
		test_return(1);
	}
	function = test_make_numbers(2, 1, 1);
	wrong = 0;
	for (index = 0; index < 6U; index++) {
		args[0] = index == 5U ? 0xFFFFFFFFU : index;
		status = test_run(*function, args, 1, results, 1);
		if (status != 0 || results[0] != (index == 0U ? 10U : index == 1U ? 20U : 30U))
			wrong++;
	}
	test_check(wrong == 0, "br_table", "each index goes to its target, and the rest to the last");

	/* ENTER zeroes what it covers. */
	test_begin();
	test_two(VM_RAW_ENTER, 1, 3);
	test_binary(VM_RAW_I64_ADD, 0, 1, 2);
	test_binary(VM_RAW_I64_ADD, 0, 0, 3);
	test_return(0);
	function = test_make_numbers(4, 1, 1);
	status = test_run(*function, args, 1, results, 1);
	test_check(status == 0 && results[0] == 0, "enter", "the locals are zero");
}

/* The memory, in bounds and past them, unaligned, little endian. */
static void
test_memory_case(
	void)
{
	static const struct {
		uint32_t op;
		uint32_t width;
		uint64_t expected;
		const char *name;
	} loads[] = {
		{ VM_RAW_I32_LOAD8_S, 1, 0xFFFFFF80ULL, "i32.load8_s" },
		{ VM_RAW_I32_LOAD8_U, 1, 0x80ULL, "i32.load8_u" },
		{ VM_RAW_I32_LOAD16_S, 2, 0xFFFF8180ULL, "i32.load16_s" },
		{ VM_RAW_I32_LOAD16_U, 2, 0x8180ULL, "i32.load16_u" },
		{ VM_RAW_I32_LOAD, 4, 0x83828180ULL, "i32.load" },
		{ VM_RAW_I64_LOAD8_S, 1, 0xFFFFFFFFFFFFFF80ULL, "i64.load8_s" },
		{ VM_RAW_I64_LOAD8_U, 1, 0x80ULL, "i64.load8_u" },
		{ VM_RAW_I64_LOAD16_S, 2, 0xFFFFFFFFFFFF8180ULL, "i64.load16_s" },
		{ VM_RAW_I64_LOAD16_U, 2, 0x8180ULL, "i64.load16_u" },
		{ VM_RAW_I64_LOAD32_S, 4, 0xFFFFFFFF83828180ULL, "i64.load32_s" },
		{ VM_RAW_I64_LOAD32_U, 4, 0x83828180ULL, "i64.load32_u" },
		{ VM_RAW_I64_LOAD, 8, 0x8786858483828180ULL, "i64.load" }
	};
	static const struct {
		uint32_t op;
		uint32_t width;
		const char *name;
	} stores[] = {
		{ VM_RAW_STORE8, 1, "store8" },
		{ VM_RAW_STORE16, 2, "store16" },
		{ VM_RAW_STORE32, 4, "store32" },
		{ VM_RAW_STORE64, 8, "store64" }
	};
	unsigned char before[64];
	uint64_t args[2];
	uint64_t results[1];
	uint32_t index;
	uint32_t at;
	uint32_t byte;
	uint32_t start;
	vm_value *function;
	int status;
	int good;
	unsigned slot_mark;

	test_memory_object.bytes = test_memory;
	test_memory_object.size = 64U;

	/* Each load: at 3 (unaligned), at the last place, and one past it; offset 2 is added to the address. */
	for (index = 0; index < sizeof(loads) / sizeof(loads[0]); index++) {
		slot_mark = test_slot_count;
		test_begin();
		test_three(loads[index].op, 0, VM_RAW_WORD(0, 1), 2);
		test_return(1);
		function = test_make_numbers(2, 1, 1);
		for (at = 0; at < 64U; at++)
			test_memory[at] = (unsigned char)at;
		for (byte = 0; byte < 8U; byte++)
			test_memory[5U + byte] = (unsigned char)(0x80U + byte);
		args[0] = 3;
		status = test_run(*function, args, 1, results, 1);
		test_check(status == 0 && results[0] == loads[index].expected, "load", loads[index].name);
		args[0] = 64U - 2U - loads[index].width;
		status = test_run(*function, args, 1, results, 1);
		test_check(status == 0, "load edge", loads[index].name);
		args[0] = 64U - 2U - loads[index].width + 1U;
		test_last_trap = -1;
		status = test_run(*function, args, 1, results, 1);
		test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_MEMORY, "load past", loads[index].name);
		test_clear_exception();
		test_slot_count = slot_mark;
	}

	/* Each store: at the last place, one past (nothing is written), and unaligned with little-endian bytes. */
	for (index = 0; index < sizeof(stores) / sizeof(stores[0]); index++) {
		slot_mark = test_slot_count;
		test_begin();
		test_three(stores[index].op, 0, VM_RAW_WORD(0, 1), 1);
		test_return(0);
		function = test_make_numbers(2, 2, 0);
		memset(test_memory, 0xEE, 64U);
		args[1] = 0x0807060504030201ULL;
		args[0] = 2;
		status = test_run(*function, args, 2, results, 0);
		good = status == 0;
		for (byte = 0; byte < 64U; byte++) {
			start = 3U;
			if (byte >= start && byte < start + stores[index].width)
				good = good && test_memory[byte] == (unsigned char)(byte - start + 1U);
			else
				good = good && test_memory[byte] == 0xEEU;
		}
		test_check(good, "store unaligned", stores[index].name);
		args[0] = 64U - 1U - stores[index].width;
		status = test_run(*function, args, 2, results, 0);
		test_check(status == 0 && test_memory[63] == (unsigned char)stores[index].width, "store edge", stores[index].name);
		memcpy(before, test_memory, sizeof(before));
		args[0] = 64U - 1U - stores[index].width + 1U;
		args[1] = 0xF1F2F3F4F5F6F7F8ULL;
		test_last_trap = -1;
		status = test_run(*function, args, 2, results, 0);
		test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_MEMORY, "store past", stores[index].name);
		test_check(memcmp(before, test_memory, sizeof(before)) == 0, "store past writes nothing", stores[index].name);
		test_clear_exception();
		test_slot_count = slot_mark;
	}

	/* The address and the offset do not wrap: 0xFFFFFFFF + 0xFFFFFFFF is past any memory. */
	test_begin();
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 1), 0xFFFFFFFFU);
	test_return(1);
	function = test_make_numbers(2, 1, 1);
	args[0] = 0xFFFFFFFFU;
	test_last_trap = -1;
	status = test_run(*function, args, 1, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_MEMORY, "offset", "the sum does not wrap");
	test_clear_exception();

	/* The size in pages. */
	test_memory_object.size = TEST_MEMORY_BYTES;
	test_begin();
	test_one(VM_RAW_MEMORY_SIZE, 0);
	test_return(0);
	function = test_make_numbers(1, 0, 1);
	status = test_run(*function, args, 0, results, 1);
	test_check(status == 0 && results[0] == 2, "memory.size", "two pages of 64 KiB are 2");

	/* An instance without a memory has none of any byte. */
	test_instance->raw.memory = &vm_raw_no_memory;
	status = test_run(*function, args, 0, results, 1);
	test_check(status == 0 && results[0] == 0, "no memory", "its size is 0");
	test_begin();
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 1), 0);
	test_return(1);
	function = test_make_numbers(2, 1, 1);
	args[0] = 0;
	test_last_trap = -1;
	status = test_run(*function, args, 1, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_MEMORY, "no memory", "a load traps");
	test_clear_exception();
	test_instance->raw.memory = &test_memory_object;
	test_memory_object.size = 64U;
}

/* Rows 11 and 12: the host's instructions, and a memory two instances have. */
static void
test_host_calls(
	void)
{
	uint64_t args[2];
	uint64_t results[2];
	vm_value *function;
	vm_value *sum;
	vm_value *grower;
	uint32_t index;
	int named;
	int status;

	/* A function of the host's: a unit of one CALL_HOST, which a CALL calls like any other. */
	test_begin();
	test_host_call(TEST_HOST_SUM);
	test_return(0);
	sum = test_make_numbers(2, 2, 1);
	test_set_function(4, *sum);
	test_begin();
	test_call(0, 2, 1, 4);
	test_return(0);
	function = test_make_numbers(2, 2, 1);
	args[0] = 40;
	args[1] = 2;
	test_operation_calls = 0;
	status = test_run(*function, args, 2, results, 1);
	test_check(status == 0 && results[0] == 42 && test_operation_calls == 1U, "row 11 import", "the host runs it");

	/* MEMORY_GROW gives the old pages, and the memory is read again after it: 1 before and 2 after. */
	test_memory[8] = 1;
	test_memory_grown[8] = 2;
	test_begin();
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 1), 0);
	test_two(VM_RAW_CONST32, 3, 1U);
	test_two(VM_RAW_MEMORY_GROW, 4, VM_RAW_WORD(3, 0));
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 2), 0);
	test_binary(VM_RAW_I32_ADD, 1, 1, 2);
	test_unary(VM_RAW_MOVE, 2, 4);
	test_return(1);
	function = test_make_numbers(5, 1, 2);
	args[0] = 8;
	test_memory_object.bytes = test_memory;
	test_memory_object.size = 65536U;
	status = test_run(*function, args, 1, results, 2);
	test_check(status == 0 && results[0] == 3 && results[1] == 1, "row 11 grow", "1 before, 2 after, one old page");

	/* A store past the old size works after the growth. */
	test_begin();
	test_two(VM_RAW_CONST32, 2, 1U);
	test_two(VM_RAW_MEMORY_GROW, 2, VM_RAW_WORD(2, 0));
	test_three(VM_RAW_STORE8, 0, VM_RAW_WORD(0, 1), 0);
	test_return(0);
	function = test_make_numbers(3, 2, 0);
	test_memory_object.bytes = test_memory;
	test_memory_object.size = 64U;
	args[0] = 1000;
	args[1] = 9;
	status = test_run(*function, args, 2, results, 0);
	test_check(status == 0 && test_memory_grown[1000] == 9, "row 11 grow", "a store past the old size");

	/* There is no COLD operation, and none of a function that is not WebAssembly's. */
	named = 0;
	for (index = 0; index < VM_RAW_OP_COUNT; index++) {
		if (strcmp(vm_raw_ops[index].name, "COLD") == 0)
			named = 1;
	}
	test_check(!named, "row 11", "there is no COLD");
	test_row("row 11", "the host's instructions and functions");

	/* Row 12: instance two grows the memory that instance one reads, through a call across them. */
	test_memory_object.bytes = test_memory;
	test_memory_object.size = 64U;
	test_memory[8] = 1;
	test_memory_grown[8] = 5;
	test_begin();
	test_two(VM_RAW_CONST32, 0, 1U);
	test_two(VM_RAW_MEMORY_GROW, 0, VM_RAW_WORD(0, 0));
	test_return(0);
	grower = test_make_in(&test_other_slot, 1, 1, TEST_NUMBERS(0, 0), 0);
	test_set_function(10, *grower);
	test_begin();
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 1), 0);
	test_call(3, 0, 0, 10);
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 2), 0);
	test_one(VM_RAW_MEMORY_SIZE, 0);
	test_unary(VM_RAW_MOVE, 4, 0);
	test_binary(VM_RAW_I32_ADD, 1, 1, 2);
	test_unary(VM_RAW_MOVE, 2, 4);
	test_return(1);
	function = test_make_numbers(5, 1, 2);
	args[0] = 8;
	status = test_run(*function, args, 1, results, 2);
	test_check(status == 0 && results[0] == 6 && results[1] == 2, "row 12 across", "the caller sees the other instance's growth");

	/* The other instance reads the grown memory in a run of its own. */
	test_begin();
	test_one(VM_RAW_MEMORY_SIZE, 0);
	test_two(VM_RAW_CONST32, 1, 8U);
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(1, 1), 0);
	test_return(0);
	function = test_make_in(&test_other_slot, 2, 2, TEST_NUMBERS(0, 2), 0);
	status = test_run(*function, args, 0, results, 2);
	test_check(status == 0 && results[0] == 2 && results[1] == 5, "row 12 other", "the other instance sees it");
	test_memory_object.bytes = test_memory;
	test_memory_object.size = 64U;
	test_row("row 12", "two instances share a memory");
}

/* A throw and a trap in the third frame end every frame, and tell where each stood. */
static void
test_throwing(
	void)
{
	uint64_t args[1];
	uint64_t results[1];
	vm_value *inner;
	vm_value *middle;
	vm_value *outer;
	uint32_t host_at;
	uint32_t middle_call_at;
	uint32_t outer_call_at;
	char expected[128];
	int status;

	/* inner: a move and the host's throw; middle and outer: a move and a call.  Line 3, 2, 1; column offset + 1. */
	test_begin();
	test_position_line = 3;
	test_unary(VM_RAW_MOVE, 0, 0);
	host_at = test_length;
	test_host_call(TEST_HOST_THROW);
	test_return(0);
	test_position_line = 0;
	inner = test_make_numbers(1, 1, 1);
	test_set_function(6, *inner);
	test_begin();
	test_position_line = 2;
	test_unary(VM_RAW_MOVE, 0, 0);
	middle_call_at = test_length;
	test_call(0, 1, 1, 6);
	test_return(0);
	test_position_line = 0;
	middle = test_make_numbers(1, 1, 1);
	test_set_function(7, *middle);
	test_begin();
	test_position_line = 1;
	test_unary(VM_RAW_MOVE, 0, 0);
	test_unary(VM_RAW_MOVE, 0, 0);
	outer_call_at = test_length;
	test_call(0, 1, 1, 7);
	test_return(0);
	test_position_line = 0;
	outer = test_make_numbers(1, 1, 1);

	args[0] = 1;
	results[0] = 5;
	status = test_run(*outer, args, 1, results, 1);
	test_check(status == VM_THROWN && results[0] == 5, "throw", "the host's throw leaves the run and writes nothing");
	test_check(test_realm->stack_top == 0, "throw", "every frame is popped");
	test_put_exception();
	test_clear_exception();
	test_check(test_script_true("e instanceof RangeError && e.message === 'host threw'"), "throw", "the exception is the host's");

	/* The places: the throwing instruction, then each call that waits. */
	snprintf(expected, sizeof(expected), "3:%u < 2:%u < 1:%u", (unsigned)host_at + 1U, (unsigned)middle_call_at + 1U,
	    (unsigned)outer_call_at + 1U);
	test_check(strcmp(test_realm->throw_stack, expected) == 0, "row 8 throw places", "each frame stands at its instruction");
	if (strcmp(test_realm->throw_stack, expected) != 0)
		printf("throw_stack \"%s\", not \"%s\"\n", test_realm->throw_stack, expected);
	test_check(test_realm->throw_line == 3U && test_realm->throw_column == host_at + 1U, "row 8 throw places", "the throw is at the inner frame");
	test_row("row 8", "a waiting frame stands at its calling instruction");

	/* A trap (UNREACHABLE) three frames down. */
	test_begin();
	test_one(VM_RAW_UNREACHABLE, 0);
	inner = test_make_numbers(1, 1, 1);
	test_set_function(6, *inner);
	test_last_trap = -1;
	status = test_run(*outer, args, 1, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_UNREACHABLE, "trap", "unreachable traps through the frames");
	test_check(test_realm->stack_top == 0, "trap", "every frame is popped");
	test_clear_exception();
}

/* The other thread: waits, then asks the task to end. */
static void *
test_requester(
	void *context)
{
	struct test_request *request;
	struct timespec delay;

	request = context;
	delay.tv_sec = request->delay_ms / 1000U;
	delay.tv_nsec = (long)(request->delay_ms % 1000U) * 1000000L;
	nanosleep(&delay, NULL);
	vm_heap_request_termination(request->heap, request->task);
	return NULL;
}

/* Calls a function that does not end while another thread asks the task to end. */
static void
test_stop_case(
	const char *name,
	vm_value function)
{
	struct test_request request;
	struct vm_raw_values arguments;
	struct vm_raw_values returned;
	pthread_t thread;
	uint64_t args[1];
	uint64_t results[1];
	int status;

	args[0] = 1;
	arguments.numbers = args;
	arguments.references = NULL;
	returned.numbers = results;
	returned.references = NULL;
	request.heap = test_heap;
	request.delay_ms = 200;
	request.task = vm_heap_task_begin(test_heap);
	if (pthread_create(&thread, NULL, test_requester, &request) != 0)
		exit(2);
	status = vm_raw_call(test_realm, function, TEST_NUMBERS(1, 1), arguments, returned);
	vm_heap_task_end(test_heap);
	pthread_join(thread, NULL);
	test_check(status == VM_TERMINATED, name, "the task leaves with VM_TERMINATED");
	test_check(test_realm->stack_top == 0, name, "every frame is popped");
}

/* A loop with no end stops when another thread asks. */
static void
test_stopping(
	void)
{
	uint64_t args[1];
	uint64_t results[1];
	vm_value *jump;
	vm_value *branch_loop;
	vm_value *body;
	uint32_t top;
	int status;

	/* A jump to itself. */
	test_begin();
	test_two(VM_RAW_JUMP, 0, 0);
	jump = test_make_numbers(1, 1, 1);
	test_stop_case("stop jump", *jump);

	/* A loop that calls a function and branches back while r0 is not zero. */
	test_begin();
	test_return(0);
	body = test_make_numbers(1, 1, 1);
	test_set_function(6, *body);
	test_begin();
	top = test_length;
	test_call(0, 1, 1, 6);
	test_two(VM_RAW_BR_IF, 0, top - test_length);
	test_return(0);
	branch_loop = test_make_numbers(1, 1, 1);
	test_stop_case("stop call loop", *branch_loop);

	/* The realm runs the next call. */
	args[0] = 4;
	status = test_run(test_instance->functions[0], args, 1, results, 1);
	test_check(status == 0 && results[0] == 24, "stop after", "4! is 24 after the stops");
}

/* Makes a young object with a tag, held by nothing but the weak reference. */
static void
test_young_object(
	struct vm_weak *weak,
	const char *tag)
{
	char script[64];
	vm_value made;
	int status;

	snprintf(script, sizeof(script), "({ tag: '%s' })", tag);
	made = test_evaluate(script);
	memset(weak, 0, sizeof(*weak));
	status = vm_weak_add(test_heap, weak, made);
	if (status != 0)
		exit(2);
}

/*
 * What a reference register holds stays alive through a collection, which
 * moves it and follows it there; the number registers are not looked at, even
 * when their bits are a cell's address.
 */
static void
test_collecting(
	void)
{
	struct vm_weak kept;
	struct vm_weak dropped;
	uint64_t args[3];
	uint64_t results[4];
	uint64_t held;
	vm_value *function;
	vm_value *inner;
	vm_value *garbage;
	vm_value *outer;
	uint32_t index;
	int status;

	/* A function of two numbers and a reference, with a reference local, that collects and gives back all four. */
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return_wide(0, 2);
	function = test_make(4, 2, VM_RAW_SHAPE(2, 2, 1, 2));

	/* The reference is the object; the numbers are its old bits and an address inside it. */
	test_young_object(&kept, "kept");
	test_young_object(&dropped, "dropped");
	held = kept.value;
	args[0] = held;
	args[1] = held + 8U;
	test_arguments[0] = held;
	test_results[1] = VM_VALUE_UNDEFINED;
	status = test_call_values(*function, VM_RAW_SHAPE(2, 2, 1, 2), args, results);
	test_check(status == 0, "gc", "the function returns");
	test_check(results[0] == held && results[1] == held + 8U, "gc", "a number that looks like a cell stays as it was");
	test_check(kept.value != held, "gc", "the collection moved the object");
	test_check(test_results[0] == kept.value && test_arguments[0] == kept.value, "gc", "the reference register followed the object");
	test_check(test_results[1] == VM_VALUE_NULL, "gc", "a reference local begins null");
	test_check(dropped.value == VM_VALUE_EMPTY, "gc", "the collection did run: the object nothing held is gone");
	test_check(test_is_object(kept.value, "kept"), "gc", "the object keeps its property");
	test_arguments[0] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	vm_weak_remove(test_heap, &kept);
	vm_weak_remove(test_heap, &dropped);

	/* A function with a reference parameter and a local that collects. */
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return(0);
	inner = test_make(2, 0, VM_RAW_SHAPE(0, 0, 1, 0));
	test_set_function(1, *inner);

	/* A function that leaves cells' addresses on the stack where the next callee's frame goes. */
	test_begin();
	for (index = 0; index < 6U; index++)
		test_three(VM_RAW_CONST64, index, 0x10U, 0x7F00U);
	test_return(0);
	garbage = test_make_numbers(6, 0, 0);
	test_set_function(2, *garbage);

	/* One whose registers are all reference locals, collecting on the garbage. */
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return(0);
	function = test_make(4, 0, TEST_NUMBERS(0, 0));
	test_set_function(3, *function);

	/* The garbage, then the reference locals over it; then the call with a reference argument. */
	test_begin();
	test_call(0, 0, 0, 2U);
	test_call(0, 0, 0, 3U);
	test_call_wide(0, 0, VM_RAW_WORD(1, 0), 0, 1U);
	test_return_wide(0, 0);
	outer = test_make(5, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_young_object(&kept, "outer");
	held = kept.value;
	test_arguments[0] = held;
	status = test_call_values(*outer, VM_RAW_SHAPE(0, 0, 1, 1), args, results);
	test_check(status == 0, "gc", "the calls return, over cells' addresses left on the stack");
	test_check(kept.value != held && test_results[0] == kept.value, "gc", "the caller's reference followed the object");
	test_check(test_is_object(kept.value, "outer"), "gc", "the object a callee had keeps its property");
	test_arguments[0] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	vm_weak_remove(test_heap, &kept);
}

/*
 * Twenty levels of a function of (i32 externref i64 externref) ->
 * (i64, externref externref), each making young and full collections: the
 * parameters, the locals and the results name the same objects all the way,
 * and the numbers are as passed.
 */
static void
test_recursion(
	void)
{
	struct vm_weak first;
	struct vm_weak second;
	uint64_t args[2];
	uint64_t results[1];
	uint32_t branch;
	uint32_t base;
	vm_value *function;
	int status;

	/*
	 * r0 the depth, r1 x, r2 one, r3 depth - 1 and then x from the callee,
	 * r4 x; r5 and r6 the references, r7 and r8 the locals that keep them.
	 */
	test_begin();
	test_host_call(TEST_HOST_KEEP);
	branch = test_length;
	test_two(VM_RAW_BR_UNLESS, 0, 0);
	test_two(VM_RAW_CONST32, 2, 1U);
	test_binary(VM_RAW_I32_SUB, 3, 0, 2);
	test_unary(VM_RAW_MOVE, 4, 1);
	test_call_wide(3, VM_RAW_WORD(2, 1), VM_RAW_WORD(2, 2), 5, 8);
	test_host_call(TEST_HOST_COMPARE);
	test_return_wide(3, 5);
	base = test_length;
	test_return_wide(1, 5);
	test_patch(branch, base);
	function = test_make(9, 5, VM_RAW_SHAPE(2, 1, 2, 2));
	test_set_function(8, *function);

	test_young_object(&first, "ra");
	test_young_object(&second, "rb");
	test_arguments[0] = first.value;
	test_arguments[1] = second.value;
	args[0] = 20;
	args[1] = 0x0123456789ABCDEFULL;
	results[0] = 0;
	test_compares = 0;
	test_compare_failures = 0;
	test_results[0] = VM_VALUE_NULL;
	test_results[1] = VM_VALUE_NULL;
	status = test_call_values(*function, VM_RAW_SHAPE(2, 1, 2, 2), args, results);
	test_check(status == 0 && results[0] == args[1], "row 13 gc", "x comes back");
	test_check(test_compares == 20U && test_compare_failures == 0U, "row 13 gc", "every level kept its registers");
	test_check(test_results[0] == first.value && test_results[1] == second.value, "row 13 gc", "the results are the objects");
	test_check(test_arguments[0] == first.value && test_arguments[1] == second.value, "row 13 gc", "so are the arguments");
	test_check(test_is_object(first.value, "ra") && test_is_object(second.value, "rb"), "row 13 gc", "they keep their properties");
	test_check(test_realm->stack_top == 0, "row 13 gc", "no frame is left");
	test_arguments[0] = VM_VALUE_NULL;
	test_arguments[1] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	test_results[1] = VM_VALUE_NULL;
	vm_weak_remove(test_heap, &first);
	vm_weak_remove(test_heap, &second);
	test_row("row 13", "references through 20 levels of young and full collections");
}

/*
 * Three frames that hold references, left by a trap, the host's throw, a
 * stack that runs out and a request to end: every frame goes, the next
 * collection is well, and an object only the frames held dies.
 */
static void
test_exits(
	void)
{
	static const char *const names[] = { "exit trap", "exit throw", "exit depth", "exit stop" };
	struct vm_weak first;
	struct vm_weak second;
	struct vm_raw_values arguments;
	struct vm_raw_values returned;
	uint64_t args[1];
	vm_value *outer;
	vm_value *middle;
	vm_value *inner;
	uint32_t way;
	int status;

	/*
	 * Each level: r0 a number, r1 and r2 the references, r3 and r4 the
	 * locals that keep them after the host's copy.
	 */
	test_begin();
	test_host_call(TEST_HOST_KEEP);
	test_call_wide(0, VM_RAW_WORD(1, 0), VM_RAW_WORD(2, 0), 1, 12);
	test_return(0);
	outer = test_make(5, 1, VM_RAW_SHAPE(1, 0, 2, 0));
	test_begin();
	test_host_call(TEST_HOST_KEEP);
	test_call_wide(0, VM_RAW_WORD(1, 0), VM_RAW_WORD(2, 0), 1, 13);
	test_return(0);
	middle = test_make(5, 1, VM_RAW_SHAPE(1, 0, 2, 0));
	test_set_function(12, *middle);

	args[0] = 1;
	arguments.numbers = args;
	arguments.references = test_arguments;
	returned.numbers = NULL;
	returned.references = NULL;

	for (way = 0; way < 4U; way++) {
		/* The third level leaves in one of the ways. */
		test_begin();
		if (way == 2U) {
			test_call_wide(0, VM_RAW_WORD(1, 0), VM_RAW_WORD(2, 0), 1, 13);
			test_return(0);
		} else {
			test_host_call(TEST_HOST_KEEP);
			if (way == 0U)
				test_one(VM_RAW_UNREACHABLE, 0);
			if (way == 1U) {
				test_host_call(TEST_HOST_THROW);
				test_return(0);
			}
			if (way == 3U) {
				test_host_call(TEST_HOST_STOP);
				test_two(VM_RAW_JUMP, 0, 0);
			}
		}
		inner = test_make(5, 1, VM_RAW_SHAPE(1, 0, 2, 0));
		test_set_function(13, *inner);

		test_young_object(&first, "first");
		test_young_object(&second, "second");
		test_arguments[0] = first.value;
		test_arguments[1] = second.value;
		test_last_trap = -1;
		test_task = vm_heap_task_begin(test_heap);
		status = vm_raw_call(test_realm, *outer, VM_RAW_SHAPE(1, 0, 2, 0), arguments, returned);
		vm_heap_task_end(test_heap);

		if (way == 3U)
			test_check(status == VM_TERMINATED, names[way], "the task ends");
		else
			test_check(status == VM_THROWN, names[way], "the call throws");
		if (way == 0U)
			test_check(test_last_trap == VM_RAW_TRAP_UNREACHABLE, names[way], "it is the trap");
		test_check(test_realm->stack_top == 0, names[way], "every frame is popped");
		test_clear_exception();

		/* Only the frames held the objects now. */
		test_arguments[0] = VM_VALUE_NULL;
		test_arguments[1] = VM_VALUE_NULL;
		test_check(first.value != VM_VALUE_EMPTY, names[way], "the object lived while the frames did");
		vm_heap_minor_collect(test_heap);
		vm_heap_collect(test_heap);
		test_check(first.value == VM_VALUE_EMPTY && second.value == VM_VALUE_EMPTY, names[way], "the objects die");
		vm_weak_remove(test_heap, &first);
		vm_weak_remove(test_heap, &second);
	}
	test_row("row 13 exits", "trap, throw, deep recursion and termination leave nothing");
}

/* Checks a changed unit, and fills a function with one that passes. */
static void
test_mutant(
	const struct vm_code *model,
	unsigned *made,
	unsigned *other)
{
	uint32_t bad;
	int error;

	bad = 0;
	error = vm_raw_check(model, &test_instance->raw, &bad);
	if (error != 0) {
		if (error != EINVAL)
			(*other)++;
		return;
	}
	(*made)++;
	error = vm_raw_function_new(test_realm, &test_instance_slot, model->raw_type, 0U, &test_slots[60]);
	if (error != 0)
		exit(2);
	error = vm_raw_function_fill(test_heap, test_slots[60], model, &bad);
	if (error != 0)
		(*other)++;
}

/* Each word and each count of the good units changed is either taken or refused with EINVAL, and nothing breaks. */
static void
test_mutations(
	void)
{
	struct vm_code model;
	struct vm_code changed_model;
	uint32_t *words;
	uint32_t original;
	uint32_t changed[4];
	uint64_t shapes[4];
	uint32_t counts[4];
	unsigned unit;
	unsigned made;
	unsigned other;
	uint32_t at;
	uint32_t kind;

	made = 0;
	other = 0;
	for (unit = 0; unit < test_model_count; unit++) {
		model = test_models[unit];
		words = model.words;
		for (at = 0; at < model.word_count; at++) {
			original = words[at];
			changed[0] = 0;
			changed[1] = 0xFFFFFFFFU;
			changed[2] = original + 1U;
			changed[3] = ~original;
			for (kind = 0; kind < 4U; kind++) {
				words[at] = changed[kind];
				test_mutant(&model, &made, &other);
			}
			words[at] = original;
		}

		/* The counts of the frame and the shape, changed the same ways. */
		for (kind = 0; kind < 4U; kind++) {
			counts[0] = 0;
			counts[1] = 0xFFFFFFFFU;
			counts[2] = model.raw_numbers + 1U;
			counts[3] = ~model.raw_numbers;
			changed_model = model;
			changed_model.raw_numbers = counts[kind];
			test_mutant(&changed_model, &made, &other);
			counts[2] = model.register_count + 1U;
			counts[3] = ~model.register_count;
			changed_model = model;
			changed_model.register_count = counts[kind];
			test_mutant(&changed_model, &made, &other);
			shapes[0] = 0;
			shapes[1] = UINT64_MAX;
			shapes[2] = model.raw_shape + 1U;
			shapes[3] = ~model.raw_shape;
			changed_model = model;
			changed_model.raw_shape = shapes[kind];
			test_mutant(&changed_model, &made, &other);
		}
		vm_heap_collect(test_heap);
	}
	test_check(test_model_count != 0, "mutations", "there are units to change");
	test_check(other == 0, "mutations", "every changed unit is taken or EINVAL");
	printf("mutations: %u units, %u changed units taken\n", test_model_count, made);
}
