/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks WebAssembly's instances (libbrowser/wasm/instance.c, host.c and
 * errors.c): modules written by hand (modules.h, made by the script) are
 * read, checked, made into instances with imports of this test's and called,
 * and their answers, errors and writes compared with ones worked out from the
 * rules of WebAssembly.  The files of wasm/ are built with this test's
 * allocator and address space, so that each request of theirs can be failed.
 * With TEST_GUEST, the program's argument names a module of C built for
 * wasm32, whose functions are compared with the same C built for the host.
 */

#include "vm/internal.h"
#include "vm/vm.h"
#include "vm/core.h"
#include "vm/raw.h"
#include "js/builtin.h"
#include "base/base.h"
#include "base/os-system.h"
#include "wasm/compile.h"
#include "wasm/instance.h"
#include "wasm/store.h"
#include "wasm/validate.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modules.h"

#if !VM_HEAP_NEW
#error "this test is for the heap of vm/cell.h"
#endif

/* The bytes of a page, written out here rather than taken from the code under test. */
#define TEST_PAGE		((size_t)65536U)

/* The values the test keeps pinned: instances, imports and what a call gives. */
#define TEST_SLOTS		32U
#define TEST_IMPORTS		8U

/* The cycles of instances made and let go. */
#define TEST_CYCLES		1000U

/* The registers of an exception instruction of the test's: the numbers first, then from here on the references. */
#define TEST_TAG_REGISTERS	2048U
#define TEST_TAG_REFERENCES	1024U

/* The parameters of each kind of the widest tag, written out here. */
#define TEST_TAG_WIDE		500U

/* The most numbers and references a call of the test passes or gets. */
#define TEST_VALUES		8U

/* The slots by name. */
enum {
	SLOT_A,
	SLOT_B,
	SLOT_C,
	SLOT_EXPORT,
	SLOT_FUNCTION,
	SLOT_MEMORY,
	SLOT_TABLE,
	SLOT_GLOBAL,
	SLOT_HOST_PRINT,
	SLOT_HOST_OTHER,
	SLOT_HOST_NINE,
	SLOT_HOST_THROW,
	SLOT_GIVEN,
	SLOT_OBJECT,
	SLOT_SECOND,
	SLOT_THIRD,
	SLOT_TWIN
};

#define LOAD(name)	load(module_##name, sizeof(module_##name))

/* The heap, the realm, and the values the test holds. */
static struct vm_heap *test_heap;
static struct vm_realm *test_realm;
static vm_value test_slots[TEST_SLOTS];
static vm_value test_imports[TEST_IMPORTS];
static vm_value test_arguments[TEST_VALUES];
static vm_value test_results[TEST_VALUES];
static uint64_t test_tag_registers[TEST_TAG_REGISTERS];

/* The shared module of the instance in each slot, which names its exports. */
static struct wasm_shared_module *test_shared[TEST_SLOTS];

/* What the functions of the embedder's were told and give. */
static uint32_t test_printed;
static unsigned test_prints;

/* The requests of the engine so far, and the one of them to fail (0 for none). */
static unsigned long test_requests;
static unsigned long test_fail_at;
static long test_allocations;

/* The checks and the ones that failed. */
static unsigned test_checks;
static unsigned test_failures;

