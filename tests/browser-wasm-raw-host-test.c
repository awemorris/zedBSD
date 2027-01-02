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
 * frames, the handlers of a unit (what they catch, what they never catch, the
 * numbers and references an exception carries, the collector meanwhile, and
 * the check of the handlers), a request to end, and the collector keeping and following what a
 * reference register holds; calls in the place of a return (their frames
 * do not move, whatever the two frames' sizes and however the arguments
 * overlap, across instances and through tables); and, where the heap compiles these units to
 * machine code, that a loop's unit is compiled, traps the same compiled, that
 * the collector follows a reference a compiled call passes, that the machine
 * code of the comparisons, the shifts and the operations with an immediate
 * answers as the interpreter does, and that what one task compiles and the
 * share of the code region these units take are limited.
 */

#include "vm/vm.h"
#include "vm/bytecode.h"
#include "vm/raw.h"
#include "vm/internal.h"
#include "vm/jit/jit.h"
#include "wasm/instance.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"
#include "base/stats.h"

#include <errno.h>
#include <math.h>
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

/* The tables of an instance, of functions then of references, and the items each may hold; the segments. */
#define TEST_TABLES		2U
#define TEST_TABLE_ITEMS	4U
#define TEST_SEGMENTS		2U

/* The bytes of each of the two buffers the memory may be. */
#define TEST_MEMORY_BYTES	(2U * 65536U)

/* The rounds of calls a unit is given to have its machine code, a millisecond apart. */
#define TEST_COMPILE_ROUNDS	500U

/* The words one assembled unit may have. */
#define TEST_WORDS		8192U

/* The host's functions of CALL_HOST (its second word). */
#define TEST_HOST_SUM		1U
#define TEST_HOST_COLLECT	2U
#define TEST_HOST_THROW		3U
#define TEST_HOST_KEEP		4U
#define TEST_HOST_COMPARE	5U
#define TEST_HOST_STOP		6U
#define TEST_HOST_SCRIPT	7U
#define TEST_HOST_SEE		8U
#define TEST_HOST_TOP		9U

/* The calls in the place of a return of the deep cases, and the registers of a frame that no room is left for. */
#define TEST_TAIL_ROUNDS	1000000U
#define TEST_TAIL_HUGE		40000U

/* The tags of an instance, the most numbers and references an exception of this test carries, the handlers of a unit. */
#define TEST_TAGS		2U
#define TEST_PAYLOAD		4U
#define TEST_HANDLERS		4U

/* The depth a throw comes from, and how often it is thrown. */
#define TEST_THROW_DEPTH	1000U
#define TEST_THROW_ROUNDS	100000U

/* The entries of the functions this group's units call, which no other group uses. */
#define TEST_THROWING_ENTRY	11U
#define TEST_ADDER_ENTRY	12U

/* The pinned values of functions: the cases take them in turn, but for the last four, which serve as scratch. */
#define TEST_SLOTS		256U
#define TEST_SLOT_STUB		(TEST_SLOTS - 1U)
#define TEST_SLOT_REFUSED	(TEST_SLOTS - 2U)
#define TEST_SLOT_INSTANCE	(TEST_SLOTS - 3U)
#define TEST_SLOT_MUTANT	(TEST_SLOTS - 4U)

/* The units a lazy function may be compiled from. */
#define TEST_LAZY_MODELS	8U

/* The most seconds a case may take before the alarm ends the program. */
#define TEST_CASE_SECONDS	60

/* The shape of a function of numbers only. */
#define TEST_NUMBERS(parameters, results)	VM_RAW_SHAPE((parameters), (results), 0, 0)

/* A table of this test: the loop's part, then its items. */
struct test_table {
	struct vm_raw_table raw;
	vm_value items[TEST_TABLE_ITEMS];
};

/* An instance of this test: the loop's part, then the tables and the globals it owns. */
struct test_instance {
	struct vm_raw_instance raw;
	vm_value table_values[TEST_TABLES];
	struct vm_raw_table *tables[TEST_TABLES];
	vm_value functions[TEST_FUNCTIONS];
	uint64_t *globals[TEST_GLOBALS];
	uint64_t values[TEST_GLOBALS];
};

