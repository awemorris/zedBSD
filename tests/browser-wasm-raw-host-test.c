/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code units of raw numbers that WebAssembly's functions are made of
 * (vm/raw.h, vm/raw.c), assembled by hand: the check of a unit, calls and
 * results, a stack that runs out, the arithmetic at the edges of 32 and 64
 * bits (against answers worked out here with 128-bit numbers and bit by
 * bit), the memory, the host's calls, throws through several frames, a
 * request to end, and the collector keeping what a raw register holds.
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

/* The functions, globals and pinned function values one test instance has. */
#define TEST_FUNCTIONS		8U
#define TEST_GLOBALS		4U

/* The bytes of each of the two buffers the memory may be. */
#define TEST_MEMORY_BYTES	(2U * 65536U)

/* The words one assembled unit may have. */
#define TEST_WORDS		8192U

/* The sub-operations of this test's COLD instructions (their third word). */
#define TEST_COLD_GROW		1U
#define TEST_COLD_COLLECT	2U
#define TEST_COLD_THROW		3U

/* The most seconds a case may take before the alarm ends the program. */
#define TEST_CASE_SECONDS	60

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

/* The instance, its value kept, and the two memories it may show. */
static struct test_instance *test_instance;
static vm_value test_instance_slot;
static unsigned char test_memory[TEST_MEMORY_BYTES];
static unsigned char test_memory_grown[TEST_MEMORY_BYTES];

/* The values of the functions the test calls from C, pinned. */
static vm_value test_slots[64];
static unsigned test_slot_count;

/* What the host saw: the last trap's reason and the counts of its calls. */
static int test_last_trap;
static unsigned test_function_calls;
static unsigned test_cold_calls;

/* The function the host fills a lazy entry with. */
static vm_value test_lazy_value;

/* The unit being assembled. */
static uint32_t test_words[TEST_WORDS];
static uint32_t test_length;

/* The reference registers of the unit being assembled. */
static uint32_t test_reference_first;
static uint32_t test_reference_count;

/* The source positions of the unit being assembled, one an instruction, when asked for. */
static struct vm_position test_positions[TEST_WORDS];
static uint32_t test_position_count;
static int test_position_line;

/* The valid units made, whose words the mutation pass changes. */
static struct vm_code test_models[256];
static uint32_t *test_model_words[256];
static unsigned test_model_count;