static void check(int condition, const char *row, const char *what);
static int test_request(void);
static void test_collect(void);
static struct wasm_shared_module *load(const unsigned char *bytes, size_t size);
static int make(uint32_t slot, struct wasm_shared_module *shared);
static void clear_imports(void);
static int export_value(uint32_t slot, const char *name, vm_value *result);
static uint32_t export_type(uint32_t slot, const char *name);
static int invoke(uint32_t slot, const char *name, uint64_t *values);
static void expect_value(uint32_t slot, const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t expected, const char *row);
static void expect_trap(uint32_t slot, const char *name, uint32_t a, uint32_t b, uint32_t c, const char *message, const char *row);
static void expect_done(uint32_t slot, const char *name, uint32_t a, uint32_t b, uint32_t c, const char *row);
static void expect_error(int status, const char *name, const char *message, const char *row);
static void exception_text(const char *property, char *text, size_t room);
static int host_new(const char *parameters, const char *results, wasm_host_call call, uint32_t slot);
static int host_print(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int host_swap(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int host_extern(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int host_given(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int host_nine(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int host_throw(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static void new_memory(uint32_t minimum, uint32_t maximum, uint32_t slot);
static void new_table(uint8_t type, uint32_t minimum, uint32_t maximum, uint32_t slot);
static void new_global(uint8_t type, uint8_t changes, uint64_t bits, uint32_t slot);
static unsigned char *memory_bytes(uint32_t slot);
static int table_call(uint32_t slot, uint32_t index, uint32_t *answer);
static void test_basic(void);
static void test_traps(void);
static void test_memory_instructions(void);
static void test_table_instructions(void);
static void test_links(void);
static void test_link(struct wasm_shared_module *shared, const char *message, const char *row);
static void test_segments(void);
static void test_start(void);
static void test_functions(void);
static void test_hosts(void);
static void test_types(void);
static void test_large(void);
static void test_tags(void);
static void test_tag_links(void);
static void test_tag_instructions(void);
static void test_tag_script(void);
static void test_tag_wide(void);
static int tag_operation(uint32_t slot, uint32_t operation, uint32_t a, uint32_t second, uint32_t third, uint32_t fourth);
static vm_value *tag_reference(uint32_t index);
static void tag_take_exception(uint32_t slot);
static void test_sharing(void);
static void test_expressions(void);
static void test_lifetime(void);
static void test_cycle(struct wasm_shared_module *a, struct wasm_shared_module *b);
static void test_failing(void);
static int test_everything(struct wasm_shared_module **shared);
#ifdef TEST_GUEST
static void test_guest(const char *path);

int guest_sort(int seed);
int guest_sha256(int n);
int guest_qsort(int seed);
double guest_matrix(int n);
#endif

/*
 * Makes a heap and a realm and runs every group of cases.
 */
int
main(
	int argc,
	char **argv)
{
	int status;
	uint32_t slot;

	/* A line at a time, so that what was said stays when a case dies. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The program's threads, which the numbers of types are kept behind. */
	status = browser_threads_set(browser_threads_posix());
	if (status != 0)
		return 2;

	/* The heap, a realm with the built-ins (the errors' classes), and the values the test holds. */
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
	for (slot = 0U; slot < TEST_SLOTS; slot++) {
		status = vm_pin_global(test_heap, &test_slots[slot]);
		if (status != 0)
			return 2;
	}
	for (slot = 0U; slot < TEST_IMPORTS; slot++) {
		status = vm_pin_global(test_heap, &test_imports[slot]);
		if (status != 0)
			return 2;
	}
	for (slot = 0U; slot < TEST_VALUES; slot++) {
		status = vm_pin_global(test_heap, &test_arguments[slot]);
		if (status != 0)
			return 2;
		status = vm_pin_global(test_heap, &test_results[slot]);
		if (status != 0)
			return 2;
	}

	/* The functions of the embedder's that the modules import. */
	host_new("i", "", host_print, SLOT_HOST_PRINT);
	host_new("", "i", host_nine, SLOT_HOST_NINE);

	/* The cases. */
	test_basic();
	test_traps();
	test_memory_instructions();
	test_table_instructions();
	test_links();
	test_segments();
	test_start();
	test_functions();
	test_hosts();
	test_types();
	test_large();
	test_sharing();
	test_expressions();
	test_tags();
	test_lifetime();
	test_failing();
#ifdef TEST_GUEST
	if (argc > 1)
		test_guest(argv[1]);
#else
	(void)argc;
	(void)argv;
#endif

	/* Everything goes with the heap. */
	memset(test_slots, 0, sizeof(test_slots));
	memset(test_imports, 0, sizeof(test_imports));
	vm_realm_destroy(test_realm);
	vm_heap_destroy(test_heap);

	/* The result. */
	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every case held. */
	return 0;
}

/* The engine's malloc. */
void *
wasm_test_malloc(
	size_t size)
{
	void *memory;
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return NULL;

	/* Counted while it is held. */
	memory = malloc(size);
	if (memory != NULL)
		test_allocations++;
	return memory;
}

/* The engine's calloc. */
void *
wasm_test_calloc(
	size_t count,
	size_t size)
{
	void *memory;
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return NULL;

	/* Counted while it is held. */
	memory = calloc(count, size);
	if (memory != NULL)
		test_allocations++;
	return memory;
}

/* The engine's realloc. */
void *
wasm_test_realloc(
	void *pointer,
	size_t size)
{
	void *memory;
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return NULL;

	/* A block that did not exist is a new one. */
	memory = realloc(pointer, size);
	if (memory != NULL && pointer == NULL)
		test_allocations++;
	return memory;
}

/* The engine's free. */
void
wasm_test_free(
	void *pointer)
{
	/* One less held. */
	if (pointer != NULL)
		test_allocations--;
	free(pointer);
}

/* The engine's reservation of address space. */
int
wasm_test_reserve(
	size_t size,
	void **memory)
{
	int failed;
	int status;

	/* The request may be the one to fail. */
	*memory = NULL;
	failed = test_request();
	if (failed)
		return ENOMEM;

	/* The real one. */
	status = wb_os_reserve(size, memory);
	return status;
}

/* The engine's commit. */
int
wasm_test_commit(
	void *memory,
	size_t offset,
	size_t size)
{
	int failed;

	/* The request may be the one to fail. */
	failed = test_request();
	if (failed)
		return ENOMEM;

	/* The real one. */
	return wb_os_commit(memory, offset, size);
}

/* The engine's release. */
void
wasm_test_release(
	void *memory,
	size_t size)
{
	/* The real one. */
	wb_os_release(memory, size);
}

/* Records a check, and reports a failed one. */
static void
check(
	int condition,
	const char *row,
	const char *what)
{
	/* Only failures are reported. */
	test_checks++;
	if (condition)
		return;

	/* One line per failed check. */
	printf("FAIL %s: %s\n", row, what);
	test_failures++;
}

/* Counts a request and reports whether it is the one to fail. */
static int
test_request(
	void)
{
	/* The number of this one, from 1. */
	test_requests++;
	if (test_fail_at != 0UL && test_requests == test_fail_at)
		return 1;

	/* It goes on. */
	return 0;
}

/* A full collection, freeing the fixed bodies nothing reaches. */
static void
test_collect(
	void)
{
	struct vm_cover cover;

	/* A cover of a task with no script running above it. */
	cover = vm_cover_task_begin(test_heap);
	vm_heap_collect_covered(test_heap, cover);
	vm_cover_task_end(test_heap, cover);
}

/* Reads, checks and shares a module that must be good. */
static struct wasm_shared_module *
load(
	const unsigned char *bytes,
	size_t size)
{
	struct wasm_module *module;
	struct wasm_shared_module *shared;
	struct wasm_error error;
	int status;

	/* The module's sections. */
	status = wasm_module_read(bytes, size, &module, &error);
	if (status != 0) {
		printf("FAIL load: read %d %u %s\n", status, (unsigned)error.offset, error.text);
		exit(2);
	}

	/* Its functions. */
	status = wasm_module_check(module, &error);
	if (status != 0) {
		printf("FAIL load: check %d %u %s\n", status, (unsigned)error.offset, error.text);
		exit(2);
	}

	/* To be shared. */
	status = wasm_module_share(module, &shared);
	if (status != 0)
		exit(2);
	return shared;
}

/* Makes an instance of the imports the test put in test_imports, into a slot. */
static int
make(
	uint32_t slot,
	struct wasm_shared_module *shared)
{
	int status;

	/* The shared module the slot's exports are named by. */
	test_shared[slot] = shared;
	test_slots[slot] = VM_VALUE_EMPTY;
	status = wasm_instance_new(test_realm, shared, test_imports, &test_slots[slot]);
	return status;
}

/* Empties the imports. */
static void
clear_imports(
	void)
{
	/* No value of any import stays. */
	memset(test_imports, 0, sizeof(test_imports));
}

/* The value of an export of the instance in a slot, by its name. */
static int
export_value(
	uint32_t slot,
	const char *name,
	vm_value *result)
{
	const struct wasm_module *module;
	const struct wasm_export *entry;
	uint32_t index;
	size_t length;
	int same;
	int status;

	/* The export of the name. */
	module = test_shared[slot]->module;
	length = strlen(name);
	for (index = 0U; index < module->export_count; index++) {
		entry = &module->exports[index];
		if (entry->name.length != length)
			continue;
		same = memcmp(module->bytes + entry->name.offset, name, length);
		if (same != 0)
			continue;
		status = wasm_instance_export(test_realm, &test_slots[slot], index, result);
		return status;
	}

	/* There is none. */
	printf("FAIL export: %s\n", name);
	exit(2);
}

/* The type of an exported function, by its name. */
static uint32_t
export_type(
	uint32_t slot,
	const char *name)
{
	const struct wasm_module *module;
	const struct wasm_export *entry;
	uint32_t index;
	size_t length;
	int same;

	/* The export of the name, and its function's type. */
	module = test_shared[slot]->module;
	length = strlen(name);
	for (index = 0U; index < module->export_count; index++) {
		entry = &module->exports[index];
		if (entry->name.length != length)
			continue;
		same = memcmp(module->bytes + entry->name.offset, name, length);
		if (same == 0)
			return module->functions[entry->index].type;
	}

	printf("FAIL export: %s\n", name);
	exit(2);
}

/*
 * Calls an exported function: values holds its numbers, in order, and gets
 * the numbers it gives; its references are in test_arguments and
 * test_results.
 */
static int
invoke(
	uint32_t slot,
	const char *name,
	uint64_t *values)
{
	struct vm_raw_values arguments;
	struct vm_raw_values results;
	uint64_t numbers[TEST_VALUES];
	uint64_t shape;
	uint32_t type;
	int status;

	/* The function and its shape. */
	status = export_value(slot, name, &test_slots[SLOT_FUNCTION]);
	if (status != 0)
		return status;
	type = export_type(slot, name);
	shape = wasm_signature_shape(test_shared[slot]->module, type);

	/* The call, which writes the results only when it succeeds. */
	arguments.numbers = values;
	arguments.references = test_arguments;
	results.numbers = numbers;
	results.references = test_results;
	status = vm_raw_call(test_realm, test_slots[SLOT_FUNCTION], shape, arguments, results);
	if (status == 0)
		memcpy(values, numbers, ((shape >> 16) & 0xFFFFU) * sizeof(numbers[0]));
	return status;
}

/* Calls an exported function of up to three i32s and checks the i32 it gives. */
static void
expect_value(
	uint32_t slot,
	const char *name,
	uint32_t a,
	uint32_t b,
	uint32_t c,
	uint32_t expected,
	const char *row)
{
	uint64_t values[TEST_VALUES];
	int status;

	/* The arguments, the call, and the answer. */
	values[0] = a;
	values[1] = b;
	values[2] = c;
	status = invoke(slot, name, values);
	if (status != 0) {
		printf("FAIL %s: %s gave status %d\n", row, name, status);
		test_failures++;
		test_realm->exception = VM_VALUE_UNDEFINED;
		return;
	}
	check((uint32_t)values[0] == expected, row, name);
	if ((uint32_t)values[0] != expected)
		printf("  %s gave %u, not %u\n", name, (unsigned)(uint32_t)values[0], (unsigned)expected);
}

/* Calls an exported function that must trap with a text. */
static void
expect_trap(
	uint32_t slot,
	const char *name,
	uint32_t a,
	uint32_t b,
	uint32_t c,
	const char *message,
	const char *row)
{
	uint64_t values[TEST_VALUES];
	int status;

	/* The arguments, the call, and the error. */
	values[0] = a;
	values[1] = b;
	values[2] = c;
	status = invoke(slot, name, values);
	expect_error(status, "RuntimeError", message, row);
}

/* Calls an exported function that must give nothing and succeed. */
static void
expect_done(
	uint32_t slot,
	const char *name,
	uint32_t a,
	uint32_t b,
	uint32_t c,
	const char *row)
{
	uint64_t values[TEST_VALUES];
	int status;

	/* The arguments and the call. */
	values[0] = a;
	values[1] = b;
	values[2] = c;
	status = invoke(slot, name, values);
	check(status == 0, row, name);
	test_realm->exception = VM_VALUE_UNDEFINED;
}

/* Checks that a status is a thrown error of a name and a message, and clears it. */
static void
expect_error(
	int status,
	const char *name,
	const char *message,
	const char *row)
{
	char given_name[64];
	char given_message[256];
	int same_name;
	int same_message;

	/* Something was thrown. */
	if (status != VM_THROWN) {
		printf("FAIL %s: status %d, not the throwing of %s %s\n", row, status, name, message);
		test_checks++;
		test_failures++;
		return;
	}

	/* What it was. */
	exception_text("name", given_name, sizeof(given_name));
	exception_text("message", given_message, sizeof(given_message));
	test_realm->exception = VM_VALUE_UNDEFINED;
	same_name = strcmp(given_name, name);
	same_message = strcmp(given_message, message);
	check(same_name == 0 && same_message == 0, row, message);
	if (same_name != 0 || same_message != 0)
		printf("  given %s: %s\n", given_name, given_message);
}

/* The text of a property of the exception. */
static void
exception_text(
	const char *property,
	char *text,
	size_t room)
{
	struct wb_buffer buffer;
	vm_value result;
	vm_key key;
	int is_string;
	int status;

	/* The property of the thrown value. */
	text[0] = '\0';
	key = vm_key_from_ascii(test_heap, property);
	result = VM_VALUE_UNDEFINED;
	status = vm_property_get(test_realm, &test_realm->exception, key, &result);
	is_string = vm_value_is_string(result);
	if (status != 0 || !is_string)
		return;

	/* Its bytes. */
	wb_buffer_init(&buffer);
	status = vm_string_to_utf8((struct vm_string *)(void *)vm_value_as_cell(result), &buffer);
	if (status == 0)
		snprintf(text, room, "%.*s", (int)buffer.length, (const char *)buffer.data);
	wb_buffer_release(&buffer);
}

/* Makes a function of the embedder's of a type given by letters (i, I numbers; r, x references): 0 or an errno value. */
static int
host_new(
	const char *parameters,
	const char *results,
	wasm_host_call call,
	uint32_t slot)
{
	uint8_t types[16];
	const char *letters;
	uint32_t counts[4];
	uint32_t count;
	uint32_t pass;
	uint32_t number;
	size_t at;
	int status;

	/* The bytes of the types, parameters then results, and how many of each kind. */
	count = 0U;
	memset(counts, 0, sizeof(counts));
	for (pass = 0U; pass < 2U; pass++) {
		letters = parameters;
		if (pass == 1U)
			letters = results;
		for (at = 0U; letters[at] != '\0'; at++) {
			switch (letters[at]) {
			case 'i':
				types[count++] = WASM_TYPE_I32;
				counts[pass]++;
				break;
			case 'I':
				types[count++] = WASM_TYPE_I64;
				counts[pass]++;
				break;
			case 'r':
				types[count++] = WASM_TYPE_FUNCREF;
				counts[2U + pass]++;
				break;
			default:
				types[count++] = WASM_TYPE_EXTERNREF;
				counts[2U + pass]++;
				break;
			}
		}
	}

	/* The type's number and the function. */
	status = wasm_type_number(types, (uint32_t)strlen(parameters), (uint32_t)strlen(results), &number);
	if (status != 0)
		return status;
	status = wasm_host_function_new(test_realm, number, VM_RAW_SHAPE(counts[0], counts[1], counts[2], counts[3]), call,
	    vm_value_int32((int32_t)slot), &test_slots[slot]);
	return status;
}

/* The embedder's print: what it was told is kept. */
static int
host_print(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	/* The number, and that it was called. */
	(void)realm;
	(void)results;
	check(callee == vm_value_int32((int32_t)SLOT_HOST_PRINT) || callee == vm_value_int32((int32_t)SLOT_HOST_OTHER), "host",
	    "the callee is given to the call");
	test_printed = (uint32_t)arguments.numbers[0];
	test_prints++;
	return 0;
}

/* The embedder's swap of an i32 and an i64; the results are in the registers of the arguments. */
static int
host_swap(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	uint64_t first;
	uint64_t second;

	/* Read before written. */
	(void)realm;
	(void)callee;
	first = arguments.numbers[0];
	second = arguments.numbers[1];
	results.numbers[0] = second;
	results.numbers[1] = (uint32_t)first;
	return 0;
}

/* The embedder's externref in, externref out. */
static int
host_extern(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	/* The same reference. */
	(void)realm;
	(void)callee;
	results.references[0] = arguments.references[0];
	return 0;
}

/* The embedder's funcref: whatever the test put in SLOT_GIVEN. */
static int
host_given(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	/* The test's choice. */
	(void)realm;
	(void)callee;
	(void)arguments;
	results.references[0] = test_slots[SLOT_GIVEN];
	return 0;
}

/* The embedder's nine. */
static int
host_nine(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	/* Nine. */
	(void)realm;
	(void)callee;
	(void)arguments;
	results.numbers[0] = 9U;
	return 0;
}

/* The embedder's function that throws. */
static int
host_throw(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	int status;

	/* An error of the embedder's. */
	(void)callee;
	(void)arguments;
	(void)results;
	status = vm_throw_type_error(realm, "from the embedder");
	return status;
}

/* A memory of the test's in a slot. */
static void
new_memory(
	uint32_t minimum,
	uint32_t maximum,
	uint32_t slot)
{
	struct wasm_limits limits;
	int status;

	/* Made with its limits. */
	limits.minimum = minimum;
	limits.maximum = maximum;
	status = wasm_memory_new(test_heap, limits, &test_slots[slot]);
	if (status != 0)
		exit(2);
}

/* A table of the test's in a slot, all null. */
static void
new_table(
	uint8_t type,
	uint32_t minimum,
	uint32_t maximum,
	uint32_t slot)
{
	struct wasm_limits limits;
	int status;

	/* Made with its limits. */
	limits.minimum = minimum;
	limits.maximum = maximum;
	status = wasm_table_new(test_heap, type, limits, VM_VALUE_NULL, &test_slots[slot]);
	if (status != 0)
		exit(2);
}

/* A global of the test's in a slot. */
static void
new_global(
	uint8_t type,
	uint8_t changes,
	uint64_t bits,
	uint32_t slot)
{
	int status;

	/* Made with its value. */
	status = wasm_variable_new(test_heap, type, changes, bits, VM_VALUE_NULL, &test_slots[slot]);
	if (status != 0)
		exit(2);
}

/* The bytes of the memory in a slot. */
static unsigned char *
memory_bytes(
	uint32_t slot)
{
	struct wasm_memory *memory;

	/* The block's bytes. */
	memory = wasm_memory_of(test_slots[slot]);
	if (memory == NULL)
		exit(2);
	return memory->block->raw.bytes;
}

/* Calls the function of () -> i32 at an index of the table in a slot: its status, and its answer. */
static int
table_call(
	uint32_t slot,
	uint32_t index,
	uint32_t *answer)
{
	struct wasm_table *table;
	struct vm_raw_values arguments;
	struct vm_raw_values results;
	uint64_t number;
	int status;

	/* The function there. */
	table = wasm_table_of(test_slots[slot]);
	if (table == NULL)
		exit(2);
	test_slots[SLOT_THIRD] = VM_VALUE_NULL;
	status = wasm_table_get(table, index, &test_slots[SLOT_THIRD]);
	if (status != 0)
		return status;

	/* Called. */
	arguments.numbers = NULL;
	arguments.references = NULL;
	results.numbers = &number;
	results.references = NULL;
	number = 0U;
	status = vm_raw_call(test_realm, test_slots[SLOT_THIRD], VM_RAW_SHAPE(0, 1, 0, 0), arguments, results);
	*answer = (uint32_t)number;
	return status;
}

/* The example: a data segment, a function of the embedder's and an exported memory. */
static void
test_basic(
	void)
{
	struct wasm_shared_module *shared;
	struct wasm_memory *memory;
	int status;

	/* The instance. */
	shared = LOAD(basic);
	clear_imports();
	test_imports[0] = test_slots[SLOT_HOST_PRINT];
	status = make(SLOT_A, shared);
	check(status == 0, "basic", "made");

	/* f reads the second byte of the data. */
	expect_value(SLOT_A, "f", 0, 0, 0, 98U, "basic");

	/* g passes its argument to the embedder. */
	test_prints = 0U;
	test_printed = 0U;
	expect_done(SLOT_A, "g", 5U, 0, 0, "basic");
	check(test_prints == 1U && test_printed == 5U, "basic", "the embedder's function was called");

	/* The exported memory holds the data. */
	status = export_value(SLOT_A, "mem", &test_slots[SLOT_MEMORY]);
	check(status == 0, "basic", "the memory is exported");
	memory = wasm_memory_of(test_slots[SLOT_MEMORY]);
	check(memory != NULL && memory->block->raw.bytes[0] == 'a', "basic", "the export is the memory");
	wasm_shared_module_release(shared);
}

/* Every trap of a running function, with its text. */
static void
test_traps(
	void)
{
	struct wasm_shared_module *shared;
	uint64_t values[TEST_VALUES];
	int status;

	/* The instance. */
	shared = LOAD(traps);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "traps", "made");

	/* Each reason. */
	expect_trap(SLOT_A, "unreachable", 0, 0, 0, "unreachable", "traps");
	expect_trap(SLOT_A, "load", 65533U, 0, 0, "memory access out of bounds", "traps");
	expect_value(SLOT_A, "load", 65532U, 0, 0, 0U, "traps");
	expect_trap(SLOT_A, "store", 65533U, 1U, 0, "memory access out of bounds", "traps");
	expect_trap(SLOT_A, "div", 1U, 0U, 0, "divide by zero", "traps");
	expect_trap(SLOT_A, "rem", 1U, 0U, 0, "remainder by zero", "traps");
	expect_trap(SLOT_A, "div", 0x80000000U, 0xFFFFFFFFU, 0, "divide result unrepresentable", "traps");
	values[0] = 0x7FC00000U;
	status = invoke(SLOT_A, "trunc", values);
	expect_error(status, "RuntimeError", "float unrepresentable in integer range", "traps");
	expect_value(SLOT_A, "icall", 0U, 0, 0, 7U, "traps");
	expect_trap(SLOT_A, "icall", 1U, 0, 0, "null function", "traps");
	expect_trap(SLOT_A, "icall", 10U, 0, 0, "table index is out of bounds", "traps");
	expect_trap(SLOT_A, "icall_wrong", 0U, 0, 0, "function signature mismatch", "traps");
	wasm_shared_module_release(shared);
}

/* memory.init, data.drop, memory.copy, memory.fill and memory.grow, with nothing written past an end. */
static void
test_memory_instructions(
	void)
{
	struct wasm_shared_module *shared;
	int status;

	/* The instance. */
	shared = LOAD(traps);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "memory", "made");

	/* A passive segment into the memory, and the ranges it may not pass. */
	expect_done(SLOT_A, "mem_init", 0U, 0U, 4U, "memory");
	expect_value(SLOT_A, "byte", 3U, 0, 0, 'd', "memory");
	expect_trap(SLOT_A, "mem_init", 0U, 1U, 4U, "memory access out of bounds", "memory");
	expect_trap(SLOT_A, "mem_init", 65533U, 0U, 4U, "memory access out of bounds", "memory");
	expect_value(SLOT_A, "byte", 65533U, 0, 0, 0U, "memory");
	expect_done(SLOT_A, "mem_init", 65536U, 4U, 0U, "memory");
	expect_trap(SLOT_A, "mem_init", 65537U, 0U, 0U, "memory access out of bounds", "memory");

	/* A dropped segment has no bytes. */
	expect_done(SLOT_A, "data_drop", 0, 0, 0, "memory");
	expect_done(SLOT_A, "mem_init", 0U, 0U, 0U, "memory");
	expect_trap(SLOT_A, "mem_init", 0U, 0U, 1U, "memory access out of bounds", "memory");
	expect_trap(SLOT_A, "mem_init", 0U, 1U, 0U, "memory access out of bounds", "memory");

	/* Copy and fill check both ranges first. */
	expect_done(SLOT_A, "mem_copy", 8U, 0U, 4U, "memory");
	expect_value(SLOT_A, "byte", 11U, 0, 0, 'd', "memory");
	expect_trap(SLOT_A, "mem_copy", 0U, 65535U, 2U, "memory access out of bounds", "memory");
	expect_value(SLOT_A, "byte", 0U, 0, 0, 'a', "memory");
	expect_trap(SLOT_A, "mem_fill", 65535U, 1U, 2U, "memory access out of bounds", "memory");
	expect_value(SLOT_A, "byte", 65535U, 0, 0, 0U, "memory");

	/* Growing. */
	expect_value(SLOT_A, "grow", 1U, 0, 0, 1U, "memory");
	expect_value(SLOT_A, "size", 0, 0, 0, 2U, "memory");
	expect_value(SLOT_A, "grow", 100000U, 0, 0, 0xFFFFFFFFU, "memory");
	wasm_shared_module_release(shared);
}

/* table.set, fill, copy, init, grow and size, and elem.drop. */
static void
test_table_instructions(
	void)
{
	struct wasm_shared_module *shared;
	int status;

	/* The instance. */
	shared = LOAD(traps);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "table", "made");

	/* Writes past the end trap and write nothing. */
	expect_trap(SLOT_A, "table_set", 10U, 0, 0, "table index is out of bounds", "table");
	expect_trap(SLOT_A, "table_fill", 0U, 11U, 0, "table index is out of bounds", "table");
	expect_value(SLOT_A, "icall", 0U, 0, 0, 7U, "table");
	expect_trap(SLOT_A, "table_copy", 5U, 0U, 6U, "table index is out of bounds", "table");
	expect_value(SLOT_A, "table_null", 5U, 0, 0, 1U, "table");
	expect_done(SLOT_A, "table_copy", 5U, 0U, 1U, "table");
	expect_value(SLOT_A, "icall", 5U, 0, 0, 7U, "table");

	/* A passive segment of elements into the table. */
	expect_trap(SLOT_A, "table_init", 8U, 0U, 3U, "table index is out of bounds", "table");
	expect_done(SLOT_A, "table_init", 8U, 0U, 2U, "table");
	expect_value(SLOT_A, "icall", 9U, 0, 0, 7U, "table");
	expect_done(SLOT_A, "table_init", 8U, 2U, 0U, "table");
	expect_trap(SLOT_A, "table_init", 8U, 3U, 0U, "table index is out of bounds", "table");
	expect_done(SLOT_A, "elem_drop", 0, 0, 0, "table");
	expect_done(SLOT_A, "table_init", 0U, 0U, 0U, "table");
	expect_trap(SLOT_A, "table_init", 0U, 0U, 1U, "table index is out of bounds", "table");

	/* Filling with null, then growing with null. */
	expect_done(SLOT_A, "table_set", 9U, 0, 0, "table");
	expect_value(SLOT_A, "table_null", 9U, 0, 0, 1U, "table");
	expect_done(SLOT_A, "table_fill", 0U, 1U, 0, "table");
	expect_trap(SLOT_A, "icall", 0U, 0, 0, "null function", "table");
	expect_value(SLOT_A, "table_grow", 5U, 0, 0, 10U, "table");
	expect_value(SLOT_A, "table_size", 0, 0, 0, 15U, "table");
	expect_value(SLOT_A, "table_grow", 1000U, 0, 0, 0xFFFFFFFFU, "table");
	wasm_shared_module_release(shared);
}

/* A module that must not be made, for a LinkError of this text. */
static void
test_link(
	struct wasm_shared_module *shared,
	const char *message,
	const char *row)
{
	int status;

	/* The making. */
	status = make(SLOT_B, shared);
	expect_error(status, "LinkError", message, row);
}

/* The imports that do not fit, each with its text, and nothing written on the way. */
static void
test_links(
	void)
{
	struct wasm_shared_module *shared;
	struct wasm_table *table;
	int status;

	/* A function of another type, and a value that is no function. */
	host_new("", "", host_print, SLOT_HOST_OTHER);
	shared = LOAD(need_func);
	clear_imports();
	test_imports[0] = test_slots[SLOT_HOST_OTHER];
	test_link(shared, "WebAssembly.Instance(): Import #0 \"m\" \"f\": imported function does not match the expected type", "link");
	test_imports[0] = VM_VALUE_NULL;
	test_link(shared, "WebAssembly.Instance(): Import #0 \"m\" \"f\": imported function does not match the expected type", "link");
	test_imports[0] = test_slots[SLOT_HOST_PRINT];
	status = make(SLOT_B, shared);
	check(status == 0, "link", "the function of the right type fits");
	wasm_shared_module_release(shared);

	/* A table: of another type, too small. */
	shared = LOAD(need_table);
	clear_imports();
	new_table(WASM_TYPE_EXTERNREF, 5U, WASM_NONE, SLOT_TABLE);
	test_imports[0] = test_slots[SLOT_TABLE];
	test_link(shared, "WebAssembly.Instance(): Import #0 \"m\" \"t\": imported table does not match the expected type", "link");
	new_table(WASM_TYPE_FUNCREF, 1U, WASM_NONE, SLOT_TABLE);
	test_imports[0] = test_slots[SLOT_TABLE];
	test_link(shared, "WebAssembly.Instance(): table import 0 is smaller than initial 5, got 1", "link");
	new_table(WASM_TYPE_FUNCREF, 6U, WASM_NONE, SLOT_TABLE);
	test_imports[0] = test_slots[SLOT_TABLE];
	status = make(SLOT_B, shared);
	check(status == 0, "link", "a larger table fits");
	wasm_shared_module_release(shared);

	/* A table with no most, or a larger one. */
	shared = LOAD(need_table_max);
	clear_imports();
	new_table(WASM_TYPE_FUNCREF, 1U, WASM_NONE, SLOT_TABLE);
	test_imports[0] = test_slots[SLOT_TABLE];
	test_link(shared, "WebAssembly.Instance(): table import 0 has no maximum length; required: 2", "link");
	new_table(WASM_TYPE_FUNCREF, 1U, 9U, SLOT_TABLE);
	test_imports[0] = test_slots[SLOT_TABLE];
	test_link(shared, "WebAssembly.Instance(): table import 0 has a larger maximum size 9 than the module's declared maximum 2",
	    "link");
	wasm_shared_module_release(shared);

	/* A memory too small. */
	shared = LOAD(need_memory);
	clear_imports();
	new_memory(1U, WASM_NONE, SLOT_MEMORY);
	test_imports[0] = test_slots[SLOT_MEMORY];
	test_link(shared,
	    "WebAssembly.Instance(): Import #0 \"m\" \"mem\": memory import has 1 pages which is smaller than the declared initial of 5",
	    "link");
	wasm_shared_module_release(shared);

	/* A memory with no most, or a larger one. */
	shared = LOAD(need_memory_max);
	clear_imports();
	new_memory(1U, WASM_NONE, SLOT_MEMORY);
	test_imports[0] = test_slots[SLOT_MEMORY];
	test_link(shared, "WebAssembly.Instance(): Import #0 \"m\" \"mem\": memory import has no maximum limit, expected at most 2",
	    "link");
	new_memory(1U, 9U, SLOT_MEMORY);
	test_imports[0] = test_slots[SLOT_MEMORY];
	test_link(shared,
	    "WebAssembly.Instance(): Import #0 \"m\" \"mem\": memory import has a larger maximum size 9 than the module's declared maximum 2",
	    "link");
	wasm_shared_module_release(shared);

	/* A global of another type, or changeable. */
	shared = LOAD(need_global);
	clear_imports();
	new_global(WASM_TYPE_I64, 0U, 1U, SLOT_GLOBAL);
	test_imports[0] = test_slots[SLOT_GLOBAL];
	test_link(shared, "WebAssembly.Instance(): Import #0 \"m\" \"g\": imported global does not match the expected type", "link");
	new_global(WASM_TYPE_I32, 1U, 1U, SLOT_GLOBAL);
	test_imports[0] = test_slots[SLOT_GLOBAL];
	test_link(shared, "WebAssembly.Instance(): Import #0 \"m\" \"g\": imported global does not match the expected mutability",
	    "link");
	wasm_shared_module_release(shared);

	/* A late import that does not fit: nothing is written into the earlier ones. */
	shared = LOAD(nothing_written);
	clear_imports();
	new_memory(1U, WASM_NONE, SLOT_MEMORY);
	new_table(WASM_TYPE_FUNCREF, 1U, WASM_NONE, SLOT_TABLE);
	new_global(WASM_TYPE_I32, 1U, 0U, SLOT_GLOBAL);
	test_imports[0] = test_slots[SLOT_MEMORY];
	test_imports[1] = test_slots[SLOT_TABLE];
	test_imports[2] = test_slots[SLOT_GLOBAL];
	test_link(shared, "WebAssembly.Instance(): Import #2 \"m\" \"g\": imported global does not match the expected mutability",
	    "link");
	check(memory_bytes(SLOT_MEMORY)[0] == 0U, "link", "no data was written");
	table = wasm_table_of(test_slots[SLOT_TABLE]);
	check(table->raw.items[0] == VM_VALUE_NULL, "link", "no element was written");
	wasm_shared_module_release(shared);
}

/* Active segments past an end: the error's text, and what was written before stays. */
static void
test_segments(
	void)
{
	struct wasm_shared_module *shared;
	uint32_t answer;
	int status;

	/* Elements: the first segment stays and its function can be called; no data is written. */
	shared = LOAD(bad_elements);
	clear_imports();
	new_table(WASM_TYPE_FUNCREF, 4U, WASM_NONE, SLOT_TABLE);
	new_memory(1U, WASM_NONE, SLOT_MEMORY);
	test_imports[0] = test_slots[SLOT_TABLE];
	test_imports[1] = test_slots[SLOT_MEMORY];
	status = make(SLOT_B, shared);
	expect_error(status, "RuntimeError", "WebAssembly.Instance(): table index is out of bounds", "segments");
	check(memory_bytes(SLOT_MEMORY)[0] == 0U, "segments", "no data after the failed elements");
	wasm_shared_module_release(shared);
	test_collect();
	answer = 0U;
	status = table_call(SLOT_TABLE, 0U, &answer);
	check(status == 0 && answer == 11U, "segments", "the function of the failed instance runs");

	/* Data: the text names the segment, the offset, the length and the size. */
	shared = LOAD(bad_data);
	clear_imports();
	new_memory(1U, WASM_NONE, SLOT_MEMORY);
	test_imports[0] = test_slots[SLOT_MEMORY];
	status = make(SLOT_B, shared);
	expect_error(status, "RuntimeError",
	    "WebAssembly.Instance(): data segment 0 is out of bounds (offset 65536, length 2, memory size 65536)", "segments");
	wasm_shared_module_release(shared);

	/* Data after elements and data that fitted: both stay. */
	shared = LOAD(bad_data_later);
	clear_imports();
	new_table(WASM_TYPE_FUNCREF, 4U, WASM_NONE, SLOT_TABLE);
	new_memory(1U, WASM_NONE, SLOT_MEMORY);
	test_imports[0] = test_slots[SLOT_TABLE];
	test_imports[1] = test_slots[SLOT_MEMORY];
	status = make(SLOT_B, shared);
	expect_error(status, "RuntimeError",
	    "WebAssembly.Instance(): data segment 1 is out of bounds (offset 65536, length 2, memory size 65536)", "segments");
	check(memory_bytes(SLOT_MEMORY)[0] == 'a', "segments", "the earlier data stays");
	answer = 0U;
	status = table_call(SLOT_TABLE, 0U, &answer);
	check(status == 0 && answer == 11U, "segments", "the earlier element stays");
	wasm_shared_module_release(shared);

	/* An active segment is dropped once written. */
	shared = LOAD(dropped);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "segments", "made");
	expect_done(SLOT_A, "memory", 0U, 0, 0, "segments");
	expect_trap(SLOT_A, "memory", 1U, 0, 0, "memory access out of bounds", "segments");
	expect_done(SLOT_A, "table", 0U, 0, 0, "segments");
	expect_trap(SLOT_A, "table", 1U, 0, 0, "table index is out of bounds", "segments");
	wasm_shared_module_release(shared);
}

/* A start function that traps, and one that runs. */
static void
test_start(
	void)
{
	struct wasm_shared_module *shared;
	uint32_t answer;
	int status;

	/* The trap ends the making; the function written into the table before still runs. */
	shared = LOAD(start_trap);
	clear_imports();
	new_table(WASM_TYPE_FUNCREF, 4U, WASM_NONE, SLOT_TABLE);
	test_imports[0] = test_slots[SLOT_TABLE];
	status = make(SLOT_B, shared);
	expect_error(status, "RuntimeError", "unreachable", "start");
	wasm_shared_module_release(shared);
	test_collect();
	answer = 0U;
	status = table_call(SLOT_TABLE, 0U, &answer);
	check(status == 0 && answer == 13U, "start", "the function of the trapped instance runs");

	/* A start that runs. */
	shared = LOAD(start_runs);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "start", "made");
	expect_value(SLOT_A, "count", 0, 0, 0, 41U, "start");
	wasm_shared_module_release(shared);
}

/* One value for each function, and an imported function of WebAssembly's is itself. */
static void
test_functions(
	void)
{
	struct wasm_shared_module *shared;
	struct wasm_shared_module *taker;
	struct wasm_table *table;
	uint64_t values[TEST_VALUES];
	int same;
	int status;

	/* The export, the table's item and ref.func are one value. */
	shared = LOAD(values);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "functions", "made");
	status = export_value(SLOT_A, "a", &test_slots[SLOT_EXPORT]);
	check(status == 0, "functions", "the export");
	status = export_value(SLOT_A, "t", &test_slots[SLOT_TABLE]);
	check(status == 0, "functions", "the table export");
	table = wasm_table_of(test_slots[SLOT_TABLE]);
	same = table != NULL && vm_same_object(table->raw.items[0], test_slots[SLOT_EXPORT]);
	check(same, "functions", "the table holds the export");
	status = invoke(SLOT_A, "ref", values);
	same = status == 0 && vm_same_object(test_results[0], test_slots[SLOT_EXPORT]);
	check(same, "functions", "ref.func gives the export");
	status = export_value(SLOT_A, "a", &test_slots[SLOT_SECOND]);
	same = status == 0 && vm_same_object(test_slots[SLOT_SECOND], test_slots[SLOT_EXPORT]);
	check(same, "functions", "exported twice it is one value");

	/* Imported into another instance, it is the same value, and it is called. */
	taker = LOAD(take_func);
	clear_imports();
	test_imports[0] = test_slots[SLOT_EXPORT];
	status = make(SLOT_B, taker);
	check(status == 0, "functions", "the taker is made");
	status = export_value(SLOT_B, "f", &test_slots[SLOT_SECOND]);
	same = status == 0 && vm_same_object(test_slots[SLOT_SECOND], test_slots[SLOT_EXPORT]);
	check(same, "functions", "the import exported again is the value itself");
	expect_value(SLOT_B, "call", 0, 0, 0, 5U, "functions");
	wasm_shared_module_release(shared);
	wasm_shared_module_release(taker);
}