/* The body of an exception of this test: its tag, then what it carries. */
struct test_exception {
	struct vm_native native;
	uint32_t tag;
	uint32_t number_count;
	uint32_t reference_count;
	uint64_t numbers[TEST_PAYLOAD];
	vm_value references[TEST_PAYLOAD];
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
static vm_value test_slots[TEST_SLOTS];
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

/* The first instance's tables, the words the host last saw, and the value of a global of references. */
static struct test_table *test_tables_of[TEST_TABLES];
static uint32_t test_seen_words[4];
static vm_value test_global_reference;

/* The handlers of the unit being assembled. */
static struct vm_handler test_handlers[TEST_HANDLERS];
static uint32_t test_handler_count;

/* The function of a script a host function calls, its result, and the first reference register the host saw. */
static vm_value test_script_function;
static vm_value test_script_result;
static vm_value test_seen_value;

/* The frame the host first looked at, how often it looked, and how often the frame was elsewhere. */
static const uint64_t *test_top_place;
static unsigned test_top_looks;
static unsigned test_top_moves;

/* The task of the running call, which a host function may ask to end. */
static uint32_t test_task;

/* The unit being assembled. */
static uint32_t test_words[TEST_WORDS];
static uint32_t test_length;

/* The source positions of the unit being assembled, one an instruction, when asked for. */
static struct vm_position test_positions[TEST_WORDS];
static uint32_t test_position_count;
static struct vm_positions *test_packed;
static int test_position_line;

/* The valid units made for the first instance, whose words and counts the mutation pass changes. */
static struct vm_code test_models[512];
static uint32_t *test_model_words[512];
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
static void test_immediates(void);
static void test_fused_branches(void);
static void test_fused_unit(uint32_t branch, int backwards, uint32_t compare);
static void test_fused_refusals(void);
static void test_values(void);
static void test_memory_case(void);
static void test_host_calls(void);
static void test_throwing(void);
static void test_handler(uint32_t start, uint32_t end, uint32_t target, uint32_t exception_register);
static void test_throw(uint32_t first, uint32_t numbers, uint32_t references, uint32_t reference_first, uint32_t tag);
static void test_tag_take(uint32_t first, uint32_t numbers, uint32_t references, uint32_t reference_first, uint32_t exception_register,
    uint32_t tag);
static void test_tag_test(uint32_t destination, uint32_t exception_register, uint32_t tag);
static int test_exception_new(struct vm_realm *realm, const uint32_t *words, const uint64_t *registers);
static struct test_exception *test_exception_of(vm_value value);
static void test_exception_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static int test_exception_operation(struct vm_realm *realm, const uint32_t *words, uint64_t *registers);
static int test_marked(vm_value value);
static void test_set_script(const char *script);
static vm_value *test_host_unit(uint32_t host);
static vm_value *test_catcher(void);
static void test_catching(void);
static void test_nesting(void);
static void test_script_values(void);
static void test_uncatchable(void);
static void test_uncatchable_script(vm_value function, const char *script, int caught, const char *name);
static void test_carry_once(int moving);
static void test_carrying(void);
static void test_tag_answers(void);
static void test_handler_checks(void);
static void test_handler_refused(const char *name, uint32_t start, uint32_t end, uint32_t target, uint32_t reg, uint32_t offset);
static void test_deep_throw(void);
static void test_exceptions(void);
static void test_stopping(void);
static void test_young_object(struct vm_weak *weak, const char *tag);
static void test_collecting(void);
static int test_compiled_tier(const vm_value *function);
static void test_compiled(void);
static vm_value *test_add_unit(void);
static void test_hot(vm_value function, unsigned count);
static int test_hot_compiled(const vm_value *function, unsigned count);
static void test_compile_limits(void);
static void test_stop_compiled(void);
static void test_templates(void);
static void test_template(uint32_t op, uint32_t width, int immediate, uint32_t destination);
static void test_float_templates(void);
static void test_float_unary(uint32_t op, const uint64_t *edges, uint32_t count, uint64_t high);
static uint32_t test_double_edges(uint64_t *edges);
static uint32_t test_single_edges(uint64_t *edges);
static void test_recursion(void);
static void test_exits(void);
static void test_mutant(const struct vm_code *model, unsigned *made, unsigned *other);
static void test_mutations(void);
static void test_table_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static uint64_t test_f32(float value);
static uint64_t test_f64(double value);
static uint64_t test_step(uint32_t op, uint64_t left, uint64_t right, int *trap);
static void test_floats(void);
static void test_remainders(void);
static int test_bulk_step(uint32_t op, uint64_t to, uint64_t second, uint64_t length);
static void test_fill_places(void);
static int test_memory_is(unsigned first, unsigned count, unsigned value, unsigned step);
static void test_bulk(void);
static void test_reference_values(void);
static void test_tables(void);
static void test_set_item(uint32_t index, vm_value item);
static vm_value *test_caller(uint32_t type, uint32_t parameters);
static void test_indirect(void);
static void test_tail_call(uint32_t first, uint32_t parameters, uint32_t results, uint32_t index);
static void test_tail_indirect(uint32_t first, uint32_t parameters, uint32_t results, uint32_t index_register, uint32_t type);
static void test_top_begin(void);
static void test_other_function(uint32_t index, vm_value function);
static void test_tail(void);
static void test_tail_deep(void);
static void test_tail_places(void);
static void test_tail_table(void);
static void test_tail_leaving(void);
static void test_host_one(uint32_t op, uint32_t a, const uint32_t *words, uint32_t count);
static void test_host_group(void);
static void test_new_refusals(void);
static void test_every_operation(void);
static void *test_requester(void *context);
static vm_value *test_slot(void);

/* The host of this test's instances. */
static const struct vm_raw_host test_host = { test_trap, test_function, test_ready, test_operation };

/* The class of a table's body: it traces the items. */
static const struct vm_native_class test_table_class = {
	{ "wasm-raw-test-table", test_table_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* The class of an exception's body: it traces what it carries. */
static const struct vm_native_class test_exception_class = {
	{ "wasm-raw-test-exception", test_exception_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	VM_NATIVE_OWNED
};

/* The class of the instance's body: it traces the tables and the functions. */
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

	/* The value of the global of references. */
	test_global_reference = VM_VALUE_NULL;
	status = vm_pin_global(test_heap, &test_global_reference);
	if (status != 0)
		return 2;

	/* The script a host function calls, and what it gives. */
	test_script_function = VM_VALUE_UNDEFINED;
	status = vm_pin_global(test_heap, &test_script_function);
	if (status != 0)
		return 2;
	test_script_result = VM_VALUE_UNDEFINED;
	status = vm_pin_global(test_heap, &test_script_result);
	if (status != 0)
		return 2;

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

	/* Every group, each under an alarm; the compiled units first, while the code region has room. */
	alarm(TEST_CASE_SECONDS);
	test_compiled();
	alarm(TEST_CASE_SECONDS);
	test_templates();
	alarm(TEST_CASE_SECONDS);
	test_float_templates();
	alarm(TEST_CASE_SECONDS);
	test_compile_limits();
	alarm(TEST_CASE_SECONDS);
	test_stop_compiled();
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
	test_immediates();
	alarm(TEST_CASE_SECONDS);
	test_fused_branches();
	alarm(TEST_CASE_SECONDS);
	test_fused_refusals();
	alarm(TEST_CASE_SECONDS);
	test_values();
	alarm(TEST_CASE_SECONDS);
	test_memory_case();
	alarm(TEST_CASE_SECONDS);
	test_host_calls();
	alarm(TEST_CASE_SECONDS);
	test_throwing();
	alarm(TEST_CASE_SECONDS);
	test_exceptions();
	alarm(TEST_CASE_SECONDS);
	test_stopping();
	alarm(TEST_CASE_SECONDS);
	test_collecting();
	alarm(TEST_CASE_SECONDS);
	test_recursion();
	alarm(TEST_CASE_SECONDS);
	test_exits();
	alarm(TEST_CASE_SECONDS);
	test_floats();
	alarm(TEST_CASE_SECONDS);
	test_remainders();
	alarm(TEST_CASE_SECONDS);
	test_bulk();
	alarm(TEST_CASE_SECONDS);
	test_reference_values();
	alarm(TEST_CASE_SECONDS);
	test_tables();
	alarm(TEST_CASE_SECONDS);
	test_indirect();
	alarm(TEST_CASE_SECONDS);
	test_tail();
	alarm(TEST_CASE_SECONDS);
	test_host_group();
	alarm(TEST_CASE_SECONDS);
	test_new_refusals();
	alarm(TEST_CASE_SECONDS);
	test_every_operation();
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
	if (status != VM_THROWN)
		return status;

	/* As a trap of an instance's, which WebAssembly's code never catches. */
	vm_throw_uncatchable(realm);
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
	status = vm_raw_function_new(realm, slot, index, index, &test_slots[TEST_SLOT_STUB]);
	if (status != 0)
		return status;
	vm_native_write(test_heap, &instance->native, &instance->functions[index], test_slots[TEST_SLOT_STUB]);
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
	memcpy(test_seen_words, words, (size_t)vm_raw_ops[words[0] & 0xFFFFU].words * sizeof(uint32_t));

	/* A global of references passes through the host, the other table and segment instructions only reach it. */
	switch (words[0] & 0xFFFFU) {
	case VM_RAW_GLOBAL_GET_REF:
		registers[words[0] >> 16] = test_global_reference;
		return 0;
	case VM_RAW_GLOBAL_SET_REF:
		test_global_reference = registers[words[0] >> 16];
		return 0;
	case VM_RAW_MEMORY_INIT:
	case VM_RAW_DATA_DROP:
	case VM_RAW_TABLE_SET:
	case VM_RAW_TABLE_GROW:
	case VM_RAW_TABLE_FILL:
	case VM_RAW_TABLE_COPY:
	case VM_RAW_TABLE_INIT:
	case VM_RAW_ELEM_DROP:
		return 0;
	case VM_RAW_THROW:
	case VM_RAW_THROW_REF:
	case VM_RAW_TAG_TEST:
	case VM_RAW_TAG_TAKE:
		status = test_exception_operation(realm, words, registers);
		return status;
	default:
		break;
	}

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
	case TEST_HOST_SCRIPT:
		status = vm_call(realm, test_script_function, VM_VALUE_UNDEFINED, NULL, 0U, &test_script_result);
		return status;
	case TEST_HOST_SEE:
		test_seen_value = registers[first];
		return 0;
	case TEST_HOST_TOP:
		/* A call in the place of a return leaves the frame where it was, its end the top of the stack. */
		if (test_top_place == NULL)
			test_top_place = registers;
		if (registers != test_top_place || realm->stack_top != (uint32_t)(registers - realm->stack) + code->register_count)
			test_top_moves++;
		test_top_looks++;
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
	vm_visit_values(visitor, instance->table_values, TEST_TABLES);
	vm_visit_values(visitor, instance->functions, TEST_FUNCTIONS);
}

/* Traces the items of a table's body. */
static void
test_table_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct test_table *table;

	table = (struct test_table *)(void *)cell;
	vm_visit_values(visitor, table->items, TEST_TABLE_ITEMS);
}

/* Makes an instance's body, kept by a pinned slot, with the shared memory. */
static struct test_instance *
test_instance_new(
	vm_value *slot)
{
	struct vm_native *native;
	struct vm_native *made;
	struct test_instance *instance;
	struct test_table *table;
	unsigned index;
	unsigned item;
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

	/* A table of 4 functions and one of 3 references, all null. */
	for (index = 0; index < TEST_TABLES; index++) {
		made = vm_native_new(test_heap, &test_table_class, sizeof(struct test_table));
		if (made == NULL)
			exit(2);
		table = (struct test_table *)(void *)made;
		table->raw.items = table->items;
		table->raw.count = TEST_TABLE_ITEMS - index;
		for (item = 0; item < TEST_TABLE_ITEMS; item++)
			table->items[item] = VM_VALUE_NULL;
		vm_native_write(test_heap, &instance->raw.native, &instance->table_values[index], vm_value_cell(made));
		instance->tables[index] = &table->raw;
		if (slot == &test_instance_slot)
			test_tables_of[index] = table;
	}
	instance->raw.tables = instance->tables;
	instance->raw.table_count = TEST_TABLES;
	instance->raw.element_count = TEST_SEGMENTS;
	instance->raw.data_count = TEST_SEGMENTS;
	instance->raw.tag_count = TEST_TAGS;
	return instance;
}

/* Starts a unit, with no words and no positions. */
static void
test_begin(
	void)
{
	test_length = 0;
	test_position_count = 0;
	test_handler_count = 0;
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
	if (test_handler_count != 0) {
		model->handlers = test_handlers;
		model->handler_count = test_handler_count;
	}
	if (test_position_count != 0) {
		free(test_packed);
		assert(vm_positions_pack(test_positions, test_position_count, &test_packed) == 0);
		model->positions = test_packed;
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

	slot = test_slot();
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

	/* A copy of the words, for the mutation pass, which changes no handlers. */
	if (keep && test_handler_count == 0 && instance == &test_instance_slot &&
	    test_model_count < sizeof(test_models) / sizeof(test_models[0])) {
		test_model_words[test_model_count] = malloc((size_t)test_length * sizeof(uint32_t));
		if (test_model_words[test_model_count] == NULL)
			exit(2);
		memcpy(test_model_words[test_model_count], test_words, (size_t)test_length * sizeof(uint32_t));
		test_models[test_model_count] = model;
		test_models[test_model_count].words = test_model_words[test_model_count];
		test_models[test_model_count].positions = NULL;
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
	slot = &test_slots[TEST_SLOT_REFUSED];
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
	test_call_wide(0, 0, VM_RAW_WORD(2001, 0), 2, 0);
	test_return(0);
	test_refused("row 9 wide count", 3000, 2, TEST_NUMBERS(0, 0), 0);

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
	slot = test_slot();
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
	test_slots[TEST_SLOT_INSTANCE] = VM_VALUE_NULL;
	error = vm_raw_function_new(test_realm, &test_slots[TEST_SLOT_INSTANCE], 1U, 0U, &test_slots[TEST_SLOT_MUTANT]);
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
	stub = test_slot();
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
	stub = test_slot();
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
	stub = test_slot();
	status = vm_raw_function_new(test_realm, &test_instance_slot, 2U, 2U, stub);
	if (status != 0)
		exit(2);
	status = test_run(*stub, args, 2, results, 1);
	test_check(status == EINVAL, "row 6 from C", "another shape from C is EINVAL");

	/* The host's failure ends the run. */
	stub = test_slot();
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
			if (kind == VM_RAW_I32_REM_S - VM_RAW_I32_ADD)
				*reason = VM_RAW_TRAP_REMAINDER;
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
			if (kind == VM_RAW_I32_REM_U - VM_RAW_I32_ADD)
				*reason = VM_RAW_TRAP_REMAINDER;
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

/*
 * Every i32 operation with an immediate against the form of two registers and
 * the answer worked out bit by bit, over every pair of edge values: the
 * immediate on the right, and the upper half of the result zero whatever the
 * left register had above its low 32 bits.
 */
static void
test_immediates(
	void)
{
	static const uint32_t immediate[] = {
		VM_RAW_I32_ADD_IMM, VM_RAW_I32_MUL_IMM, VM_RAW_I32_AND_IMM, VM_RAW_I32_OR_IMM, VM_RAW_I32_XOR_IMM,
		VM_RAW_I32_SHL_IMM, VM_RAW_I32_SHR_S_IMM, VM_RAW_I32_SHR_U_IMM, VM_RAW_I32_ROTL_IMM, VM_RAW_I32_EQ_IMM,
		VM_RAW_I32_NE_IMM, VM_RAW_I32_LT_S_IMM, VM_RAW_I32_LT_U_IMM, VM_RAW_I32_GT_S_IMM, VM_RAW_I32_GT_U_IMM,
		VM_RAW_I32_LE_S_IMM, VM_RAW_I32_LE_U_IMM, VM_RAW_I32_GE_S_IMM, VM_RAW_I32_GE_U_IMM
	};
	static const uint32_t registers_form[] = {
		VM_RAW_I32_ADD, VM_RAW_I32_MUL, VM_RAW_I32_AND, VM_RAW_I32_OR, VM_RAW_I32_XOR,
		VM_RAW_I32_SHL, VM_RAW_I32_SHR_S, VM_RAW_I32_SHR_U, VM_RAW_I32_ROTL, VM_RAW_I32_EQ,
		VM_RAW_I32_NE, VM_RAW_I32_LT_S, VM_RAW_I32_LT_U, VM_RAW_I32_GT_S, VM_RAW_I32_GT_U,
		VM_RAW_I32_LE_S, VM_RAW_I32_LE_U, VM_RAW_I32_GE_S, VM_RAW_I32_GE_U
	};
	static const uint32_t edges[] = {
		0, 1, 0xFFFFFFFFU, 0x7FFFFFFFU, 0x80000000U, 31, 32, 33, 0x12345678U
	};
	uint64_t args[2];
	uint64_t results[1];
	uint64_t pair_results[1];
	uint64_t expected;
	uint32_t edge_count;
	uint32_t op;
	uint32_t index;
	uint32_t other;
	vm_value *function;
	vm_value *pair;
	char what[128];
	int traps;
	int reason;
	int status;
	unsigned wrong;
	unsigned slot_mark;

	edge_count = sizeof(edges) / sizeof(edges[0]);
	for (op = 0; op < sizeof(immediate) / sizeof(immediate[0]); op++) {
		/* The two-register form, once: r2 = r0 op r1. */
		slot_mark = test_slot_count;
		test_begin();
		test_binary(registers_form[op], 2, 0, 1);
		test_return(2);
		pair = test_make_in(&test_instance_slot, 3, 3, TEST_NUMBERS(2, 1), 0);
		wrong = 0;
		for (other = 0; other < edge_count; other++) {
			/* The unit with the edge as the immediate: r1 = r0 op edge. */
			test_begin();
			test_three(immediate[op], 1, VM_RAW_WORD(0, 0), edges[other]);
			test_return(1);
			function = test_make_in(&test_instance_slot, 2, 2, TEST_NUMBERS(1, 1), 0);
			for (index = 0; index < edge_count; index++) {
				args[0] = 0x5A5A5A5A00000000ULL | edges[index];
				args[1] = edges[other];
				expected = test_expect(registers_form[op], 32, edges[index], edges[other], &traps, &reason);
				results[0] = 0xABABABABABABABABULL;
				pair_results[0] = 0xCDCDCDCDCDCDCDCDULL;
				status = test_run(*function, args, 1, results, 1);
				if (status == 0)
					status = test_run(*pair, args, 2, pair_results, 1);
				if (status != 0 || results[0] != expected || pair_results[0] != expected) {
					if (wrong == 0)
						printf("op %u: %x %x gave %llx and %llx (%d), not %llx\n", (unsigned)immediate[op],
						    (unsigned)edges[index], (unsigned)edges[other], (unsigned long long)results[0],
						    (unsigned long long)pair_results[0], status, (unsigned long long)expected);
					wrong++;
				}
			}
		}
		snprintf(what, sizeof(what), "%s over every pair of edges", vm_raw_ops[immediate[op]].name);
		test_check(wrong == 0, "immediates", what);
		test_slot_count = slot_mark;
	}
	test_row("immediates", "the i32 operations with an immediate answer as those of two registers");
}

/*
 * Assembles r2 = 1 when a branch on r0 and r1 is taken and 0 when not: the
 * compare-and-branch of the operation, or, for a compare operation, that
 * comparison into r3 and BR_IF.  A backward branch goes to a part before the
 * jump into the check.
 */
static void
test_fused_unit(
	uint32_t branch,
	int backwards,
	uint32_t compare)
{
	uint32_t at;
	uint32_t taken;

	/* A backward branch's target is written before the check, which a jump goes to. */
	test_begin();
	taken = 0U;
	if (backwards) {
		test_two(VM_RAW_JUMP, 0, 0);
		taken = test_length;
		test_two(VM_RAW_CONST32, 2, 1);
		test_return(2);
		test_words[1] = test_length;
	}

	/* The branch, by one instruction or by the comparison and BR_IF. */
	if (compare != 0U) {
		test_binary(compare, 3, 0, 1);
		at = test_length;
		test_two(VM_RAW_BR_IF, 3, 0);
	} else {
		at = test_length;
		test_three(branch, 0, VM_RAW_WORD(1, 0), 0);
	}

	/* The way not taken. */
	test_two(VM_RAW_CONST32, 2, 0);
	test_return(2);
	if (backwards == 0) {
		taken = test_length;
		test_two(VM_RAW_CONST32, 2, 1);
		test_return(2);
	}

	/* The target is the difference from the branch's start. */
	if (compare != 0U) {
		test_words[at + 1U] = taken - at;
	} else {
		test_words[at + 2U] = taken - at;
	}
}

/* Every compare-and-branch goes the way the comparison and BR_IF go, forwards and backwards. */
static void
test_fused_branches(
	void)
{
	static const uint32_t fused[] = {
		VM_RAW_BR_I32_EQ, VM_RAW_BR_I32_NE, VM_RAW_BR_I32_LT_S, VM_RAW_BR_I32_LT_U, VM_RAW_BR_I32_GT_S,
		VM_RAW_BR_I32_GT_U, VM_RAW_BR_I32_LE_S, VM_RAW_BR_I32_LE_U, VM_RAW_BR_I32_GE_S, VM_RAW_BR_I32_GE_U
	};
	static const uint32_t compares[] = {
		VM_RAW_I32_EQ, VM_RAW_I32_NE, VM_RAW_I32_LT_S, VM_RAW_I32_LT_U, VM_RAW_I32_GT_S,
		VM_RAW_I32_GT_U, VM_RAW_I32_LE_S, VM_RAW_I32_LE_U, VM_RAW_I32_GE_S, VM_RAW_I32_GE_U
	};
	static const uint32_t edges[] = {
		0, 1, 0xFFFFFFFFU, 0x7FFFFFFFU, 0x80000000U, 31, 32, 33, 0x12345678U
	};
	uint64_t args[2];
	uint64_t results[3];
	uint64_t expected;
	uint32_t edge_count;
	uint32_t op;
	uint32_t index;
	uint32_t other;
	uint32_t way;
	uint32_t loop;
	uint32_t at;
	vm_value *functions[3];
	vm_value *counter;
	char what[128];
	int traps;
	int reason;
	int status;
	unsigned wrong;
	unsigned slot_mark;

	edge_count = sizeof(edges) / sizeof(edges[0]);
	for (op = 0; op < sizeof(fused) / sizeof(fused[0]); op++) {
		/* The instruction forwards, the same backwards and the two instructions. */
		slot_mark = test_slot_count;
		test_fused_unit(fused[op], 0, 0U);
		functions[0] = test_make_in(&test_instance_slot, 4, 4, TEST_NUMBERS(2, 1), 0);
		test_fused_unit(fused[op], 1, 0U);
		functions[1] = test_make_in(&test_instance_slot, 4, 4, TEST_NUMBERS(2, 1), 0);
		test_fused_unit(fused[op], 0, compares[op]);
		functions[2] = test_make_in(&test_instance_slot, 4, 4, TEST_NUMBERS(2, 1), 0);
		wrong = 0;
		for (index = 0; index < edge_count; index++) {
			for (other = 0; other < edge_count; other++) {
				args[0] = 0x5A5A5A5A00000000ULL | edges[index];
				args[1] = 0xA5A5A5A500000000ULL | edges[other];
				expected = test_expect(compares[op], 32, edges[index], edges[other], &traps, &reason);
				for (way = 0; way < 3U; way++) {
					results[way] = 0xABABABABABABABABULL;
					status = test_run(*functions[way], args, 2, &results[way], 1);
					if (status != 0 || results[way] != expected) {
						if (wrong == 0)
							printf("op %u way %u: %x %x gave %llx (%d), not %llx\n", (unsigned)fused[op],
							    (unsigned)way, (unsigned)edges[index], (unsigned)edges[other],
							    (unsigned long long)results[way], status, (unsigned long long)expected);
						wrong++;
					}
				}
			}
		}
		snprintf(what, sizeof(what), "%s over every pair of edges", vm_raw_ops[fused[op]].name);
		test_check(wrong == 0, "fused branches", what);
		test_slot_count = slot_mark;
	}

	/* A loop that counts r1 up while it is below r0, by the backward branch. */
	test_begin();
	test_two(VM_RAW_ENTER, 1, 1);
	loop = test_length;
	test_three(VM_RAW_I32_ADD_IMM, 1, VM_RAW_WORD(1, 0), 1);
	at = test_length;
	test_three(VM_RAW_BR_I32_LT_U, 1, VM_RAW_WORD(0, 0), loop - at);
	test_return(1);
	counter = test_make_numbers(2, 1, 1);
	args[0] = 100000;
	status = test_run(*counter, args, 1, results, 1);
	test_check(status == 0 && results[0] == 100000U, "fused branches", "a loop counts to 100000");
	test_row("fused branches", "a compare-and-branch goes as the comparison and BR_IF do");
}

/* The check refuses a fused instruction with a bad register, half or target. */
static void
test_fused_refusals(
	void)
{
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 2, VM_RAW_WORD(1, 0), 3);
	test_return(0);
	test_refused("branch on a reference", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(2, 0), 3);
	test_return(0);
	test_refused("branch on a reference second", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(3, 0), 3);
	test_return(0);
	test_refused("branch register out of range", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(1, 1), 3);
	test_return(0);
	test_refused("branch unused half", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(1, 0), 1);
	test_return(0);
	test_refused("branch into an instruction", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(1, 0), 100);
	test_return(0);
	test_refused("branch past the unit", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(1, 0), 0xFFFFFFFFU);
	test_return(0);
	test_refused("branch before the unit", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_I32_ADD_IMM, 2, VM_RAW_WORD(0, 0), 1);
	test_return(0);
	test_refused("immediate into a reference", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_I32_ADD_IMM, 0, VM_RAW_WORD(2, 0), 1);
	test_return(0);
	test_refused("immediate of a reference", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_I32_ADD_IMM, 0, VM_RAW_WORD(3, 0), 1);
	test_return(0);
	test_refused("immediate register out of range", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_three(VM_RAW_I32_ADD_IMM, 0, VM_RAW_WORD(1, 1), 1);
	test_return(0);
	test_refused("immediate unused half", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_row("fused refusals", "the check of the fused instructions");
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

	/* An instance without a memory has none of any byte; a unit keeps the memory its instance was made with. */
	test_instance->raw.memory = &vm_raw_no_memory;
	test_begin();
	test_one(VM_RAW_MEMORY_SIZE, 0);
	test_return(0);
	function = test_make_numbers(1, 0, 1);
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

/* Appends a handler to the unit being assembled. */
static void
test_handler(
	uint32_t start,
	uint32_t end,
	uint32_t target,
	uint32_t exception_register)
{
	if (test_handler_count >= TEST_HANDLERS)
		exit(2);
	test_handlers[test_handler_count].start = start;
	test_handlers[test_handler_count].end = end;
	test_handlers[test_handler_count].handler = target;
	test_handlers[test_handler_count].exception_register = exception_register;
	test_handler_count++;
}

/* Appends a throw: numbers from first and references from reference_first. */
static void
test_throw(
	uint32_t first,
	uint32_t numbers,
	uint32_t references,
	uint32_t reference_first,
	uint32_t tag)
{
	test_three(VM_RAW_THROW, first, VM_RAW_WORD(numbers, references), reference_first);
	test_emit(tag);
}

/* Appends the taking of what an exception carries. */
static void
test_tag_take(
	uint32_t first,
	uint32_t numbers,
	uint32_t references,
	uint32_t reference_first,
	uint32_t exception_register,
	uint32_t tag)
{
	test_three(VM_RAW_TAG_TAKE, first, VM_RAW_WORD(numbers, references), VM_RAW_WORD(reference_first, exception_register));
	test_emit(tag);
}

/* Appends the test of an exception's tag. */
static void
test_tag_test(
	uint32_t destination,
	uint32_t exception_register,
	uint32_t tag)
{
	test_three(VM_RAW_TAG_TEST, destination, VM_RAW_WORD(exception_register, 0), tag);
}

/* Traces what an exception carries. */
static void
test_exception_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct test_exception *exception;

	exception = (struct test_exception *)(void *)cell;
	vm_visit_values(visitor, exception->references, TEST_PAYLOAD);
}

/* The body of an exception of this test, or NULL for any other value. */
static struct test_exception *
test_exception_of(
	vm_value value)
{
	struct vm_native *native;

	native = vm_native_of(value, &test_exception_class);
	return (struct test_exception *)(void *)native;
}

/*
 * THROW: an object with a body of the tag and what the registers hold, then
 * thrown.  Every allocation is made before a register is read, for each may
 * collect and move what a reference register refers to.
 */
static int
test_exception_new(
	struct vm_realm *realm,
	const uint32_t *words,
	const uint64_t *registers)
{
	struct vm_native *native;
	struct test_exception *exception;
	const vm_value *references;
	vm_value made;
	size_t mark;
	uint32_t index;
	int status;

	mark = vm_pin_enter(test_heap);
	vm_pin_local(test_heap, &made);
	status = vm_native_room(test_heap);
	if (status != 0)
		return vm_pin_return(test_heap, mark, status);
	status = vm_object_new(test_heap, realm->object_prototype, &made);
	if (status != 0) {
		vm_native_room_end(test_heap);
		return vm_pin_return(test_heap, mark, status);
	}
	native = vm_native_new(test_heap, &test_exception_class, sizeof(struct test_exception));
	if (native == NULL) {
		vm_native_room_end(test_heap);
		return vm_pin_return(test_heap, mark, ENOMEM);
	}
	exception = (struct test_exception *)(void *)native;
	for (index = 0; index < TEST_PAYLOAD; index++)
		exception->references[index] = VM_VALUE_NULL;
	vm_native_tie(test_heap, native, &vm_object_of(made)->cell);

	/* The registers, now that nothing more is allocated. */
	exception->tag = words[3];
	exception->number_count = words[1] & 0xFFFFU;
	exception->reference_count = words[1] >> 16;
	if (exception->number_count > TEST_PAYLOAD || exception->reference_count > TEST_PAYLOAD)
		return vm_pin_return(test_heap, mark, EINVAL);
	for (index = 0; index < exception->number_count; index++)
		exception->numbers[index] = registers[(words[0] >> 16) + index];
	references = (const vm_value *)registers + words[2];
	for (index = 0; index < exception->reference_count; index++)
		vm_native_write(test_heap, native, &exception->references[index], references[index]);
	status = vm_throw(realm, made);
	return vm_pin_return(test_heap, mark, status);
}

/* The host's exception instructions (vm/raw-ops.inc). */
static int
test_exception_operation(
	struct vm_realm *realm,
	const uint32_t *words,
	uint64_t *registers)
{
	struct test_exception *exception;
	uint32_t index;
	uint32_t first;
	vm_value value;
	int status;

	switch (words[0] & 0xFFFFU) {
	case VM_RAW_THROW:
		status = test_exception_new(realm, words, registers);
		return status;
	case VM_RAW_THROW_REF:
		/* A null is no exception; a caught null is thrown as the script's null. */
		value = registers[words[0] >> 16];
		if (value == VM_VALUE_NULL) {
			status = test_trap(realm, VM_RAW_TRAP_RETHROW_NULL);
			return status;
		}
		if (value == VM_VALUE_EMPTY)
			value = VM_VALUE_NULL;
		status = vm_throw(realm, value);
		return status;
	case VM_RAW_TAG_TEST:
		exception = test_exception_of(registers[words[1] & 0xFFFFU]);
		registers[words[0] >> 16] = 0;
		if (exception != NULL && exception->tag == words[2])
			registers[words[0] >> 16] = 1;
		return 0;
	default:
		break;
	}

	/* TAG_TAKE: the exception is read first, for the references may land in its register. */
	exception = test_exception_of(registers[words[2] >> 16]);
	if (exception == NULL || exception->tag != words[3])
		return EINVAL;
	if (exception->number_count != (words[1] & 0xFFFFU) || exception->reference_count != words[1] >> 16)
		return EINVAL;
	first = words[0] >> 16;
	for (index = 0; index < exception->number_count; index++)
		registers[first + index] = exception->numbers[index];
	first = words[2] & 0xFFFFU;
	for (index = 0; index < exception->reference_count; index++)
		registers[first + index] = exception->references[index];
	return 0;
}

/* Tells whether a value is an error WebAssembly's code never catches. */
static int
test_marked(
	vm_value value)
{
	const struct vm_object *object;
	int is_object;

	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if ((object->flags & VM_OBJECT_WASM_UNCATCHABLE) == 0U)
		return 0;
	return 1;
}

/* Makes the function a script gives the one TEST_HOST_SCRIPT calls. */
static void
test_set_script(
	const char *script)
{
	test_script_function = test_evaluate(script);
	test_check(test_script_function != VM_VALUE_UNDEFINED, "script", script);
}

/* A function of no arguments that calls one host function and returns; one number and one reference register. */
static vm_value *
test_host_unit(
	uint32_t host)
{
	test_begin();
	test_host_call(host);
	test_return(0);
	return test_make(2, 1, VM_RAW_SHAPE(0, 0, 0, 0));
}

/*
 * A function that calls the throwing entry under a handler and gives back what it
 * caught, as a reference, after a call of the adder entry which adds one to 5: (0,
 * 6, the caught value) when it caught, (0, 0, null) when the callee returned.
 */
static vm_value *
test_catcher(
	void)
{
	uint32_t pad;

	test_begin();
	test_call(0, 0, 0, TEST_THROWING_ENTRY);
	test_two(VM_RAW_CONST32, 0, 0);
	test_return_wide(0, 2);
	pad = test_length;
	test_two(VM_RAW_CONST32, 0, 5);
	test_call(0, 1, 1, TEST_ADDER_ENTRY);
	test_return_wide(0, 2);
	test_handler(0, 3, pad, 2);
	return test_make(3, 2, VM_RAW_SHAPE(0, 1, 0, 1));
}

/* A handler takes what a script threw, two frames down, and the frame goes on. */
static void
test_catching(
	void)
{
	vm_value *callee;
	vm_value *adder;
	vm_value *catcher;
	uint64_t args[1];
	uint64_t results[1];
	int status;

	/* The callee runs the script; the adder is what is called after the catch. */
	callee = test_host_unit(TEST_HOST_SCRIPT);
	test_set_function(TEST_THROWING_ENTRY, *callee);
	test_begin();
	test_three(VM_RAW_I32_ADD_IMM, 0, VM_RAW_WORD(0, 0), 1);
	test_return(0);
	adder = test_make_numbers(1, 1, 1);
	test_set_function(TEST_ADDER_ENTRY, *adder);
	catcher = test_catcher();

	test_set_script("(function () { throw { tag: 'caught' }; })");
	results[0] = 99;
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*catcher, VM_RAW_SHAPE(0, 1, 0, 1), args, results);
	test_check(status == 0 && results[0] == 6, "catch", "the handler takes the exception and the frame goes on");
	test_check(test_is_object(test_results[0], "caught"), "catch", "the register holds what was thrown");
	test_check(test_realm->exception == VM_VALUE_UNDEFINED, "catch", "no exception is left");
	test_check(test_realm->stack_top == 0, "catch", "the stack is as before");

	/* Nothing thrown: the handler is not entered. */
	test_set_script("(function () { })");
	results[0] = 99;
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*catcher, VM_RAW_SHAPE(0, 1, 0, 1), args, results);
	test_check(status == 0 && results[0] == 0 && test_results[0] == VM_VALUE_NULL, "catch", "no handler without a throw");
	test_results[0] = VM_VALUE_NULL;
	test_row("exceptions catch", "a handler takes a throw from a callee");
}

/* Two handlers that overlap: the first that holds the instruction takes it. */
static void
test_nesting(
	void)
{
	vm_value *callee;
	vm_value *function;
	uint64_t args[1];
	uint64_t results[1];
	uint32_t branch;
	uint32_t inner;
	uint32_t outer_call;
	uint32_t inner_pad;
	uint32_t outer_pad;
	uint32_t pass;
	int status;

	callee = test_host_unit(TEST_HOST_SCRIPT);
	test_set_function(TEST_THROWING_ENTRY, *callee);
	test_set_script("(function () { throw 1; })");

	/* r0 chooses the call inside both ranges (1) or inside the outer only (0); registers r0 a number, r1 a reference. */
	for (pass = 0; pass < 2U; pass++) {
		test_begin();
		branch = test_length;
		test_two(VM_RAW_BR_UNLESS, 0, 0);
		inner = test_length;
		test_call(0, 0, 0, TEST_THROWING_ENTRY);
		test_two(VM_RAW_CONST32, 0, 99);
		test_return(0);
		outer_call = test_length;
		test_call(0, 0, 0, TEST_THROWING_ENTRY);
		test_two(VM_RAW_CONST32, 0, 99);
		test_return(0);
		inner_pad = test_length;
		test_two(VM_RAW_CONST32, 0, 1);
		test_return(0);
		outer_pad = test_length;
		test_two(VM_RAW_CONST32, 0, 2);
		test_return(0);
		test_patch(branch, outer_call);
		test_handler(inner, inner + 3U, inner_pad, 1);
		if (pass == 0U)
			test_handler(0, inner_pad, outer_pad, 1);
		function = test_make(2, 1, VM_RAW_SHAPE(1, 1, 0, 0));

		args[0] = 1;
		status = test_run(*function, args, 1, results, 1);
		test_check(status == 0 && results[0] == 1, "ranges", "the first handler that holds the instruction takes it");
		args[0] = 0;
		status = test_run(*function, args, 1, results, 1);
		if (pass == 0U) {
			test_check(status == 0 && results[0] == 2, "ranges", "outside the first range, the second takes it");
		} else {
			test_check(status == VM_THROWN, "ranges", "outside every range, the exception leaves");
			test_clear_exception();
		}
		test_check(test_realm->stack_top == 0, "ranges", "the stack is as before");
	}
	test_row("exceptions ranges", "the handlers' ranges");
}

/* What a script threw is what THROW_REF throws again, a null among them, which a register holds as the empty value. */
static void
test_script_values(
	void)
{
	static const char *const scripts[4] = {
		"(function () { throw null; })",
		"(function () { throw undefined; })",
		"(function () { throw 5; })",
		"(function () { throw o; })"
	};
	static const char *const same[4] = { "e === null", "e === undefined", "e === 5", "e === o" };
	vm_value *callee;
	vm_value *function;
	uint64_t args[1];
	uint64_t results[1];
	uint32_t pad;
	unsigned index;
	int status;
	vm_value object;
	vm_value key;

	/* The object a script throws, kept in the global o; its key first, so that nothing collects before the global holds it. */
	key = vm_key_from_ascii(test_heap, "o");
	object = test_evaluate("({ tag: 'thrown' })");
	status = vm_put_global(test_realm, key, object, 0);
	if (status != 0)
		exit(2);

	/* The callee runs the script; the catcher shows the host what it caught and throws it again. */
	callee = test_host_unit(TEST_HOST_SCRIPT);
	test_set_function(TEST_THROWING_ENTRY, *callee);
	test_begin();
	test_call(0, 0, 0, TEST_THROWING_ENTRY);
	test_return(0);
	pad = test_length;
	test_host_call(TEST_HOST_SEE);
	test_one(VM_RAW_THROW_REF, 0);
	test_handler(0, 3, pad, 0);
	function = test_make(1, 0, VM_RAW_SHAPE(0, 0, 0, 0));

	for (index = 0; index < 4U; index++) {
		test_set_script(scripts[index]);
		test_seen_value = VM_VALUE_UNDEFINED;
		status = test_call_values(*function, VM_RAW_SHAPE(0, 0, 0, 0), args, results);
		test_check(status == VM_THROWN, "values", scripts[index]);
		if (index == 0U)
			test_check(test_seen_value == VM_VALUE_EMPTY, "values", "a caught null is the empty value");
		else
			test_check(test_seen_value != VM_VALUE_EMPTY, "values", "another value is itself");
		test_put_exception();
		test_clear_exception();
		test_check(test_script_true(same[index]), "values", same[index]);
		test_check(test_realm->stack_top == 0, "values", "the stack is as before");
	}
	test_seen_value = VM_VALUE_UNDEFINED;
	test_row("exceptions values", "a script's values go through and come back");
}

/* Runs a script as the callee of the catcher and checks whether its throw is caught. */
static void
test_uncatchable_script(
	vm_value function,
	const char *script,
	int caught,
	const char *name)
{
	uint64_t args[1];
	uint64_t results[1];
	int status;

	test_set_script(script);
	results[0] = 99;
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(function, VM_RAW_SHAPE(0, 1, 0, 1), args, results);
	if (caught) {
		test_check(status == 0 && results[0] == 6, name, script);
	} else {
		test_check(status == VM_THROWN && results[0] == 99, name, script);
		test_clear_exception();
	}
	test_check(test_realm->stack_top == 0, name, "the stack is as before");
	test_results[0] = VM_VALUE_NULL;
}

/* Traps and stack overflows pass every handler of these units, thrown again by a script too; other errors do not. */
static void
test_uncatchable(
	void)
{
	static const enum vm_raw_trap reasons[] = {
		VM_RAW_TRAP_UNREACHABLE, VM_RAW_TRAP_MEMORY, VM_RAW_TRAP_DIVIDE, VM_RAW_TRAP_OVERFLOW, VM_RAW_TRAP_TABLE,
		VM_RAW_TRAP_SIGNATURE, VM_RAW_TRAP_CONVERSION, VM_RAW_TRAP_REMAINDER, VM_RAW_TRAP_NULL, VM_RAW_TRAP_RETHROW_NULL
	};
	vm_value *divider;
	vm_value *adder;
	vm_value *catcher;
	vm_value *callee;
	vm_value *self;
	uint64_t args[1];
	uint64_t results[1];
	uint32_t pad;
	unsigned index;
	int status;

	/* The adder the catcher calls after a catch. */
	test_begin();
	test_three(VM_RAW_I32_ADD_IMM, 0, VM_RAW_WORD(0, 0), 1);
	test_return(0);
	adder = test_make_numbers(1, 1, 1);
	test_set_function(TEST_ADDER_ENTRY, *adder);

	/* A division by zero in the callee. */
	test_begin();
	test_two(VM_RAW_CONST32, 0, 1);
	test_two(VM_RAW_CONST32, 1, 0);
	test_binary(VM_RAW_I32_DIV_S, 0, 0, 1);
	test_return(0);
	divider = test_make(2, 2, VM_RAW_SHAPE(0, 0, 0, 0));
	test_set_function(TEST_THROWING_ENTRY, *divider);
	catcher = test_catcher();
	test_last_trap = -1;
	results[0] = 99;
	status = test_call_values(*catcher, VM_RAW_SHAPE(0, 1, 0, 1), args, results);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_DIVIDE, "uncaught", "a trap passes the handler");
	test_check(test_marked(test_realm->exception), "uncaught", "the trap's error is marked");
	test_check(test_realm->stack_top == 0, "uncaught", "the stack is as before");
	test_put_exception();
	test_clear_exception();

	/* A script catches it as any other, and throws it again, frozen too: still not caught here. */
	test_check(test_script_true("(function () { try { throw e; } catch (x) { return x === e; } })()"), "uncaught", "a script catches a trap");
	callee = test_host_unit(TEST_HOST_SCRIPT);
	test_set_function(TEST_THROWING_ENTRY, *callee);
	test_uncatchable_script(*catcher, "(function () { try { throw e; } catch (x) { throw x; } })", 0, "thrown again");
	test_uncatchable_script(*catcher, "(function () { throw Object.freeze(e); })", 0, "frozen");

	/* The page's own errors, and one that has a marked one as its prototype, are caught. */
	test_uncatchable_script(*catcher, "(function () { var x = new Error('m'); x.name = 'RuntimeError'; throw x; })", 1, "own error");
	test_uncatchable_script(*catcher, "(function () { throw Object.create(e); })", 1, "marked prototype");

	/* A script's recursion that runs out. */
	test_uncatchable_script(*catcher, "(function () { var f = function () { f(); }; f(); })", 0, "script overflow");

	/* A unit's recursion that runs out, with a handler at every frame. */
	test_begin();
	test_call(0, 0, 0, TEST_THROWING_ENTRY);
	test_return(0);
	pad = test_length;
	test_return(0);
	test_handler(0, 3, pad, 0);
	self = test_make(1, 0, VM_RAW_SHAPE(0, 0, 0, 0));
	test_set_function(TEST_THROWING_ENTRY, *self);
	status = test_call_values(*self, VM_RAW_SHAPE(0, 0, 0, 0), args, results);
	test_check(status == VM_THROWN, "uncaught", "a stack that runs out passes the handlers");
	test_check(test_marked(test_realm->exception), "uncaught", "the overflow's error is marked");
	test_check(test_realm->stack_top == 0, "uncaught", "the stack is as before");
	test_clear_exception();

	/* A null thrown again. */
	test_begin();
	test_one(VM_RAW_REF_NULL, 0);
	test_one(VM_RAW_THROW_REF, 0);
	self = test_make(1, 0, VM_RAW_SHAPE(0, 0, 0, 0));
	test_last_trap = -1;
	status = test_call_values(*self, VM_RAW_SHAPE(0, 0, 0, 0), args, results);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_RETHROW_NULL, "uncaught", "THROW_REF of a null traps");
	test_clear_exception();

	/* The instances' own host marks each of its traps. */
	for (index = 0; index < sizeof(reasons) / sizeof(reasons[0]); index++) {
		status = wasm_instance_host.trap(test_realm, reasons[index]);
		test_check(status == VM_THROWN && test_marked(test_realm->exception), "uncaught", "an instance's trap is marked");
		test_clear_exception();
	}
	test_row("exceptions uncaught", "traps and stack overflows are never caught");
}

/*
 * An exception keeps its numbers and references while the collector runs, and
 * gives them back to the registers TAG_TAKE names, the exception's own among
 * them.  moving says that every allocation copies.
 */
static void
test_carry_once(
	int moving)
{
	vm_value *thrower;
	vm_value *catcher;
	uint64_t args[2];
	uint64_t results[4];
	uint32_t pad;
	int status;

	/* The thrower: 2 numbers and 2 references into an exception of tag 1. */
	test_begin();
	test_throw(0, 2, 2, 2, 1);
	thrower = test_make(4, 2, VM_RAW_SHAPE(2, 0, 2, 0));
	test_set_function(TEST_THROWING_ENTRY, *thrower);

	/* The catcher: registers r0 to r3 numbers, r4 to r8 references; the exception goes to r6. */
	test_begin();
	test_call_wide(0, VM_RAW_WORD(2, 0), VM_RAW_WORD(2, 0), 4, TEST_THROWING_ENTRY);
	test_return_wide(0, 6);
	pad = test_length;
	test_host_call(TEST_HOST_COLLECT);
	test_host_call(TEST_HOST_COLLECT);
	test_tag_test(2, 6, 1);
	test_tag_test(3, 6, 0);
	test_two(VM_RAW_CONST32, 0, 0);
	test_two(VM_RAW_CONST32, 1, 0);
	test_one(VM_RAW_REF_NULL, 4);
	test_one(VM_RAW_REF_NULL, 5);
	test_tag_take(0, 2, 2, 6, 6, 1);
	test_return_wide(0, 6);
	test_handler(0, 5, pad, 6);
	catcher = test_make(9, 4, VM_RAW_SHAPE(2, 4, 2, 2));

	args[0] = 0x0123456789ABCDEFULL;
	args[1] = 42;
	test_arguments[0] = test_evaluate("({ tag: 'first' })");
	test_arguments[1] = test_evaluate("({ tag: 'second' })");
	test_results[0] = VM_VALUE_NULL;
	test_results[1] = VM_VALUE_NULL;
	results[0] = 0;
	results[1] = 0;
	results[2] = 9;
	results[3] = 9;
	if (moving) {
		vm_heap_set_move_stress(test_heap, 1, 0);
		test_heap->space.modes.bodies = 1U;
	}
	status = test_call_values(*catcher, VM_RAW_SHAPE(2, 4, 2, 2), args, results);
	test_check(status == 0, "carry", "the exception is caught and read");
	test_check(results[0] == 0x0123456789ABCDEFULL && results[1] == 42, "carry", "the numbers come back");
	test_check(results[2] == 1 && results[3] == 0, "carry", "the tag is the thrown one");
	test_check(test_results[0] == test_arguments[0] && test_results[1] == test_arguments[1], "carry", "the references are the same");
	test_check(test_is_object(test_results[0], "first") && test_is_object(test_results[1], "second"), "carry", "and whole");
	test_check(test_realm->stack_top == 0, "carry", "the stack is as before");
	test_arguments[0] = VM_VALUE_NULL;
	test_arguments[1] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	test_results[1] = VM_VALUE_NULL;
}

/* The carried values with two collections after the catch, then with a copy at every allocation, the throw's among them. */
static void
test_carrying(
	void)
{
	struct heap_modes saved;
	size_t copies;

	test_carry_once(0);
	test_row("exceptions carry", "an exception keeps what it carries");

	saved = test_heap->space.modes;
	copies = vm_heap_minor_collections(test_heap);
	test_carry_once(1);
	test_heap->space.modes = saved;
	test_check(vm_heap_minor_collections(test_heap) > copies, "moving", "the collector copied meanwhile");
	test_row("exceptions moving", "the throw's allocations collect");
}

/* TAG_TEST of values that are no exception gives 0; TAG_TAKE of another tag ends the run with EINVAL. */
static void
test_tag_answers(
	void)
{
	static const char *const scripts[2] = { "(function () { throw 5; })", "(function () { throw null; })" };
	vm_value *callee;
	vm_value *function;
	uint64_t args[1];
	uint64_t results[1];
	uint32_t pad;
	unsigned index;
	int status;

	callee = test_host_unit(TEST_HOST_SCRIPT);
	test_set_function(TEST_THROWING_ENTRY, *callee);

	/* r0 a number, r1 a reference. */
	test_begin();
	test_call(0, 0, 0, TEST_THROWING_ENTRY);
	test_return(0);
	pad = test_length;
	test_two(VM_RAW_CONST32, 0, 9);
	test_tag_test(0, 1, 0);
	test_return(0);
	test_handler(0, 3, pad, 1);
	function = test_make(2, 1, VM_RAW_SHAPE(0, 1, 0, 0));
	for (index = 0; index < 2U; index++) {
		test_set_script(scripts[index]);
		results[0] = 9;
		status = test_run(*function, args, 0, results, 1);
		test_check(status == 0 && results[0] == 0, "TAG_TEST", scripts[index]);
	}

	/* A throw of tag 1 taken as tag 0, caught in the same function (THROW inside its own handler's range). */
	test_begin();
	test_throw(0, 0, 0, 1, 1);
	pad = test_length;
	test_tag_take(0, 0, 0, 1, 1, 0);
	test_return(0);
	test_handler(0, pad, pad, 1);
	function = test_make(2, 1, VM_RAW_SHAPE(0, 0, 0, 0));
	status = test_call_values(*function, VM_RAW_SHAPE(0, 0, 0, 0), args, results);
	test_check(status == EINVAL, "TAG_TAKE", "another tag is the translator's fault");

	/* THROW_REF in a second handler's range: the exception goes on to it and is read there. */
	test_begin();
	test_two(VM_RAW_CONST32, 0, 31);
	test_throw(0, 1, 0, 1, 0);
	pad = test_length;
	test_one(VM_RAW_THROW_REF, 1);
	test_two(VM_RAW_CONST32, 0, 0);
	test_tag_take(0, 1, 0, 1, 2, 0);
	test_return(0);
	test_handler(0, pad, pad, 1);
	test_handler(pad, pad + 1U, pad + 1U, 2);
	function = test_make(3, 1, VM_RAW_SHAPE(0, 1, 0, 0));
	results[0] = 0;
	status = test_run(*function, args, 0, results, 1);
	test_check(status == 0 && results[0] == 31, "THROW_REF", "the same exception, caught twice");
	test_check(test_realm->stack_top == 0, "THROW_REF", "the stack is as before");
	test_row("exceptions tags", "the tags' answers and a rethrow");
}

/* Checks that a unit with one handler, or one beside a good one, is refused. */
static void
test_handler_refused(
	const char *name,
	uint32_t start,
	uint32_t end,
	uint32_t target,
	uint32_t reg,
	uint32_t offset)
{
	unsigned pass;

	for (pass = 0; pass < 2U; pass++) {
		/* Instructions at 0, 2 and 4; the unit is 6 words; r0 and r1 numbers, r2 a reference. */
		test_begin();
		test_two(VM_RAW_CONST32, 0, 1);
		test_two(VM_RAW_CONST32, 0, 2);
		test_return(0);
		if (pass == 1U)
			test_handler(0, 4, 4, 2);
		test_handler(start, end, target, reg);
		test_refused(name, 3, 2, TEST_NUMBERS(0, 1), offset);
	}
}

/* The check of the handlers and of the numbers the exception instructions name. */
static void
test_handler_checks(
	void)
{
	test_handler_refused("handler start inside an instruction", 1, 4, 4, 2, 1);
	test_handler_refused("handler end inside an instruction", 0, 3, 4, 2, 0);
	test_handler_refused("handler place inside an instruction", 0, 4, 3, 2, 0);
	test_handler_refused("handler reversed", 4, 2, 4, 2, 4);
	test_handler_refused("handler empty", 2, 2, 4, 2, 2);
	test_handler_refused("handler end past the unit", 0, 7, 4, 2, 0);
	test_handler_refused("handler start at the end", 6, 7, 4, 2, 6);
	test_handler_refused("handler start past the unit", 100, 101, 4, 2, 6);
	test_handler_refused("handler place past the unit", 0, 4, 6, 2, 0);
	test_handler_refused("handler register of numbers", 0, 4, 4, 1, 0);
	test_handler_refused("handler register past the frame", 0, 4, 4, 3, 0);

	/* A range to the end of the unit is good. */
	test_begin();
	test_two(VM_RAW_CONST32, 0, 1);
	test_two(VM_RAW_CONST32, 0, 2);
	test_return(0);
	test_handler(0, 6, 4, 2);
	(void)test_make(3, 2, TEST_NUMBERS(0, 1));

	/* Registers r0 and r1 numbers, r2 and r3 references; the instance has tags 0 and 1. */
	test_begin();
	test_throw(0, 1, 1, 2, TEST_TAGS);
	test_refused("THROW tag number", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_throw(1, 2, 0, 2, 0);
	test_refused("THROW numbers into the references", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_throw(0, 0, 1, 1, 0);
	test_refused("THROW references in the numbers", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_throw(0, 0, 3, 2, 0);
	test_refused("THROW references past the frame", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_throw(0, VM_RAW_VALUES_MAX + 1U, 0, 2, 0);
	test_refused("THROW too many numbers", 2000, 1800, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_throw(0, 0, VM_RAW_VALUES_MAX + 1U, 2, 0);
	test_refused("THROW too many references", 2000, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_one(VM_RAW_THROW_REF, 1);
	test_refused("THROW_REF of a number", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_test(0, 2, TEST_TAGS);
	test_return(0);
	test_refused("TAG_TEST tag number", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_test(2, 2, 0);
	test_return(0);
	test_refused("TAG_TEST answer in a reference", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_test(0, 1, 0);
	test_return(0);
	test_refused("TAG_TEST of a number", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_three(VM_RAW_TAG_TEST, 0, VM_RAW_WORD(2, 1), 0);
	test_return(0);
	test_refused("TAG_TEST unused half", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_take(0, 1, 1, 2, 2, TEST_TAGS);
	test_return(0);
	test_refused("TAG_TAKE tag number", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_take(1, 2, 0, 2, 2, 0);
	test_return(0);
	test_refused("TAG_TAKE numbers into the references", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_take(0, 0, 1, 1, 2, 0);
	test_return(0);
	test_refused("TAG_TAKE references in the numbers", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_take(0, 0, 0, 2, 1, 0);
	test_return(0);
	test_refused("TAG_TAKE exception in a number", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_begin();
	test_tag_take(0, 0, 0, 2, 4, 0);
	test_return(0);
	test_refused("TAG_TAKE exception past the frame", 4, 2, TEST_NUMBERS(0, 0), 0);
	test_row("exceptions checks", "handlers and numbers the check refuses");
}

/* A throw from many frames down to the handler of the first, again and again. */
static void
test_deep_throw(
	void)
{
	vm_value *deep;
	vm_value *outer;
	uint64_t args[1];
	uint64_t results[1];
	uint32_t branch;
	uint32_t call_at;
	uint32_t pad;
	unsigned round;
	int status;
	int good;

	/* deep(n, v): throws v at the bottom; r0 n, r1 v, r2 and r3 the next call's. */
	test_begin();
	branch = test_length;
	test_two(VM_RAW_BR_UNLESS, 0, 0);
	test_three(VM_RAW_I32_ADD_IMM, 2, VM_RAW_WORD(0, 0), 0xFFFFFFFFU);
	test_unary(VM_RAW_MOVE, 3, 1);
	test_call(2, 2, 0, TEST_THROWING_ENTRY);
	test_return(0);
	test_patch(branch, test_length);
	test_throw(1, 1, 0, 4, 0);
	deep = test_make(5, 4, VM_RAW_SHAPE(2, 0, 0, 0));
	test_set_function(TEST_THROWING_ENTRY, *deep);

	/* outer(v): deep(TEST_THROW_DEPTH, v) under a handler, which gives v back; r0 to r3 numbers, r4 the exception. */
	test_begin();
	test_two(VM_RAW_CONST32, 2, TEST_THROW_DEPTH);
	test_unary(VM_RAW_MOVE, 3, 0);
	call_at = test_length;
	test_call(2, 2, 0, TEST_THROWING_ENTRY);
	test_two(VM_RAW_CONST32, 0, 0);
	test_return(0);
	pad = test_length;
	test_tag_take(1, 1, 0, 4, 4, 0);
	test_return(1);
	test_handler(call_at, call_at + 3U, pad, 4);
	outer = test_make(5, 4, VM_RAW_SHAPE(1, 1, 0, 0));

	good = 1;
	for (round = 0; round < TEST_THROW_ROUNDS; round++) {
		args[0] = round + 1U;
		results[0] = 0;
		status = test_run(*outer, args, 1, results, 1);
		if (status != 0 || results[0] != round + 1U || test_realm->stack_top != 0) {
			good = 0;
			break;
		}
	}
	test_check(good, "depth", "every round's value arrives and leaves the stack as before");
	test_row("exceptions depth", "a throw through many frames, over and over");
}

/* The handlers of a unit and the exceptions, from the catch to the check. */
static void
test_exceptions(
	void)
{
	unsigned slot_mark;

	slot_mark = test_slot_count;
	test_catching();
	alarm(TEST_CASE_SECONDS);
	test_nesting();
	alarm(TEST_CASE_SECONDS);
	test_script_values();
	alarm(TEST_CASE_SECONDS);
	test_uncatchable();
	alarm(TEST_CASE_SECONDS);
	test_carrying();
	alarm(TEST_CASE_SECONDS);
	test_tag_answers();
	alarm(TEST_CASE_SECONDS);
	test_handler_checks();
	alarm(TEST_CASE_SECONDS * 5);
	test_deep_throw();

	/* The functions of this group are no longer called: their slots serve the next. */
	test_slot_count = slot_mark;
}

/* The bits of an f32. */
static uint64_t
test_f32(
	float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* The bits of an f64. */
static uint64_t
test_f64(
	double value)
{
	uint64_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* Runs one instruction of two operands through the loop and tells its result, or its trap (-1 in *trap for none). */
static uint64_t
test_step(
	uint32_t op,
	uint64_t left,
	uint64_t right,
	int *trap)
{
	uint64_t args[2];
	uint64_t results[1];
	const char *operands;
	vm_value *function;
	unsigned slot_mark;
	int status;

	slot_mark = test_slot_count;
	test_begin();
	operands = vm_raw_ops[op].operands;
	if (strcmp(operands, "d rr") == 0)
		test_binary(op, 2, 0, 1);
	else
		test_unary(op, 2, 0);
	test_return(2);
	function = test_make_numbers(3, 2, 1);
	args[0] = left;
	args[1] = right;
	results[0] = 0;
	test_last_trap = -1;
	status = test_run(*function, args, 2, results, 1);
	if (status == VM_THROWN)
		test_clear_exception();
	*trap = test_last_trap;
	test_check(status == 0 || status == VM_THROWN, "float run", vm_raw_ops[op].name);
	test_slot_count = slot_mark;
	return results[0];
}

/* The loop runs each float operation and conversion, on inputs that tell the operations apart. */
static void
test_floats(
	void)
{
	struct test_case {
		uint32_t op;
		uint64_t left;
		uint64_t right;
		uint64_t expected;
	};
	static struct test_case cases[80];
	unsigned count;
	unsigned index;
	uint64_t result;
	int trap;

	count = 0;
#define TEST_F(operation, a, b, c) \
	do { \
		cases[count].op = (operation); \
		cases[count].left = (a); \
		cases[count].right = (b); \
		cases[count].expected = (c); \
		count++; \
	} while (0)

	/* 2.5 and -4: each binary and comparison gives another value. */
	TEST_F(VM_RAW_F32_ADD, test_f32(2.5f), test_f32(-4.0f), test_f32(-1.5f));
	TEST_F(VM_RAW_F32_SUB, test_f32(2.5f), test_f32(-4.0f), test_f32(6.5f));
	TEST_F(VM_RAW_F32_MUL, test_f32(2.5f), test_f32(-4.0f), test_f32(-10.0f));
	TEST_F(VM_RAW_F32_DIV, test_f32(2.5f), test_f32(-4.0f), test_f32(-0.625f));
	TEST_F(VM_RAW_F32_MIN, test_f32(2.5f), test_f32(-4.0f), test_f32(-4.0f));
	TEST_F(VM_RAW_F32_MAX, test_f32(2.5f), test_f32(-4.0f), test_f32(2.5f));
	TEST_F(VM_RAW_F32_COPYSIGN, test_f32(2.5f), test_f32(-4.0f), test_f32(-2.5f));
	TEST_F(VM_RAW_F32_EQ, test_f32(2.5f), test_f32(2.5f), 1);
	TEST_F(VM_RAW_F32_NE, test_f32(2.5f), test_f32(2.5f), 0);
	TEST_F(VM_RAW_F32_LT, test_f32(-4.0f), test_f32(2.5f), 1);
	TEST_F(VM_RAW_F32_GT, test_f32(-4.0f), test_f32(2.5f), 0);
	TEST_F(VM_RAW_F32_LE, test_f32(2.5f), test_f32(2.5f), 1);
	TEST_F(VM_RAW_F32_GE, test_f32(-4.0f), test_f32(2.5f), 0);
	TEST_F(VM_RAW_F64_ADD, test_f64(2.5), test_f64(-4.0), test_f64(-1.5));
	TEST_F(VM_RAW_F64_SUB, test_f64(2.5), test_f64(-4.0), test_f64(6.5));
	TEST_F(VM_RAW_F64_MUL, test_f64(2.5), test_f64(-4.0), test_f64(-10.0));
	TEST_F(VM_RAW_F64_DIV, test_f64(2.5), test_f64(-4.0), test_f64(-0.625));
	TEST_F(VM_RAW_F64_MIN, test_f64(2.5), test_f64(-4.0), test_f64(-4.0));
	TEST_F(VM_RAW_F64_MAX, test_f64(2.5), test_f64(-4.0), test_f64(2.5));
	TEST_F(VM_RAW_F64_COPYSIGN, test_f64(2.5), test_f64(-4.0), test_f64(-2.5));
	TEST_F(VM_RAW_F64_EQ, test_f64(2.5), test_f64(2.5), 1);
	TEST_F(VM_RAW_F64_NE, test_f64(2.5), test_f64(2.5), 0);
	TEST_F(VM_RAW_F64_LT, test_f64(-4.0), test_f64(2.5), 1);
	TEST_F(VM_RAW_F64_GT, test_f64(-4.0), test_f64(2.5), 0);
	TEST_F(VM_RAW_F64_LE, test_f64(2.5), test_f64(2.5), 1);
	TEST_F(VM_RAW_F64_GE, test_f64(-4.0), test_f64(2.5), 0);

	/* The unary ones. */
	TEST_F(VM_RAW_F32_ABS, test_f32(-2.5f), 0, test_f32(2.5f));
	TEST_F(VM_RAW_F32_NEG, test_f32(2.5f), 0, test_f32(-2.5f));
	TEST_F(VM_RAW_F32_CEIL, test_f32(-2.5f), 0, test_f32(-2.0f));
	TEST_F(VM_RAW_F32_FLOOR, test_f32(-2.5f), 0, test_f32(-3.0f));
	TEST_F(VM_RAW_F32_TRUNC, test_f32(-2.7f), 0, test_f32(-2.0f));
	TEST_F(VM_RAW_F32_NEAREST, test_f32(-2.5f), 0, test_f32(-2.0f));
	TEST_F(VM_RAW_F32_SQRT, test_f32(6.25f), 0, test_f32(2.5f));
	TEST_F(VM_RAW_F64_ABS, test_f64(-2.5), 0, test_f64(2.5));
	TEST_F(VM_RAW_F64_NEG, test_f64(2.5), 0, test_f64(-2.5));
	TEST_F(VM_RAW_F64_CEIL, test_f64(-2.5), 0, test_f64(-2.0));
	TEST_F(VM_RAW_F64_FLOOR, test_f64(-2.5), 0, test_f64(-3.0));
	TEST_F(VM_RAW_F64_TRUNC, test_f64(-2.7), 0, test_f64(-2.0));
	TEST_F(VM_RAW_F64_NEAREST, test_f64(-2.5), 0, test_f64(-2.0));
	TEST_F(VM_RAW_F64_SQRT, test_f64(6.25), 0, test_f64(2.5));

	/* The truncations: a negative number for the signed, one past the signed range for the unsigned. */
	TEST_F(VM_RAW_I32_TRUNC_F32_S, test_f32(-7.9f), 0, 0xFFFFFFF9ULL);
	TEST_F(VM_RAW_I32_TRUNC_F32_U, test_f32(3000000000.0f), 0, 3000000000ULL);
	TEST_F(VM_RAW_I32_TRUNC_F64_S, test_f64(-7.9), 0, 0xFFFFFFF9ULL);
	TEST_F(VM_RAW_I32_TRUNC_F64_U, test_f64(3000000000.5), 0, 3000000000ULL);
	TEST_F(VM_RAW_I64_TRUNC_F32_S, test_f32(-7.9f), 0, 0xFFFFFFFFFFFFFFF9ULL);
	TEST_F(VM_RAW_I64_TRUNC_F32_U, test_f32(9223372036854775808.0f), 0, 0x8000000000000000ULL);
	TEST_F(VM_RAW_I64_TRUNC_F64_S, test_f64(-7.9), 0, 0xFFFFFFFFFFFFFFF9ULL);
	TEST_F(VM_RAW_I64_TRUNC_F64_U, test_f64(1e19), 0, 10000000000000000000ULL);
	TEST_F(VM_RAW_I32_TRUNC_SAT_F32_S, test_f32(-1e30f), 0, 0x80000000ULL);
	TEST_F(VM_RAW_I32_TRUNC_SAT_F32_U, test_f32(1e30f), 0, 0xFFFFFFFFULL);
	TEST_F(VM_RAW_I32_TRUNC_SAT_F64_S, test_f64(1e30), 0, 0x7FFFFFFFULL);
	TEST_F(VM_RAW_I32_TRUNC_SAT_F64_U, test_f64(-7.9), 0, 0ULL);
	TEST_F(VM_RAW_I64_TRUNC_SAT_F32_S, test_f32(-1e30f), 0, 0x8000000000000000ULL);
	TEST_F(VM_RAW_I64_TRUNC_SAT_F32_U, test_f32(1e30f), 0, 0xFFFFFFFFFFFFFFFFULL);
	TEST_F(VM_RAW_I64_TRUNC_SAT_F64_S, test_f64(1e30), 0, 0x7FFFFFFFFFFFFFFFULL);
	TEST_F(VM_RAW_I64_TRUNC_SAT_F64_U, test_f64(-7.9), 0, 0ULL);

	/* From integers, and between the formats; -3 as an unsigned i32 is 4294967293. */
	TEST_F(VM_RAW_F32_CONVERT_I32_S, 0xFFFFFFFDULL, 0, test_f32(-3.0f));
	TEST_F(VM_RAW_F32_CONVERT_I32_U, 0xFFFFFFFDULL, 0, test_f32(4294967296.0f));
	TEST_F(VM_RAW_F32_CONVERT_I64_S, 0xFFFFFFFFFFFFFFFDULL, 0, test_f32(-3.0f));
	TEST_F(VM_RAW_F32_CONVERT_I64_U, 0xFFFFFFFFFFFFFFFDULL, 0, test_f32(18446744073709551616.0f));
	TEST_F(VM_RAW_F64_CONVERT_I32_S, 0xFFFFFFFDULL, 0, test_f64(-3.0));
	TEST_F(VM_RAW_F64_CONVERT_I32_U, 0xFFFFFFFDULL, 0, test_f64(4294967293.0));
	TEST_F(VM_RAW_F64_CONVERT_I64_S, 0xFFFFFFFFFFFFFFFDULL, 0, test_f64(-3.0));
	TEST_F(VM_RAW_F64_CONVERT_I64_U, 0xFFFFFFFFFFFFFFFDULL, 0, test_f64(18446744073709551616.0));
	TEST_F(VM_RAW_F32_DEMOTE_F64, test_f64(1.5), 0, test_f32(1.5f));
	TEST_F(VM_RAW_F64_PROMOTE_F32, test_f32(1.5f), 0, test_f64(1.5));
#undef TEST_F

	for (index = 0; index < count; index++) {
		result = test_step(cases[index].op, cases[index].left, cases[index].right, &trap);
		test_check(trap == -1 && result == cases[index].expected, "float", vm_raw_ops[cases[index].op].name);
	}

	/* A truncation that does not fit traps; a signaling NaN stays signaling through a move. */
	(void)test_step(VM_RAW_I32_TRUNC_F64_S, test_f64(2147483648.0), 0, &trap);
	test_check(trap == VM_RAW_TRAP_CONVERSION, "float trap", "i32.trunc_f64_s of 2^31");
	(void)test_step(VM_RAW_I64_TRUNC_F32_U, 0x7FC00000ULL, 0, &trap);
	test_check(trap == VM_RAW_TRAP_CONVERSION, "float trap", "i64.trunc_f32_u of a NaN");
	result = test_step(VM_RAW_MOVE, 0x7FA00001ULL, 0, &trap);
	test_check(result == 0x7FA00001ULL, "float bits", "a move keeps a signaling NaN");
	test_row("ops row 1", "the loop runs every float operation and conversion");
}

/* Row 12: a remainder by zero traps with a reason of its own. */
static void
test_remainders(
	void)
{
	static const uint32_t ops[] = { VM_RAW_I32_REM_S, VM_RAW_I32_REM_U, VM_RAW_I64_REM_S, VM_RAW_I64_REM_U };
	unsigned index;
	int trap;

	for (index = 0; index < 4U; index++) {
		(void)test_step(ops[index], 7, 0, &trap);
		test_check(trap == VM_RAW_TRAP_REMAINDER, "row 12", vm_raw_ops[ops[index]].name);
	}
	(void)test_step(VM_RAW_I32_DIV_S, 7, 0, &trap);
	test_check(trap == VM_RAW_TRAP_DIVIDE, "row 12", "a division by zero is another reason");
	test_row("ops row 12", "a remainder by zero has its own reason");
}

/* Runs memory.copy or memory.fill and tells the trap (-1 for none). */
static int
test_bulk_step(
	uint32_t op,
	uint64_t to,
	uint64_t second,
	uint64_t length)
{
	uint64_t args[3];
	uint64_t results[1];
	vm_value *function;
	unsigned slot_mark;
	int status;

	slot_mark = test_slot_count;
	test_begin();
	test_two(op, 0, VM_RAW_WORD(1, 2));
	test_return(0);
	function = test_make_numbers(3, 3, 0);
	args[0] = to;
	args[1] = second;
	args[2] = length;
	test_last_trap = -1;
	status = test_run(*function, args, 3, results, 0);
	if (status == VM_THROWN)
		test_clear_exception();
	test_slot_count = slot_mark;
	if (status != 0 && status != VM_THROWN)
		return -2;
	return test_last_trap;
}

/* Fills the memory's 64 bytes with their places. */
static void
test_fill_places(
	void)
{
	unsigned at;

	for (at = 0; at < 64U; at++)
		test_memory[at] = (unsigned char)at;
}

/* Whether the memory's 64 bytes are their places, but count from first hold value plus step times their rank. */
static int
test_memory_is(
	unsigned first,
	unsigned count,
	unsigned value,
	unsigned step)
{
	unsigned at;
	unsigned expected;

	for (at = 0; at < 64U; at++) {
		expected = at;
		if (at >= first && at < first + count)
			expected = value + step * (at - first);
		if (test_memory[at] != (unsigned char)expected)
			return 0;
	}
	return 1;
}

/* Row 13: memory.copy and memory.fill. */
static void
test_bulk(
	void)
{
	static const uint32_t ops[] = { VM_RAW_MEMORY_COPY, VM_RAW_MEMORY_FILL };
	unsigned index;
	int trap;

	test_memory_object.bytes = test_memory;
	test_memory_object.size = 64U;

	/* Overlapping runs, forwards and backwards. */
	test_fill_places();
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 4, 0, 8);
	test_check(trap == -1 && test_memory_is(4, 8, 0, 1), "row 13 copy", "a copy onto bytes it reads, above");
	test_fill_places();
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 0, 4, 8);
	test_check(trap == -1 && test_memory_is(0, 8, 4, 1), "row 13 copy", "a copy onto bytes it reads, below");
	test_fill_places();
	trap = test_bulk_step(VM_RAW_MEMORY_FILL, 2, 0x1AB, 5);
	test_check(trap == -1 && test_memory_is(2, 5, 0xAB, 0), "row 13 fill", "the low byte of the value");

	/* Out of the memory, nothing is written. */
	test_fill_places();
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 60, 0, 8);
	test_check(trap == VM_RAW_TRAP_MEMORY && test_memory_is(0, 0, 0, 0), "row 13 copy", "past the end where to");
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 0, 60, 8);
	test_check(trap == VM_RAW_TRAP_MEMORY && test_memory_is(0, 0, 0, 0), "row 13 copy", "past the end where from");
	trap = test_bulk_step(VM_RAW_MEMORY_FILL, 60, 1, 8);
	test_check(trap == VM_RAW_TRAP_MEMORY && test_memory_is(0, 0, 0, 0), "row 13 fill", "past the end");
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 0xFFFFFFFFU, 0, 0xFFFFFFFFU);
	test_check(trap == VM_RAW_TRAP_MEMORY, "row 13 copy", "the sum does not wrap");

	/* No bytes: the start at the end is right, past it is not. */
	for (index = 0; index < 2U; index++) {
		trap = test_bulk_step(ops[index], 64, 0, 0);
		test_check(trap == -1, "row 13 empty", vm_raw_ops[ops[index]].name);
		trap = test_bulk_step(ops[index], 65, 0, 0);
		test_check(trap == VM_RAW_TRAP_MEMORY, "row 13 empty past", vm_raw_ops[ops[index]].name);
	}
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 0, 65, 0);
	test_check(trap == VM_RAW_TRAP_MEMORY, "row 13 empty past", "the source past the end");

	/* A memory of no bytes. */
	test_instance->raw.memory = &vm_raw_no_memory;
	trap = test_bulk_step(VM_RAW_MEMORY_COPY, 0, 0, 0);
	test_check(trap == -1, "row 13 no memory", "a copy of no bytes");
	trap = test_bulk_step(VM_RAW_MEMORY_FILL, 0, 0, 1);
	test_check(trap == VM_RAW_TRAP_MEMORY, "row 13 no memory", "a fill of one byte");
	test_instance->raw.memory = &test_memory_object;
	test_row("ops row 13", "memory.copy and memory.fill");
}

/* Row 14: the references' own instructions. */
static void
test_reference_values(
	void)
{
	uint64_t args[1];
	uint64_t results[2];
	vm_value *function;
	int status;

	/*
	 * r0 the condition, r1 whether null is null and r2 whether a is; r3 a,
	 * r4 b, r5 a null, r6 the selected, r7 a copy of b.
	 */
	test_begin();
	test_one(VM_RAW_REF_NULL, 5);
	test_unary(VM_RAW_REF_IS_NULL, 1, 5);
	test_unary(VM_RAW_REF_IS_NULL, 2, 3);
	test_three(VM_RAW_REF_SELECT, 6, VM_RAW_WORD(3, 4), VM_RAW_WORD(0, 0));
	test_unary(VM_RAW_REF_MOVE, 7, 4);
	test_return_wide(1, 6);
	function = test_make(8, 3, VM_RAW_SHAPE(1, 2, 2, 2));

	test_arguments[0] = test_evaluate("({ tag: 'a' })");
	test_arguments[1] = VM_VALUE_NULL;
	args[0] = 1;
	test_results[0] = VM_VALUE_UNDEFINED;
	test_results[1] = VM_VALUE_UNDEFINED;
	status = test_call_values(*function, VM_RAW_SHAPE(1, 2, 2, 2), args, results);
	test_check(status == 0 && results[0] == 1 && results[1] == 0, "row 14", "null is null and an object is not");
	test_check(test_results[0] == test_arguments[0] && test_results[1] == VM_VALUE_NULL, "row 14", "the first is taken, and null moved");
	args[0] = 0;
	status = test_call_values(*function, VM_RAW_SHAPE(1, 2, 2, 2), args, results);
	test_check(status == 0 && test_results[0] == VM_VALUE_NULL, "row 14", "the second is taken");
	test_arguments[0] = VM_VALUE_UNDEFINED;
	status = test_call_values(*function, VM_RAW_SHAPE(1, 2, 2, 2), args, results);
	test_check(status == 0 && results[1] == 0, "row 14", "undefined is not the null reference");
	test_arguments[0] = VM_VALUE_NULL;
	status = test_call_values(*function, VM_RAW_SHAPE(1, 2, 2, 2), args, results);
	test_check(status == 0 && results[1] == 1, "row 14", "a null argument is null");
	test_row("ops row 14", "ref.null, ref.is_null, moves and selects of references");
}

/* Rows 15 and 16: ref.func makes a function and compiles nothing; table.get and table.size. */
static void
test_tables(
	void)
{
	static const uint64_t past[] = { 3U, 0xFFFFFFFFU };
	uint64_t args[1];
	uint64_t results[1];
	vm_value *function;
	vm_value *getter;
	const struct vm_code *stub;
	unsigned index;
	int status;

	/* ref.func of an empty entry: the host's function, once; the stub stays a stub. */
	test_instance->functions[5] = VM_VALUE_EMPTY;
	test_lazy_value = VM_VALUE_EMPTY;
	test_begin();
	test_two(VM_RAW_REF_FUNC, 0, 5);
	test_return_wide(0, 0);
	function = test_make(1, 0, VM_RAW_SHAPE(0, 0, 0, 1));
	test_function_calls = 0;
	test_ready_calls = 0;
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*function, VM_RAW_SHAPE(0, 0, 0, 1), args, results);
	test_check(status == 0 && test_results[0] == test_instance->functions[5], "row 15", "the function of the table");
	stub = vm_function_fixed_part(test_results[0])->code;
	test_check((stub->flags & VM_CODE_LAZY) != 0U && test_ready_calls == 0U, "row 15", "it is not compiled");
	status = test_call_values(*function, VM_RAW_SHAPE(0, 0, 0, 1), args, results);
	test_check(status == 0 && test_function_calls == 1U, "row 15", "the host makes it once");

	/* table.size and table.get of the table of references: 'x', null, 'y'. */
	vm_native_write(test_heap, &test_tables_of[1]->raw.native, &test_tables_of[1]->items[0], test_evaluate("({ tag: 'x' })"));
	vm_native_write(test_heap, &test_tables_of[1]->raw.native, &test_tables_of[1]->items[2], test_evaluate("({ tag: 'y' })"));
	test_begin();
	test_two(VM_RAW_TABLE_SIZE, 1, 1);
	test_three(VM_RAW_TABLE_GET, 0, VM_RAW_WORD(0, 2), 1);
	test_return_wide(1, 2);
	getter = test_make(3, 2, VM_RAW_SHAPE(1, 1, 0, 1));
	args[0] = 0;
	status = test_call_values(*getter, VM_RAW_SHAPE(1, 1, 0, 1), args, results);
	test_check(status == 0 && results[0] == 3 && test_is_object(test_results[0], "x"), "row 16", "item 0 and the size");
	args[0] = 1;
	status = test_call_values(*getter, VM_RAW_SHAPE(1, 1, 0, 1), args, results);
	test_check(status == 0 && test_results[0] == VM_VALUE_NULL, "row 16", "a null item");
	args[0] = 2;
	status = test_call_values(*getter, VM_RAW_SHAPE(1, 1, 0, 1), args, results);
	test_check(status == 0 && test_is_object(test_results[0], "y"), "row 16", "item 2");
	for (index = 0; index < 2U; index++) {
		args[0] = past[index];
		test_last_trap = -1;
		status = test_call_values(*getter, VM_RAW_SHAPE(1, 1, 0, 1), args, results);
		test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_TABLE, "row 16", "past the table");
		test_clear_exception();
	}
	test_results[0] = VM_VALUE_NULL;
	test_check(test_realm->stack_top == 0, "row 16", "no frame is left");
	test_row("ops rows 15 and 16", "ref.func, table.get and table.size");
}

/* Puts an item in the first instance's table of functions. */
static void
test_set_item(
	uint32_t index,
	vm_value item)
{
	vm_native_write(test_heap, &test_tables_of[0]->raw.native, &test_tables_of[0]->items[index], item);
}

/* Makes a caller through the table of functions: (i64, i32 index) -> i64 of a type. */
static vm_value *
test_caller(
	uint32_t type,
	uint32_t parameters)
{
	test_begin();
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(parameters, 1));
	test_emit(VM_RAW_WORD(2, 0));
	test_emit(type);
	test_emit(0);
	test_return(0);
	return test_make_numbers(3, parameters + 1U, 1);
}

/* Row 17: call_indirect. */
static void
test_indirect(
	void)
{
	uint64_t args[3];
	uint64_t results[1];
	vm_value *twice;
	vm_value *other;
	vm_value *caller;
	vm_value *lazy_caller;
	vm_value *wrong;
	vm_value *wide;
	vm_value *echo;
	vm_value *stub;
	const struct vm_code *code;
	int status;

	/* The items: 0 doubles, 1 a stub of type 4 that will double, 2 the other instance's, 3 null. */
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 0, 0);
	test_return(0);
	twice = test_make_numbers(1, 1, 1);
	test_set_item(0, *twice);
	test_save_lazy(4, 1, 1, TEST_NUMBERS(1, 1));
	stub = test_slot();
	status = vm_raw_function_new(test_realm, &test_instance_slot, 4U, 4U, stub);
	if (status != 0)
		exit(2);
	test_set_item(1, *stub);
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 0, 0);
	test_binary(VM_RAW_I64_ADD, 0, 0, 0);
	test_return(0);
	other = test_make_in(&test_other_slot, 1, 1, TEST_NUMBERS(1, 1), 0);
	test_set_item(2, *other);
	test_set_item(3, VM_VALUE_NULL);

	/* The arguments: the number, then the index in r1, moved to r2 by the caller's frame. */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 1);
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(2, 0));
	test_emit(1U);
	test_emit(0);
	test_return(0);
	caller = test_make_numbers(3, 2, 1);
	args[0] = 21;
	args[1] = 0;
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 42, "row 17", "the function at index 0");
	args[1] = 2;
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 84, "row 17", "another instance's function");
	args[1] = 3;
	test_last_trap = -1;
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_NULL, "row 17", "a null item traps");
	test_clear_exception();
	args[1] = 4;
	test_last_trap = -1;
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_TABLE, "row 17", "past the table traps");
	test_clear_exception();

	/* A stub of the type is compiled once. */
	test_begin();
	test_unary(VM_RAW_MOVE, 2, 1);
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(2, 0));
	test_emit(4U);
	test_emit(0);
	test_return(0);
	lazy_caller = test_make_numbers(3, 2, 1);
	test_ready_calls = 0;
	args[1] = 1;
	status = test_run(*lazy_caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 42 && test_ready_calls == 1U, "row 17 stub", "the stub is compiled");
	status = test_run(*lazy_caller, args, 2, results, 1);
	test_check(status == 0 && results[0] == 42 && test_ready_calls == 1U, "row 17 stub", "once");
	code = vm_function_fixed_part(test_tables_of[0]->items[1])->code;
	test_check((code->flags & VM_CODE_LAZY) == 0U, "row 17 stub", "the item is compiled");

	/* Another type traps, the right type of another shape is EINVAL. */
	args[1] = 1;
	test_last_trap = -1;
	status = test_run(*caller, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_SIGNATURE, "row 17", "a type that is another traps");
	test_clear_exception();
	wrong = test_caller(1U, 2U);
	args[0] = 21;
	args[1] = 0;
	args[2] = 0;
	status = test_run(*wrong, args, 3, results, 1);
	test_check(status == EINVAL, "row 17 shape", "the type with another shape is EINVAL");
	test_check(test_realm->stack_top == 0, "row 17", "no frame is left");

	/* The wide form: (i32 index, externref) -> externref through the table. */
	test_begin();
	test_return_wide(0, 0);
	echo = test_make(1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_set_item(0, *echo);
	test_begin();
	test_one(VM_RAW_CALL_INDIRECT_WIDE, 0);
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(1U);
	test_emit(0);
	test_return_wide(0, 1);
	wide = test_make(3, 1, VM_RAW_SHAPE(1, 0, 1, 1));
	test_arguments[0] = test_evaluate("({ tag: 'wide' })");
	test_results[0] = VM_VALUE_NULL;
	args[0] = 0;
	status = test_call_values(*wide, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
	test_check(status == 0 && test_results[0] == test_arguments[0] && test_is_object(test_results[0], "wide"), "row 17 wide",
	    "a reference through the table");
	args[0] = 1;
	test_last_trap = -1;
	status = test_call_values(*wide, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_SIGNATURE, "row 17 wide", "a type that is another traps");
	test_clear_exception();

	/* The garbage collector while the stub is compiled and while the callee runs. */
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return_wide(0, 0);
	test_save_lazy(3, 1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	stub = test_slot();
	status = vm_raw_function_new(test_realm, &test_instance_slot, 1U, 3U, stub);
	if (status != 0)
		exit(2);
	test_lazy_models[3].raw_type = 1U;
	test_set_item(0, *stub);
	test_ready_collects = 1;
	test_ready_calls = 0;
	test_arguments[0] = test_evaluate("({ tag: 'collected' })");
	test_results[0] = VM_VALUE_NULL;
	args[0] = 0;
	status = test_call_values(*wide, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
	test_check(status == 0 && test_ready_calls == 1U, "row 17 collect", "the stub is compiled and runs");
	test_check(test_results[0] == test_arguments[0] && test_is_object(test_results[0], "collected"), "row 17 collect",
	    "the reference followed through both collections");
	test_ready_collects = 0;
	test_arguments[0] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	test_check(test_realm->stack_top == 0, "row 17", "no frame is left");
	test_row("ops row 17", "call_indirect");
}

/* Appends a call of numbers in the place of a return. */
static void
test_tail_call(
	uint32_t first,
	uint32_t parameters,
	uint32_t results,
	uint32_t index)
{
	test_three(VM_RAW_RETURN_CALL, first, VM_RAW_WORD(parameters, results), index);
}

/* Appends a call of numbers through table 0 in the place of a return. */
static void
test_tail_indirect(
	uint32_t first,
	uint32_t parameters,
	uint32_t results,
	uint32_t index_register,
	uint32_t type)
{
	test_three(VM_RAW_RETURN_CALL_INDIRECT, first, VM_RAW_WORD(parameters, results), VM_RAW_WORD(index_register, 0));
	test_emit(type);
	test_emit(0);
}

/* Forgets the frame the host looked at. */
static void
test_top_begin(
	void)
{
	test_top_place = NULL;
	test_top_looks = 0;
	test_top_moves = 0;
}

/* Puts a function in the other instance's table of functions. */
static void
test_other_function(
	uint32_t index,
	vm_value function)
{
	vm_native_write(test_heap, &test_other->raw.native, &test_other->functions[index], function);
}

/* Calls in the place of a return. */
static void
test_tail(
	void)
{
	test_tail_deep();
	test_tail_places();
	test_tail_table();
	test_tail_leaving();
	test_row("tail", "calls in the place of a return");
}

/* A million calls in the place of a return, to itself, to a frame of another size and to another instance, move no frame. */
static void
test_tail_deep(
	void)
{
	uint64_t args[2];
	uint64_t results[1];
	vm_value *self;
	vm_value *small;
	vm_value *large;
	vm_value *near;
	vm_value *far;
	uint32_t branch;
	int status;

	/* f(n, a) = n != 0 ? f(n - 1, a + 1) : a, the arguments made above their places. */
	test_begin();
	test_host_call(TEST_HOST_TOP);
	branch = test_length;
	test_two(VM_RAW_BR_IF, 0, 0);
	test_return(1);
	test_patch(branch, test_length);
	test_three(VM_RAW_I32_ADD_IMM, 2, VM_RAW_WORD(0, 0), 0xFFFFFFFFU);
	test_three(VM_RAW_I32_ADD_IMM, 3, VM_RAW_WORD(1, 0), 1U);
	test_tail_call(2, 2, 1, 9);
	self = test_make_numbers(4, 2, 1);
	test_set_function(9, *self);
	test_top_begin();
	args[0] = TEST_TAIL_ROUNDS;
	args[1] = 0;
	status = test_run(*self, args, 2, results, 1);
	test_check(status == 0 && results[0] == TEST_TAIL_ROUNDS, "tail self", "a million calls");
	test_check(test_top_looks == TEST_TAIL_ROUNDS + 1U && test_top_moves == 0, "tail self", "the frame stays");

	/* A frame of 1 register and one of 200, each the other's callee. */
	test_begin();
	test_host_call(TEST_HOST_TOP);
	test_tail_call(0, 1, 1, 8);
	small = test_make_numbers(1, 1, 1);
	test_set_function(7, *small);
	test_begin();
	branch = test_length;
	test_two(VM_RAW_BR_IF, 0, 0);
	test_two(VM_RAW_CONST32, 199, 5U);
	test_return(199);
	test_patch(branch, test_length);
	test_three(VM_RAW_I32_ADD_IMM, 199, VM_RAW_WORD(0, 0), 0xFFFFFFFFU);
	test_tail_call(199, 1, 1, 7);
	large = test_make_numbers(200, 1, 1);
	test_set_function(8, *large);
	test_top_begin();
	args[0] = TEST_TAIL_ROUNDS;
	status = test_run(*small, args, 1, results, 1);
	test_check(status == 0 && results[0] == 5, "tail sizes", "a million calls");
	test_check(test_top_looks == TEST_TAIL_ROUNDS + 1U && test_top_moves == 0, "tail sizes", "the frame stays");
	test_check(test_realm->stack_top == 0, "tail sizes", "no frame is left");

	/* The two instances call each other; the last gives a global of the other one's. */
	test_begin();
	test_host_call(TEST_HOST_TOP);
	test_tail_call(0, 1, 1, 11);
	near = test_make_numbers(1, 1, 1);
	test_begin();
	branch = test_length;
	test_two(VM_RAW_BR_IF, 0, 0);
	test_two(VM_RAW_GLOBAL_GET, 1, 0);
	test_return(1);
	test_patch(branch, test_length);
	test_three(VM_RAW_I32_ADD_IMM, 1, VM_RAW_WORD(0, 0), 0xFFFFFFFFU);
	test_tail_call(1, 1, 1, 10);
	far = test_make_in(&test_other_slot, 2, 2, TEST_NUMBERS(1, 1), 0);
	test_set_function(10, *near);
	test_set_function(11, *far);
	test_other_function(10, *near);
	test_other_function(11, *far);
	test_other->values[0] = 1234U;
	test_top_begin();
	args[0] = TEST_TAIL_ROUNDS;
	status = test_run(*near, args, 1, results, 1);
	test_check(status == 0 && results[0] == 1234U, "tail instances", "the other instance's global");
	test_check(test_top_looks == TEST_TAIL_ROUNDS + 1U && test_top_moves == 0, "tail instances", "the frame stays");
}

/*
 * The arguments move to the callee's places in six arrangements of the two
 * frames: the references' places below, at, above and past the caller's, and
 * the numbers' places over one another; a collection then follows what the
 * callee's references hold, the others null.
 */
static void
test_tail_places(
	void)
{
	/* The callee's number registers and registers, and where the caller puts the numbers and the references. */
	static const uint32_t places[6][4] = {
		{ 4U, 8U, 2U, 12U },
		{ 8U, 16U, 0U, 8U },
		{ 9U, 16U, 1U, 8U },
		{ 7U, 16U, 4U, 8U },
		{ 40U, 48U, 3U, 9U },
		{ 12U, 16U, 1U, 13U },
	};
	uint64_t args[3];
	uint64_t results[4];
	vm_value *callee;
	vm_value *caller;
	vm_value *outer;
	const uint32_t *place;
	uint64_t shape;
	uint32_t index;
	uint32_t round;
	uint32_t n;
	int status;

	shape = VM_RAW_SHAPE(3, 4, 3, 3);
	for (index = 0; index < 6U; index++) {
		place = places[index];

		/* The callee gives its arguments back, and whether its last reference register is null. */
		test_begin();
		test_host_call(TEST_HOST_COLLECT);
		test_unary(VM_RAW_REF_IS_NULL, 3, place[1] - 1U);
		test_return_wide(0, place[0]);
		callee = test_make(place[1], place[0], shape);
		test_set_function(14, *callee);

		/* The caller puts other values in its registers, then the arguments where the case has them. */
		test_begin();
		for (n = 3; n < 8U; n++)
			test_two(VM_RAW_CONST32, n, 0x55U + n);
		test_unary(VM_RAW_REF_MOVE, 15, 8);
		for (n = 3; n > 0U; n--)
			test_unary(VM_RAW_MOVE, place[2] + n - 1U, n - 1U);
		for (n = 3; n > 0U; n--)
			test_unary(VM_RAW_REF_MOVE, place[3] + n - 1U, 8U + n - 1U);
		test_three(VM_RAW_RETURN_CALL_WIDE, place[2], VM_RAW_WORD(3, 4), VM_RAW_WORD(3, 3));
		test_emit(VM_RAW_WORD(place[3], 0));
		test_emit(14);
		caller = test_make(16, 8, shape);
		test_set_function(15, *caller);

		/* A caller of the caller, so that the callee also returns to a frame of WebAssembly's. */
		test_begin();
		test_call_wide(0, VM_RAW_WORD(3, 4), VM_RAW_WORD(3, 3), 4, 15);
		test_return_wide(0, 4);
		outer = test_make(8, 4, shape);

		for (round = 0; round < 2U; round++) {
			args[0] = 11;
			args[1] = 22;
			args[2] = 33;
			memset(results, 0, sizeof(results));
			test_arguments[0] = test_evaluate("({ tag: 'first' })");
			test_arguments[1] = test_evaluate("({ tag: 'second' })");
			test_arguments[2] = test_evaluate("({ tag: 'third' })");
			for (n = 0; n < 4U; n++)
				test_results[n] = VM_VALUE_NULL;
			status = test_call_values(round == 0U ? *caller : *outer, shape, args, results);
			test_check(status == 0, "tail places", "the call runs");
			test_check(results[0] == 11 && results[1] == 22 && results[2] == 33, "tail places", "the numbers");
			test_check(results[3] == 1, "tail places", "a register past the arguments is null");
			test_check(test_is_object(test_results[0], "first") && test_is_object(test_results[1], "second") &&
			    test_is_object(test_results[2], "third"), "tail places", "the references");
		}
	}
	for (n = 0; n < 4U; n++) {
		test_arguments[n] = VM_VALUE_NULL;
		test_results[n] = VM_VALUE_NULL;
	}
}

/* Through a table: a million calls, the three traps, a stub compiled by the call, and references; and a direct call of an empty entry. */
static void
test_tail_table(
	void)
{
	uint64_t args[2];
	uint64_t results[1];
	vm_value *self;
	vm_value *away;
	vm_value *echo;
	vm_value *wide;
	vm_value *stub;
	uint32_t branch;
	int status;

	/* f(n, i) = n != 0 ? table[i](n - 1, i) : n. */
	test_begin();
	test_host_call(TEST_HOST_TOP);
	branch = test_length;
	test_two(VM_RAW_BR_IF, 0, 0);
	test_return(0);
	test_patch(branch, test_length);
	test_three(VM_RAW_I32_ADD_IMM, 2, VM_RAW_WORD(0, 0), 0xFFFFFFFFU);
	test_unary(VM_RAW_MOVE, 3, 1);
	test_tail_indirect(2, 2, 1, 3, 1U);
	self = test_make_numbers(4, 2, 1);
	test_set_item(0, *self);
	test_set_item(1, VM_VALUE_NULL);
	stub = test_slot();
	status = vm_raw_function_new(test_realm, &test_instance_slot, 4U, 4U, stub);
	if (status != 0)
		exit(2);
	test_set_item(2, *stub);
	test_top_begin();
	args[0] = TEST_TAIL_ROUNDS;
	args[1] = 0;
	status = test_run(*self, args, 2, results, 1);
	test_check(status == 0 && results[0] == 0, "tail table", "a million calls");
	test_check(test_top_looks == TEST_TAIL_ROUNDS + 1U && test_top_moves == 0, "tail table", "the frame stays");

	/* The traps, in the order of a call through a table. */
	test_begin();
	test_tail_indirect(0, 2, 1, 1, 1U);
	away = test_make_numbers(2, 2, 1);
	args[0] = 1;
	args[1] = 4;
	test_last_trap = -1;
	status = test_run(*away, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_TABLE, "tail table", "past the table traps");
	test_clear_exception();
	args[1] = 1;
	test_last_trap = -1;
	status = test_run(*away, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_NULL, "tail table", "a null item traps");
	test_clear_exception();
	args[1] = 2;
	test_last_trap = -1;
	status = test_run(*away, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_SIGNATURE, "tail table", "another type traps");
	test_clear_exception();
	test_check(test_realm->stack_top == 0, "tail table", "no frame is left");

	/* A stub of the type, compiled by the call, which collects. */
	test_begin();
	test_binary(VM_RAW_I64_ADD, 0, 0, 1);
	test_return(0);
	test_save_lazy(5, 2, 2, TEST_NUMBERS(2, 1));
	stub = test_slot();
	status = vm_raw_function_new(test_realm, &test_instance_slot, 5U, 5U, stub);
	if (status != 0)
		exit(2);
	test_set_item(3, *stub);
	test_begin();
	test_tail_indirect(0, 2, 1, 1, 5U);
	away = test_make_numbers(2, 2, 1);
	test_ready_collects = 1;
	test_ready_calls = 0;
	args[0] = 40;
	args[1] = 3;
	status = test_run(*away, args, 2, results, 1);
	test_check(status == 0 && results[0] == 43 && test_ready_calls == 1U, "tail table", "the stub is compiled and runs");
	test_ready_collects = 0;

	/* A reference through the table. */
	test_begin();
	test_return_wide(0, 0);
	echo = test_make(1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_set_item(0, *echo);
	test_begin();
	test_three(VM_RAW_RETURN_CALL_INDIRECT_WIDE, 0, VM_RAW_WORD(0, 0), VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(1U);
	test_emit(0);
	wide = test_make(3, 1, VM_RAW_SHAPE(1, 0, 1, 1));
	test_arguments[0] = test_evaluate("({ tag: 'through' })");
	test_results[0] = VM_VALUE_NULL;
	args[0] = 0;
	status = test_call_values(*wide, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
	test_check(status == 0 && test_is_object(test_results[0], "through"), "tail table", "a reference through the table");

	/* A direct call of an empty entry, filled and compiled, with a collection. */
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return_wide(0, 0);
	test_save_lazy(6, 1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_instance->functions[6] = VM_VALUE_EMPTY;
	test_lazy_value = VM_VALUE_EMPTY;
	test_begin();
	test_three(VM_RAW_RETURN_CALL_WIDE, 0, VM_RAW_WORD(0, 0), VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(6);
	wide = test_make(1, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_ready_collects = 1;
	test_ready_calls = 0;
	test_arguments[0] = test_evaluate("({ tag: 'filled' })");
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*wide, VM_RAW_SHAPE(0, 0, 1, 1), args, results);
	test_check(status == 0 && test_ready_calls == 1U && test_is_object(test_results[0], "filled"), "tail stub",
	    "the reference followed");
	test_ready_collects = 0;
	test_arguments[0] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
}

/* What a call in the place of a return leaves: the unit's handlers, a frame with no room, and a request to end. */
static void
test_tail_leaving(
	void)
{
	uint64_t args[1];
	uint64_t results[1];
	vm_value *thrower;
	vm_value *caught;
	vm_value *huge;
	vm_value *deep;
	vm_value *endless;
	uint32_t branch;
	uint32_t call;
	uint32_t after;
	unsigned in_place;
	int status;

	/* A call of a function that throws, then the same in the place of a return, under a handler that gives 99. */
	test_begin();
	test_host_call(TEST_HOST_THROW);
	test_return(0);
	thrower = test_make_numbers(1, 0, 1);
	test_set_function(9, *thrower);
	for (in_place = 0; in_place < 2U; in_place++) {
		test_begin();
		call = test_length;
		if (in_place == 0U) {
			test_call(0, 0, 1, 9);
		} else {
			test_tail_call(0, 0, 1, 9);
		}

		after = test_length;
		test_return(0);
		branch = test_length;
		test_two(VM_RAW_CONST32, 0, 99U);
		test_return(0);
		test_handler(call, after, branch, 1);
		caught = test_make(2, 1, TEST_NUMBERS(0, 1));
		results[0] = 0;
		status = test_run(*caught, args, 0, results, 1);
		if (in_place == 0U) {
			test_check(status == 0 && results[0] == 99, "tail handler", "a call's exception is caught");
		} else {
			test_check(status == VM_THROWN, "tail handler", "the frame and its handlers are gone");
			test_clear_exception();
		}
	}

	/* A frame of many registers in the place of one near the stack's end. */
	test_begin();
	test_return(0);
	huge = test_make_numbers(TEST_TAIL_HUGE, 1, 1);
	test_set_function(13, *huge);
	test_begin();
	branch = test_length;
	test_two(VM_RAW_BR_IF, 0, 0);
	test_tail_call(0, 1, 1, 13);
	test_patch(branch, test_length);
	test_three(VM_RAW_I32_ADD_IMM, 1, VM_RAW_WORD(0, 0), 0xFFFFFFFFU);
	test_call(1, 1, 1, 12);
	test_return(1);
	deep = test_make_numbers(2, 1, 1);
	test_set_function(12, *deep);
	args[0] = 10;
	status = test_run(*deep, args, 1, results, 1);
	test_check(status == 0 && results[0] == 0, "tail room", "there is room near the start");
	args[0] = 27000;
	status = test_run(*deep, args, 1, results, 1);
	test_check(status == VM_THROWN, "tail room", "no room near the end");
	test_put_exception();
	test_clear_exception();
	test_check(test_script_true("e instanceof RangeError && e.message === 'Maximum call stack size exceeded'"),
	    "tail room", "it is the RangeError of the stack");
	test_check(test_realm->stack_top == 0, "tail room", "every frame is popped");

	/* A function that calls itself in the place of its return for ever. */
	test_begin();
	test_tail_call(0, 1, 1, 9);
	endless = test_make_numbers(1, 1, 1);
	test_set_function(9, *endless);
	test_stop_case("tail stop", *endless);
}

/* Runs a unit of one instruction of the host's and a CONST32 after it, and checks what the host saw. */
static void
test_host_one(
	uint32_t op,
	uint32_t a,
	const uint32_t *words,
	uint32_t count)
{
	uint64_t args[2];
	uint64_t results[1];
	vm_value *function;
	unsigned slot_mark;
	uint32_t index;
	int status;

	slot_mark = test_slot_count;
	test_begin();
	test_one(op, a);
	for (index = 0; index < count; index++)
		test_emit(words[index]);
	test_two(VM_RAW_CONST32, 2, 77U);
	test_return(2);
	function = test_make(6, 3, VM_RAW_SHAPE(2, 1, 1, 0));
	args[0] = 5;
	args[1] = 6;
	test_operation_calls = 0;
	memset(test_seen_words, 0, sizeof(test_seen_words));
	status = test_call_values(*function, VM_RAW_SHAPE(2, 1, 1, 0), args, results);
	test_check(status == 0 && results[0] == 77 && test_operation_calls == 1U, "row 18 goes on", vm_raw_ops[op].name);
	test_check(test_seen_words[0] == VM_RAW_WORD(op, a), "row 18 words", vm_raw_ops[op].name);
	for (index = 0; index < count; index++)
		test_check(test_seen_words[index + 1U] == words[index], "row 18 words", vm_raw_ops[op].name);
	test_slot_count = slot_mark;
}

/* Row 18: the host's instructions reach the host with their words, and a global of references passes through it. */
static void
test_host_group(
	void)
{
	uint32_t words[3];
	vm_value *function;
	uint64_t results[1];
	uint64_t args[1];
	int status;

	test_arguments[0] = VM_VALUE_NULL;
	words[0] = VM_RAW_WORD(1, 2);
	words[1] = 1U;
	test_host_one(VM_RAW_MEMORY_INIT, 0, words, 2);
	words[0] = 1U;
	test_host_one(VM_RAW_DATA_DROP, 0, words, 1);
	words[0] = VM_RAW_WORD(0, 3);
	words[1] = 1U;
	test_host_one(VM_RAW_TABLE_SET, 0, words, 2);
	test_host_one(VM_RAW_TABLE_GROW, 1, words, 2);
	words[0] = VM_RAW_WORD(1, 3);
	test_host_one(VM_RAW_TABLE_FILL, 0, words, 2);
	words[0] = VM_RAW_WORD(1, 2);
	words[1] = 1U;
	words[2] = 0U;
	test_host_one(VM_RAW_TABLE_COPY, 0, words, 3);
	words[1] = 0U;
	words[2] = 1U;
	test_host_one(VM_RAW_TABLE_INIT, 0, words, 3);
	words[0] = 1U;
	test_host_one(VM_RAW_ELEM_DROP, 0, words, 1);
	words[0] = TEST_REFERENCE_GLOBAL;
	test_host_one(VM_RAW_GLOBAL_GET_REF, 3, words, 1);
	test_host_one(VM_RAW_GLOBAL_SET_REF, 3, words, 1);

	/* global.set then global.get of references: the object comes back. */
	test_begin();
	test_two(VM_RAW_GLOBAL_SET_REF, 0, TEST_REFERENCE_GLOBAL);
	test_two(VM_RAW_GLOBAL_GET_REF, 1, TEST_REFERENCE_GLOBAL);
	test_return_wide(0, 1);
	function = test_make(2, 0, VM_RAW_SHAPE(0, 0, 1, 1));
	test_arguments[0] = test_evaluate("({ tag: 'global' })");
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*function, VM_RAW_SHAPE(0, 0, 1, 1), args, results);
	test_check(status == 0 && test_is_object(test_results[0], "global"), "row 18", "a global of references");
	test_global_reference = VM_VALUE_NULL;
	test_arguments[0] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	test_row("ops row 18", "the host's instructions");
}

/* The numbers the new instructions name are checked against their kinds and the instance. */
static void
test_new_refusals(
	void)
{
	test_begin();
	test_three(VM_RAW_TABLE_GET, 0, VM_RAW_WORD(0, 2), 2);
	test_return(0);
	test_refused("table number", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_DATA_DROP, 0, 2);
	test_return(0);
	test_refused("data number", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_ELEM_DROP, 0, 2);
	test_return(0);
	test_refused("element number", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_GLOBAL_GET_REF, 2, 0);
	test_return(0);
	test_refused("global of numbers", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_unary(VM_RAW_REF_MOVE, 0, 2);
	test_return(0);
	test_refused("reference into a number", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_binary(VM_RAW_F32_ADD, 0, 1, 2);
	test_return(0);
	test_refused("float of a reference", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_MEMORY_COPY, 0, VM_RAW_WORD(1, 2));
	test_return(0);
	test_refused("copy of a reference", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_two(VM_RAW_REF_FUNC, 2, TEST_FUNCTIONS);
	test_return(0);
	test_refused("function number", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(2, 0));
	test_emit(1);
	test_emit(0);
	test_return(0);
	test_refused("indirect index of a reference", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(1);
	test_emit(TEST_TABLES);
	test_return(0);
	test_refused("indirect table number", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(1);
	test_emit(0);
	test_return(0);
	test_refused("indirect unused half", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_begin();
	test_one(VM_RAW_CALL_INDIRECT_WIDE, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(VM_RAW_WORD(0, 0));
	test_emit(1);
	test_emit(0);
	test_return(0);
	test_refused("indirect references in numbers", 3, 2, TEST_NUMBERS(1, 1), 0);
	test_row("ops rows 14 to 18", "the checks of the new instructions' numbers");
}

/* One unit that has every operation of this kind, which the mutation pass changes. */
static void
test_every_operation(
	void)
{
	uint32_t op;
	const char *operands;
	const char *token;
	uint32_t half;
	vm_value *function;
	struct wb_buffer dump;
	const char *text;
	const char *found;
	int status;

	/* r0 to r3 numbers, r4 to r7 references; each operand by its letter. */
	test_begin();
	for (op = VM_RAW_F32_ABS; op <= VM_RAW_I64_TRUNC_SAT_F64_U; op++) {
		operands = vm_raw_ops[op].operands;
		if (strcmp(operands, "d rr") == 0)
			test_binary(op, 1, 2, 3);
		else
			test_unary(op, 1, 2);
	}
	for (op = VM_RAW_I32_ADD_IMM; op <= VM_RAW_I32_GE_U_IMM; op++)
		test_three(op, 1, VM_RAW_WORD(2, 0), 5);
	for (op = VM_RAW_BR_I32_EQ; op <= VM_RAW_BR_I32_GE_U; op++)
		test_three(op, 2, VM_RAW_WORD(3, 0), 3);
	test_two(VM_RAW_MEMORY_COPY, 0, VM_RAW_WORD(1, 2));
	test_two(VM_RAW_MEMORY_FILL, 0, VM_RAW_WORD(1, 2));
	for (op = VM_RAW_REF_MOVE; op < VM_RAW_OP_COUNT; op++) {
		if (op == VM_RAW_MEMORY_GROW || op == VM_RAW_CALL_HOST || op == VM_RAW_THROW || op == VM_RAW_TAG_TAKE)
			continue;
		operands = vm_raw_ops[op].operands;
		half = 0;
		if (*operands == 'd' || *operands == 'r')
			half = 1;
		if (*operands == 'e' || *operands == 's')
			half = 4;
		test_one(op, half);
		for (token = operands; *token != '\0'; token++) {
			if (*token != ' ')
				continue;
			token++;
			if (*token == 'F' || *token == 'D' || *token == 'L' || *token == 'T') {
				test_emit(1U);
			} else if (*token == 'H') {
				test_emit(TEST_REFERENCE_GLOBAL);
			} else if (*token == 'X' || *token == 'I' || *token == 'G') {
				/* The first tag or global, or an immediate of zero (an offset, a lane). */
				test_emit(0);
			} else {
				half = 0;
				if (token[0] == 'r' || token[0] == 'd')
					half = 1;
				if (token[0] == 's' || token[0] == 'e')
					half = 5;
				if (token[1] == 'r' || token[1] == 'd')
					half |= 2U << 16;
				if (token[1] == 's' || token[1] == 'e')
					half |= 6U << 16;
				test_emit(half);
				token++;
			}
		}
	}
	test_throw(1, 1, 1, 4, 1);
	test_tag_take(1, 1, 1, 4, 5, 1);
	test_one(VM_RAW_CALL_INDIRECT, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 0));
	test_emit(1U);
	test_emit(0);
	test_one(VM_RAW_CALL_INDIRECT_WIDE, 0);
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(1, 1));
	test_emit(VM_RAW_WORD(4, 1));
	test_emit(1U);
	test_emit(0);
	test_return(0);
	function = test_make(8, 4, VM_RAW_SHAPE(1, 1, 0, 0));

	/* The dump writes each of them by its name. */
	wb_buffer_init(&dump);
	status = vm_code_dump(vm_function_fixed_part(*function)->code, &dump);
	test_check(status == 0, "every operation", "the unit is dumped");
	text = wb_buffer_string(&dump);
	found = strstr(text, "F64_PROMOTE_F32");
	test_check(found != NULL, "every operation", "the dump has a conversion");
	found = strstr(text, "CALL_INDIRECT_WIDE");
	test_check(found != NULL, "every operation", "the dump has a wide call through a table");
	found = strstr(text, "GLOBAL_SET_REF");
	test_check(found != NULL, "every operation", "the dump has a host's instruction");
	found = strstr(text, "I32_GE_U_IMM");
	test_check(found != NULL, "every operation", "the dump has an operation with an immediate");
	found = strstr(text, "BR_I32_GE_U");
	test_check(found != NULL, "every operation", "the dump has a compare-and-branch");
	found = strstr(text, "TAG_TAKE");
	test_check(found != NULL, "every operation", "the dump has an exception's instruction");
	wb_buffer_release(&dump);
	test_row("every operation", "a unit with every new instruction passes the check and is dumped");
}

/* The next pinned value for a function of a case. */
static vm_value *
test_slot(
	void)
{
	/* A case past the last would use memory the collector does not know. */
	if (test_slot_count >= TEST_SLOT_MUTANT) {
		printf("FAIL test slots: more functions than TEST_SLOTS\n");
		exit(1);
	}
	return &test_slots[test_slot_count++];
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

	/* A compare-and-branch that always goes back to itself. */
	test_begin();
	test_three(VM_RAW_BR_I32_EQ, 0, VM_RAW_WORD(0, 0), 0);
	test_return(0);
	jump = test_make_numbers(1, 1, 1);
	test_stop_case("stop compare branch", *jump);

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

/* Tells whether a function's unit has machine code of the baseline compiler. */
static int
test_compiled_tier(
	const vm_value *function)
{
	const struct vm_code *code;

	code = vm_function_fixed_part(*function)->code;
	if (code->jit == NULL)
		return 0;
	return code->jit->tier == VM_JIT_TIER_BASELINE;
}

/*
 * Units compiled to machine code, when the heap compiles them: a loop is
 * compiled while it runs, a division's traps are the same ones, and a
 * collection in a callee of a compiled call moves the reference passed.
 */
static void
test_compiled(
	void)
{
	struct vm_weak kept;
	uint64_t args[2];
	uint64_t results[2];
	uint64_t held;
	vm_value *loop;
	vm_value *divide;
	vm_value *inner;
	vm_value *outer;
	uint32_t top;
	uint32_t branch;
	uint32_t end;
	unsigned index;
	int compiled;
	int status;

	/* Without compiled units, the other groups have covered all there is. */
	if (test_heap->jit.wasm == 0U)
		return;

	/* sum(n) = n + (n - 1) + ... + 1, in i64: r0 n, r1 the sum, r2 the test, r3 the one. */
	test_begin();
	test_three(VM_RAW_CONST64, 1, 0, 0);
	top = test_length;
	test_unary(VM_RAW_I64_EQZ, 2, 0);
	branch = test_length;
	test_two(VM_RAW_BR_IF, 2, 0);
	test_binary(VM_RAW_I64_ADD, 1, 1, 0);
	test_three(VM_RAW_CONST64, 3, 1, 0);
	test_binary(VM_RAW_I64_SUB, 0, 0, 3);
	end = test_length;
	test_two(VM_RAW_JUMP, 0, 0);
	test_patch(end, top);
	test_patch(branch, test_length);
	test_return(1);
	loop = test_make_in(&test_instance_slot, 4, 4, TEST_NUMBERS(1, 1), 0);

	/* 10000 * 10001 / 2 is 50005000. */
	args[0] = 10000;
	results[0] = 0;
	status = test_run(*loop, args, 1, results, 1);
	test_check(status == 0 && results[0] == 50005000ULL, "compiled loop", "the sum is 50005000");
	compiled = test_compiled_tier(loop);
	test_check(compiled, "compiled loop", "the loop's unit has machine code");

	/* divide(a, b) = a / b, signed, in i32, called until it is compiled. */
	test_begin();
	test_binary(VM_RAW_I32_DIV_S, 2, 0, 1);
	test_return(2);
	divide = test_make_in(&test_instance_slot, 3, 3, TEST_NUMBERS(2, 1), 0);
	args[0] = 7;
	args[1] = 2;
	for (index = 0; index < 200U; index++) {
		results[0] = 0;
		status = test_run(*divide, args, 2, results, 1);
		test_check(status == 0 && results[0] == 3, "compiled divide", "7 / 2 is 3");
	}
	compiled = test_compiled_tier(divide);
	test_check(compiled, "compiled divide", "the division's unit has machine code");

	/* A division by zero, then the one quotient too large for i32. */
	args[1] = 0;
	test_last_trap = -1;
	status = test_run(*divide, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_DIVIDE, "compiled divide", "a division by zero traps");
	test_clear_exception();
	args[0] = 0x80000000ULL;
	args[1] = 0xFFFFFFFFULL;
	test_last_trap = -1;
	status = test_run(*divide, args, 2, results, 1);
	test_check(status == VM_THROWN && test_last_trap == VM_RAW_TRAP_OVERFLOW, "compiled divide", "INT32_MIN / -1 traps");
	test_clear_exception();
	test_check(test_realm->stack_top == 0, "compiled divide", "every frame is popped");

	/* inner(ref) collects and gives the reference back. */
	test_begin();
	test_host_call(TEST_HOST_COLLECT);
	test_return_wide(0, 0);
	inner = test_make_in(&test_instance_slot, 1, 0, VM_RAW_SHAPE(0, 0, 1, 1), 0);
	test_set_function(10, *inner);

	/* outer(n, ref) counts n down, then passes ref to inner: r0 n, r1 the test, r2 the one, r3 ref. */
	test_begin();
	top = test_length;
	test_unary(VM_RAW_I64_EQZ, 1, 0);
	branch = test_length;
	test_two(VM_RAW_BR_IF, 1, 0);
	test_three(VM_RAW_CONST64, 2, 1, 0);
	test_binary(VM_RAW_I64_SUB, 0, 0, 2);
	end = test_length;
	test_two(VM_RAW_JUMP, 0, 0);
	test_patch(end, top);
	test_patch(branch, test_length);
	test_call_wide(0, 0, VM_RAW_WORD(1, 1), 3, 10);
	test_return_wide(0, 3);
	outer = test_make_in(&test_instance_slot, 4, 3, VM_RAW_SHAPE(1, 0, 1, 1), 0);

	/* A long run compiles the outer unit, and many runs compile the inner one. */
	args[0] = 2000;
	test_arguments[0] = VM_VALUE_NULL;
	status = test_call_values(*outer, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
	test_check(status == 0, "compiled collect", "the long run returns");
	args[0] = 1;
	for (index = 0; index < 150U; index++) {
		status = test_call_values(*outer, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
		test_check(status == 0, "compiled collect", "a short run returns");
	}
	compiled = test_compiled_tier(outer) && test_compiled_tier(inner);
	test_check(compiled, "compiled collect", "both units have machine code");

	/* A young object passed through the compiled call moves in the callee's collection. */
	test_young_object(&kept, "compiled");
	held = kept.value;
	test_arguments[0] = held;
	test_results[0] = VM_VALUE_NULL;
	status = test_call_values(*outer, VM_RAW_SHAPE(1, 0, 1, 1), args, results);
	test_check(status == 0, "compiled collect", "the call returns");
	test_check(kept.value != held, "compiled collect", "the collection moved the object");
	test_check(test_results[0] == kept.value && test_arguments[0] == kept.value, "compiled collect", "the reference followed the object");
	test_check(test_is_object(kept.value, "compiled"), "compiled collect", "the object keeps its property");
	test_arguments[0] = VM_VALUE_NULL;
	test_results[0] = VM_VALUE_NULL;
	vm_weak_remove(test_heap, &kept);
	test_row("compiled", "machine code of a loop, of a division's traps and of a call that collects");
}

/* Makes a unit of its own that returns r0 + r0 in r1, in i64. */
static vm_value *
test_add_unit(
	void)
{
	vm_value *function;

	/* A new function with a unit of its own, so that each counts its own calls. */
	test_begin();
	test_binary(VM_RAW_I64_ADD, 1, 0, 0);
	test_return(1);
	function = test_make_in(&test_instance_slot, 2, 2, TEST_NUMBERS(1, 1), 0);
	return function;
}

/*
 * Calls a function of one number a count of times in the task that runs now
 * (or in none, outside one), checking that each call gives twice the argument.
 * test_run would begin a task of its own for each call.
 */
static void
test_hot(
	vm_value function,
	unsigned count)
{
	struct vm_raw_values arguments;
	struct vm_raw_values returned;
	uint64_t args[1];
	uint64_t results[1];
	unsigned index;
	unsigned wrong;
	int status;

	/* The calls, which make the unit's budget run out. */
	args[0] = 21;
	arguments.numbers = args;
	arguments.references = test_arguments;
	returned.numbers = results;
	returned.references = test_results;
	wrong = 0;
	for (index = 0; index < count; index++) {
		results[0] = 0;
		status = vm_raw_call(test_realm, function, TEST_NUMBERS(1, 1), arguments, returned);
		if (status != 0 || results[0] != 42U)
			wrong++;
	}
	test_check(wrong == 0, "compile limits", "every call returns twice the argument");
}

/*
 * Calls a function until its unit has machine code, in the task that runs now,
 * in rounds a millisecond apart: a small code memory that filled up takes code
 * again only after a flush, which waits a short time after the one before.
 * Returns 1 when it has machine code.
 */
static int
test_hot_compiled(
	const vm_value *function,
	unsigned count)
{
	struct timespec pause;
	unsigned round;
	int compiled;

	/* A round of calls, then a look. */
	pause.tv_sec = 0;
	pause.tv_nsec = 1000000L;
	for (round = 0; round < TEST_COMPILE_ROUNDS; round++) {
		test_hot(*function, count);
		compiled = test_compiled_tier(function);
		if (compiled)
			return 1;
		nanosleep(&pause, NULL);
	}

	/* No round gave it machine code. */
	return 0;
}

/*
 * The limits on what WebAssembly's units are compiled, when the heap compiles
 * them: past the words a task may compile, a unit waits a few times before it
 * is compiled all the same, and a new task counts from nothing; outside a task
 * there is no limit; past the share of the region no unit of WebAssembly's is
 * compiled, while JavaScript's functions are.
 */
static void
test_compile_limits(
	void)
{
	struct vm_jit_config saved;
	struct vm_jit_heap *jit;
	vm_value *first;
	vm_value *second;
	vm_value *third;
	vm_value *fourth;
	vm_value *fifth;
	vm_value *javascript;
	int64_t retries;
	int64_t after;
	size_t raw_bytes;
	unsigned calls;
	uint32_t words;
	int32_t per;
	int compiled;

	/* Without compiled units there is nothing to limit. */
	jit = &test_heap->jit;
	if (jit->wasm == 0U)
		return;

	/* The configuration is put back at the end; twice the calls that make a new unit hot. */
	saved = jit->config;
	per = jit->initial_budget / jit->call_weight;
	calls = 2U * (unsigned)per;
	jit->config.eager = 0;

	/* A heap that compiles every unit at its first call keeps no count of calls, so the task's limit is not tried. */
	if (per > 0) {
		(void)vm_heap_task_begin(test_heap);
		jit->config.wasm_task_words = 1;

		/* The task's first unit is compiled; the second waits, and is put off. */
		first = test_add_unit();
		compiled = test_hot_compiled(first, calls);
		test_check(compiled, "compile limits", "the task's first unit is compiled");
		second = test_add_unit();
		retries = wb_stats_get(WB_STAT_JS_JIT_BASELINE_RETRY_COUNT);
		test_hot(*second, calls);
		compiled = test_compiled_tier(second);
		test_check(!compiled, "compile limits", "a unit past the task's words waits");
		after = wb_stats_get(WB_STAT_JS_JIT_BASELINE_RETRY_COUNT);
		test_check(after > retries, "compile limits", "the waiting unit is counted as put off");

		/* After it was put off often enough, it is compiled. */
		compiled = test_hot_compiled(second, calls);
		test_check(compiled, "compile limits", "a unit that waited long enough is compiled");

		/* A new task counts from nothing. */
		third = test_add_unit();
		test_hot(*third, calls);
		compiled = test_compiled_tier(third);
		test_check(!compiled, "compile limits", "a third unit waits in the same task");
		vm_heap_task_end(test_heap);
		(void)vm_heap_task_begin(test_heap);
		compiled = test_hot_compiled(third, calls);
		test_check(compiled, "compile limits", "a new task compiles the unit");
		words = vm_function_fixed_part(*third)->code->word_count;
		test_check(jit->raw_task_words == words, "compile limits", "a new task counts from nothing");
		vm_heap_task_end(test_heap);
	}

	/* Outside a task there is no limit. */
	jit->config.wasm_task_words = 1;
	fourth = test_add_unit();
	compiled = test_hot_compiled(fourth, calls + 1U);
	test_check(compiled, "compile limits", "outside a task a unit is compiled");

	/* With the share taken, no unit of WebAssembly's is compiled, and a JavaScript function is. */
	fifth = test_add_unit();
	raw_bytes = jit->raw_bytes;
	jit->config.wasm_share = 1;
	jit->raw_bytes = jit->region.reserved;
	jit->raw_generation = jit->region.generation;
	test_hot(*fifth, calls + 1U);
	compiled = test_compiled_tier(fifth);
	test_check(!compiled, "compile limits", "past the share no unit is compiled");
	javascript = test_slot();
	*javascript = test_evaluate("(function(){function j(x){return x+1}for(var i=0;i<999;i++)j(i);return j})()");
	compiled = test_compiled_tier(javascript);
	test_check(compiled, "compile limits", "past the share a JavaScript function is compiled");
	jit->config.wasm_share = saved.wasm_share;
	jit->raw_bytes = raw_bytes;
	compiled = test_hot_compiled(fifth, calls + 1U);
	test_check(compiled, "compile limits", "with room again the unit is compiled");

	/* The heap goes on as it was configured. */
	jit->config = saved;
	test_row("compile limits", "a task's words, the share of the region and no limit outside a task");
}

/*
 * A loop with no end in a unit that has machine code stops when another thread
 * asks, soon after it asks.
 */
static void
test_stop_compiled(
	void)
{
	struct timespec before;
	struct timespec after;
	struct timespec pause;
	unsigned round;
	uint64_t args[1];
	uint64_t results[1];
	vm_value *function;
	uint32_t branch;
	uint32_t loop;
	unsigned calls;
	unsigned index;
	unsigned wrong;
	long milliseconds;
	int compiled;
	int status;

	/* Without compiled units, the loops of the other cases are all there is. */
	if (test_heap->jit.wasm == 0U)
		return;

	/* A jump to itself when r0 is not zero, else a return of r0. */
	test_begin();
	branch = test_length;
	test_two(VM_RAW_BR_IF, 0, 0);
	test_return(0);
	loop = test_length;
	test_two(VM_RAW_JUMP, 0, 0);
	test_patch(branch, loop);
	function = test_make_numbers(1, 1, 1);

	/* Calls with zero, in rounds, until the unit is compiled (a full small code memory takes code again after a flush). */
	calls = 2U * (unsigned)(test_heap->jit.initial_budget / test_heap->jit.call_weight) + 1U;
	pause.tv_sec = 0;
	pause.tv_nsec = 1000000L;
	wrong = 0;
	args[0] = 0;
	compiled = 0;
	for (round = 0; round < TEST_COMPILE_ROUNDS && !compiled; round++) {
		for (index = 0; index < calls; index++) {
			status = test_run(*function, args, 1, results, 1);
			if (status != 0)
				wrong++;
		}
		compiled = test_compiled_tier(function);
		if (!compiled)
			nanosleep(&pause, NULL);
	}
	test_check(wrong == 0, "stop compiled", "the calls with zero return");
	test_check(compiled, "stop compiled", "the loop's unit has machine code");

	/* The loop with no end, stopped by another thread 200 ms in. */
	clock_gettime(CLOCK_MONOTONIC, &before);
	test_stop_case("stop compiled loop", *function);
	clock_gettime(CLOCK_MONOTONIC, &after);
	milliseconds = (long)(after.tv_sec - before.tv_sec) * 1000L + (after.tv_nsec - before.tv_nsec) / 1000000L;
	test_check(milliseconds < 2000L, "stop compiled", "the task stops within 2 seconds");
	test_row("stop compiled", "a loop with no end in machine code stops when another thread asks");
}

/*
 * One operation of two registers (or of one register and an immediate) as
 * machine code against the interpreter's loop, over every pair of edge
 * values: r2 = r0 op r1, or r0 = r0 op r1 when the destination is the left
 * register.  The interpreter's answer is that of the same unit run with no
 * unit counted, which is never compiled.
 */
static void
test_template(
	uint32_t op,
	uint32_t width,
	int immediate,
	uint32_t destination)
{
	static const uint64_t edges32[] = {
		0, 1, 0xFFFFFFFFULL, 0x7FFFFFFFULL, 0x80000000ULL, 31, 32, 33, 0x12345678ULL, 0x80000001ULL
	};
	static const uint64_t edges64[] = {
		0, 1, 0xFFFFFFFFFFFFFFFFULL, 0x8000000000000000ULL, 0x7FFFFFFFFFFFFFFFULL, 0x80000000ULL, 0xFFFFFFFFULL,
		32, 33, 0x100000000ULL
	};
	const uint64_t *edges;
	uint64_t args[2];
	uint64_t results[1];
	uint64_t interpreted[1];
	uint64_t high;
	uint32_t wasm;
	uint32_t index;
	uint32_t other;
	vm_value *compiled[10];
	vm_value *plain[10];
	vm_value *function;
	vm_value *reference;
	char what[128];
	int status;
	int tier;
	int compiled_now;
	unsigned warm;
	unsigned wrong;
	unsigned slot_mark;

	/* The edges of the width, and the garbage above an i32's low half. */
	edges = edges32;
	high = 0x5A5A5A5A00000000ULL;
	if (width == 64U) {
		edges = edges64;
		high = 0;
	}

	/* One unit for both, or one for each immediate. */
	slot_mark = test_slot_count;
	wasm = test_heap->jit.wasm;
	for (other = 0; other < 10U; other++) {
		if (immediate == 0 && other > 0U) {
			compiled[other] = compiled[0];
			plain[other] = plain[0];
			continue;
		}
		test_begin();
		if (immediate != 0) {
			test_three(op, destination, VM_RAW_WORD(0, 0), (uint32_t)edges[other]);
		} else {
			test_binary(op, destination, 0, 1);
		}
		test_return(destination);
		compiled[other] = test_make_in(&test_instance_slot, 3, 3, TEST_NUMBERS(2, 1), 0);
		plain[other] = test_make_in(&test_instance_slot, 3, 3, TEST_NUMBERS(2, 1), 0);
	}

	/* Every pair of edges, the unit compiled by enough calls. */
	wrong = 0;
	tier = 1;
	for (other = 0; other < 10U; other++) {
		function = compiled[other];
		reference = plain[other];
		args[0] = high | edges[0];
		args[1] = high | edges[other];
		for (warm = 0; warm < 120U; warm++)
			(void)test_run(*function, args, 2, results, 1);
		compiled_now = test_compiled_tier(function);
		if (!compiled_now)
			tier = 0;
		for (index = 0; index < 10U; index++) {
			args[0] = high | edges[index];
			args[1] = high | edges[other];
			results[0] = 0xABABABABABABABABULL;
			interpreted[0] = 0xCDCDCDCDCDCDCDCDULL;
			status = test_run(*function, args, 2, results, 1);
			test_heap->jit.wasm = 0;
			if (status == 0)
				status = test_run(*reference, args, 2, interpreted, 1);
			test_heap->jit.wasm = wasm;
			if (status != 0 || results[0] != interpreted[0]) {
				if (wrong == 0)
					printf("op %u: %llx %llx gave %llx (%d), not %llx\n", (unsigned)op,
					    (unsigned long long)edges[index], (unsigned long long)edges[other],
					    (unsigned long long)results[0], status, (unsigned long long)interpreted[0]);
				wrong++;
			}
		}
	}
	snprintf(what, sizeof(what), "%s into r%u over every pair of edges", vm_raw_ops[op].name, (unsigned)destination);
	test_check(wrong == 0, "templates", what);
	test_check(tier, "templates", "the units have machine code");
	test_slot_count = slot_mark;
}

/* The comparisons, the shifts and the operations with an immediate, compiled. */
static void
test_templates(
	void)
{
	static const uint32_t binary32[] = {
		VM_RAW_I32_ADD, VM_RAW_I32_SUB, VM_RAW_I32_AND, VM_RAW_I32_OR, VM_RAW_I32_XOR,
		VM_RAW_I32_SHL, VM_RAW_I32_SHR_S, VM_RAW_I32_SHR_U, VM_RAW_I32_EQ, VM_RAW_I32_NE,
		VM_RAW_I32_LT_S, VM_RAW_I32_LT_U, VM_RAW_I32_GT_S, VM_RAW_I32_GT_U, VM_RAW_I32_LE_S,
		VM_RAW_I32_LE_U, VM_RAW_I32_GE_S, VM_RAW_I32_GE_U
	};
	static const uint32_t immediate32[] = {
		VM_RAW_I32_ADD_IMM, VM_RAW_I32_AND_IMM, VM_RAW_I32_OR_IMM, VM_RAW_I32_XOR_IMM, VM_RAW_I32_SHL_IMM,
		VM_RAW_I32_SHR_S_IMM, VM_RAW_I32_SHR_U_IMM, VM_RAW_I32_EQ_IMM, VM_RAW_I32_NE_IMM,
		VM_RAW_I32_LT_S_IMM, VM_RAW_I32_LT_U_IMM, VM_RAW_I32_GT_S_IMM, VM_RAW_I32_GT_U_IMM,
		VM_RAW_I32_LE_S_IMM, VM_RAW_I32_LE_U_IMM, VM_RAW_I32_GE_S_IMM, VM_RAW_I32_GE_U_IMM
	};
	static const uint32_t binary64[] = {
		VM_RAW_I64_ADD, VM_RAW_I64_SUB, VM_RAW_I64_AND, VM_RAW_I64_OR, VM_RAW_I64_XOR,
		VM_RAW_I64_EQ, VM_RAW_I64_NE, VM_RAW_I64_LT_S, VM_RAW_I64_LT_U, VM_RAW_I64_GT_S,
		VM_RAW_I64_GT_U, VM_RAW_I64_LE_S, VM_RAW_I64_LE_U, VM_RAW_I64_GE_S, VM_RAW_I64_GE_U
	};
	uint32_t index;

	/* Without compiled units there is nothing to compare. */
	if (test_heap->jit.wasm == 0U)
		return;

	/* The two-register forms, into a third register and into the left one. */
	for (index = 0; index < sizeof(binary32) / sizeof(binary32[0]); index++) {
		test_template(binary32[index], 32, 0, 2);
		test_template(binary32[index], 32, 0, 0);
	}
	for (index = 0; index < sizeof(binary64) / sizeof(binary64[0]); index++) {
		test_template(binary64[index], 64, 0, 2);
		test_template(binary64[index], 64, 0, 0);
	}

	/* The immediate forms. */
	for (index = 0; index < sizeof(immediate32) / sizeof(immediate32[0]); index++)
		test_template(immediate32[index], 32, 1, 2);
	test_row("templates", "the machine code of the comparisons, the shifts and the immediates answers as the loop");
}

/*
 * The doubles at the edges of the conversions and the roundings, as their
 * bits: the zeros, halves, the ends of int32, uint32, int64 and uint64 with
 * their neighbours, the last numbers with a fraction, the infinities, NaNs and
 * the smallest number.  Gives their count.
 */
static uint32_t
test_double_edges(
	uint64_t *edges)
{
	static const double numbers[] = {
		0.0, 0.5, 1.0, 1.5, 2.5, 2147483647.0, 2147483647.5, 2147483647.9, 2147483648.0, 2147483648.5,
		2147483648.9, 2147483649.0, 4294967295.0, 4294967295.5, 4294967296.0, 4503599627370496.0,
		9223372036854775808.0, 18446744073709551616.0
	};
	static const uint64_t bits[] = {
		0x7FF0000000000000ULL, 0xFFF0000000000000ULL, 0x7FF8000000000000ULL, 0xFFF8000000000000ULL,
		0x7FF0000000000001ULL, 0x0000000000000001ULL, 0x8000000000000001ULL
	};
	uint32_t count;
	uint32_t index;
	double number;
	double below;
	double above;

	/* Each number and its neighbours, of both signs. */
	count = 0;
	for (index = 0; index < sizeof(numbers) / sizeof(numbers[0]); index++) {
		number = numbers[index];
		below = nextafter(number, 0.0);
		above = nextafter(number, 2.0 * number + 1.0);
		edges[count++] = test_f64(number);
		edges[count++] = test_f64(-number);
		edges[count++] = test_f64(below);
		edges[count++] = test_f64(-below);
		edges[count++] = test_f64(above);
		edges[count++] = test_f64(-above);
	}

	/* The values with no neighbour of their own. */
	for (index = 0; index < sizeof(bits) / sizeof(bits[0]); index++)
		edges[count++] = bits[index];

	return count;
}

/* The same of the singles. */
static uint32_t
test_single_edges(
	uint64_t *edges)
{
	static const float numbers[] = {
		0.0f, 0.5f, 1.0f, 1.5f, 2.5f, 8388608.0f, 2147483648.0f, 4294967296.0f, 4503599627370496.0f,
		9223372036854775808.0f, 18446744073709551616.0f
	};
	static const uint32_t bits[] = {
		0x7F800000U, 0xFF800000U, 0x7FC00000U, 0xFFC00000U, 0x7F800001U, 0x00000001U, 0x80000001U
	};
	uint32_t count;
	uint32_t index;
	float number;
	float below;
	float above;

	/* Each number and its neighbours, of both signs. */
	count = 0;
	for (index = 0; index < sizeof(numbers) / sizeof(numbers[0]); index++) {
		number = numbers[index];
		below = nextafterf(number, 0.0f);
		above = nextafterf(number, 2.0f * number + 1.0f);
		edges[count++] = test_f32(number);
		edges[count++] = test_f32(-number);
		edges[count++] = test_f32(below);
		edges[count++] = test_f32(-below);
		edges[count++] = test_f32(above);
		edges[count++] = test_f32(-above);
	}

	/* The values with no neighbour of their own. */
	for (index = 0; index < sizeof(bits) / sizeof(bits[0]); index++)
		edges[count++] = bits[index];

	return count;
}

/*
 * One operation of one register as machine code against the interpreter's
 * loop, over every edge: r1 = op r0.  The answer, the status and the trap are
 * to be the same.  high goes above an operand of 32 bits, which is not to be
 * read.
 */
static void
test_float_unary(
	uint32_t op,
	const uint64_t *edges,
	uint32_t count,
	uint64_t high)
{
	uint64_t args[1];
	uint64_t results[1];
	uint64_t interpreted[1];
	uint32_t wasm;
	uint32_t index;
	vm_value *function;
	vm_value *reference;
	char what[128];
	int status;
	int reference_status;
	int trap;
	int reference_trap;
	int tier;
	unsigned warm;
	unsigned wrong;
	unsigned slot_mark;

	/* One unit to compile and one never to compile. */
	slot_mark = test_slot_count;
	wasm = test_heap->jit.wasm;
	test_begin();
	test_unary(op, 1, 0);
	test_return(1);
	function = test_make_in(&test_instance_slot, 2, 2, TEST_NUMBERS(1, 1), 0);
	reference = test_make_in(&test_instance_slot, 2, 2, TEST_NUMBERS(1, 1), 0);

	/* The unit compiled by enough calls with an operand that does not trap, and its code let run at once. */
	args[0] = high;
	for (warm = 0; warm < 120U; warm++)
		(void)test_run(*function, args, 1, results, 1);
	tier = test_compiled_tier(function);
	(void)vm_jit_seal(test_heap, 1);

	/* Every edge. */
	wrong = 0;
	for (index = 0; index < count; index++) {
		args[0] = high | edges[index];
		results[0] = 0xABABABABABABABABULL;
		interpreted[0] = 0xABABABABABABABABULL;

		/* The machine code's answer. */
		test_last_trap = -1;
		status = test_run(*function, args, 1, results, 1);
		trap = test_last_trap;
		test_clear_exception();

		/* The interpreter's. */
		test_heap->jit.wasm = 0;
		test_last_trap = -1;
		reference_status = test_run(*reference, args, 1, interpreted, 1);
		reference_trap = test_last_trap;
		test_clear_exception();
		test_heap->jit.wasm = wasm;

		if (status != reference_status || trap != reference_trap || results[0] != interpreted[0]) {
			if (wrong == 0)
				printf("op %u: %llx gave %llx (%d, %d), not %llx (%d, %d)\n", (unsigned)op,
				    (unsigned long long)edges[index], (unsigned long long)results[0], status, trap,
				    (unsigned long long)interpreted[0], reference_status, reference_trap);
			wrong++;
		}
	}

	snprintf(what, sizeof(what), "%s over every edge", vm_raw_ops[op].name);
	test_check(wrong == 0, "float templates", what);
	test_check(tier, "float templates", "the unit has machine code");
	test_slot_count = slot_mark;
}

/* The conversions and the roundings, compiled, over the edges of their operands. */
static void
test_float_templates(
	void)
{
	static const uint32_t from_double[] = {
		VM_RAW_F64_CEIL, VM_RAW_F64_FLOOR, VM_RAW_F64_TRUNC, VM_RAW_F64_NEAREST, VM_RAW_I32_TRUNC_F64_S,
		VM_RAW_I32_TRUNC_F64_U, VM_RAW_I64_TRUNC_F64_S, VM_RAW_I64_TRUNC_F64_U, VM_RAW_F32_DEMOTE_F64,
		VM_RAW_I32_TRUNC_SAT_F64_S, VM_RAW_I32_TRUNC_SAT_F64_U, VM_RAW_I64_TRUNC_SAT_F64_S, VM_RAW_I64_TRUNC_SAT_F64_U
	};
	static const uint32_t from_single[] = {
		VM_RAW_F32_CEIL, VM_RAW_F32_FLOOR, VM_RAW_F32_TRUNC, VM_RAW_F32_NEAREST, VM_RAW_I32_TRUNC_F32_S,
		VM_RAW_I32_TRUNC_F32_U, VM_RAW_I64_TRUNC_F32_S, VM_RAW_I64_TRUNC_F32_U, VM_RAW_F64_PROMOTE_F32,
		VM_RAW_I32_TRUNC_SAT_F32_S, VM_RAW_I32_TRUNC_SAT_F32_U, VM_RAW_I64_TRUNC_SAT_F32_S, VM_RAW_I64_TRUNC_SAT_F32_U
	};
	static const uint32_t from_int32[] = {
		VM_RAW_F32_CONVERT_I32_S, VM_RAW_F32_CONVERT_I32_U, VM_RAW_F64_CONVERT_I32_S, VM_RAW_F64_CONVERT_I32_U
	};
	static const uint32_t from_int64[] = {
		VM_RAW_F32_CONVERT_I64_S, VM_RAW_F32_CONVERT_I64_U, VM_RAW_F64_CONVERT_I64_S, VM_RAW_F64_CONVERT_I64_U
	};

	/*
	 * 2 to the 24 and to the 53 with 1 more, and 2 to the 53 and to the 29
	 * with 1 more, which a single rounds once and a double between would not.
	 */
	static const uint64_t integers[] = {
		0, 1, 0xFFFFFFFFFFFFFFFFULL, 0x7FFFFFFFULL, 0x80000000ULL, 0xFFFFFFFFULL, 0x1000001ULL, 0x20000000000001ULL,
		0x20000020000001ULL, 0x7FFFFFFFFFFFFFFFULL, 0x8000000000000000ULL, 0x8000000000000001ULL, 0x123456789ABCDEF0ULL
	};
	uint64_t doubles[128];
	uint64_t singles[96];
	uint32_t double_count;
	uint32_t single_count;
	uint32_t integer_count;
	uint32_t index;

	/* Without compiled units there is nothing to compare. */
	if (test_heap->jit.wasm == 0U)
		return;

	/* The operands of each type. */
	double_count = test_double_edges(doubles);
	single_count = test_single_edges(singles);
	integer_count = sizeof(integers) / sizeof(integers[0]);

	/* Each operation over its operands. */
	for (index = 0; index < sizeof(from_double) / sizeof(from_double[0]); index++)
		test_float_unary(from_double[index], doubles, double_count, 0);
	for (index = 0; index < sizeof(from_single) / sizeof(from_single[0]); index++)
		test_float_unary(from_single[index], singles, single_count, 0x5A5A5A5A00000000ULL);
	for (index = 0; index < sizeof(from_int32) / sizeof(from_int32[0]); index++)
		test_float_unary(from_int32[index], integers, integer_count, 0x5A5A5A5A00000000ULL);
	for (index = 0; index < sizeof(from_int64) / sizeof(from_int64[0]); index++)
		test_float_unary(from_int64[index], integers, integer_count, 0);
	test_row("float templates", "the machine code of the conversions and the roundings answers as the loop");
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
	error = vm_raw_function_new(test_realm, &test_instance_slot, model->raw_type, 0U, &test_slots[TEST_SLOT_MUTANT]);
	if (error != 0)
		exit(2);
	error = vm_raw_function_fill(test_heap, test_slots[TEST_SLOT_MUTANT], model, &bad);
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