static void test_check(int condition, const char *name, const char *what);
static int test_trap(struct vm_realm *realm, enum vm_raw_trap reason);
static int test_function(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
static int test_cold(struct vm_realm *realm, struct vm_raw_instance *instance, const uint32_t *words, uint64_t *registers);
static void test_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static int test_sum(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void test_begin(void);
static uint32_t test_op(uint32_t op, uint32_t a);
static void test_emit(uint32_t word);
static void test_one(uint32_t op, uint32_t a);
static void test_two(uint32_t op, uint32_t a, uint32_t second);
static void test_three(uint32_t op, uint32_t a, uint32_t second, uint32_t third);
static void test_binary(uint32_t op, uint32_t d, uint32_t left, uint32_t right);
static void test_unary(uint32_t op, uint32_t d, uint32_t value);
static void test_return(uint32_t first, uint32_t count);
static void test_call(uint32_t first, uint32_t arguments, uint32_t results, uint32_t index);
static void test_cold_instruction(uint32_t first, uint32_t operation);
static void test_patch(uint32_t branch, uint32_t target);
static struct vm_code *test_code(uint32_t registers, uint32_t parameters, int keep);
static vm_value *test_make(uint32_t registers, uint32_t parameters);
static int test_run(vm_value function, const uint64_t *args, uint32_t count, uint64_t *results, uint32_t result_count);
static int test_script_true(const char *script);
static void test_clear_exception(void);
static void test_put_exception(void);
static void test_refused(const char *name, uint32_t registers, uint32_t parameters, uint32_t functions, uint32_t globals, uint32_t expected_offset);
static uint64_t test_expect(uint32_t op, uint32_t width, uint64_t left, uint64_t right, int *traps, int *reason);
static uint64_t test_expect_unary(uint32_t op, uint64_t value);
static void test_stop_case(const char *name, vm_value function);
static void test_checking(void);
static void test_calls(void);
static void test_depth(void);
static void test_arithmetic(void);
static void test_memory_case(void);
static void test_host_calls(void);
static void test_throwing(void);
static void test_stopping(void);
static void test_young_object(struct vm_weak *weak);
static int test_object_keeps(const struct vm_weak *weak);
static void test_collecting(void);
static void test_values(void);
static void test_mutations(void);
static void *test_requester(void *context);

/* The host of this test's instances. */
static const struct vm_raw_host test_host = { test_trap, test_function, test_cold };

/* The class of the instance's body: it traces the functions. */
static const struct vm_native_class test_class = {
	{ "wasm-raw-test-instance", test_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/*
 * Makes a heap, a realm and an instance, then runs every group of cases.
 */
int
main(
	void)
{
	struct vm_native *native;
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

	/* The instance's body, kept by a pinned slot. */
	native = vm_native_new(test_heap, &test_class, sizeof(struct test_instance));
	if (native == NULL)
		return 2;
	test_instance = (struct test_instance *)(void *)native;
	test_instance_slot = vm_value_cell(native);
	status = vm_pin_global(test_heap, &test_instance_slot);
	if (status != 0)
		return 2;
	test_instance->raw.host = &test_host;
	test_instance->raw.memory = test_memory;
	test_instance->raw.memory_bytes = 64U;
	test_instance->raw.functions = test_instance->functions;
	test_instance->raw.function_count = TEST_FUNCTIONS;
	test_instance->raw.globals = test_instance->globals;
	test_instance->raw.global_count = TEST_GLOBALS;
	for (index = 0; index < TEST_GLOBALS; index++)
		test_instance->globals[index] = &test_instance->values[index];

	/* The lazy entry's and the function values' slots. */
	test_lazy_value = VM_VALUE_EMPTY;
	status = vm_pin_global(test_heap, &test_lazy_value);
	if (status != 0)
		return 2;
	for (index = 0; index < sizeof(test_slots) / sizeof(test_slots[0]); index++) {
		status = vm_pin_global(test_heap, &test_slots[index]);
		if (status != 0)
			return 2;
	}

	/* Every group, each under an alarm. */
	alarm(TEST_CASE_SECONDS);
	test_checking();
	alarm(TEST_CASE_SECONDS);
	test_calls();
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

/* The host's making of a lazy function: the value set for it. */
static int
test_function(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	uint32_t index)
{
	UNUSED_PARAMETER(realm);

	test_function_calls++;
	vm_native_write(test_heap, &instance->native, &instance->functions[index], test_lazy_value);
	return 0;
}

/* The host's COLD instructions, and the calls of functions that are not WebAssembly's. */
static int
test_cold(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	const uint32_t *words,
	uint64_t *registers)
{
	uint32_t first;
	uint32_t arguments;
	uint32_t index;
	uint64_t sum;
	int status;

	test_cold_calls++;
	first = words[0] >> 16;

	/* A call of a function that is not WebAssembly's gives the sum of its arguments in the first result. */
	if ((words[0] & 0xFFFFU) == VM_RAW_CALL) {
		arguments = words[1] & 0xFFFFU;
		sum = 0;
		for (index = 0; index < arguments; index++)
			sum += registers[first + index];
		if ((words[1] >> 16) != 0U)
			registers[first] = sum;
		return 0;
	}

	/* The sub-operation of a COLD instruction. */
	switch (words[2]) {
	case TEST_COLD_GROW:
		/* The memory moves to the other buffer, which is longer. */
		instance->memory = test_memory_grown;
		instance->memory_bytes = TEST_MEMORY_BYTES;
		return 0;
	case TEST_COLD_COLLECT:
		vm_heap_collect(test_heap);
		return 0;
	case TEST_COLD_THROW:
		status = vm_throw_range_error(realm, "host threw");
		return status;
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

/* A native function, which stands for an import from JavaScript. */
static int
test_sum(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Starts a unit, with no words and no positions. */
static void
test_begin(
	void)
{
	test_length = 0;
	test_position_count = 0;
	test_reference_first = 0;
	test_reference_count = 0;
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

/* Appends a return of count registers from first. */
static void
test_return(
	uint32_t first,
	uint32_t count)
{
	test_two(VM_RAW_RETURN, first, count);
}

/* Appends a call. */
static void
test_call(
	uint32_t first,
	uint32_t arguments,
	uint32_t results,
	uint32_t index)
{
	test_one(VM_RAW_CALL, first);
	test_emit(VM_RAW_WORD(arguments, results));
	test_emit(index);
	test_emit(0);
}

/* Appends a COLD instruction of this test's. */
static void
test_cold_instruction(
	uint32_t first,
	uint32_t operation)
{
	test_three(VM_RAW_COLD, first, 3U, operation);
}

/* Puts in a branch at word offset branch the difference to target. */
static void
test_patch(
	uint32_t branch,
	uint32_t target)
{
	test_words[branch + 1U] = target - branch;
}

/* Makes the code of the assembled unit, which must pass; keeps its words for the mutations when asked. */
static struct vm_code *
test_code(
	uint32_t registers,
	uint32_t parameters,
	int keep)
{
	struct vm_code model;
	struct vm_code *code;
	uint32_t bad;
	int error;

	memset(&model, 0, sizeof(model));
	model.words = test_words;
	model.word_count = test_length;
	model.register_count = registers;
	model.parameter_count = parameters;
	model.flags = VM_CODE_WASM;
	model.source_start = TEST_FUNCTIONS;
	model.source_end = TEST_GLOBALS;
	model.raw_reference_first = test_reference_first;
	model.raw_reference_count = test_reference_count;
	if (test_position_count != 0) {
		model.positions = test_positions;
		model.position_count = test_position_count;
	}
	error = vm_code_create(test_heap, &model, &code, &bad);
	if (error != 0) {
		printf("unit refused at %u (error %d)\n", (unsigned)bad, error);
		return NULL;
	}

	/* A copy of the words, for the mutation pass. */
	if (keep && test_model_count < sizeof(test_models) / sizeof(test_models[0])) {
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
	return code;
}

/* Makes the function of the assembled unit, pinned in a slot of the test's, whose data is the instance. */
static vm_value *
test_make(
	uint32_t registers,
	uint32_t parameters)
{
	struct vm_function *function;
	struct vm_code *code;
	vm_value *slot;

	code = test_code(registers, parameters, 1);
	if (code == NULL) {
		test_check(0, "unit", "a unit of the test passes the check");
		exit(1);
	}
	function = vm_function_create(test_realm, code);
	if (function == NULL)
		exit(2);
	slot = &test_slots[test_slot_count++];
	*slot = vm_value_cell(function);
	function = vm_function_of(*slot);
	vm_write(test_heap, function, &function->data, test_instance_slot);
	return slot;
}

/* Calls a function as one task. */
static int
test_run(
	vm_value function,
	const uint64_t *args,
	uint32_t count,
	uint64_t *results,
	uint32_t result_count)
{
	int status;

	(void)vm_heap_task_begin(test_heap);
	status = vm_raw_call(test_realm, function, args, count, results, result_count);
	vm_heap_task_end(test_heap);
	return status;
}

/* Runs a script and tells whether its value is true. */
static int
test_script_true(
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
	return status == 0 && result == VM_VALUE_TRUE;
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

/* Checks that the assembled unit is refused with EINVAL at an offset. */
static void
test_refused(
	const char *name,
	uint32_t registers,
	uint32_t parameters,
	uint32_t functions,
	uint32_t globals,
	uint32_t expected_offset)
{
	struct vm_code model;
	struct vm_code *code;
	uint32_t bad;
	int error;

	memset(&model, 0, sizeof(model));
	model.words = test_words;
	model.word_count = test_length;
	model.register_count = registers;
	model.parameter_count = parameters;
	model.flags = VM_CODE_WASM;
	model.source_start = functions;
	model.source_end = globals;
	model.raw_reference_first = test_reference_first;
	model.raw_reference_count = test_reference_count;
	bad = 0xFFFFFFFFU;
	error = vm_code_create(test_heap, &model, &code, &bad);
	test_check(error == EINVAL, name, "the unit is refused with EINVAL");
	test_check(error != EINVAL || bad == expected_offset, name, "the position of the fault is told");
}

/* Row 1: the check of a unit refuses what would break the memory, and says where. */
static void
test_checking(
	void)
{
	struct vm_code model;
	struct vm_code *code;
	struct wb_buffer out;
	struct vm_handler handler;
	uint32_t bad;
	int error;

	/* A register past the frame: the move's destination. */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 0);
	test_return(0, 1);
	test_refused("check register write", 2, 1, 0, 0, 0);

	/* A register read past the frame. */
	test_begin();
	test_unary(VM_RAW_MOVE, 0, 2);
	test_return(0, 1);
	test_refused("check register read", 2, 1, 0, 0, 0);

	/* A branch into the middle of an instruction. */
	test_begin();
	test_two(VM_RAW_JUMP, 0, 1U);
	test_return(0, 1);
	test_refused("check jump middle", 1, 1, 0, 0, 0);

	/* A branch past the end. */
	test_begin();
	test_two(VM_RAW_JUMP, 0, 100U);
	test_return(0, 1);
	test_refused("check jump past", 1, 1, 0, 0, 0);

	/* An instruction cut off by the end. */
	test_begin();
	test_return(0, 1);
	test_emit(test_op(VM_RAW_CONST64, 0));
	test_emit(1);
	test_refused("check truncated", 1, 1, 0, 0, 2);

	/* An operation there is none of. */
	test_begin();
	test_emit(test_op(VM_RAW_OP_COUNT, 0));
	test_return(0, 1);
	test_refused("check unknown", 1, 1, 0, 0, 0);

	/* A global and a function past their counts. */
	test_begin();
	test_two(VM_RAW_GLOBAL_GET, 0, 2U);
	test_return(0, 1);
	test_refused("check global", 1, 1, 0, 2, 0);
	test_begin();
	test_call(0, 1, 1, 3U);
	test_return(0, 1);
	test_refused("check function", 1, 1, 3, 0, 0);

	/* Reference registers past the frame, the second with a sum that would wrap. */
	test_begin();
	test_return(0, 1);
	test_reference_first = 1;
	test_reference_count = 2;
	test_refused("check references past", 2, 1, 0, 0, 0);
	test_begin();
	test_return(0, 1);
	test_reference_first = 0xFFFFFFFFU;
	test_reference_count = 2;
	test_refused("check references wrap", 2, 1, 0, 0, 0);

	/* A number written into a reference register: by a constant, a load's value, ENTER and a call's result. */
	test_begin();
	test_two(VM_RAW_CONST32, 1, 1U);
	test_return(0, 1);
	test_reference_first = 1;
	test_reference_count = 1;
	test_refused("check reference constant", 3, 1, 0, 0, 0);
	test_begin();
	test_three(VM_RAW_I32_LOAD, 0, VM_RAW_WORD(0, 1), 0);
	test_return(0, 1);
	test_reference_first = 1;
	test_reference_count = 1;
	test_refused("check reference load", 3, 1, 0, 0, 0);
	test_begin();
	test_two(VM_RAW_ENTER, 0, 2U);
	test_return(0, 1);
	test_reference_first = 1;
	test_reference_count = 2;
	test_refused("check reference enter", 3, 1, 0, 0, 0);
	test_begin();
	test_call(0, 2, 2, 0);
	test_return(0, 1);
	test_reference_first = 1;
	test_reference_count = 1;
	test_refused("check reference result", 3, 1, 1, 0, 0);

	/* A call's and a return's range past the frame. */
	test_begin();
	test_call(1, 1, 2, 0);
	test_return(0, 1);
	test_refused("check call range", 2, 1, 1, 0, 0);
	test_begin();
	test_return(1, 2);
	test_refused("check return range", 2, 1, 0, 0, 0);
	test_begin();
	test_two(VM_RAW_ENTER, 1, 2U);
	test_return(0, 1);
	test_refused("check enter range", 2, 1, 0, 0, 0);

	/* A BR_TABLE whose count does not fit the unit. */
	test_begin();
	test_two(VM_RAW_BR_TABLE, 0, 0x7FFFFFFFU);
	test_emit(0);
	test_return(0, 1);
	test_refused("check br_table count", 1, 1, 0, 0, 0);

	/* A unit that runs off its end. */
	test_begin();
	test_unary(VM_RAW_MOVE, 0, 0);
	test_refused("check falls off", 1, 1, 0, 0, 2);

	/* An exception handler, which the loop does not have yet. */
	test_begin();
	test_return(0, 1);
	memset(&handler, 0, sizeof(handler));
	handler.end = test_length;
	memset(&model, 0, sizeof(model));
	model.words = test_words;
	model.word_count = test_length;
	model.register_count = 1;
	model.parameter_count = 1;
	model.flags = VM_CODE_WASM;
	model.handlers = &handler;
	model.handler_count = 1;
	bad = 0;
	error = vm_code_create(test_heap, &model, &code, &bad);
	test_check(error == EINVAL, "check handler", "a unit with a handler is refused");

	/* A good unit is made raw, and is written out by the dump. */
	test_begin();
	test_binary(VM_RAW_I32_ADD, 2, 0, 1);
	test_return(2, 1);
	code = test_code(3, 2, 1);
	test_check(code != NULL, "check good", "a good unit passes");
	if (code != NULL) {
		test_check((code->flags & VM_CODE_RAW) != 0U, "check good", "a unit of WebAssembly's is raw");
		wb_buffer_init(&out);
		error = vm_code_dump(code, &out);
		test_check(error == 0, "check dump", "the dump is written");
		test_check(out.length != 0 && memmem(out.data, out.length, "I32_ADD", 7) != NULL, "check dump", "the dump names the operation");
		wb_buffer_release(&out);
	}
}

/* Row 2: calls, results and their counts. */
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
	 * fact(n) = n == 0 ? 1 : n * fact(n - 1), in i64 (the example of
	 * the design): r0 n, r1 the test, r2 the one, r3 the call.
	 */
	test_begin();
	test_unary(VM_RAW_I64_EQZ, 1, 0);
	branch = test_length;
	test_two(VM_RAW_BR_IF, 1, 0);
	test_three(VM_RAW_CONST64, 2, 1, 0);
	test_binary(VM_RAW_I64_SUB, 3, 0, 2);
	test_call(3, 1, 1, 0);
	test_binary(VM_RAW_I64_MUL, 0, 0, 3);
	test_return(0, 1);
	base = test_length;
	test_three(VM_RAW_CONST64, 1, 1, 0);
	test_return(1, 1);
	test_patch(branch, base);
	fact = test_make(4, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[0], *fact);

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
	test_return(2, 2);
	swap = test_make(4, 2);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[1], *swap);
	args[0] = 10;
	args[1] = 3;
	status = test_run(*swap, args, 2, results, 2);
	test_check(status == 0 && results[0] == 3 && results[1] == 10, "two results", "swap(10, 3) is 3, 10");

	/* A caller takes both results: swap(10, 3) then 3 - 10 = -7, an i32. */
	test_begin();
	test_call(0, 2, 2, 1);
	test_binary(VM_RAW_I32_SUB, 2, 0, 1);
	test_return(2, 1);
	caller = test_make(3, 2);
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
	test_return(0, 1);
	caller = test_make(4, 2);
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 23, "call above", "10 + 3 + 10 is 23");

	/* No result. */
	test_begin();
	test_return(0, 0);
	nothing = test_make(1, 0);
	results[0] = 77;
	status = test_run(*nothing, args, 0, results, 0);
	test_check(status == 0 && results[0] == 77, "no result", "nothing is written");

	/* 1000 results, the numbers from 0 to 999, taken by C and by a caller. */
	test_begin();
	for (index = 0; index < 1000U; index++)
		test_two(VM_RAW_CONST32, index, index);
	test_return(0, 1000);
	many = test_make(1000, 0);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[2], *many);
	status = test_run(*many, args, 0, results, 1000);
	same = status == 0;
	for (index = 0; index < 1000U; index++)
		same = same && results[index] == index;
	test_check(same, "1000 results", "each result is its number");
	test_begin();
	test_call(0, 0, 1000, 2);
	test_return(0, 1000);
	caller = test_make(1000, 0);
	memset(results, 0, sizeof(results));
	status = test_run(*caller, args, 0, results, 1000);
	same = status == 0;
	for (index = 0; index < 1000U; index++)
		same = same && results[index] == index;
	test_check(same, "1000 results called", "each result is its number");

	/* Counts that are not the function's, and a function that is none, are EINVAL with nothing written. */
	results[0] = 77;
	status = test_run(*swap, args, 1, results, 2);
	test_check(status == EINVAL, "counts", "too few arguments are EINVAL");
	status = test_run(*swap, args, 2, results, 1);
	test_check(status == EINVAL && results[0] == 77, "counts", "another count of results is EINVAL and writes nothing");
	status = test_run(VM_VALUE_UNDEFINED, args, 0, results, 0);
	test_check(status == EINVAL, "counts", "a value that is no function is EINVAL");
	test_check(test_realm->stack_top == 0, "counts", "no frame is left");

	/* A callee whose parameters are not as the call says. */
	test_begin();
	test_call(0, 1, 2, 1);
	test_return(0, 1);
	caller = test_make(2, 1);
	status = test_run(*caller, args, 1, results, 1);
	test_check(status == EINVAL, "call counts", "a call with another count of arguments is EINVAL");
	test_begin();
	test_call(0, 2, 1, 1);
	test_return(0, 1);
	caller = test_make(2, 2);
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == EINVAL, "call counts", "a callee with another count of results is EINVAL");
}

/* Row 3: a stack that runs out is a RangeError, and the realm goes on. */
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
	test_return(0, 1);
	again = test_make(1, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[3], *again);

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
	test_return(0, 1);
	again = test_make(4001, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[3], *again);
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
			test_return(2, 1);
			function = test_make(3, 2);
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
			test_return(1, 1);
			function = test_make(2, 1);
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
	test_return(3, 1);
	function = test_make(4, 3);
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
	test_return(0, 1);
	function = test_make(2, 0);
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
	test_return(1, 1);
	test_patch(branch, done);
	function = test_make(3, 1);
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
		test_return(1, 1);
	}
	function = test_make(2, 1);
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
	test_return(0, 1);
	function = test_make(4, 1);
	status = test_run(*function, args, 1, results, 1);
	test_check(status == 0 && results[0] == 0, "enter", "the locals are zero");
}

/* Row 7: the memory, in bounds and past them, unaligned, little endian. */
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

	test_instance->raw.memory = test_memory;
	test_instance->raw.memory_bytes = 64U;

	/* Each load: at 3 (unaligned), at the last place, and one past it; offset 2 is added to the address. */
	for (index = 0; index < sizeof(loads) / sizeof(loads[0]); index++) {
		slot_mark = test_slot_count;
		test_begin();
		test_three(loads[index].op, 0, VM_RAW_WORD(0, 1), 2);
		test_return(1, 1);
		function = test_make(2, 1);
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
		test_return(0, 0);
		function = test_make(2, 2);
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
	test_return(1, 1);
	function = test_make(2, 1);
	args[0] = 0xFFFFFFFFU;
	test_last_trap = -1;
	status = test_run(*function, args, 1, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_MEMORY, "offset", "the sum does not wrap");
	test_clear_exception();

	/* The size in pages. */
	test_instance->raw.memory_bytes = TEST_MEMORY_BYTES;
	test_begin();
	test_one(VM_RAW_MEMORY_SIZE, 0);
	test_return(0, 1);
	function = test_make(1, 0);
	status = test_run(*function, args, 0, results, 1);
	test_check(status == 0 && results[0] == 2, "memory.size", "two pages of 64 KiB are 2");
	test_instance->raw.memory_bytes = 64U;
}

/* Row 8: the host's calls, a lazy function, and the memory read again afterwards. */
static void
test_host_calls(
	void)
{
	uint64_t args[2];
	uint64_t results[1];
	vm_value *function;
	vm_value *lazy;
	struct vm_function *native;
	int status;

	/* A function that is not WebAssembly's is called by the host: the sum of the arguments. */
	native = vm_function_create_native(test_realm, "sum", 2, test_sum);
	if (native == NULL)
		exit(2);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[4], vm_value_cell(native));
	test_begin();
	test_call(0, 2, 1, 4);
	test_return(0, 1);
	function = test_make(2, 2);
	args[0] = 40;
	args[1] = 2;
	test_cold_calls = 0;
	status = test_run(*function, args, 2, results, 1);
	test_check(status == 0 && results[0] == 42 && test_cold_calls == 1U, "import", "the host runs a function that is not WebAssembly's");

	/* A function filled by the host at its first call, once. */
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 0, 0);
	test_return(0, 1);
	lazy = test_make(1, 1);
	test_lazy_value = *lazy;
	test_instance->functions[5] = VM_VALUE_EMPTY;
	test_begin();
	test_call(0, 1, 1, 5);
	test_return(0, 1);
	function = test_make(1, 1);
	test_function_calls = 0;
	args[0] = 21;
	status = test_run(*function, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42, "lazy", "the filled function runs");
	status = test_run(*function, args, 1, results, 1);
	test_check(status == 0 && results[0] == 42 && test_function_calls == 1U, "lazy", "it is filled once");

	/* The host moves and grows the memory: the next load reads the new one. */
	test_memory[8] = 1;
	test_memory_grown[8] = 2;
	test_begin();
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 1), 0);
	test_cold_instruction(0, TEST_COLD_GROW);
	test_three(VM_RAW_I32_LOAD8_U, 0, VM_RAW_WORD(0, 2), 0);
	test_binary(VM_RAW_I32_ADD, 1, 1, 2);
	test_return(1, 1);
	function = test_make(3, 1);
	args[0] = 8;
	test_instance->raw.memory = test_memory;
	test_instance->raw.memory_bytes = 64U;
	status = test_run(*function, args, 1, results, 1);
	test_check(status == 0 && results[0] == 3, "memory after cold", "1 before the growth and 2 after it");

	/* A store past the old size works after the growth. */
	test_begin();
	test_cold_instruction(0, TEST_COLD_GROW);
	test_three(VM_RAW_STORE8, 0, VM_RAW_WORD(0, 1), 0);
	test_return(0, 0);
	function = test_make(2, 2);
	test_instance->raw.memory = test_memory;
	test_instance->raw.memory_bytes = 64U;
	args[0] = 1000;
	args[1] = 9;
	status = test_run(*function, args, 2, results, 0);
	test_check(status == 0 && test_memory_grown[1000] == 9, "memory after cold", "a store past the old size");

	test_instance->raw.memory = test_memory;
	test_instance->raw.memory_bytes = 64U;
}