/* The type of a number, read back without the mutex, and the numbers of no type. */
static void
test_types(
	void)
{
	static const uint8_t types[] = { WASM_TYPE_I64, WASM_TYPE_EXTERNREF, WASM_TYPE_FUNCREF };
	struct wasm_function_type type;
	uint32_t number;
	int status;

	/* A type gets its number, and the number gives the type back. */
	status = wasm_type_number(types, 2U, 1U, &number);
	check(status == 0, "types", "numbered");
	memset(&type, 0, sizeof(type));
	status = wasm_type_of(number, &type);
	check(status == 0 && type.parameters == 2U && type.results == 1U, "types", "counts of the number");
	check(status == 0 && memcmp(type.types, types, sizeof(types)) == 0, "types", "bytes of the number");

	/* No type has the number 0 or one not given. */
	status = wasm_type_of(0U, &type);
	check(status == EINVAL, "types", "no number 0");
	status = wasm_type_of(WASM_MAX_TYPES, &type);
	check(status == EINVAL, "types", "no number not given");
}

/* The functions of the embedder's: numbers and references in and out, the checks of what they give, and throwing. */
static void
test_hosts(
	void)
{
	struct wasm_shared_module *shared;
	struct vm_object *object;
	uint64_t values[TEST_VALUES];
	int same;
	int status;

	/* The four functions. */
	host_new("iI", "Ii", host_swap, SLOT_HOST_OTHER);
	test_imports[0] = test_slots[SLOT_HOST_OTHER];
	host_new("x", "x", host_extern, SLOT_HOST_OTHER);
	test_imports[1] = test_slots[SLOT_HOST_OTHER];
	host_new("", "r", host_given, SLOT_HOST_OTHER);
	test_imports[2] = test_slots[SLOT_HOST_OTHER];
	test_imports[3] = test_slots[SLOT_HOST_NINE];
	shared = LOAD(host);
	status = make(SLOT_A, shared);
	check(status == 0, "host", "made");

	/* Numbers swapped. */
	values[0] = 7U;
	values[1] = 0x123456789ULL;
	status = invoke(SLOT_A, "swap", values);
	check(status == 0 && values[0] == 0x123456789ULL && (uint32_t)values[1] == 7U, "host", "swap");

	/* Any reference of externref. */
	object = vm_object_create(test_heap, NULL);
	if (object == NULL)
		exit(2);
	test_slots[SLOT_OBJECT] = vm_value_cell(object);
	test_arguments[0] = test_slots[SLOT_OBJECT];
	status = invoke(SLOT_A, "extern", values);
	same = status == 0 && vm_same_object(test_results[0], test_slots[SLOT_OBJECT]);
	check(same, "host", "an object through externref");

	/* A funcref is null or a function of WebAssembly's. */
	test_slots[SLOT_GIVEN] = VM_VALUE_NULL;
	status = invoke(SLOT_A, "func", values);
	check(status == 0 && test_results[0] == VM_VALUE_NULL, "host", "null funcref");
	test_slots[SLOT_GIVEN] = test_slots[SLOT_HOST_NINE];
	status = invoke(SLOT_A, "func", values);
	same = status == 0 && vm_same_object(test_results[0], test_slots[SLOT_HOST_NINE]);
	check(same, "host", "a function as funcref");
	test_slots[SLOT_GIVEN] = test_slots[SLOT_OBJECT];
	status = invoke(SLOT_A, "func", values);
	expect_error(status, "TypeError", "type incompatibility when transforming from/to JS", "host");

	/* A function of the embedder's through a table. */
	expect_value(SLOT_A, "icall", 0, 0, 0, 9U, "host");

	/* What the embedder throws comes out of the call. */
	host_new("i", "", host_throw, SLOT_HOST_THROW);
	wasm_shared_module_release(shared);
	shared = LOAD(basic);
	clear_imports();
	test_imports[0] = test_slots[SLOT_HOST_THROW];
	status = make(SLOT_A, shared);
	check(status == 0, "host", "made with a throwing function");
	values[0] = 1U;
	status = invoke(SLOT_A, "g", values);
	expect_error(status, "TypeError", "from the embedder", "host");
	wasm_shared_module_release(shared);
}

/* A function too large for the loop throws when called; the others run. */
static void
test_large(
	void)
{
	struct wasm_shared_module *shared;
	uint64_t values[TEST_VALUES];
	int status;

	/* The instance is made. */
	shared = LOAD(large);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "large", "made");

	/* The large one throws every time, the small one runs. */
	status = invoke(SLOT_A, "big", values);
	expect_error(status, "RangeError", "Maximum call stack size exceeded", "large");
	expect_value(SLOT_A, "small", 0, 0, 0, 3U, "large");
	status = invoke(SLOT_A, "big", values);
	expect_error(status, "RangeError", "Maximum call stack size exceeded", "large");
	wasm_shared_module_release(shared);
}

/* Two instances of one memory, table and global see each other's writes and growth at once. */
static void
test_sharing(
	void)
{
	struct wasm_shared_module *a;
	struct wasm_shared_module *b;
	int status;

	/* A, then B with A's grow. */
	a = LOAD(share_a);
	b = LOAD(share_b);
	clear_imports();
	new_memory(1U, 10U, SLOT_MEMORY);
	new_table(WASM_TYPE_FUNCREF, 2U, 10U, SLOT_TABLE);
	new_global(WASM_TYPE_I32, 1U, 5U, SLOT_GLOBAL);
	test_imports[0] = test_slots[SLOT_MEMORY];
	test_imports[1] = test_slots[SLOT_TABLE];
	test_imports[2] = test_slots[SLOT_GLOBAL];
	status = make(SLOT_A, a);
	check(status == 0, "sharing", "a made");
	status = export_value(SLOT_A, "grow", &test_slots[SLOT_EXPORT]);
	check(status == 0, "sharing", "grow exported");
	test_imports[3] = test_slots[SLOT_EXPORT];
	status = make(SLOT_B, b);
	check(status == 0, "sharing", "b made");

	/* Writes. */
	expect_done(SLOT_A, "write", 3U, 42U, 0, "sharing");
	expect_value(SLOT_B, "read", 3U, 0, 0, 42U, "sharing");
	expect_done(SLOT_A, "bump", 0, 0, 0, "sharing");
	expect_value(SLOT_B, "global", 0, 0, 0, 6U, "sharing");
	expect_done(SLOT_A, "put", 0, 0, 0, "sharing");
	expect_value(SLOT_B, "icall", 0U, 0, 0, 77U, "sharing");
	expect_done(SLOT_A, "table_grow", 0, 0, 0, "sharing");
	expect_value(SLOT_B, "table_size", 0, 0, 0, 3U, "sharing");

	/* Growth in the middle of B's call. */
	expect_value(SLOT_B, "after_grow", 0, 0, 0, 2U, "sharing");
	wasm_shared_module_release(a);
	wasm_shared_module_release(b);
}