/* Row 9: a throw and a trap in the third frame end every frame, and tell where each stood. */
static void
test_throwing(
	void)
{
	uint64_t args[1];
	uint64_t results[1];
	vm_value *inner;
	vm_value *middle;
	vm_value *outer;
	uint32_t cold_at;
	uint32_t middle_call_at;
	uint32_t outer_call_at;
	char expected[128];
	int status;

	/* inner: a move and the host's throw; middle and outer: a move and a call.  Line 3, 2, 1; column offset + 1. */
	test_begin();
	test_position_line = 3;
	test_unary(VM_RAW_MOVE, 0, 0);
	cold_at = test_length;
	test_cold_instruction(0, TEST_COLD_THROW);
	test_return(0, 1);
	test_position_line = 0;
	inner = test_make(1, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[6], *inner);
	test_begin();
	test_position_line = 2;
	test_unary(VM_RAW_MOVE, 0, 0);
	middle_call_at = test_length;
	test_call(0, 1, 1, 6);
	test_return(0, 1);
	test_position_line = 0;
	middle = test_make(1, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[7], *middle);
	test_begin();
	test_position_line = 1;
	test_unary(VM_RAW_MOVE, 0, 0);
	test_unary(VM_RAW_MOVE, 0, 0);
	outer_call_at = test_length;
	test_call(0, 1, 1, 7);
	test_return(0, 1);
	test_position_line = 0;
	outer = test_make(1, 1);

	args[0] = 1;
	results[0] = 5;
	status = test_run(*outer, args, 1, results, 1);
	test_check(status == VM_THROWN && results[0] == 5, "throw", "the host's throw leaves the run and writes nothing");
	test_check(test_realm->stack_top == 0, "throw", "every frame is popped");
	test_put_exception();
	test_clear_exception();
	test_check(test_script_true("e instanceof RangeError && e.message === 'host threw'"), "throw", "the exception is the host's");

	/* The places: the throwing instruction, then each call that waits. */
	snprintf(expected, sizeof(expected), "3:%u < 2:%u < 1:%u", (unsigned)cold_at + 1U, (unsigned)middle_call_at + 1U,
	    (unsigned)outer_call_at + 1U);
	test_check(strcmp(test_realm->throw_stack, expected) == 0, "throw places", "each frame stands at its instruction");
	if (strcmp(test_realm->throw_stack, expected) != 0)
		printf("throw_stack \"%s\", not \"%s\"\n", test_realm->throw_stack, expected);
	test_check(test_realm->throw_line == 3U && test_realm->throw_column == cold_at + 1U, "throw places", "the throw is at the inner frame");

	/* A trap (UNREACHABLE) three frames down. */
	test_begin();
	test_one(VM_RAW_UNREACHABLE, 0);
	inner = test_make(1, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[6], *inner);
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
	pthread_t thread;
	uint64_t args[1];
	uint64_t results[1];
	int status;

	args[0] = 1;
	request.heap = test_heap;
	request.delay_ms = 200;
	request.task = vm_heap_task_begin(test_heap);
	if (pthread_create(&thread, NULL, test_requester, &request) != 0)
		exit(2);
	status = vm_raw_call(test_realm, function, args, 1, results, 1);
	vm_heap_task_end(test_heap);
	pthread_join(thread, NULL);
	test_check(status == VM_TERMINATED, name, "the task leaves with VM_TERMINATED");
	test_check(test_realm->stack_top == 0, name, "every frame is popped");
}