/* The constant expressions of globals and offsets. */
static void
test_expressions(
	void)
{
	struct wasm_shared_module *shared;
	uint64_t values[TEST_VALUES];
	int status;

	/* The imported global is 100. */
	shared = LOAD(expressions);
	clear_imports();
	new_global(WASM_TYPE_I32, 0U, 100U, SLOT_GLOBAL);
	test_imports[0] = test_slots[SLOT_GLOBAL];
	status = make(SLOT_A, shared);
	check(status == 0, "expressions", "made");

	/* (100 + 5) * 3, 10 - 3, the data at 100 and the function at 2. */
	expect_value(SLOT_A, "sum", 0, 0, 0, 315U, "expressions");
	status = invoke(SLOT_A, "long", values);
	check(status == 0 && values[0] == 7U, "expressions", "i64");
	expect_value(SLOT_A, "at", 0, 0, 0, 'q', "expressions");
	expect_value(SLOT_A, "third", 0, 0, 0, 315U, "expressions");
	wasm_shared_module_release(shared);
}

/* What one of an instance's things keeps alive, and cycles of instances that go. */
static void
test_lifetime(
	void)
{
	struct wasm_shared_module *shared;
	struct wasm_shared_module *a;
	struct wasm_shared_module *b;
	struct vm_heap_stats before;
	struct vm_heap_stats after;
	struct vm_raw_values arguments;
	struct vm_raw_values results;
	uint64_t numbers[3];
	uint32_t answer;
	uint32_t cycle;
	int status;

	/* Only an exported function is kept: the instance and its module stay. */
	shared = LOAD(traps);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "lifetime", "made");
	status = export_value(SLOT_A, "mem_init", &test_slots[SLOT_EXPORT]);
	check(status == 0, "lifetime", "exported");
	test_slots[SLOT_A] = VM_VALUE_EMPTY;
	test_slots[SLOT_FUNCTION] = VM_VALUE_EMPTY;
	wasm_shared_module_release(shared);
	test_collect();
	check(shared->uses == 1, "lifetime", "the function keeps the module");
	numbers[0] = 0U;
	numbers[1] = 0U;
	numbers[2] = 4U;
	arguments.numbers = numbers;
	arguments.references = NULL;
	results.numbers = NULL;
	results.references = NULL;
	status = vm_raw_call(test_realm, test_slots[SLOT_EXPORT], VM_RAW_SHAPE(3, 0, 0, 0), arguments, results);
	check(status == 0, "lifetime", "a segment is still there after the collection");
	test_slots[SLOT_EXPORT] = VM_VALUE_EMPTY;

	/* Only an exported table is kept: its function keeps the instance. */
	shared = LOAD(values);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "lifetime", "made");
	status = export_value(SLOT_A, "t", &test_slots[SLOT_TABLE]);
	check(status == 0, "lifetime", "the table exported");
	test_slots[SLOT_A] = VM_VALUE_EMPTY;
	wasm_shared_module_release(shared);
	test_collect();
	answer = 0U;
	status = table_call(SLOT_TABLE, 0U, &answer);
	check(status == 0 && answer == 5U, "lifetime", "the table keeps what its function needs");
	test_slots[SLOT_TABLE] = VM_VALUE_EMPTY;
	test_slots[SLOT_THIRD] = VM_VALUE_EMPTY;

	/* Cycles of two instances and a table: after a full collection nothing stays. */
	a = LOAD(cycle_a);
	b = LOAD(cycle_b);
	test_cycle(a, b);
	memset(test_slots + SLOT_A, 0, sizeof(test_slots[0]) * (SLOT_TABLE - SLOT_A + 1));
	test_slots[SLOT_THIRD] = VM_VALUE_EMPTY;
	test_collect();
	test_collect();
	vm_heap_stats(test_heap, &before);
	for (cycle = 0U; cycle < TEST_CYCLES; cycle++)
		test_cycle(a, b);
	clear_imports();
	memset(test_slots + SLOT_A, 0, sizeof(test_slots[0]) * (SLOT_TABLE - SLOT_A + 1));
	test_slots[SLOT_THIRD] = VM_VALUE_EMPTY;
	test_collect();
	test_collect();
	vm_heap_stats(test_heap, &after);
	check(a->uses == 1 && b->uses == 1, "lifetime", "every instance gave up its module");
	check(after.live_cells <= before.live_cells, "lifetime", "the bodies are back to the number at the start");
	if (after.live_cells > before.live_cells)
		printf("  cells %lu before, %lu after\n", (unsigned long)before.live_cells, (unsigned long)after.live_cells);
	wasm_shared_module_release(a);
	wasm_shared_module_release(b);
}

/* One cycle: A's table holds A's function and B's, and B imports the table. */
static void
test_cycle(
	struct wasm_shared_module *a,
	struct wasm_shared_module *b)
{
	int status;

	/* A, its table, and B writing into it. */
	clear_imports();
	status = make(SLOT_A, a);
	if (status != 0)
		exit(2);
	status = export_value(SLOT_A, "t", &test_slots[SLOT_TABLE]);
	if (status != 0)
		exit(2);
	test_imports[0] = test_slots[SLOT_TABLE];
	status = make(SLOT_B, b);
	if (status != 0)
		exit(2);
	expect_value(SLOT_B, "first", 0, 0, 0, 2U, "lifetime");
	test_slots[SLOT_FUNCTION] = VM_VALUE_EMPTY;
}

/*
 * Tags and exceptions: what a module defines, imports and exports, the
 * instructions the host runs on them (given words by hand), and what a
 * script's tag takes.
 */
static void
test_tags(
	void)
{
	size_t mark;

	/* The references of the registers are followed while objects are made. */
	mark = vm_pin_enter(test_heap);
	vm_pin_local_values(test_heap, (vm_value *)(void *)&test_tag_registers[TEST_TAG_REFERENCES],
	    TEST_TAG_REGISTERS - TEST_TAG_REFERENCES);

	test_tag_links();
	test_tag_instructions();
	test_tag_script();
	test_tag_wide();

	memset(test_tag_registers, 0, sizeof(test_tag_registers));
	vm_pin_leave(test_heap, mark);
}

/* Imports and exports: one tag is the same value wherever it goes, and each instance's own are others. */
static void
test_tag_links(
	void)
{
	struct wasm_shared_module *tags;
	struct wasm_shared_module *need;
	struct wasm_shared_module *funcref;
	struct wasm_tag_body *body;
	vm_value a;
	vm_value again;
	int status;

	/* Two instances of the module of tags. */
	tags = LOAD(tags);
	clear_imports();
	status = make(SLOT_A, tags);
	check(status == 0, "tags", "made");
	status = make(SLOT_TWIN, tags);
	check(status == 0, "tags", "a second instance");
	status = export_value(SLOT_A, "a", &test_slots[SLOT_MEMORY]);
	check(status == 0, "tags", "a tag is exported");
	a = test_slots[SLOT_MEMORY];
	body = wasm_tag_of(a);
	check(body != NULL && body->numbers == 2U && body->references == 1U && body->script == 0U, "tags", "it is a tag");
	status = export_value(SLOT_A, "a2", &test_slots[SLOT_TABLE]);
	check(status == 0 && test_slots[SLOT_TABLE] == a, "tags", "one tag exported twice is one");
	status = export_value(SLOT_A, "b", &test_slots[SLOT_TABLE]);
	check(status == 0 && test_slots[SLOT_TABLE] != a, "tags", "two tags of one type are two");
	status = export_value(SLOT_TWIN, "a", &test_slots[SLOT_TABLE]);
	check(status == 0 && test_slots[SLOT_TABLE] != a, "tags", "each instance has its own");

	/* Imported, it is the same value again. */
	need = LOAD(need_tag);
	clear_imports();
	test_imports[0] = test_slots[SLOT_MEMORY];
	status = make(SLOT_C, need);
	check(status == 0, "tags", "a tag is imported");
	status = export_value(SLOT_C, "t", &test_slots[SLOT_TABLE]);
	again = test_slots[SLOT_TABLE];
	check(status == 0 && again == test_slots[SLOT_MEMORY], "tags", "and exported as the same");

	/* What is no tag, and a tag of another type. */
	clear_imports();
	test_imports[0] = VM_VALUE_NULL;
	test_link(need, "WebAssembly.Instance(): Import #0 \"m\" \"t\": tag import requires a WebAssembly.Tag", "tags");
	test_imports[0] = vm_value_int32(1);
	test_link(need, "WebAssembly.Instance(): Import #0 \"m\" \"t\": tag import requires a WebAssembly.Tag", "tags");
	new_global(WASM_TYPE_I32, 0U, 1U, SLOT_GLOBAL);
	test_imports[0] = test_slots[SLOT_GLOBAL];
	test_link(need, "WebAssembly.Instance(): Import #0 \"m\" \"t\": tag import requires a WebAssembly.Tag", "tags");
	status = export_value(SLOT_A, "e", &test_slots[SLOT_TABLE]);
	check(status == 0, "tags", "a tag of nothing");
	test_imports[0] = test_slots[SLOT_TABLE];
	test_link(need, "WebAssembly.Instance(): Import #0 \"m\" \"t\": imported tag does not match the expected type", "tags");
	wasm_shared_module_release(need);

	/* A tag of funcref is not one of externref. */
	funcref = LOAD(need_tag_funcref);
	clear_imports();
	test_imports[0] = test_slots[SLOT_MEMORY];
	test_link(funcref, "WebAssembly.Instance(): Import #0 \"m\" \"t\": imported tag does not match the expected type", "tags");
	wasm_shared_module_release(funcref);
	wasm_shared_module_release(tags);
}