/* Row 10: a loop with no end stops when another thread asks. */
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
	jump = test_make(1, 1);
	test_stop_case("stop jump", *jump);

	/* A loop that calls a function and branches back while r0 is not zero. */
	test_begin();
	test_return(0, 1);
	body = test_make(1, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[6], *body);
	test_begin();
	top = test_length;
	test_call(0, 1, 1, 6);
	test_two(VM_RAW_BR_IF, 0, top - test_length);
	test_return(0, 1);
	branch_loop = test_make(1, 1);
	test_stop_case("stop call loop", *branch_loop);

	/* The realm runs the next call. */
	args[0] = 4;
	status = test_run(test_instance->functions[0], args, 1, results, 1);
	test_check(status == 0 && results[0] == 24, "stop after", "4! is 24 after the stops");
}

/* Makes a young object held by nothing but the weak reference. */
static void
test_young_object(
	struct vm_weak *weak)
{
	static const char source[] = "({ tag: 42 })";
	struct js_syntax_error error;
	uint16_t units[32];
	vm_value made;
	size_t length;
	size_t index;
	int status;

	length = sizeof(source) - 1U;
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)source[index];
	made = VM_VALUE_UNDEFINED;
	status = js_run_script(test_realm, units, length, 0, &made, &error);
	if (status != 0)
		exit(2);
	memset(weak, 0, sizeof(*weak));
	status = vm_weak_add(test_heap, weak, made);
	if (status != 0)
		exit(2);
}

/* Tells whether the object the weak reference holds still has its property. */
static int
test_object_keeps(
	const struct vm_weak *weak)
{
	vm_value key;
	int status;

	key = vm_key_from_ascii(test_heap, "o");
	status = vm_put_global(test_realm, key, weak->value, 0);
	if (status != 0)
		exit(2);
	return test_script_true("o.tag === 42");
}

/*
 * Row 11: what a reference register holds stays alive through a collection,
 * which moves it and follows it there; the other registers are not looked at,
 * even when their bits are a cell's address.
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
	test_cold_instruction(0, TEST_COLD_COLLECT);
	test_return(0, 4);
	test_reference_first = 2;
	test_reference_count = 2;
	function = test_make(4, 3);

	/* The reference is the object; the numbers are its old bits and an address inside it. */
	test_young_object(&kept);
	test_young_object(&dropped);
	held = kept.value;
	args[0] = held;
	args[1] = held + 8U;
	args[2] = held;
	status = test_run(*function, args, 3, results, 4);
	test_check(status == 0, "gc", "the function returns");
	test_check(results[0] == held && results[1] == held + 8U, "gc", "a number that looks like a cell stays as it was");
	test_check(kept.value != held, "gc", "the collection moved the object");
	test_check(results[2] == kept.value, "gc", "the reference register followed the object");
	test_check(results[3] == VM_VALUE_UNDEFINED, "gc", "a reference local begins undefined");
	test_check(dropped.value == VM_VALUE_EMPTY, "gc", "the collection did run: the object nothing held is gone");
	test_check(test_object_keeps(&kept), "gc", "the object keeps its property");
	vm_weak_remove(test_heap, &kept);
	vm_weak_remove(test_heap, &dropped);

	/* A frame of WebAssembly's calls one with a reference parameter, which gets its value and follows it. */
	test_begin();
	test_cold_instruction(0, TEST_COLD_COLLECT);
	test_return(0, 0);
	test_reference_first = 0;
	test_reference_count = 2;
	inner = test_make(2, 1);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[1], *inner);

	/* A function that leaves cells' addresses on the stack where the next callee's frame goes. */
	test_begin();
	for (index = 0; index < 4U; index++)
		test_three(VM_RAW_CONST64, index, 0x10U, 0x7F00U);
	test_return(0, 0);
	garbage = test_make(4, 0);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[2], *garbage);

	/* One whose registers are all reference locals, collecting on the garbage. */
	test_begin();
	test_cold_instruction(0, TEST_COLD_COLLECT);
	test_return(0, 0);
	test_reference_first = 0;
	test_reference_count = 4;
	function = test_make(4, 0);
	vm_native_write(test_heap, &test_instance->raw.native, &test_instance->functions[3], *function);

	/* The garbage, then the reference locals over it; then the call with a reference argument. */
	test_begin();
	test_call(1, 0, 0, 2U);
	test_call(1, 0, 0, 3U);
	test_call(0, 1, 0, 1U);
	test_return(0, 1);
	test_reference_first = 0;
	test_reference_count = 1;
	outer = test_make(5, 1);
	test_young_object(&kept);
	held = kept.value;
	args[0] = held;
	status = test_run(*outer, args, 1, results, 1);
	test_check(status == 0, "gc", "the calls return, over cells' addresses left on the stack");
	test_check(kept.value != held && results[0] == kept.value, "gc", "the caller's reference followed the object");
	test_check(test_object_keeps(&kept), "gc", "the object a callee had keeps its property");
	vm_weak_remove(test_heap, &kept);

	/* A reference parameter cannot be given a number's register. */
	test_begin();
	test_two(VM_RAW_CONST32, 1, 7U);
	test_call(1, 1, 0, 1U);
	test_return(0, 0);
	outer = test_make(2, 0);
	status = test_run(*outer, args, 0, results, 0);
	test_check(status == EINVAL, "gc", "a number is not passed for a reference");
}

/* Condition 3: each word of the good units changed is either taken or refused with EINVAL, and nothing breaks. */
static void
test_mutations(
	void)
{
	struct vm_code model;
	struct vm_code *code;
	uint32_t *words;
	uint32_t original;
	uint32_t changed[4];
	uint32_t bad;
	unsigned unit;
	unsigned made;
	unsigned other;
	uint32_t at;
	uint32_t kind;
	int error;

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
				bad = 0;
				error = vm_code_create(test_heap, &model, &code, &bad);
				if (error == 0)
					made++;
				else if (error != EINVAL)
					other++;
			}
			words[at] = original;
		}
		vm_heap_collect(test_heap);
	}
	test_check(test_model_count != 0, "mutations", "there are units to change");
	test_check(other == 0, "mutations", "every changed unit is taken or EINVAL");
	printf("mutations: %u units, %u changed units taken\n", test_model_count, made);
}