/* The instructions on the tags of the instances in SLOT_A, SLOT_TWIN and SLOT_C, which imports A's first. */
static void
test_tag_instructions(
	void)
{
	struct wasm_exception *exception;
	const vm_value *carried;
	int status;
	int same;

	/* The payload: an i32, an object and an f64. */
	status = vm_object_new(test_heap, test_realm->object_prototype, tag_reference(0U));
	check(status == 0, "throw", "a payload");
	test_tag_registers[0] = 0xfffffffbU;
	test_tag_registers[1] = 0x3ff8000000000000ULL;

	/* Thrown by C, which imports A's tag: the object is an exception of that tag. */
	status = tag_operation(SLOT_C, VM_RAW_THROW, 0U, VM_RAW_WORD(2, 1), TEST_TAG_REFERENCES, 0U);
	check(status == VM_THROWN, "throw", "it throws");
	tag_take_exception(SLOT_OBJECT);
	exception = wasm_exception_of_object(test_slots[SLOT_OBJECT]);
	check(exception != NULL && exception->numbers == 2U && exception->references == 1U, "throw", "an exception");
	if (exception == NULL)
		return;
	check(wasm_exception_numbers(exception)[0] == 0xfffffffbU &&
	    wasm_exception_numbers(exception)[1] == 0x3ff8000000000000ULL, "throw", "its numbers");
	carried = wasm_exception_references(exception);
	same = vm_same_object(carried[0], *tag_reference(0U));
	check(same != 0, "throw", "its reference");
	check(vm_object_of(test_slots[SLOT_OBJECT])->link.prototype == vm_value_cell(test_realm->object_prototype), "throw",
	    "the prototype of a realm with none of its own");

	/* Tested by each instance: the tag it imports or defines is the one, the others are not. */
	*tag_reference(1U) = test_slots[SLOT_OBJECT];
	status = tag_operation(SLOT_A, VM_RAW_TAG_TEST, 5U, VM_RAW_WORD(TEST_TAG_REFERENCES + 1U, 0), 0U, 0U);
	check(status == 0 && test_tag_registers[5] == 1U, "test", "caught by the tag's instance");
	status = tag_operation(SLOT_A, VM_RAW_TAG_TEST, 5U, VM_RAW_WORD(TEST_TAG_REFERENCES + 1U, 0), 1U, 0U);
	check(status == 0 && test_tag_registers[5] == 0U, "test", "not by another tag of the same type");
	status = tag_operation(SLOT_TWIN, VM_RAW_TAG_TEST, 5U, VM_RAW_WORD(TEST_TAG_REFERENCES + 1U, 0), 0U, 0U);
	check(status == 0 && test_tag_registers[5] == 0U, "test", "not by another instance's");
	test_tag_registers[5] = 9U;
	status = tag_operation(SLOT_A, VM_RAW_TAG_TEST, 5U, VM_RAW_WORD(TEST_TAG_REFERENCES, 0), 0U, 0U);
	check(status == 0 && test_tag_registers[5] == 0U, "test", "a plain object is no exception");

	/* Taken apart into the register the exception was in and two numbers. */
	test_tag_registers[10] = 0U;
	test_tag_registers[11] = 0U;
	status = tag_operation(SLOT_A, VM_RAW_TAG_TAKE, 10U, VM_RAW_WORD(2, 1),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + 1U, TEST_TAG_REFERENCES + 1U), 0U);
	check(status == 0 && test_tag_registers[10] == 0xfffffffbU && test_tag_registers[11] == 0x3ff8000000000000ULL, "take",
	    "the numbers");
	same = vm_same_object(*tag_reference(1U), *tag_reference(0U));
	check(same != 0, "take", "the reference");

	/* What does not agree with the tag is refused. */
	*tag_reference(1U) = test_slots[SLOT_OBJECT];
	status = tag_operation(SLOT_A, VM_RAW_TAG_TAKE, 10U, VM_RAW_WORD(2, 1),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + 2U, TEST_TAG_REFERENCES + 1U), 1U);
	check(status == EINVAL, "take", "by another tag");
	status = tag_operation(SLOT_A, VM_RAW_TAG_TAKE, 10U, VM_RAW_WORD(1, 1),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + 2U, TEST_TAG_REFERENCES + 1U), 0U);
	check(status == EINVAL, "take", "of other counts");
	status = tag_operation(SLOT_A, VM_RAW_TAG_TAKE, 10U, VM_RAW_WORD(2, 1),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + 2U, TEST_TAG_REFERENCES), 0U);
	check(status == EINVAL, "take", "from what is no exception");
	status = tag_operation(SLOT_A, VM_RAW_THROW, 0U, VM_RAW_WORD(1, 1), TEST_TAG_REFERENCES, 0U);
	check(status == EINVAL, "throw", "of other counts than the tag's");

	/* Thrown again: the exception itself, a caught null as null, and null is a trap. */
	status = tag_operation(SLOT_A, VM_RAW_THROW_REF, TEST_TAG_REFERENCES + 1U, 0U, 0U, 0U);
	same = vm_same_object(test_realm->exception, test_slots[SLOT_OBJECT]);
	check(status == VM_THROWN && same != 0, "rethrow", "the exception again");
	*tag_reference(2U) = VM_VALUE_EMPTY;
	status = tag_operation(SLOT_A, VM_RAW_THROW_REF, TEST_TAG_REFERENCES + 2U, 0U, 0U, 0U);
	check(status == VM_THROWN && test_realm->exception == VM_VALUE_NULL, "rethrow", "a caught null");
	*tag_reference(2U) = VM_VALUE_NULL;
	status = tag_operation(SLOT_A, VM_RAW_THROW_REF, TEST_TAG_REFERENCES + 2U, 0U, 0U, 0U);
	check(status == VM_THROWN && vm_value_is_object(test_realm->exception) &&
	    (vm_object_of(test_realm->exception)->flags & VM_OBJECT_WASM_UNCATCHABLE) != 0U, "rethrow", "null traps for good");
	expect_error(status, "RuntimeError", "rethrowing null value", "rethrow");

	/* A tag of nothing. */
	status = tag_operation(SLOT_A, VM_RAW_THROW, 0U, VM_RAW_WORD(0, 0), 0U, 2U);
	check(status == VM_THROWN, "nothing", "it throws");
	tag_take_exception(SLOT_OBJECT);
	*tag_reference(1U) = test_slots[SLOT_OBJECT];
	status = tag_operation(SLOT_A, VM_RAW_TAG_TEST, 5U, VM_RAW_WORD(TEST_TAG_REFERENCES + 1U, 0), 2U, 0U);
	check(status == 0 && test_tag_registers[5] == 1U, "nothing", "it is of its tag");
	status = tag_operation(SLOT_A, VM_RAW_TAG_TAKE, 10U, VM_RAW_WORD(0, 0),
	    VM_RAW_WORD(0, TEST_TAG_REFERENCES + 1U), 2U);
	check(status == 0, "nothing", "nothing is taken");
}

/* A script's tag (WebAssembly.JSTag), imported: it throws and takes the value itself. */
static void
test_tag_script(
	void)
{
	static const uint8_t externref[] = {WASM_TYPE_EXTERNREF};
	struct wasm_shared_module *shared;
	vm_value values[5];
	uint32_t number;
	uint32_t index;
	int status;
	int same;

	/* The tag, and the instance that imports it. */
	status = wasm_type_number(externref, 1U, 0U, &number);
	if (status == 0)
		status = wasm_tag_new(test_heap, number, 1, &test_slots[SLOT_GIVEN]);
	check(status == 0, "script", "a script's tag");
	shared = LOAD(need_tag_extern);
	clear_imports();
	test_imports[0] = test_slots[SLOT_GIVEN];
	status = make(SLOT_SECOND, shared);
	check(status == 0, "script", "imported as a tag of externref");

	/* It throws the value itself: an object, and null. */
	status = vm_object_new(test_heap, test_realm->object_prototype, tag_reference(0U));
	check(status == 0, "script", "a value");
	status = tag_operation(SLOT_SECOND, VM_RAW_THROW, 0U, VM_RAW_WORD(0, 1), TEST_TAG_REFERENCES, 0U);
	same = vm_same_object(test_realm->exception, *tag_reference(0U));
	check(status == VM_THROWN && same != 0, "script", "an object is thrown as it is");
	*tag_reference(1U) = VM_VALUE_NULL;
	status = tag_operation(SLOT_SECOND, VM_RAW_THROW, 0U, VM_RAW_WORD(0, 1), TEST_TAG_REFERENCES + 1U, 0U);
	check(status == VM_THROWN && test_realm->exception == VM_VALUE_NULL, "script", "null is thrown as null");
	test_realm->exception = VM_VALUE_UNDEFINED;

	/* Every value that is not an exception of a tag is its own, and an exception is not. */
	values[0] = VM_VALUE_NULL;
	values[1] = VM_VALUE_UNDEFINED;
	values[2] = vm_value_int32(5);
	values[3] = VM_VALUE_EMPTY;
	values[4] = test_slots[SLOT_OBJECT];
	for (index = 0U; index < 5U; index++) {
		*tag_reference(2U) = values[index];
		test_tag_registers[5] = 9U;
		status = tag_operation(SLOT_SECOND, VM_RAW_TAG_TEST, 5U, VM_RAW_WORD(TEST_TAG_REFERENCES + 2U, 0), 0U, 0U);
		if (index < 4U)
			check(status == 0 && test_tag_registers[5] == 1U, "script", "a value that is no exception");
		else
			check(status == 0 && test_tag_registers[5] == 0U, "script", "an exception of a tag");
	}

	/* What it takes is the value, a caught null as null. */
	*tag_reference(2U) = VM_VALUE_EMPTY;
	status = tag_operation(SLOT_SECOND, VM_RAW_TAG_TAKE, 0U, VM_RAW_WORD(0, 1),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + 3U, TEST_TAG_REFERENCES + 2U), 0U);
	check(status == 0 && *tag_reference(3U) == VM_VALUE_NULL, "script", "a caught null is taken as null");
	*tag_reference(2U) = *tag_reference(0U);
	status = tag_operation(SLOT_SECOND, VM_RAW_TAG_TAKE, 0U, VM_RAW_WORD(0, 1),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + 3U, TEST_TAG_REFERENCES + 2U), 0U);
	same = vm_same_object(*tag_reference(3U), *tag_reference(0U));
	check(status == 0 && same != 0, "script", "an object is taken as it is");
	wasm_shared_module_release(shared);
}

/* A tag of a thousand parameters, numbers and references: each comes back in its place. */
static void
test_tag_wide(
	void)
{
	uint32_t index;
	uint32_t first;
	uint32_t taken;
	int status;
	int same;
	int whole;

	/* Numbers, and an object of its own for each reference. */
	status = 0;
	for (index = 0U; index < TEST_TAG_WIDE && status == 0; index++) {
		test_tag_registers[index] = 3U * index + 1U;
		status = vm_object_new(test_heap, test_realm->object_prototype, tag_reference(index));
	}
	check(status == 0, "wide", "the payload");

	/* Thrown by the instance of the module of tags, whose fourth is the widest. */
	status = tag_operation(SLOT_A, VM_RAW_THROW, 0U, VM_RAW_WORD(TEST_TAG_WIDE, TEST_TAG_WIDE), TEST_TAG_REFERENCES, 3U);
	check(status == VM_THROWN, "wide", "it throws");
	tag_take_exception(SLOT_OBJECT);

	/* Taken into other registers. */
	first = TEST_TAG_WIDE + 8U;
	taken = TEST_TAG_WIDE;
	*tag_reference(1010U) = test_slots[SLOT_OBJECT];
	status = tag_operation(SLOT_A, VM_RAW_TAG_TAKE, first, VM_RAW_WORD(TEST_TAG_WIDE, TEST_TAG_WIDE),
	    VM_RAW_WORD(TEST_TAG_REFERENCES + taken, TEST_TAG_REFERENCES + 1010U), 3U);
	check(status == 0, "wide", "taken");
	whole = 1;
	for (index = 0U; index < TEST_TAG_WIDE; index++) {
		same = vm_same_object(*tag_reference(taken + index), *tag_reference(index));
		if (test_tag_registers[first + index] != 3U * index + 1U || same == 0)
			whole = 0;
	}
	check(whole == 1, "wide", "every number and reference");
}

/* Runs an instruction of the host's, given its words, on the test's registers, of the instance in a slot. */
static int
tag_operation(
	uint32_t slot,
	uint32_t operation,
	uint32_t a,
	uint32_t second,
	uint32_t third,
	uint32_t fourth)
{
	struct wasm_instance *instance;
	uint32_t words[4];
	int status;

	/* The words as a unit would hold them. */
	words[0] = operation | (a << 16);
	words[1] = second;
	words[2] = third;
	words[3] = fourth;
	instance = (struct wasm_instance *)(void *)vm_value_as_cell(test_slots[slot]);
	status = wasm_instance_host.operation(test_realm, &instance->raw, NULL, words, test_tag_registers);
	return status;
}

/* The reference register of an index of the test's registers. */
static vm_value *
tag_reference(
	uint32_t index)
{
	return (vm_value *)(void *)&test_tag_registers[TEST_TAG_REFERENCES + index];
}

/* Moves the realm's exception to a slot. */
static void
tag_take_exception(
	uint32_t slot)
{
	test_slots[slot] = test_realm->exception;
	test_realm->exception = VM_VALUE_UNDEFINED;
}

/* Reads, shares, makes, exports and calls the module of everything: 0, VM_THROWN or ENOMEM. */
static int
test_everything(
	struct wasm_shared_module **shared)
{
	struct wasm_module *module;
	struct wasm_error error;
	uint64_t values[TEST_VALUES];
	uint32_t index;
	int status;

	/* The module, from its bytes. */
	*shared = NULL;
	status = wasm_module_read(module_everything, sizeof(module_everything), &module, &error);
	if (status != 0)
		return status;
	status = wasm_module_check(module, &error);
	if (status != 0) {
		wasm_module_free(module);
		return status;
	}
	status = wasm_module_share(module, shared);
	if (status != 0) {
		wasm_module_free(module);
		return status;
	}

	/* The instance, with the embedder's print. */
	clear_imports();
	status = host_new("i", "", host_print, SLOT_HOST_OTHER);
	if (status != 0)
		return status;
	test_imports[0] = test_slots[SLOT_HOST_OTHER];
	status = make(SLOT_A, *shared);
	if (status != 0)
		return status;

	/* Every export. */
	for (index = 0U; index < (*shared)->module->export_count; index++) {
		status = wasm_instance_export(test_realm, &test_slots[SLOT_A], index, &test_slots[SLOT_SECOND]);
		if (status != 0)
			return status;
	}

	/* An exception of the module's tag, whose object is made in the heap. */
	test_tag_registers[0] = 5U;
	status = tag_operation(SLOT_A, VM_RAW_THROW, 0U, VM_RAW_WORD(1, 0), TEST_TAG_REFERENCES, 0U);
	if (status != VM_THROWN)
		return status;
	test_realm->exception = VM_VALUE_UNDEFINED;

	/* A call of the function that calls the embedder. */
	status = invoke(SLOT_A, "h", values);
	if (status != 0)
		return status;
	status = invoke(SLOT_A, "f", values);
	return status;
}

/*
 * Each request for memory failed once, those of the engine and those of the
 * heap: an errno value or an exception, no crash, and nothing that stays.
 */
static void
test_failing(
	void)
{
	struct wasm_shared_module *shared;
	unsigned long fail;
	unsigned long reached;
	unsigned pass;
	long baseline;
	int status;

	/* Once through, so that what is made once for the process is made. */
	status = test_everything(&shared);
	check(status == 0, "failing", "without failure");
	wasm_shared_module_release(shared);

	/* The engine's requests, then the heap's. */
	for (pass = 0U; pass < 2U; pass++) {
		for (fail = 1U; fail < 4000U; fail++) {
			memset(test_slots + SLOT_A, 0, sizeof(test_slots[0]) * (SLOT_TABLE - SLOT_A + 1));
			clear_imports();
			test_slots[SLOT_HOST_OTHER] = VM_VALUE_EMPTY;
			test_slots[SLOT_SECOND] = VM_VALUE_EMPTY;
			test_collect();
			test_collect();
			baseline = test_allocations;
			test_requests = 0UL;
			if (pass == 0U)
				test_fail_at = fail;
			else
				test_heap->space.modes.fail = test_heap->space.allocations + fail;
			status = test_everything(&shared);
			reached = test_requests;
			test_fail_at = 0UL;
			if (pass != 0U && test_heap->space.modes.fail != 0U && test_heap->space.allocations < test_heap->space.modes.fail)
				reached = 0UL;
			test_heap->space.modes.fail = 0U;
			check(status == 0 || status == ENOMEM || status == VM_THROWN, "failing", "an errno or an exception");
			if (status != 0 && status != ENOMEM && status != VM_THROWN)
				printf("  pass %u request %lu gave %d\n", pass, fail, status);
			test_realm->exception = VM_VALUE_UNDEFINED;
			memset(test_slots + SLOT_A, 0, sizeof(test_slots[0]) * (SLOT_TABLE - SLOT_A + 1));
			clear_imports();
			test_slots[SLOT_HOST_OTHER] = VM_VALUE_EMPTY;
			test_slots[SLOT_SECOND] = VM_VALUE_EMPTY;
			if (shared != NULL)
				wasm_shared_module_release(shared);
			test_collect();
			test_collect();
			check(test_allocations == baseline, "failing", "nothing of the engine's stays");
			if (test_allocations != baseline)
				printf("  pass %u request %lu left %ld\n", pass, fail, test_allocations - baseline);

			/* Past the last request: the run had no failure. */
			if (pass == 0U && reached < fail)
				break;
			if (pass != 0U && reached == 0UL)
				break;
		}
		printf("failing pass %u: %lu requests failed one at a time\n", pass, fail - 1U);
	}
}

#ifdef TEST_GUEST
/* Calls the guest's functions of C and compares them with the same C built for the host. */
static void
test_guest(
	const char *path)
{
	struct wasm_shared_module *shared;
	unsigned char *bytes;
	uint64_t values[TEST_VALUES];
	double matrix;
	double given;
	FILE *file;
	long size;
	size_t got;
	uint32_t seed;
	int status;

	/* The module's bytes. */
	file = fopen(path, "rb");
	if (file == NULL)
		exit(2);
	status = fseek(file, 0, SEEK_END);
	if (status != 0)
		exit(2);
	size = ftell(file);
	rewind(file);
	bytes = malloc((size_t)size);
	if (bytes == NULL)
		exit(2);
	got = fread(bytes, 1U, (size_t)size, file);
	fclose(file);
	if (got != (size_t)size)
		exit(2);

	/* Its instance, with no imports. */
	shared = load(bytes, (size_t)size);
	free(bytes);
	clear_imports();
	status = make(SLOT_A, shared);
	check(status == 0, "guest", "made");
	if (status != 0) {
		test_realm->exception = VM_VALUE_UNDEFINED;
		wasm_shared_module_release(shared);
		return;
	}

	/* Each function, for a few arguments. */
	for (seed = 1U; seed <= 3U; seed++) {
		expect_value(SLOT_A, "guest_sort", seed, 0, 0, (uint32_t)guest_sort((int)seed), "guest");
		expect_value(SLOT_A, "guest_sha256", seed * 131U, 0, 0, (uint32_t)guest_sha256((int)(seed * 131U)), "guest");
		expect_value(SLOT_A, "guest_qsort", seed, 0, 0, (uint32_t)guest_qsort((int)seed), "guest");
	}

	/* A double comes back in a number of 64 bits. */
	matrix = guest_matrix(64);
	values[0] = 64U;
	status = invoke(SLOT_A, "guest_matrix", values);
	memcpy(&given, values, sizeof(given));
	check(status == 0 && given == matrix, "guest", "the matrix");
	printf("guest: sort, sha-256, qsort and a matrix of C ran\n");
	wasm_shared_module_release(shared);
}
#endif
