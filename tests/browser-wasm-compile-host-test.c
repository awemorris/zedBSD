/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the translation of WebAssembly's functions into code units of raw
 * numbers (libbrowser/wasm/compile.c): modules built by hand are read,
 * validated, translated and run, their answers compared with ones worked out
 * by hand, every unit checked against its instance, the time of the
 * translation measured at two sizes, each of its allocations made to fail,
 * and, when WASM_SPEC_CASES names a file of modules taken from the
 * specification's tests, every function of each of them translated.  The
 * modules that run are run a second time translated without the writing of a
 * result into its local, and modules changed a byte at a time are read,
 * validated, translated and checked.
 */

#include "vm/vm.h"
#include "vm/bytecode.h"
#include "vm/raw.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"
#include "wasm/module.h"
#include "wasm/validate.h"
#include "wasm/compile.h"
#include "wasm/reader.h"
#include "wasm/store.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if !VM_HEAP_NEW
#error "this test is for the heap of vm/cell.h"
#endif

/* The most functions, types and globals of a module of this test. */
#define TEST_FUNCTIONS		32U
#define TEST_TYPES		64U
#define TEST_GLOBALS		8U

/* The most tables, segments and items of one segment of a module of this test. */
#define TEST_TABLES		4U
#define TEST_SEGMENTS		4U
#define TEST_ITEMS		16U

/* The most modules changed a byte at a time, and the sizes of the ones taken from the specification's tests. */
#define TEST_MUTANTS		50U
#define TEST_MUTANT_SMALLEST	40U
#define TEST_MUTANT_LARGEST	1500U

/* The most programs, each with a pinned slot for its instance. */
#define TEST_PROGRAMS		256U

/* The pages of the memory of an instance, and the most it may grow to. */
#define TEST_PAGES_MAX		4U

/* The most arguments or results of a call from C. */
#define TEST_VALUES		16U

/* The most seconds the whole program may take before the alarm ends it. */
#define TEST_SECONDS		800

/* A growing run of bytes. */
struct blob {
	uint8_t *data;
	size_t size;
	size_t room;
};

/* A module being written: the contents of its sections and what the test must know of them. */
struct text {
	struct blob types;
	struct blob functions;
	struct blob code;
	struct blob globals;
	struct blob imports;
	struct blob tables;
	struct blob elements;
	struct blob datas;
	struct blob module;
	uint32_t type_count;
	uint32_t function_count;	/* the imported ones first */
	uint32_t import_count;
	uint32_t global_count;
	uint32_t table_count;
	uint32_t element_count;
	uint32_t data_count;
	int counts_data;		/* writes the data count section, which memory.init needs */
	uint32_t memory_pages;
	char type_keys[TEST_TYPES][64];
	uint64_t global_values[TEST_GLOBALS];
};

/* An instance of this test: the loop's part, then what it reaches. */
struct test_instance {
	struct vm_raw_instance raw;
	vm_value functions[TEST_FUNCTIONS];
	uint64_t *globals[TEST_GLOBALS];
	uint64_t values[TEST_GLOBALS];
	vm_value references[TEST_GLOBALS];
	vm_value table_values[TEST_TABLES];
	struct vm_raw_table *tables[TEST_TABLES];
	vm_value items[TEST_SEGMENTS][TEST_ITEMS];
	uint32_t item_counts[TEST_SEGMENTS];	/* 0 for a segment dropped */
	uint32_t data_sizes[TEST_SEGMENTS];	/* the same */
};

/* A module and the one instance of it. */
struct program {
	struct wasm_module *module;
	struct test_instance *instance;
	vm_value *slot;
	uint32_t type_ids[TEST_TYPES];
};

static struct vm_heap *test_heap;
static struct vm_realm *test_realm;
static unsigned test_checks;
static unsigned test_failures;

/* The instances' slots, and the slots of the values passed and received. */
static vm_value test_slots[TEST_PROGRAMS];
static vm_value test_stub;
static vm_value test_entry;
static vm_value test_arguments[TEST_VALUES];
static vm_value test_results[TEST_VALUES];

/* The programs, which the host finds its module by. */
static struct program test_programs[TEST_PROGRAMS];
static unsigned test_program_count;

/* The memory every instance shows. */
static struct vm_raw_memory test_memory_object;
static unsigned char test_memory[TEST_PAGES_MAX * VM_RAW_PAGE_BYTES];

/* The bytes of the small modules run, to be changed a byte at a time. */
static struct blob test_corpus[TEST_MUTANTS];
static unsigned test_corpus_count;

/* The instructions of the units run, and whether a result is written into its local (compile.c reads it). */
static unsigned long test_instructions;
int wasm_test_retarget = 1;

/* The last trap's reason, and the allocation that is to fail next (0 for none). */
static int test_last_trap;
static long test_countdown;

void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);

static void check(const char *label, int condition);
static void blob_byte(struct blob *blob, uint8_t byte);
static void blob_bytes(struct blob *blob, const uint8_t *bytes, size_t size);
static void blob_unsigned(struct blob *blob, uint64_t value);
static void blob_signed(struct blob *blob, int64_t value);
static void blob_section(struct blob *blob, unsigned id, uint32_t count, const struct blob *contents);
static uint8_t type_byte(char letter);
static void text_begin(struct text *text);
static void text_free(struct text *text);
static uint32_t text_type(struct text *text, const char *parameters, const char *results);
static uint32_t text_function(struct text *text, const char *parameters, const char *results, const char *locals, const uint8_t *body, size_t size);
static void text_global(struct text *text, char letter, unsigned changes, int64_t value);
static void text_import(struct text *text, const char *parameters, const char *results);
static void text_table(struct text *text, char letter, uint32_t minimum, uint32_t maximum);
static void text_elements(struct text *text, unsigned flags, uint32_t table, uint32_t offset, const uint8_t *functions, uint32_t count);
static void text_data(struct text *text, const char *bytes);
static void corpus_add(const uint8_t *bytes, size_t size);
static uint32_t text_type_long(struct text *text, uint32_t results);
static uint32_t text_function_long(struct text *text, uint32_t type, uint32_t numbers, uint32_t references, const struct blob *body);
static void text_finish(struct text *text);
static struct wasm_module *text_module(struct text *text, const char *label);
static int test_trap(struct vm_realm *realm, enum vm_raw_trap reason);
static int test_function(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
static int test_ready(struct vm_realm *realm, const vm_value *function);
static int test_operation(struct vm_realm *realm, struct vm_raw_instance *instance, const struct vm_code *code, const uint32_t *words, uint64_t *registers);
static int test_call_host(struct vm_realm *realm, const struct vm_code *code, uint32_t host, uint64_t *registers);
static void test_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static struct program *program_new(struct text *text, const char *label);
static struct program *program_of(const struct vm_raw_instance *instance);
static int program_run(struct program *program, uint32_t function, const uint64_t *arguments, uint64_t *results);
static void expect(const char *label, struct program *program, uint32_t function, const uint64_t *arguments, const uint64_t *expected, uint32_t count);
static void expect_one(const char *label, struct program *program, uint32_t function, uint64_t first, uint64_t second, uint64_t expected);
static uint32_t unit_length(const struct wasm_module *module, uint32_t function, int *status);
static int unit_check(const struct wasm_module *module, uint32_t function, int *answer);
static void check_units(const char *label, const struct program *program);
static unsigned dump_lines(const struct wasm_module *module, uint32_t function);
static void test_add(void);
static void test_globals(void);
static void test_values(void);
static void test_control(void);
static void test_calls(void);
static void test_memory_case(void);
static void test_references(void);
static void test_indirect(void);
static void test_tables(void);
static void test_bulk(void);
static void test_reference_values(void);
static void test_retarget(void);
static void test_immediate_forms(void);
static void test_fused_forms(void);
static void test_unfused_forms(void);
static void test_groups(void);
static void test_mutants(void);
static void test_layout(void);
static void test_limits(void);
static struct wasm_module *time_module(unsigned shape, uint32_t size);
static double time_translation(const struct wasm_module *module);
static void test_time(void);
static void test_memory_failure(void);
static void test_specification(void);
static void test_exceptions(void);

/* The host of this test's instances. */
static const struct vm_raw_host test_host = { test_trap, test_function, test_ready, test_operation };

/* The class of an instance's body: it traces the functions. */
static const struct vm_native_class test_class = {
	{ "wasm-compile-test-instance", test_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* A function of a module from the bytes of its body. */
#define FUNCTION(text, parameters, results, locals, ...) \
	do { \
		static const uint8_t body[] = {__VA_ARGS__}; \
		text_function(text, parameters, results, locals, body, sizeof(body)); \
	} while (0)

/*
 * Makes a heap and a realm, then runs every group of cases.
 */
int
main(
	void)
{
	unsigned index;
	int status;

	/* A line at a time, so that what was said stays when the alarm ends the program. */
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(TEST_SECONDS);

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

	/* The memory every instance shows, and the slots. */
	test_memory_object.bytes = test_memory;
	test_memory_object.size = VM_RAW_PAGE_BYTES;
	test_stub = VM_VALUE_NULL;
	test_entry = VM_VALUE_NULL;
	status = vm_pin_global(test_heap, &test_stub);
	if (status == 0)
		status = vm_pin_global(test_heap, &test_entry);
	for (index = 0U; status == 0 && index < TEST_PROGRAMS; index++)
		status = vm_pin_global(test_heap, &test_slots[index]);
	for (index = 0U; status == 0 && index < TEST_VALUES; index++) {
		test_arguments[index] = VM_VALUE_NULL;
		test_results[index] = VM_VALUE_NULL;
		status = vm_pin_global(test_heap, &test_arguments[index]);
		if (status == 0)
			status = vm_pin_global(test_heap, &test_results[index]);
	}
	if (status != 0)
		return 2;

	/* The groups of cases that run code, with and without the writing of a result into its local. */
	wasm_test_retarget = 1;
	test_groups();
	printf("instructions of the units run, results written into locals: %lu\n", test_instructions);
	wasm_test_retarget = 0;
	test_instructions = 0UL;
	test_groups();
	printf("instructions of the units run, results copied into locals: %lu\n", test_instructions);
	wasm_test_retarget = 1;

	/* The rest. */
	test_limits();
	test_exceptions();
	test_time();
	test_memory_failure();
	test_mutants();
	test_specification();

	/* Everything the programs, the realm and the heap hold. */
	for (index = 0U; index < test_program_count; index++)
		wasm_module_free(test_programs[index].module);
	vm_realm_destroy(test_realm);
	vm_heap_destroy(test_heap);

	printf("%u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Every group of cases that runs the code. */
static void
test_groups(
	void)
{
	test_add();
	test_globals();
	test_values();
	test_control();
	test_calls();
	test_memory_case();
	test_references();
	test_indirect();
	test_tables();
	test_bulk();
	test_reference_values();
	test_retarget();
	test_immediate_forms();
	test_fused_forms();
	test_unfused_forms();
	test_layout();
}

/* The test's allocator: fails the allocation the countdown reaches. */
void *
wasm_test_malloc(
	size_t size)
{
	if (test_countdown > 0 && --test_countdown == 0)
		return NULL;

	return malloc(size);
}

/* The test's calloc, as wasm_test_malloc. */
void *
wasm_test_calloc(
	size_t count,
	size_t size)
{
	if (test_countdown > 0 && --test_countdown == 0)
		return NULL;

	return calloc(count, size);
}

/* The test's realloc, as wasm_test_malloc. */
void *
wasm_test_realloc(
	void *pointer,
	size_t size)
{
	if (test_countdown > 0 && --test_countdown == 0)
		return NULL;

	return realloc(pointer, size);
}

/* Counts one check and says which failed. */
static void
check(
	const char *label,
	int condition)
{
	test_checks++;
	if (condition != 0) {
		printf("ok %s\n", label);
		return;
	}

	test_failures++;
	printf("FAIL %s\n", label);
}

/* Appends one byte. */
static void
blob_byte(
	struct blob *blob,
	uint8_t byte)
{
	size_t room;

	if (blob->size == blob->room) {
		room = blob->room * 2U + 256U;
		blob->data = realloc(blob->data, room);
		if (blob->data == NULL)
			exit(2);
		blob->room = room;
	}

	blob->data[blob->size++] = byte;
}

/* Appends a run of bytes. */
static void
blob_bytes(
	struct blob *blob,
	const uint8_t *bytes,
	size_t size)
{
	size_t index;

	for (index = 0U; index < size; index++)
		blob_byte(blob, bytes[index]);
}

/* Appends an unsigned LEB128 number. */
static void
blob_unsigned(
	struct blob *blob,
	uint64_t value)
{
	while (value >= 0x80U) {
		blob_byte(blob, (uint8_t)(value | 0x80U));
		value >>= 7;
	}

	blob_byte(blob, (uint8_t)value);
}

/* Appends a signed LEB128 number. */
static void
blob_signed(
	struct blob *blob,
	int64_t value)
{
	uint8_t byte;

	for (;;) {
		byte = (uint8_t)((uint64_t)value & 0x7fU);
		value >>= 7;
		if ((value == 0 && (byte & 0x40U) == 0U) || (value == -1 && (byte & 0x40U) != 0U)) {
			blob_byte(blob, byte);
			return;
		}

		blob_byte(blob, (uint8_t)(byte | 0x80U));
	}
}

/* Appends a section: its number, its size, the count of its entries and the entries. */
static void
blob_section(
	struct blob *blob,
	unsigned id,
	uint32_t count,
	const struct blob *contents)
{
	struct blob counted;

	memset(&counted, 0, sizeof(counted));
	blob_unsigned(&counted, count);
	blob_bytes(&counted, contents->data, contents->size);
	blob_byte(blob, (uint8_t)id);
	blob_unsigned(blob, counted.size);
	blob_bytes(blob, counted.data, counted.size);
	free(counted.data);
}

/* The byte of a value type by its letter. */
static uint8_t
type_byte(
	char letter)
{
	switch (letter) {
	case 'i':
		return WASM_TYPE_I32;
	case 'I':
		return WASM_TYPE_I64;
	case 'f':
		return WASM_TYPE_F32;
	case 'F':
		return WASM_TYPE_F64;
	case 'r':
		return WASM_TYPE_FUNCREF;
	default:
		break;
	}

	return WASM_TYPE_EXTERNREF;
}

/* Starts a module with no sections. */
static void
text_begin(
	struct text *text)
{
	memset(text, 0, sizeof(*text));
}

/* Frees what a module being written holds. */
static void
text_free(
	struct text *text)
{
	free(text->types.data);
	free(text->functions.data);
	free(text->code.data);
	free(text->globals.data);
	free(text->imports.data);
	free(text->tables.data);
	free(text->elements.data);
	free(text->datas.data);
	free(text->module.data);
	text_begin(text);
}

/* Finds or adds a function type, and says its number. */
static uint32_t
text_type(
	struct text *text,
	const char *parameters,
	const char *results)
{
	char key[64];
	uint32_t index;
	size_t at;

	snprintf(key, sizeof(key), "%s>%s", parameters, results);
	for (index = 0U; index < text->type_count; index++) {
		if (strcmp(text->type_keys[index], key) == 0)
			return index;
	}

	if (text->type_count >= TEST_TYPES)
		exit(2);
	strcpy(text->type_keys[text->type_count], key);
	blob_byte(&text->types, 0x60U);
	blob_unsigned(&text->types, strlen(parameters));
	for (at = 0U; at < strlen(parameters); at++)
		blob_byte(&text->types, type_byte(parameters[at]));
	blob_unsigned(&text->types, strlen(results));
	for (at = 0U; at < strlen(results); at++)
		blob_byte(&text->types, type_byte(results[at]));
	return text->type_count++;
}

/* Adds a function of the given type, with one local for each letter of locals, and says its number. */
static uint32_t
text_function(
	struct text *text,
	const char *parameters,
	const char *results,
	const char *locals,
	const uint8_t *body,
	size_t size)
{
	struct blob entry;
	uint32_t type;
	size_t at;

	type = text_type(text, parameters, results);
	blob_unsigned(&text->functions, type);
	memset(&entry, 0, sizeof(entry));
	blob_unsigned(&entry, strlen(locals));
	for (at = 0U; at < strlen(locals); at++) {
		blob_unsigned(&entry, 1U);
		blob_byte(&entry, type_byte(locals[at]));
	}

	blob_bytes(&entry, body, size);
	blob_unsigned(&text->code, entry.size);
	blob_bytes(&text->code, entry.data, entry.size);
	free(entry.data);
	return text->function_count++;
}

/* Adds the type () -> (i32 ... i32) of that many results, and says its number. */
static uint32_t
text_type_long(
	struct text *text,
	uint32_t results)
{
	uint32_t index;

	if (text->type_count >= TEST_TYPES)
		exit(2);
	text->type_keys[text->type_count][0] = '*';
	blob_byte(&text->types, 0x60U);
	blob_unsigned(&text->types, 0U);
	blob_unsigned(&text->types, results);
	for (index = 0U; index < results; index++)
		blob_byte(&text->types, WASM_TYPE_I32);
	return text->type_count++;
}

/* Adds a function of a type with many locals: i32s, then externrefs. */
static uint32_t
text_function_long(
	struct text *text,
	uint32_t type,
	uint32_t numbers,
	uint32_t references,
	const struct blob *body)
{
	struct blob entry;

	blob_unsigned(&text->functions, type);
	memset(&entry, 0, sizeof(entry));
	blob_unsigned(&entry, 2U);
	blob_unsigned(&entry, numbers);
	blob_byte(&entry, WASM_TYPE_I32);
	blob_unsigned(&entry, references);
	blob_byte(&entry, WASM_TYPE_EXTERNREF);
	blob_bytes(&entry, body->data, body->size);
	blob_unsigned(&text->code, entry.size);
	blob_bytes(&text->code, entry.data, entry.size);
	free(entry.data);
	return text->function_count++;
}

/* Adds a global with its first value, null for a reference type. */
static void
text_global(
	struct text *text,
	char letter,
	unsigned changes,
	int64_t value)
{
	if (text->global_count >= TEST_GLOBALS)
		exit(2);
	blob_byte(&text->globals, type_byte(letter));
	blob_byte(&text->globals, (uint8_t)changes);
	if (letter == 'r' || letter == 'x') {
		/* A global of references begins null. */
		blob_byte(&text->globals, WASM_OP_REF_NULL);
		blob_byte(&text->globals, type_byte(letter));
		blob_byte(&text->globals, WASM_OP_END);
		text->global_count++;
		return;
	}

	if (letter == 'I') {
		blob_byte(&text->globals, WASM_OP_I64_CONST);
	} else {
		blob_byte(&text->globals, WASM_OP_I32_CONST);
	}

	blob_signed(&text->globals, value);
	blob_byte(&text->globals, WASM_OP_END);
	text->global_values[text->global_count] = (uint64_t)value;
	text->global_count++;
}

/* Adds a function imported from the module "m" under the name "f"; before any function of its own. */
static void
text_import(
	struct text *text,
	const char *parameters,
	const char *results)
{
	uint32_t type;

	if (text->function_count != text->import_count)
		exit(2);
	type = text_type(text, parameters, results);
	blob_byte(&text->imports, 1U);
	blob_byte(&text->imports, 'm');
	blob_byte(&text->imports, 1U);
	blob_byte(&text->imports, 'f');
	blob_byte(&text->imports, 0U);
	blob_unsigned(&text->imports, type);
	text->import_count++;
	text->function_count++;
}

/* Adds a table of references of a type, with a maximum unless it is 0. */
static void
text_table(
	struct text *text,
	char letter,
	uint32_t minimum,
	uint32_t maximum)
{
	if (text->table_count >= TEST_TABLES)
		exit(2);
	blob_byte(&text->tables, type_byte(letter));
	if (maximum == 0U) {
		blob_byte(&text->tables, 0U);
		blob_unsigned(&text->tables, minimum);
	} else {
		blob_byte(&text->tables, 1U);
		blob_unsigned(&text->tables, minimum);
		blob_unsigned(&text->tables, maximum);
	}

	text->table_count++;
}

/*
 * Adds a segment of functions' numbers: flags 0 goes into table 0 and 2 into
 * the table named, both at offset; 1 waits to be used; 3 only declares.
 */
static void
text_elements(
	struct text *text,
	unsigned flags,
	uint32_t table,
	uint32_t offset,
	const uint8_t *functions,
	uint32_t count)
{
	uint32_t index;

	if (text->element_count >= TEST_SEGMENTS || count > TEST_ITEMS)
		exit(2);
	blob_byte(&text->elements, (uint8_t)flags);
	if (flags == 2U)
		blob_unsigned(&text->elements, table);
	if (flags == 0U || flags == 2U) {
		blob_byte(&text->elements, WASM_OP_I32_CONST);
		blob_signed(&text->elements, (int64_t)offset);
		blob_byte(&text->elements, WASM_OP_END);
	}

	if (flags != 0U)
		blob_byte(&text->elements, 0U);
	blob_unsigned(&text->elements, count);
	for (index = 0U; index < count; index++)
		blob_unsigned(&text->elements, functions[index]);
	text->element_count++;
}

/* Adds a data segment of the bytes of a string, which waits to be used. */
static void
text_data(
	struct text *text,
	const char *bytes)
{
	size_t length;
	size_t at;

	if (text->data_count >= TEST_SEGMENTS)
		exit(2);
	length = strlen(bytes);
	blob_byte(&text->datas, 1U);
	blob_unsigned(&text->datas, length);
	for (at = 0U; at < length; at++)
		blob_byte(&text->datas, (uint8_t)bytes[at]);
	text->data_count++;
	text->counts_data = 1;
}

/* Keeps the bytes of a small module for the changing of its bytes, unless as many are kept already. */
static void
corpus_add(
	const uint8_t *bytes,
	size_t size)
{
	unsigned index;

	if (test_corpus_count >= TEST_MUTANTS)
		return;

	/* The second run of the groups makes the same modules again. */
	for (index = 0U; index < test_corpus_count; index++) {
		if (test_corpus[index].size == size && memcmp(test_corpus[index].data, bytes, size) == 0)
			return;
	}

	blob_bytes(&test_corpus[test_corpus_count], bytes, size);
	test_corpus_count++;
}

/* Puts the module together from its sections. */
static void
text_finish(
	struct text *text)
{
	static const uint8_t header[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
	struct blob memory;

	text->module.size = 0U;
	blob_bytes(&text->module, header, sizeof(header));
	blob_section(&text->module, 1U, text->type_count, &text->types);
	if (text->import_count != 0U)
		blob_section(&text->module, 2U, text->import_count, &text->imports);
	blob_section(&text->module, 3U, text->function_count - text->import_count, &text->functions);
	if (text->table_count != 0U)
		blob_section(&text->module, 4U, text->table_count, &text->tables);
	if (text->memory_pages != 0U) {
		memset(&memory, 0, sizeof(memory));
		blob_byte(&memory, 0x00U);
		blob_unsigned(&memory, text->memory_pages);
		blob_section(&text->module, 5U, 1U, &memory);
		free(memory.data);
	}

	if (text->global_count != 0U)
		blob_section(&text->module, 6U, text->global_count, &text->globals);
	if (text->element_count != 0U)
		blob_section(&text->module, 9U, text->element_count, &text->elements);
	if (text->counts_data != 0) {
		/* The data count section holds one number. */
		blob_byte(&text->module, 12U);
		blob_unsigned(&text->module, 1U);
		blob_unsigned(&text->module, text->data_count);
	}

	blob_section(&text->module, 10U, text->function_count - text->import_count, &text->code);
	if (text->data_count != 0U)
		blob_section(&text->module, 11U, text->data_count, &text->datas);
}

/* Reads and validates the module written; NULL, having said so, when it is refused. */
static struct wasm_module *
text_module(
	struct text *text,
	const char *label)
{
	struct wasm_module *module;
	struct wasm_error error;
	int status;

	text_finish(text);
	module = NULL;
	status = wasm_module_read(text->module.data, text->module.size, &module, &error);
	if (status != 0) {
		printf("  %s: not read: %s @%u\n", label, error.text, (unsigned)error.offset);
		check(label, 0);
		return NULL;
	}

	status = wasm_module_check(module, &error);
	if (status != 0) {
		printf("  %s: not valid: %s @%u\n", label, error.text, (unsigned)error.offset);
		check(label, 0);
		wasm_module_free(module);
		return NULL;
	}

	return module;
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

/* Fills an empty entry with a stub of the function's type. */
static int
test_function(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	uint32_t index)
{
	struct program *program;
	uint32_t type;
	int status;

	program = program_of(instance);
	type = program->module->functions[index].type;
	status = vm_raw_function_new(realm, program->slot, program->type_ids[type], index, &test_stub);
	if (status != 0)
		return status;
	vm_native_write(test_heap, &instance->native, &instance->functions[index], test_stub);
	return 0;
}

/* Compiles the stub of a function. */
static int
test_ready(
	struct vm_realm *realm,
	const vm_value *function)
{
	const struct vm_code *stub;
	struct vm_function *made;
	struct program *program;
	struct vm_code model;
	uint32_t bad;
	uint32_t type;
	uint32_t offset;
	uint32_t operation;
	uint32_t length;
	int status;

	UNUSED_PARAMETER(realm);

	stub = vm_function_fixed_part(*function)->code;
	made = vm_function_of(*function);
	program = program_of((struct vm_raw_instance *)(void *)vm_value_as_cell(made->data));
	if (program->module->functions[stub->lazy_state].import != WASM_NONE) {
		type = program->module->functions[stub->lazy_state].type;
		status = wasm_host_call_compile(wasm_signature_shape(program->module, type), program->type_ids[type],
						stub->lazy_state, &model);
	} else {
		status = wasm_function_compile(program->module, stub->lazy_state, program->type_ids, &model);
	}
	if (status != 0) {
		printf("  function %u is not translated: %d\n", (unsigned)stub->lazy_state, status);
		return status;
	}

	/* Counts the instructions of the unit. */
	for (offset = 0U; offset < model.word_count; offset += length) {
		operation = model.words[offset] & 0xFFFFU;
		length = vm_raw_ops[operation].words;
		if (operation == VM_RAW_BR_TABLE)
			length = model.words[offset + 1U] + 3U;
		test_instructions++;
	}

	bad = 0U;
	status = vm_raw_function_fill(test_heap, *function, &model, &bad);
	if (status != 0)
		printf("  function %u is refused at word %u: %d\n", (unsigned)stub->lazy_state, (unsigned)bad, status);
	wasm_compiled_free(&model);
	return status;
}

/*
 * The host's instructions: the memory's growth, the globals of references, the
 * writes of tables and segments, and the calls of the functions imported.
 */
static int
test_operation(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	const struct vm_code *code,
	const uint32_t *words,
	uint64_t *registers)
{
	struct test_instance *own;
	struct program *program;
	struct wasm_table *table;
	struct wasm_table *source;
	const struct wasm_data *data;
	uint64_t pages;
	uint64_t grown;
	uint64_t to;
	uint64_t from;
	uint64_t count;
	int64_t before;
	uint32_t a;
	uint32_t low;
	uint32_t high;
	int status;

	own = (struct test_instance *)(void *)instance;
	a = words[0] >> 16;
	low = words[1] & 0xFFFFU;
	high = words[1] >> 16;

	/* Each of the host's instructions. */
	switch (words[0] & 0xFFFFU) {
	case VM_RAW_MEMORY_GROW:
		break;
	case VM_RAW_GLOBAL_GET_REF:
		registers[a] = own->references[words[1]];
		return 0;
	case VM_RAW_GLOBAL_SET_REF:
		vm_native_write(test_heap, &instance->native, &own->references[words[1]], registers[a]);
		return 0;
	case VM_RAW_TABLE_SET:
		table = wasm_table_of(own->table_values[words[2]]);
		status = wasm_table_set(test_heap, table, (uint32_t)registers[low], registers[high]);
		if (status != 0)
			return test_trap(realm, VM_RAW_TRAP_TABLE);
		return 0;
	case VM_RAW_TABLE_GROW:
		table = wasm_table_of(own->table_values[words[2]]);
		before = wasm_table_grow(test_heap, table, (uint32_t)registers[low], registers[high]);
		registers[a] = (uint32_t)before;
		return 0;
	case VM_RAW_TABLE_FILL:
		table = wasm_table_of(own->table_values[words[2]]);
		status = wasm_table_fill(test_heap, table, (uint32_t)registers[a], (uint32_t)registers[low], registers[high]);
		if (status != 0)
			return test_trap(realm, VM_RAW_TRAP_TABLE);
		return 0;
	case VM_RAW_TABLE_COPY:
		table = wasm_table_of(own->table_values[words[2]]);
		source = wasm_table_of(own->table_values[words[3]]);
		status = wasm_table_copy(test_heap, table, (uint32_t)registers[a], source, (uint32_t)registers[low],
					 (uint32_t)registers[high]);
		if (status != 0)
			return test_trap(realm, VM_RAW_TRAP_TABLE);
		return 0;
	case VM_RAW_TABLE_INIT:
		table = wasm_table_of(own->table_values[words[2]]);
		from = (uint32_t)registers[low];
		count = (uint32_t)registers[high];
		if (from + count > own->item_counts[words[3]])
			return test_trap(realm, VM_RAW_TRAP_TABLE);
		status = wasm_table_init(test_heap, table, (uint32_t)registers[a], &own->items[words[3]][from], (uint32_t)count);
		if (status != 0)
			return test_trap(realm, VM_RAW_TRAP_TABLE);
		return 0;
	case VM_RAW_ELEM_DROP:
		own->item_counts[words[1]] = 0U;
		return 0;
	case VM_RAW_MEMORY_INIT:
		program = program_of(instance);
		data = &program->module->data[words[2]];
		to = (uint32_t)registers[a];
		from = (uint32_t)registers[low];
		count = (uint32_t)registers[high];
		if (from + count > own->data_sizes[words[2]] || to + count > instance->memory->size)
			return test_trap(realm, VM_RAW_TRAP_MEMORY);
		memcpy(instance->memory->bytes + to, program->module->bytes + data->bytes.offset + from, (size_t)count);
		return 0;
	case VM_RAW_DATA_DROP:
		own->data_sizes[words[1]] = 0U;
		return 0;
	case VM_RAW_CALL_HOST:
		return test_call_host(realm, code, words[1], registers);
	default:
		return EINVAL;
	}

	pages = instance->memory->size / VM_RAW_PAGE_BYTES;
	grown = pages + (uint32_t)registers[words[1] & 0xFFFFU];
	if (grown > TEST_PAGES_MAX) {
		registers[words[0] >> 16] = 0xFFFFFFFFU;
		return 0;
	}

	instance->memory->size = grown * VM_RAW_PAGE_BYTES;
	registers[words[0] >> 16] = pages;
	return 0;
}

/*
 * The functions a module of this test imports, by their numbers: 0 subtracts
 * its second i32 from its first; 1 takes a reference and an i64 and gives the
 * i64 plus one and the reference.
 */
static int
test_call_host(
	struct vm_realm *realm,
	const struct vm_code *code,
	uint32_t host,
	uint64_t *registers)
{
	UNUSED_PARAMETER(realm);

	if (host == 0U) {
		registers[0] = (uint32_t)((uint32_t)registers[0] - (uint32_t)registers[1]);
		return 0;
	}

	if (host != 1U || code->raw_numbers == 0U)
		return EINVAL;

	/* The reference stays in the first reference register, which is the result's too. */
	registers[0] = registers[0] + 1U;
	return 0;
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
	vm_visit_values(visitor, instance->references, TEST_GLOBALS);
	vm_visit_values(visitor, instance->table_values, TEST_TABLES);
	vm_visit_values(visitor, &instance->items[0][0], TEST_SEGMENTS * TEST_ITEMS);
}

/* Finds the program of an instance. */
static struct program *
program_of(
	const struct vm_raw_instance *instance)
{
	unsigned index;

	for (index = 0U; index < test_program_count; index++) {
		if (&test_programs[index].instance->raw == instance)
			return &test_programs[index];
	}

	exit(2);
}

/* Makes the program of a module written, with one instance of it, its tables and its segments. */
static struct program *
program_new(
	struct text *text,
	const char *label)
{
	struct program *program;
	struct wasm_module *module;
	struct vm_native *native;
	struct test_instance *instance;
	const struct wasm_elements *elements;
	const struct wasm_table_type *table;
	struct wasm_reader reader;
	struct wasm_error error;
	uint32_t index;
	uint32_t item;
	uint32_t function;
	int status;

	module = text_module(text, label);
	if (module == NULL)
		return NULL;
	if (test_program_count >= TEST_PROGRAMS || module->function_count > TEST_FUNCTIONS || module->global_count > TEST_GLOBALS ||
	    module->table_count > TEST_TABLES || module->element_count > TEST_SEGMENTS || module->data_count > TEST_SEGMENTS)
		exit(2);
	corpus_add(text->module.data, text->module.size);

	program = &test_programs[test_program_count];
	program->module = module;
	program->slot = &test_slots[test_program_count];
	for (index = 0U; index < module->type_count; index++)
		program->type_ids[index] = index;

	native = vm_native_new(test_heap, &test_class, sizeof(struct test_instance));
	if (native == NULL)
		exit(2);
	instance = (struct test_instance *)(void *)native;
	*program->slot = vm_value_cell(native);
	program->instance = instance;
	instance->raw.host = &test_host;
	instance->raw.memory = &test_memory_object;
	instance->raw.functions = instance->functions;
	instance->raw.function_count = module->function_count;
	instance->raw.globals = instance->globals;
	instance->raw.global_count = module->global_count;
	instance->raw.tables = instance->tables;
	instance->raw.table_count = module->table_count;
	instance->raw.element_count = module->element_count;
	instance->raw.data_count = module->data_count;
	for (index = 0U; index < TEST_GLOBALS; index++) {
		instance->values[index] = text->global_values[index];
		instance->globals[index] = &instance->values[index];
		instance->references[index] = VM_VALUE_NULL;
		if (index >= module->global_count)
			continue;
		if (module->globals[index].type == WASM_TYPE_FUNCREF || module->globals[index].type == WASM_TYPE_EXTERNREF)
			instance->globals[index] = NULL;
	}

	test_program_count++;

	/* The tables, of nulls. */
	for (index = 0U; index < module->table_count; index++) {
		table = &module->tables[index];
		status = wasm_table_new(test_heap, table->element, table->limits, VM_VALUE_NULL, &test_stub);
		if (status != 0)
			exit(2);
		vm_native_write(test_heap, &instance->raw.native, &instance->table_values[index], test_stub);
		instance->tables[index] = &wasm_table_of(test_stub)->raw;
	}

	/* The segments of elements, each a list of functions' values, then those that go into a table. */
	for (index = 0U; index < module->element_count; index++) {
		elements = &module->elements[index];
		memset(&reader, 0, sizeof(reader));
		reader.bytes = module->bytes;
		reader.error = &error;
		reader.at = elements->items.offset;
		reader.end = elements->items.offset + elements->items.length;
		for (item = 0U; item < elements->count; item++) {
			status = wasm_read_u32(&reader, &function, "function");
			if (status != 0)
				exit(2);
			if (instance->functions[function] == VM_VALUE_EMPTY) {
				status = test_function(test_realm, &instance->raw, function);
				if (status != 0)
					exit(2);
			}

			vm_native_write(test_heap, &instance->raw.native, &instance->items[index][item], instance->functions[function]);
		}

		instance->item_counts[index] = elements->count;
		if (elements->mode == WASM_SEGMENT_DECLARED)
			instance->item_counts[index] = 0U;
		if (elements->mode != WASM_SEGMENT_ACTIVE)
			continue;

		/* The offset is the one constant of the segment's expression, a byte of i32.const and its number. */
		reader.at = elements->place.offset + 1U;
		reader.end = elements->place.offset + elements->place.length;
		status = wasm_read_u32(&reader, &function, "offset");
		if (status != 0)
			exit(2);
		status = wasm_table_init(test_heap, wasm_table_of(instance->table_values[elements->table]), function,
					 instance->items[index], elements->count);
		if (status != 0)
			exit(2);
		instance->item_counts[index] = 0U;
	}

	/* What is left of each data segment. */
	for (index = 0U; index < module->data_count; index++)
		instance->data_sizes[index] = module->data[index].bytes.length;

	return program;
}

/* Calls a function of a program from C; the references are in test_arguments and test_results. */
static int
program_run(
	struct program *program,
	uint32_t function,
	const uint64_t *arguments,
	uint64_t *results)
{
	struct vm_raw_values taken;
	struct vm_raw_values given;
	uint64_t shape;
	uint32_t task;
	int status;

	if (program->instance->functions[function] == VM_VALUE_EMPTY) {
		status = test_function(test_realm, &program->instance->raw, function);
		if (status != 0)
			return status;
	}

	test_entry = program->instance->functions[function];
	shape = wasm_signature_shape(program->module, program->module->functions[function].type);
	taken.numbers = (uint64_t *)arguments;
	taken.references = test_arguments;
	given.numbers = results;
	given.references = test_results;
	task = vm_heap_task_begin(test_heap);
	(void)task;
	status = vm_raw_call(test_realm, test_entry, shape, taken, given);
	vm_heap_task_end(test_heap);
	if (status == VM_THROWN)
		test_realm->exception = VM_VALUE_UNDEFINED;
	return status;
}

/* Runs a function and compares count number results. */
static void
expect(
	const char *label,
	struct program *program,
	uint32_t function,
	const uint64_t *arguments,
	const uint64_t *expected,
	uint32_t count)
{
	uint64_t results[TEST_VALUES];
	uint32_t index;
	int status;
	int same;

	memset(results, 0xa5, sizeof(results));
	status = program_run(program, function, arguments, results);
	same = 1;
	for (index = 0U; index < count; index++) {
		if (results[index] != expected[index])
			same = 0;
	}

	if (status != 0 || same == 0) {
		printf("  status %d, first result %llu\n", status, (unsigned long long)results[0]);
		same = 0;
	}

	check(label, same);
}

/* Runs a function of up to two number parameters and one result. */
static void
expect_one(
	const char *label,
	struct program *program,
	uint32_t function,
	uint64_t first,
	uint64_t second,
	uint64_t expected)
{
	uint64_t arguments[2];

	if (program == NULL)
		return;

	arguments[0] = first;
	arguments[1] = second;
	expect(label, program, function, arguments, &expected, 1U);
}

/* The number of instructions of a translated function; status gets the translator's answer. */
static uint32_t
unit_length(
	const struct wasm_module *module,
	uint32_t function,
	int *status)
{
	static uint32_t type_ids[TEST_TYPES];
	struct vm_code model;
	uint32_t offset;
	uint32_t operation;
	uint32_t length;
	uint32_t count;

	*status = wasm_function_compile(module, function, type_ids, &model);
	if (*status != 0)
		return 0U;

	count = 0U;
	for (offset = 0U; offset < model.word_count; offset += length) {
		operation = model.words[offset] & 0xFFFFU;
		length = vm_raw_ops[operation].words;
		if (operation == VM_RAW_BR_TABLE)
			length = model.words[offset + 1U] + 3U;
		count++;
	}

	wasm_compiled_free(&model);
	return count;
}

/*
 * Translates a function and checks the unit against an instance that has the
 * module's counts; 0 when the answer is one the translator may give and a
 * unit passes.  answer gets what the translator said.
 */
static int
unit_check(
	const struct wasm_module *module,
	uint32_t function,
	int *answer)
{
	static uint64_t value;
	struct vm_raw_instance instance;
	uint64_t **globals;
	uint32_t *type_ids;
	struct vm_code model;
	uint32_t index;
	uint32_t bad;
	int status;

	type_ids = calloc((size_t)module->type_count + 1U, sizeof(*type_ids));
	globals = calloc((size_t)module->global_count + 1U, sizeof(*globals));
	if (type_ids == NULL || globals == NULL)
		exit(2);
	for (index = 0U; index < module->global_count; index++) {
		if (module->globals[index].type != WASM_TYPE_FUNCREF && module->globals[index].type != WASM_TYPE_EXTERNREF)
			globals[index] = &value;
	}

	memset(&instance, 0, sizeof(instance));
	instance.globals = globals;
	instance.global_count = module->global_count;
	instance.function_count = module->function_count;
	instance.table_count = module->table_count;
	instance.element_count = module->element_count;
	instance.data_count = module->data_count;

	*answer = wasm_function_compile(module, function, type_ids, &model);
	status = 0;
	if (*answer == 0) {
		bad = 0U;
		status = vm_raw_check(&model, &instance, &bad);
		if (status != 0)
			printf("  function %u: refused at word %u of %u\n", (unsigned)function, (unsigned)bad, (unsigned)model.word_count);
		wasm_compiled_free(&model);
	} else if (*answer != E2BIG) {
		printf("  function %u: translator answered %d\n", (unsigned)function, *answer);
		status = *answer;
	}

	free(type_ids);
	free(globals);
	return status;
}

/* Translates every function of a program and checks each unit against its instance's counts. */
static void
check_units(
	const char *label,
	const struct program *program)
{
	uint32_t function;
	int answer;
	int status;
	int passed;

	if (program == NULL)
		return;

	passed = 1;
	for (function = program->module->imported_functions; function < program->module->function_count; function++) {
		status = unit_check(program->module, function, &answer);
		if (status != 0 || answer != 0)
			passed = 0;
	}

	check(label, passed);
}

/* The first example: two locals added need two instructions, and no copy. */
static void
test_add(
	void)
{
	static struct text text;
	struct program *program;
	unsigned lines;

	text_begin(&text);
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_ADD, WASM_OP_END);
	program = program_new(&text, "add");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("add: every unit passes the check", program);
	expect_one("add: 2 + 3", program, 0U, 2U, 3U, 5U);
	expect_one("add: wraps at 32 bits", program, 0U, 0xffffffffU, 2U, 1U);
	/* The dump has its line of counts and then one line for each of the two instructions. */
	lines = dump_lines(program->module, 0U);
	check("add: two instructions", lines == 3U);
}

/* The lines vm_code_dump writes for the unit of a function, which are also printed; 0 when it cannot. */
static unsigned
dump_lines(
	const struct wasm_module *module,
	uint32_t function)
{
	static const uint32_t type_ids[TEST_TYPES];
	struct vm_code model;
	struct wb_buffer out;
	size_t index;
	unsigned lines;
	int status;

	status = wasm_function_compile(module, function, type_ids, &model);
	if (status != 0)
		return 0U;

	wb_buffer_init(&out);
	lines = 0U;
	status = vm_code_dump(&model, &out);
	if (status == 0) {
		for (index = 0U; index < out.length; index++) {
			if (out.data[index] == '\n')
				lines++;
		}

		printf("%.*s", (int)out.length, (const char *)out.data);
	}

	wb_buffer_release(&out);
	wasm_compiled_free(&model);
	return lines;
}

/* A global of each number type read and written. */
static void
test_globals(
	void)
{
	static struct text text;
	struct program *program;

	text_begin(&text);
	text_global(&text, 'i', 1U, 7);
	text_global(&text, 'I', 1U, -3);
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_GLOBAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_ADD, WASM_OP_GLOBAL_SET, 0,
		 WASM_OP_GLOBAL_GET, 0, WASM_OP_END);
	FUNCTION(&text, "", "I", "",
		 WASM_OP_GLOBAL_GET, 1, WASM_OP_I64_CONST, 1, WASM_OP_I64_ADD, WASM_OP_GLOBAL_SET, 1,
		 WASM_OP_GLOBAL_GET, 1, WASM_OP_END);
	program = program_new(&text, "globals");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("globals: every unit passes the check", program);
	expect_one("globals: i32 adds into the global", program, 0U, 5U, 0U, 12U);
	expect_one("globals: the value stays for the next call", program, 0U, 1U, 0U, 13U);
	expect_one("globals: i64", program, 1U, 0U, 0U, (uint64_t)-2);
}

/* Constants, locals, the numbers of every width, select, drop and return. */
static void
test_values(
	void)
{
	static struct text text;
	struct program *program;
	uint64_t arguments[3];
	uint64_t wanted[2];
	uint32_t count;
	int status;

	text_begin(&text);

	/* 0: the old value stays when the local is written after it was read. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 5, WASM_OP_LOCAL_SET, 0, WASM_OP_END);

	/* 1: tee leaves the local, which the next set must not change. p * 2 then the local becomes 9. */
	FUNCTION(&text, "i", "i", "i",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_TEE, 1, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 9,
		 WASM_OP_LOCAL_SET, 1, WASM_OP_I32_ADD, WASM_OP_END);

	/* 2: a local that was never written is zero. */
	FUNCTION(&text, "", "i", "ii",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_ADD, WASM_OP_END);

	/* 3: a constant dropped writes nothing. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 5, WASM_OP_DROP, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 4: select of two locals. */
	FUNCTION(&text, "iii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, WASM_OP_SELECT, WASM_OP_END);

	/* 5: select of two constants. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 11, WASM_OP_I32_CONST, 22, WASM_OP_LOCAL_GET, 0, WASM_OP_SELECT, WASM_OP_END);

	/* 6: f64 1.5 + 2.25. */
	FUNCTION(&text, "", "F", "",
		 WASM_OP_F64_CONST, 0, 0, 0, 0, 0, 0, 0xf8, 0x3f, WASM_OP_F64_CONST, 0, 0, 0, 0, 0, 0, 0x02, 0x40,
		 WASM_OP_F64_ADD, WASM_OP_END);

	/* 7: f32 3.0 * 0.5, its bits read as an i32. */
	FUNCTION(&text, "", "i", "",
		 WASM_OP_F32_CONST, 0, 0, 0x40, 0x40, WASM_OP_F32_CONST, 0, 0, 0, 0x3f,
		 WASM_OP_F32_MUL, WASM_OP_I32_REINTERPRET_F32, WASM_OP_END);

	/* 8: i64 arithmetic with constants past 32 bits: (2^40 + p) * 3. */
	FUNCTION(&text, "I", "I", "",
		 WASM_OP_I64_CONST, 0x80, 0x80, 0x80, 0x80, 0x80, 0x20, WASM_OP_LOCAL_GET, 0, WASM_OP_I64_ADD,
		 WASM_OP_I64_CONST, 3, WASM_OP_I64_MUL, WASM_OP_END);

	/* 9: return in the middle leaves the rest unrun, its two results in order. */
	FUNCTION(&text, "i", "ii", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 3, WASM_OP_RETURN, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_END);

	/* 10: unreachable traps. */
	FUNCTION(&text, "", "", "", WASM_OP_UNREACHABLE, WASM_OP_END);

	/* 11: a division by a local, which traps for zero. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_DIV_U, WASM_OP_END);

	program = program_new(&text, "values");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("values: every unit passes the check", program);
	expect_one("values: the value read before a set stays", program, 0U, 7U, 0U, 7U);
	expect_one("values: tee and a later set", program, 1U, 21U, 0U, 42U);
	expect_one("values: locals begin zero", program, 2U, 0U, 0U, 0U);
	expect_one("values: a dropped constant", program, 3U, 8U, 0U, 8U);
	count = unit_length(program->module, 3U, &status);
	check("values: a dropped constant writes nothing", status == 0 && count == 1U);
	count = unit_length(program->module, 4U, &status);
	check("values: select of two locals needs no copy", status == 0 && count == 2U);

	/* The select of two locals takes by its condition. */
	arguments[0] = 4U;
	arguments[1] = 5U;
	arguments[2] = 1U;
	wanted[0] = 4U;
	expect("values: select takes the first", program, 4U, arguments, wanted, 1U);
	arguments[2] = 0U;
	wanted[0] = 5U;
	expect("values: select takes the second", program, 4U, arguments, wanted, 1U);

	expect_one("values: select of constants, true", program, 5U, 1U, 0U, 11U);
	expect_one("values: select of constants, false", program, 5U, 0U, 0U, 22U);
	expect_one("values: f64 add", program, 6U, 0U, 0U, 0x400e000000000000ULL);
	expect_one("values: f32 multiply and reinterpret", program, 7U, 0U, 0U, 0x3fc00000U);
	expect_one("values: i64 past 32 bits", program, 8U, 1U, 0U, 3298534883331ULL);

	/* A return in the middle, and the trap of unreachable. */
	arguments[0] = 6U;
	wanted[0] = 6U;
	wanted[1] = 3U;
	expect("values: return in the middle", program, 9U, arguments, wanted, 2U);
	test_last_trap = -1;
	status = program_run(program, 10U, arguments, wanted);
	check("values: unreachable traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_UNREACHABLE);

	expect_one("values: a division", program, 11U, 100U, 7U, 14U);

	/* A division by zero traps. */
	arguments[0] = 1U;
	arguments[1] = 0U;
	status = program_run(program, 11U, arguments, wanted);
	check("values: a division by zero traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_DIVIDE);
}

/* Blocks, loops, ifs and branches, with the values they carry. */
static void
test_control(
	void)
{
	static struct text text;
	struct program *program;
	uint64_t arguments[2];
	uint64_t wanted[3];
	uint32_t count;
	int status;

	text_begin(&text);
	(void)text_type(&text, "i", "ii");
	(void)text_type(&text, "i", "i");

	/* 0: factorial with a loop: acc = 1; while (n != 0) { acc *= n; n -= 1 }. */
	FUNCTION(&text, "I", "I", "I",
		 WASM_OP_I64_CONST, 1, WASM_OP_LOCAL_SET, 1,
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOOP, 0x40,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I64_EQZ, WASM_OP_BR_IF, 1,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_I64_MUL, WASM_OP_LOCAL_SET, 1,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I64_CONST, 1, WASM_OP_I64_SUB, WASM_OP_LOCAL_SET, 0,
		 WASM_OP_BR, 0,
		 WASM_OP_END, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_END);

	/* 1: the greatest common divisor: the old b is on the stack while b is written. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOOP, 0x40,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_I32_EQZ, WASM_OP_BR_IF, 1,
		 WASM_OP_LOCAL_GET, 1,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_REM_U, WASM_OP_LOCAL_SET, 1,
		 WASM_OP_LOCAL_SET, 0,
		 WASM_OP_BR, 0,
		 WASM_OP_END, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 2: the primes below n, by trial division; a block gives 1 for a prime. */
	FUNCTION(&text, "i", "i", "iii",
		 WASM_OP_I32_CONST, 2, WASM_OP_LOCAL_SET, 1,
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOOP, 0x40,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_GE_U, WASM_OP_BR_IF, 1,
		 WASM_OP_I32_CONST, 2, WASM_OP_LOCAL_SET, 3,
		 WASM_OP_BLOCK, 0x7f, WASM_OP_LOOP, 0x7f,
		 WASM_OP_LOCAL_GET, 3, WASM_OP_LOCAL_GET, 3, WASM_OP_I32_MUL, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_GT_U,
		 WASM_OP_IF, 0x40, WASM_OP_I32_CONST, 1, WASM_OP_BR, 2, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 3, WASM_OP_I32_REM_U, WASM_OP_I32_EQZ,
		 WASM_OP_IF, 0x40, WASM_OP_I32_CONST, 0, WASM_OP_BR, 2, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 3, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_LOCAL_SET, 3,
		 WASM_OP_BR, 0,
		 WASM_OP_END, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 2, WASM_OP_I32_ADD, WASM_OP_LOCAL_SET, 2,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_LOCAL_SET, 1,
		 WASM_OP_BR, 0,
		 WASM_OP_END, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 2, WASM_OP_END);

	/* 3: br_table out of three blocks with values below each: copies differ by target. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 0xe8, 0x07,
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 0xc8, 0x01,
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 30,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_BR_TABLE, 3, 0, 1, 2, 2,
		 WASM_OP_END, WASM_OP_I32_ADD,
		 WASM_OP_END, WASM_OP_I32_ADD,
		 WASM_OP_END, WASM_OP_END);

	/* 4: br_table with nothing below, the targets named more than once. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_BLOCK, 0x7f, WASM_OP_BLOCK, 0x7f,
		 WASM_OP_I32_CONST, 0xe4, 0x00, WASM_OP_LOCAL_GET, 0, WASM_OP_BR_TABLE, 4, 0, 1, 2, 0, 2,
		 WASM_OP_END, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_END, WASM_OP_I32_CONST, 10, WASM_OP_I32_ADD,
		 WASM_OP_END, WASM_OP_END);

	/* 5: a loop that takes and gives its sum: 1 + ... + n. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 0,
		 WASM_OP_LOOP, 1,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_ADD,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_SUB, WASM_OP_LOCAL_TEE, 0,
		 WASM_OP_BR_IF, 0,
		 WASM_OP_END, WASM_OP_END);

	/* 6: a block and a function of several values. */
	FUNCTION(&text, "i", "iii", "",
		 WASM_OP_LOCAL_GET, 0,
		 WASM_OP_BLOCK, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_END,
		 WASM_OP_I32_CONST, 7, WASM_OP_END);

	/* 7: br_if with a value below: 42 when taken, 7 + 42 when not. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 7, WASM_OP_I32_CONST, 42,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_BR_IF, 0, WASM_OP_I32_ADD, WASM_OP_END, WASM_OP_END);

	/* 8: br_if carrying a local past a constant. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 1, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0,
		 WASM_OP_BR_IF, 0, WASM_OP_DROP, WASM_OP_DROP, WASM_OP_I32_CONST, 5, WASM_OP_END, WASM_OP_END);

	/* 9: br_if to the function is a return. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_BR_IF, 0, WASM_OP_DROP,
		 WASM_OP_I32_CONST, 0xcd, 0x00, WASM_OP_END);

	/* 10: br_table to the function and to a block. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 9, WASM_OP_LOCAL_GET, 0, WASM_OP_BR_TABLE, 2, 0, 1, 1,
		 WASM_OP_END, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_END);

	/* 11: if with both arms, taking a value: x + 1 or x * 2. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0,
		 WASM_OP_IF, 1, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_ELSE, WASM_OP_I32_CONST, 2, WASM_OP_I32_MUL, WASM_OP_END, WASM_OP_END);

	/* 12: if with no else, which gives what it takes. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0,
		 WASM_OP_IF, 1, WASM_OP_I32_CONST, 10, WASM_OP_I32_ADD, WASM_OP_END, WASM_OP_END);

	/* 13: a local read before an if that writes it in one arm. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0,
		 WASM_OP_IF, 0x40, WASM_OP_I32_CONST, 0xe4, 0x00, WASM_OP_LOCAL_SET, 1, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_I32_ADD, WASM_OP_END);

	/* 14: a local read before a block whose br_if skips its write. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 1,
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOCAL_GET, 0, WASM_OP_BR_IF, 0,
		 WASM_OP_I32_CONST, 0xe4, 0x00, WASM_OP_LOCAL_SET, 1, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_I32_ADD, WASM_OP_END);

	/* 15: blocks, a loop and an unreachable after a br are not translated. */
	FUNCTION(&text, "", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 4, WASM_OP_BR, 0,
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOOP, 0x40, WASM_OP_I32_CONST, 1, WASM_OP_DROP, WASM_OP_BR, 0,
		 WASM_OP_END, WASM_OP_END, WASM_OP_UNREACHABLE, WASM_OP_END, WASM_OP_END);

	/* 16: an unreachable where the results are due. */
	FUNCTION(&text, "", "ii", "", WASM_OP_UNREACHABLE, WASM_OP_END);

	/* 17: both arms leave: the end of the if is reached from neither. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_IF, 0x40, WASM_OP_I32_CONST, 1, WASM_OP_RETURN,
		 WASM_OP_ELSE, WASM_OP_I32_CONST, 2, WASM_OP_RETURN, WASM_OP_END,
		 WASM_OP_UNREACHABLE, WASM_OP_END);

	program = program_new(&text, "control");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("control: every unit passes the check", program);
	expect_one("control: factorial of 0", program, 0U, 0U, 0U, 1U);
	expect_one("control: factorial of 20", program, 0U, 20U, 0U, 2432902008176640000ULL);
	expect_one("control: gcd of 1071 and 462", program, 1U, 1071U, 462U, 21U);
	expect_one("control: gcd of 17 and 5", program, 1U, 17U, 5U, 1U);
	expect_one("control: gcd of 0 and 9", program, 1U, 0U, 9U, 9U);
	expect_one("control: gcd of 9 and 0", program, 1U, 9U, 0U, 9U);
	expect_one("control: primes below 2", program, 2U, 2U, 0U, 0U);
	expect_one("control: primes below 100", program, 2U, 100U, 0U, 25U);
	expect_one("control: primes below 1000", program, 2U, 1000U, 0U, 168U);
	expect_one("control: br_table to the inner block", program, 3U, 0U, 0U, 1230U);
	expect_one("control: br_table to the middle block", program, 3U, 1U, 0U, 1030U);
	expect_one("control: br_table to the outer block", program, 3U, 2U, 0U, 30U);
	expect_one("control: br_table's default", program, 3U, 99U, 0U, 30U);
	expect_one("control: br_table in place, 0", program, 4U, 0U, 0U, 111U);
	expect_one("control: br_table in place, 1", program, 4U, 1U, 0U, 110U);
	expect_one("control: br_table in place, 2", program, 4U, 2U, 0U, 100U);
	expect_one("control: br_table in place, 3", program, 4U, 3U, 0U, 111U);
	expect_one("control: br_table in place, default", program, 4U, 4U, 0U, 100U);
	expect_one("control: a loop with a value", program, 5U, 10U, 0U, 55U);
	if (program != NULL) {
		arguments[0] = 5U;
		wanted[0] = 5U;
		wanted[1] = 6U;
		wanted[2] = 7U;
		expect("control: a block and a function of several values", program, 6U, arguments, wanted, 3U);
	}

	expect_one("control: br_if taken", program, 7U, 1U, 0U, 42U);
	expect_one("control: br_if not taken", program, 7U, 0U, 0U, 49U);
	expect_one("control: br_if carrying a local", program, 8U, 1U, 33U, 33U);
	expect_one("control: br_if not carrying", program, 8U, 0U, 33U, 5U);
	expect_one("control: br_if returns", program, 9U, 1U, 8U, 8U);
	expect_one("control: br_if goes on", program, 9U, 0U, 8U, 77U);
	expect_one("control: br_table to a block", program, 10U, 0U, 0U, 10U);
	expect_one("control: br_table to the function", program, 10U, 1U, 0U, 9U);
	expect_one("control: br_table's default to the function", program, 10U, 5U, 0U, 9U);
	expect_one("control: if, the first arm", program, 11U, 1U, 20U, 21U);
	expect_one("control: if, the other arm", program, 11U, 0U, 20U, 40U);
	expect_one("control: if without else, true", program, 12U, 1U, 20U, 30U);
	expect_one("control: if without else, false", program, 12U, 0U, 20U, 20U);
	expect_one("control: an arm writes the local", program, 13U, 1U, 3U, 103U);
	expect_one("control: the local is not written", program, 13U, 0U, 3U, 6U);
	expect_one("control: br_if skips the write", program, 14U, 1U, 3U, 6U);
	expect_one("control: the write is not skipped", program, 14U, 0U, 3U, 103U);
	expect_one("control: code after a br", program, 15U, 0U, 0U, 4U);
	count = unit_length(program->module, 15U, &status);
	check("control: code after a br is not written", status == 0 && count == 3U);
	status = program_run(program, 16U, arguments, wanted);
	check("control: an unreachable where results are due", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_UNREACHABLE);
	expect_one("control: the first arm returns", program, 17U, 1U, 0U, 1U);
	expect_one("control: the other arm returns", program, 17U, 0U, 0U, 2U);
}

/* Calls: recursion, several results, values below a call, and a stack that runs out. */
static void
test_calls(
	void)
{
	static struct text text;
	struct program *program;
	uint64_t arguments[2];
	uint64_t wanted[3];
	int status;

	text_begin(&text);
	(void)text_type(&text, "i", "i");

	/* 0: factorial by recursion: n == 0 ? 1 : n * f(n - 1). */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_EQZ,
		 WASM_OP_IF, 0x7f, WASM_OP_I32_CONST, 1,
		 WASM_OP_ELSE, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_SUB,
		 WASM_OP_CALL, 0, WASM_OP_I32_MUL, WASM_OP_END, WASM_OP_END);

	/* 1: the sum 0 + ... + n by recursion, which a deep n runs out of stack. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_EQZ,
		 WASM_OP_IF, 0x7f, WASM_OP_I32_CONST, 0,
		 WASM_OP_ELSE, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_SUB,
		 WASM_OP_CALL, 1, WASM_OP_I32_ADD, WASM_OP_END, WASM_OP_END);

	/* 2: swaps its two parameters. */
	FUNCTION(&text, "ii", "ii", "", WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 3: calls the swap, then subtracts: b - a. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_CALL, 2, WASM_OP_I32_SUB, WASM_OP_END);

	/* 4: three results and no arguments. */
	FUNCTION(&text, "", "iii", "", WASM_OP_I32_CONST, 1, WASM_OP_I32_CONST, 2, WASM_OP_I32_CONST, 3, WASM_OP_END);

	/* 5: a local below a call keeps its value: a + (1 - (2 + 3)), which is a - 4. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_CALL, 4, WASM_OP_I32_ADD, WASM_OP_I32_SUB, WASM_OP_I32_ADD,
		 WASM_OP_END);

	/* 6: two numbers to give as 64 bits, one of them a constant. */
	FUNCTION(&text, "II", "I", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I64_SUB, WASM_OP_END);

	/* 7: calls it with a constant first. */
	FUNCTION(&text, "I", "I", "",
		 WASM_OP_I64_CONST, 0x80, 0x80, 0x80, 0x80, 0x80, 0x20, WASM_OP_LOCAL_GET, 0, WASM_OP_CALL, 6,
		 WASM_OP_END);

	program = program_new(&text, "calls");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("calls: every unit passes the check", program);
	expect_one("calls: factorial of 10", program, 0U, 10U, 0U, 3628800U);
	expect_one("calls: sum to 10000, deep", program, 1U, 10000U, 0U, 50005000U);
	arguments[0] = 1000000U;
	status = program_run(program, 1U, arguments, wanted);
	check("calls: a stack that runs out is thrown", status == VM_THROWN);
	expect_one("calls: several results of a call", program, 3U, 10U, 3U, (uint64_t)(uint32_t)-7);
	arguments[0] = 5U;
	wanted[0] = 1U;
	wanted[1] = 2U;
	wanted[2] = 3U;
	expect("calls: no arguments, three results", program, 4U, arguments, wanted, 3U);
	expect_one("calls: values below a call stay", program, 5U, 100U, 0U, 96U);
	expect_one("calls: a constant argument of 64 bits", program, 7U, 1U, 0U, 1099511627775ULL);
}

/* The memory: loads and stores of every width, their offsets, traps and growth. */
static void
test_memory_case(
	void)
{
	static struct text text;
	struct program *program;
	uint64_t arguments[2];
	uint64_t result;
	int status;

	test_memory_object.size = VM_RAW_PAGE_BYTES;
	memset(test_memory, 0, sizeof(test_memory));
	text_begin(&text);
	text.memory_pages = 1U;

	/* 0: stores an i32 and reads one of its bytes. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_STORE, 2, 0,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_LOAD8_U, 0, 1, WASM_OP_END);

	/* 1: 16 bits, read back with their sign. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_STORE16, 1, 0,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_LOAD16_S, 1, 0, WASM_OP_END);

	/* 2: 64 bits through a constant address and an offset. */
	FUNCTION(&text, "I", "I", "",
		 WASM_OP_I32_CONST, 16, WASM_OP_LOCAL_GET, 0, WASM_OP_I64_STORE, 3, 8,
		 WASM_OP_I32_CONST, 24, WASM_OP_I64_LOAD, 3, 0, WASM_OP_END);

	/* 3: an f64 constant stored, its high word read. */
	FUNCTION(&text, "", "i", "",
		 WASM_OP_I32_CONST, 32, WASM_OP_F64_CONST, 0, 0, 0, 0, 0, 0, 0xf8, 0x3f, WASM_OP_F64_STORE, 3, 0,
		 WASM_OP_I32_CONST, 36, WASM_OP_I32_LOAD, 2, 0, WASM_OP_END);

	/* 4: a load at the address given. */
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_I32_LOAD, 2, 0, WASM_OP_END);

	/* 5: the size in pages. */
	FUNCTION(&text, "", "i", "", WASM_OP_MEMORY_SIZE, 0, WASM_OP_END);

	/* 6: grows by the pages given. */
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_MEMORY_GROW, 0, WASM_OP_END);

	/* 7: a store past a local that was written after it was read. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 40, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_STORE, 2, 0,
		 WASM_OP_I32_CONST, 40, WASM_OP_I32_LOAD, 2, 0, WASM_OP_I32_ADD, WASM_OP_END);

	program = program_new(&text, "memory");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("memory: every unit passes the check", program);
	expect_one("memory: a byte of a stored i32", program, 0U, 100U, 0x11223344U, 0x33U);
	expect_one("memory: 16 bits with their sign", program, 1U, 200U, 0xffffU, 0xffffffffU);
	expect_one("memory: 64 bits", program, 2U, 0x0123456789abcdefULL, 0U, 0x0123456789abcdefULL);
	expect_one("memory: an f64 constant", program, 3U, 0U, 0U, 0x3ff80000U);
	expect_one("memory: size", program, 5U, 0U, 0U, 1U);
	arguments[0] = VM_RAW_PAGE_BYTES;
	status = program_run(program, 4U, arguments, &result);
	check("memory: out of bounds traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_MEMORY);
	expect_one("memory: grow gives the old size", program, 6U, 1U, 0U, 1U);
	expect_one("memory: size after growing", program, 5U, 0U, 0U, 2U);
	expect_one("memory: the address past the first page is inside now", program, 4U, VM_RAW_PAGE_BYTES, 0U, 0U);
	expect_one("memory: growing too far gives -1", program, 6U, 100U, 0U, 0xffffffffU);
	expect_one("memory: a value kept across a store", program, 7U, 6U, 0U, 12U);
	test_memory_object.size = VM_RAW_PAGE_BYTES;
}

/* References as parameters, locals and results, among numbers. */
static void
test_references(
	void)
{
	static struct text text;
	struct program *program;
	uint64_t arguments[2];
	uint64_t results[2];
	uint32_t count;
	int status;

	text_begin(&text);
	(void)text_type(&text, "x", "x");

	/* 0: (externref, i32, externref) -> (externref, i32, externref): the references swapped. */
	FUNCTION(&text, "xix", "xix", "", WASM_OP_LOCAL_GET, 2, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 1: calls it, passing through locals. */
	FUNCTION(&text, "xix", "xix", "xx",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_SET, 3, WASM_OP_LOCAL_GET, 2, WASM_OP_LOCAL_TEE, 4,
		 WASM_OP_DROP, WASM_OP_LOCAL_GET, 3, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 4, WASM_OP_CALL, 0,
		 WASM_OP_END);

	/* 2: a local of references that was never written is null. */
	FUNCTION(&text, "", "x", "x", WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 3: a block's result is a reference carried by br_if past a number below it. */
	FUNCTION(&text, "xxi", "x", "",
		 WASM_OP_BLOCK, 0x6f, WASM_OP_I32_CONST, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 2,
		 WASM_OP_BR_IF, 0, WASM_OP_DROP, WASM_OP_DROP, WASM_OP_LOCAL_GET, 1, WASM_OP_END, WASM_OP_END);

	/* 4: a loop and an if carry a reference and a number: the reference of x after n turns. */
	FUNCTION(&text, "xi", "x", "",
		 WASM_OP_LOCAL_GET, 0,
		 WASM_OP_LOOP, 0,
		 WASM_OP_LOCAL_GET, 1,
		 WASM_OP_IF, 0,
		 WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 1, WASM_OP_I32_SUB, WASM_OP_LOCAL_SET, 1,
		 WASM_OP_BR, 1,
		 WASM_OP_END,
		 WASM_OP_END, WASM_OP_END);

	/* 5: the reference local is read before it is set. */
	FUNCTION(&text, "xx", "xx", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 6: a number result beside references of locals. */
	FUNCTION(&text, "xi", "i", "x",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_SET, 2, WASM_OP_LOCAL_GET, 1, WASM_OP_END);

	/* 7: a select of references. */
	FUNCTION(&text, "xxi", "x", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, WASM_OP_SELECT_TYPED, 1, 0x6f,
		 WASM_OP_END);

	program = program_new(&text, "references");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("references: every unit passes the check", program);

	test_arguments[0] = VM_VALUE_TRUE;
	test_arguments[1] = VM_VALUE_FALSE;
	arguments[0] = 1U;
	status = program_run(program, 7U, arguments, results);
	check("references: a select takes the first", status == 0 && test_results[0] == VM_VALUE_TRUE);
	arguments[0] = 0U;
	status = program_run(program, 7U, arguments, results);
	check("references: a select takes the second", status == 0 && test_results[0] == VM_VALUE_FALSE);
	arguments[0] = 5U;
	status = program_run(program, 0U, arguments, results);
	check("references: swapped", status == 0 && results[0] == 5U && test_results[0] == VM_VALUE_FALSE && test_results[1] == VM_VALUE_TRUE);
	status = program_run(program, 1U, arguments, results);
	check("references: swapped by a call", status == 0 && results[0] == 5U && test_results[0] == VM_VALUE_FALSE && test_results[1] == VM_VALUE_TRUE);
	status = program_run(program, 2U, arguments, results);
	check("references: a local begins null", status == 0 && test_results[0] == VM_VALUE_NULL);
	arguments[0] = 1U;
	status = program_run(program, 3U, arguments, results);
	check("references: br_if taken", status == 0 && test_results[0] == VM_VALUE_TRUE);
	arguments[0] = 0U;
	status = program_run(program, 3U, arguments, results);
	check("references: br_if not taken", status == 0 && test_results[0] == VM_VALUE_FALSE);
	arguments[0] = 5U;
	status = program_run(program, 4U, arguments, results);
	check("references: a loop carries it", status == 0 && test_results[0] == VM_VALUE_TRUE);
	status = program_run(program, 5U, arguments, results);
	check("references: read before a set", status == 0 && test_results[0] == VM_VALUE_TRUE && test_results[1] == VM_VALUE_FALSE);
	arguments[0] = 9U;
	status = program_run(program, 6U, arguments, results);
	check("references: a number result", status == 0 && results[0] == 9U);
	count = unit_length(program->module, 2U, &status);
	check("references: a single local result is returned from it", status == 0 && count == 1U);
}

/* Calls through a table: each kind of value, the index from each place, the traps, a second table and a function imported. */
static void
test_indirect(
	void)
{
	static const uint8_t in_table[] = {2, 3, 0, 4, 5, 1};
	static const uint8_t in_second[] = {3};
	static struct text text;
	struct program *program;
	uint64_t arguments[2];
	uint64_t results[2];
	int status;

	text_begin(&text);
	text_import(&text, "ii", "i");
	text_import(&text, "xI", "Ix");
	(void)text_type(&text, "i", "i");
	(void)text_type(&text, "xix", "xix");
	text_table(&text, 'r', 8U, 0U);
	text_table(&text, 'r', 2U, 0U);
	text_elements(&text, 0U, 0U, 0U, in_table, 6U);
	text_elements(&text, 2U, 1U, 1U, in_second, 1U);

	/* 2 and 3: add and multiply; 4: of another type; 5: swaps its references. */
	FUNCTION(&text, "ii", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_ADD, WASM_OP_END);
	FUNCTION(&text, "ii", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_MUL, WASM_OP_END);
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_END);
	FUNCTION(&text, "xix", "xix", "", WASM_OP_LOCAL_GET, 2, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 6: the index from a local. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 10, WASM_OP_I32_CONST, 3, WASM_OP_LOCAL_GET, 0, WASM_OP_CALL_INDIRECT, 0, 0, WASM_OP_END);

	/* 7: the index a constant. */
	FUNCTION(&text, "", "i", "",
		 WASM_OP_I32_CONST, 10, WASM_OP_I32_CONST, 3, WASM_OP_I32_CONST, 1, WASM_OP_CALL_INDIRECT, 0, 0, WASM_OP_END);

	/* 8: the index computed, above the arguments. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 10, WASM_OP_I32_CONST, 3, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_CALL_INDIRECT, 0, 0, WASM_OP_END);

	/* 9: arguments from a local, with a value below the call. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 0xe4, 0x00, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 0,
		 WASM_OP_CALL_INDIRECT, 0, 0, WASM_OP_I32_ADD, WASM_OP_END);

	/* 10: the second table. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 10, WASM_OP_I32_CONST, 3, WASM_OP_LOCAL_GET, 0, WASM_OP_CALL_INDIRECT, 0, 1, WASM_OP_END);

	/* 11: references among numbers, the index a local. */
	FUNCTION(&text, "xixi", "xix", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, WASM_OP_LOCAL_GET, 3,
		 WASM_OP_CALL_INDIRECT, 3, 0, WASM_OP_END);

	/* 12: references among numbers, the index a constant. */
	FUNCTION(&text, "xi", "xix", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 4,
		 WASM_OP_CALL_INDIRECT, 3, 0, WASM_OP_END);

	/* 13: the imported function with a reference, through the table; 14: called straight. */
	FUNCTION(&text, "xI", "Ix", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 5, WASM_OP_CALL_INDIRECT, 1, 0, WASM_OP_END);
	FUNCTION(&text, "xI", "Ix", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_CALL, 1, WASM_OP_END);

	/* 15: the imported function of numbers, called straight. */
	FUNCTION(&text, "ii", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_CALL, 0, WASM_OP_END);

	program = program_new(&text, "indirect");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("indirect: every unit passes the check", program);
	expect_one("indirect: the first item", program, 6U, 0U, 0U, 13U);
	expect_one("indirect: another item", program, 6U, 1U, 0U, 30U);
	expect_one("indirect: an imported function through the table", program, 6U, 2U, 0U, 7U);
	arguments[0] = 3U;
	status = program_run(program, 6U, arguments, results);
	check("indirect: a function of another type traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_SIGNATURE);
	arguments[0] = 6U;
	status = program_run(program, 6U, arguments, results);
	check("indirect: a null item traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_NULL);
	arguments[0] = 8U;
	status = program_run(program, 6U, arguments, results);
	check("indirect: an index past the table traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_TABLE);
	expect_one("indirect: a constant index", program, 7U, 0U, 0U, 30U);
	expect_one("indirect: a computed index", program, 8U, 0U, 0U, 30U);
	expect_one("indirect: a computed index, imported", program, 8U, 1U, 0U, 7U);
	expect_one("indirect: a value below the call", program, 9U, 5U, 0U, 110U);
	expect_one("indirect: the second table", program, 10U, 1U, 0U, 30U);
	arguments[0] = 0U;
	status = program_run(program, 10U, arguments, results);
	check("indirect: the second table's null", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_NULL);

	/* The references are swapped and the number passes between them. */
	test_arguments[0] = VM_VALUE_TRUE;
	test_arguments[1] = VM_VALUE_FALSE;
	arguments[0] = 9U;
	arguments[1] = 4U;
	status = program_run(program, 11U, arguments, results);
	check("indirect: references and numbers", status == 0 && results[0] == 9U &&
	      test_results[0] == VM_VALUE_FALSE && test_results[1] == VM_VALUE_TRUE);
	arguments[0] = 7U;
	status = program_run(program, 12U, arguments, results);
	check("indirect: references and a constant index", status == 0 && results[0] == 7U &&
	      test_results[0] == VM_VALUE_TRUE && test_results[1] == VM_VALUE_TRUE);
	arguments[0] = 41U;
	status = program_run(program, 13U, arguments, results);
	check("indirect: the imported function with a reference", status == 0 && results[0] == 42U && test_results[0] == VM_VALUE_TRUE);
	test_arguments[0] = VM_VALUE_FALSE;
	status = program_run(program, 14U, arguments, results);
	check("indirect: the imported function called straight", status == 0 && results[0] == 42U && test_results[0] == VM_VALUE_FALSE);
	expect_one("indirect: the imported function of numbers", program, 15U, 10U, 3U, 7U);
}

/* The table instructions and elem.drop, with the values they take apart from one another. */
static void
test_tables(
	void)
{
	static const uint8_t passive[] = {0, 1};
	static const uint8_t declared[] = {0, 1, 2};
	static struct text text;
	struct program *program;
	uint64_t arguments[3];
	uint64_t results[1];
	int status;

	text_begin(&text);
	(void)text_type(&text, "", "i");
	text_table(&text, 'r', 3U, 8U);
	text_table(&text, 'x', 2U, 0U);
	text_elements(&text, 1U, 0U, 0U, passive, 2U);
	text_elements(&text, 3U, 0U, 0U, declared, 3U);

	/* 0 to 2: the functions the items are. */
	FUNCTION(&text, "", "i", "", WASM_OP_I32_CONST, 10, WASM_OP_END);
	FUNCTION(&text, "", "i", "", WASM_OP_I32_CONST, 20, WASM_OP_END);
	FUNCTION(&text, "", "i", "", WASM_OP_I32_CONST, 30, WASM_OP_END);

	/* 3: calls item i; 4: table.init; 5: table.size; 6: table.grow. */
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_CALL_INDIRECT, 0, 0, WASM_OP_END);
	FUNCTION(&text, "iii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, 0xfc, 0x0c, 0, 0, WASM_OP_END);
	FUNCTION(&text, "", "i", "", 0xfc, 0x10, 0, WASM_OP_END);
	FUNCTION(&text, "i", "i", "", WASM_OP_REF_FUNC, 2, WASM_OP_LOCAL_GET, 0, 0xfc, 0x0f, 0, WASM_OP_END);

	/* 7: table.fill; 8: table.copy; 9: table.set. */
	FUNCTION(&text, "ii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_REF_FUNC, 1, WASM_OP_LOCAL_GET, 1, 0xfc, 0x11, 0, WASM_OP_END);
	FUNCTION(&text, "iii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, 0xfc, 0x0e, 0, 0, WASM_OP_END);
	FUNCTION(&text, "i", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_REF_FUNC, 2, WASM_OP_TABLE_SET, 0, WASM_OP_END);

	/* 10: whether item i is null; 11: elem.drop. */
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_TABLE_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);
	FUNCTION(&text, "", "", "", 0xfc, 0x0d, 0, WASM_OP_END);

	/* 12: sets an item of the external references; 13: gets one; 14: grows them; 15: their count. */
	FUNCTION(&text, "ix", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_TABLE_SET, 1, WASM_OP_END);
	FUNCTION(&text, "i", "x", "", WASM_OP_LOCAL_GET, 0, WASM_OP_TABLE_GET, 1, WASM_OP_END);
	FUNCTION(&text, "xi", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, 0xfc, 0x0f, 1, WASM_OP_END);
	FUNCTION(&text, "", "i", "", 0xfc, 0x10, 1, WASM_OP_END);

	program = program_new(&text, "tables");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("tables: every unit passes the check", program);
	expect_one("tables: an item begins null", program, 10U, 0U, 0U, 1U);
	expect_one("tables: the size", program, 5U, 0U, 0U, 3U);

	/* table.init writes the passive segment's two functions. */
	arguments[0] = 0U;
	arguments[1] = 0U;
	arguments[2] = 2U;
	status = program_run(program, 4U, arguments, results);
	check("tables: init", status == 0);
	expect_one("tables: the first function of the segment", program, 3U, 0U, 0U, 10U);
	expect_one("tables: the second", program, 3U, 1U, 0U, 20U);
	expect_one("tables: the item past them stays null", program, 10U, 2U, 0U, 1U);
	arguments[0] = 2U;
	status = program_run(program, 9U, arguments, results);
	check("tables: set", status == 0);
	expect_one("tables: the item set", program, 3U, 2U, 0U, 30U);
	expect_one("tables: grow gives the old size", program, 6U, 1U, 0U, 3U);
	expect_one("tables: the size after growing", program, 5U, 0U, 0U, 4U);
	expect_one("tables: the item grown", program, 3U, 3U, 0U, 30U);

	/* table.fill writes the second function into the first two items. */
	arguments[0] = 0U;
	arguments[1] = 2U;
	status = program_run(program, 7U, arguments, results);
	check("tables: fill", status == 0);
	expect_one("tables: filled, the first", program, 3U, 0U, 0U, 20U);
	expect_one("tables: filled, the second", program, 3U, 1U, 0U, 20U);
	expect_one("tables: not filled", program, 3U, 2U, 0U, 30U);

	/* table.copy moves items 2 and 3 over items 1 and 2. */
	arguments[0] = 1U;
	arguments[1] = 2U;
	arguments[2] = 2U;
	status = program_run(program, 8U, arguments, results);
	check("tables: copy", status == 0);
	expect_one("tables: copied, the source read first", program, 3U, 1U, 0U, 30U);
	expect_one("tables: copied, the second", program, 3U, 2U, 0U, 30U);
	expect_one("tables: the item before the copy", program, 3U, 0U, 0U, 20U);

	/* A run past the end traps and writes nothing. */
	arguments[0] = 3U;
	arguments[1] = 0U;
	arguments[2] = 2U;
	status = program_run(program, 4U, arguments, results);
	check("tables: init past the end traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_TABLE);
	expect_one("tables: nothing was written", program, 3U, 3U, 0U, 30U);
	expect_one("tables: grow past the maximum gives -1", program, 6U, 100U, 0U, 0xffffffffU);
	expect_one("tables: the size stays", program, 5U, 0U, 0U, 4U);
	status = program_run(program, 11U, arguments, results);
	check("tables: drop", status == 0);
	arguments[0] = 0U;
	arguments[1] = 0U;
	arguments[2] = 1U;
	status = program_run(program, 4U, arguments, results);
	check("tables: init of a dropped segment traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_TABLE);
	arguments[0] = 4U;
	arguments[2] = 0U;
	status = program_run(program, 4U, arguments, results);
	check("tables: init of nothing at the end", status == 0);

	/* The external references. */
	test_arguments[0] = VM_VALUE_TRUE;
	arguments[0] = 1U;
	status = program_run(program, 12U, arguments, results);
	check("tables: an external reference set", status == 0);
	status = program_run(program, 13U, arguments, results);
	check("tables: and got", status == 0 && test_results[0] == VM_VALUE_TRUE);
	arguments[0] = 0U;
	status = program_run(program, 13U, arguments, results);
	check("tables: another stays null", status == 0 && test_results[0] == VM_VALUE_NULL);
	arguments[0] = 2U;
	status = program_run(program, 13U, arguments, results);
	check("tables: get past the end traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_TABLE);
	test_arguments[0] = VM_VALUE_FALSE;
	arguments[0] = 3U;
	status = program_run(program, 14U, arguments, results);
	check("tables: grow by a reference", status == 0 && results[0] == 2U);
	expect_one("tables: the grown count", program, 15U, 0U, 0U, 5U);
	arguments[0] = 4U;
	status = program_run(program, 13U, arguments, results);
	check("tables: the grown item", status == 0 && test_results[0] == VM_VALUE_FALSE);
}

/* The memory's bulk instructions and data.drop. */
static void
test_bulk(
	void)
{
	static struct text text;
	struct program *program;
	uint64_t arguments[3];
	uint64_t results[1];
	int status;

	test_memory_object.size = VM_RAW_PAGE_BYTES;
	memset(test_memory, 0, sizeof(test_memory));
	text_begin(&text);
	text.memory_pages = 1U;
	text_data(&text, "hello");

	/* 0: memory.init; 1: data.drop; 2: memory.copy; 3: memory.fill; 4: a byte. */
	FUNCTION(&text, "iii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, 0xfc, 0x08, 0, 0, WASM_OP_END);
	FUNCTION(&text, "", "", "", 0xfc, 0x09, 0, WASM_OP_END);
	FUNCTION(&text, "iii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, 0xfc, 0x0a, 0, 0, WASM_OP_END);
	FUNCTION(&text, "iii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, 0xfc, 0x0b, 0, WASM_OP_END);
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_I32_LOAD8_U, 0, 0, WASM_OP_END);

	program = program_new(&text, "bulk");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("bulk: every unit passes the check", program);
	arguments[0] = 100U;
	arguments[1] = 1U;
	arguments[2] = 3U;
	status = program_run(program, 0U, arguments, results);
	check("bulk: init", status == 0);
	expect_one("bulk: the first byte written", program, 4U, 100U, 0U, 'e');
	expect_one("bulk: the last", program, 4U, 102U, 0U, 'l');
	expect_one("bulk: the byte after", program, 4U, 103U, 0U, 0U);

	/* The runs overlap; the source is read as if first. */
	arguments[0] = 101U;
	arguments[1] = 100U;
	arguments[2] = 3U;
	status = program_run(program, 2U, arguments, results);
	check("bulk: copy", status == 0);
	expect_one("bulk: copied over itself", program, 4U, 101U, 0U, 'e');
	expect_one("bulk: the copy's last", program, 4U, 103U, 0U, 'l');
	arguments[0] = 200U;
	arguments[1] = 0x1ffU;
	arguments[2] = 4U;
	status = program_run(program, 3U, arguments, results);
	check("bulk: fill", status == 0);
	expect_one("bulk: filled with the low byte", program, 4U, 203U, 0U, 255U);
	expect_one("bulk: filled no further", program, 4U, 204U, 0U, 0U);

	/* A run past the end of the segment or the memory traps and writes nothing. */
	arguments[0] = 300U;
	arguments[1] = 3U;
	arguments[2] = 3U;
	status = program_run(program, 0U, arguments, results);
	check("bulk: init past the segment traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_MEMORY);
	expect_one("bulk: nothing was written", program, 4U, 300U, 0U, 0U);
	arguments[0] = VM_RAW_PAGE_BYTES - 3U;
	arguments[1] = 1U;
	arguments[2] = 4U;
	status = program_run(program, 3U, arguments, results);
	check("bulk: fill past the memory traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_MEMORY);
	expect_one("bulk: nothing was filled", program, 4U, VM_RAW_PAGE_BYTES - 3U, 0U, 0U);
	status = program_run(program, 1U, arguments, results);
	check("bulk: drop", status == 0);
	arguments[0] = 0U;
	arguments[1] = 0U;
	arguments[2] = 1U;
	status = program_run(program, 0U, arguments, results);
	check("bulk: init of a dropped segment traps", status == VM_THROWN && test_last_trap == (int)VM_RAW_TRAP_MEMORY);
	arguments[2] = 0U;
	status = program_run(program, 0U, arguments, results);
	check("bulk: init of nothing", status == 0);
}

/* The reference instructions, the globals of references and select of references. */
static void
test_reference_values(
	void)
{
	static const uint8_t declared[] = {0};
	static struct text text;
	struct program *program;
	uint64_t arguments[1];
	uint64_t results[1];
	int status;

	text_begin(&text);
	text_global(&text, 'r', 1U, 0);
	text_global(&text, 'x', 1U, 0);
	text_elements(&text, 3U, 0U, 0U, declared, 1U);

	/* 0: global.get; 1: global.set; 2: select; 3: select of a null. */
	FUNCTION(&text, "", "x", "", WASM_OP_GLOBAL_GET, 1, WASM_OP_END);
	FUNCTION(&text, "x", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_GLOBAL_SET, 1, WASM_OP_END);
	FUNCTION(&text, "xxi", "x", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, WASM_OP_SELECT_TYPED, 1, 0x6f, WASM_OP_END);
	FUNCTION(&text, "xi", "x", "",
		 WASM_OP_REF_NULL, 0x6f, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_SELECT_TYPED, 1, 0x6f, WASM_OP_END);

	/* 4: ref.is_null of a parameter; 5: of ref.null; 6: ref.func into a global; 7: whether the global is null. */
	FUNCTION(&text, "x", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);
	FUNCTION(&text, "", "i", "", WASM_OP_REF_NULL, 0x70, WASM_OP_REF_IS_NULL, WASM_OP_END);
	FUNCTION(&text, "", "i", "",
		 WASM_OP_REF_FUNC, 0, WASM_OP_GLOBAL_SET, 0, WASM_OP_GLOBAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);
	FUNCTION(&text, "", "i", "", WASM_OP_GLOBAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);

	program = program_new(&text, "reference values");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("reference values: every unit passes the check", program);
	expect_one("reference values: the global begins null", program, 7U, 0U, 0U, 1U);
	expect_one("reference values: ref.func", program, 6U, 0U, 0U, 0U);
	expect_one("reference values: the global keeps it", program, 7U, 0U, 0U, 0U);
	test_arguments[0] = VM_VALUE_TRUE;
	test_arguments[1] = VM_VALUE_FALSE;
	status = program_run(program, 1U, arguments, results);
	check("reference values: global.set", status == 0);
	status = program_run(program, 0U, arguments, results);
	check("reference values: global.get", status == 0 && test_results[0] == VM_VALUE_TRUE);
	arguments[0] = 1U;
	status = program_run(program, 2U, arguments, results);
	check("reference values: select, the first", status == 0 && test_results[0] == VM_VALUE_TRUE);
	arguments[0] = 0U;
	status = program_run(program, 2U, arguments, results);
	check("reference values: select, the second", status == 0 && test_results[0] == VM_VALUE_FALSE);
	arguments[0] = 1U;
	status = program_run(program, 3U, arguments, results);
	check("reference values: select takes the null", status == 0 && test_results[0] == VM_VALUE_NULL);
	arguments[0] = 0U;
	status = program_run(program, 3U, arguments, results);
	check("reference values: select takes the parameter", status == 0 && test_results[0] == VM_VALUE_TRUE);
	status = program_run(program, 4U, arguments, results);
	check("reference values: a reference is not null", status == 0 && results[0] == 0U);
	test_arguments[0] = VM_VALUE_NULL;
	status = program_run(program, 4U, arguments, results);
	check("reference values: null is null", status == 0 && results[0] == 1U);
	expect_one("reference values: ref.null", program, 5U, 0U, 0U, 1U);
}

/*
 * A constant on the right of an i32 operation is in the instruction.  Each
 * operation is run on a negative value and on the constant itself, against
 * answers worked out by hand; the unit has that instruction and the return.
 */
static void
test_immediate_forms(
	void)
{
	static const struct {
		const char *name;
		uint8_t opcode;
		uint32_t of_negative;	/* 0x80000001 op 3 */
		uint32_t of_three;	/* 3 op 3 */
	} cases[] = {
		{"immediates: add", WASM_OP_I32_ADD, 0x80000004U, 6U},
		{"immediates: sub", WASM_OP_I32_SUB, 0x7ffffffeU, 0U},
		{"immediates: mul", WASM_OP_I32_MUL, 0x80000003U, 9U},
		{"immediates: and", WASM_OP_I32_AND, 1U, 3U},
		{"immediates: or", WASM_OP_I32_OR, 0x80000003U, 3U},
		{"immediates: xor", WASM_OP_I32_XOR, 0x80000002U, 0U},
		{"immediates: shl", WASM_OP_I32_SHL, 0x00000008U, 24U},
		{"immediates: shr_s", WASM_OP_I32_SHR_S, 0xf0000000U, 0U},
		{"immediates: shr_u", WASM_OP_I32_SHR_U, 0x10000000U, 0U},
		{"immediates: rotl", WASM_OP_I32_ROTL, 0x0000000cU, 24U},
		{"immediates: eq", WASM_OP_I32_EQ, 0U, 1U},
		{"immediates: ne", WASM_OP_I32_NE, 1U, 0U},
		{"immediates: lt_s", WASM_OP_I32_LT_S, 1U, 0U},
		{"immediates: lt_u", WASM_OP_I32_LT_U, 0U, 0U},
		{"immediates: gt_s", WASM_OP_I32_GT_S, 0U, 0U},
		{"immediates: gt_u", WASM_OP_I32_GT_U, 1U, 0U},
		{"immediates: le_s", WASM_OP_I32_LE_S, 1U, 1U},
		{"immediates: le_u", WASM_OP_I32_LE_U, 0U, 1U},
		{"immediates: ge_s", WASM_OP_I32_GE_S, 0U, 1U},
		{"immediates: ge_u", WASM_OP_I32_GE_U, 1U, 1U}
	};
	static struct text text;
	struct program *program;
	uint8_t body[6];
	uint32_t count;
	uint32_t first;
	uint32_t index;
	uint32_t number;
	int status;

	text_begin(&text);
	number = sizeof(cases) / sizeof(cases[0]);
	for (index = 0U; index < number; index++) {
		body[0] = WASM_OP_LOCAL_GET;
		body[1] = 0U;
		body[2] = WASM_OP_I32_CONST;
		body[3] = 3U;
		body[4] = cases[index].opcode;
		body[5] = WASM_OP_END;
		text_function(&text, "i", "i", "", body, sizeof(body));
	}

	/* The first after the table: x - 0; then x - 0x80000000. */
	first = number;
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 0, WASM_OP_I32_SUB, WASM_OP_END);
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 0x80, 0x80, 0x80, 0x80, 0x78, WASM_OP_I32_SUB, WASM_OP_END);

	/* Two constants, a constant on the left, and a division, which has no form with an immediate. */
	FUNCTION(&text, "", "i", "", WASM_OP_I32_CONST, 7, WASM_OP_I32_CONST, 2, WASM_OP_I32_SUB, WASM_OP_END);
	FUNCTION(&text, "i", "i", "", WASM_OP_I32_CONST, 10, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_SUB, WASM_OP_END);
	FUNCTION(&text, "i", "i", "", WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 3, WASM_OP_I32_DIV_U, WASM_OP_END);

	program = program_new(&text, "immediates");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("immediates: every unit passes the check", program);
	for (index = 0U; index < number; index++) {
		expect_one(cases[index].name, program, index, 0x80000001U, 0U, cases[index].of_negative);
		expect_one(cases[index].name, program, index, 3U, 0U, cases[index].of_three);
		count = unit_length(program->module, index, &status);
		check("immediates: one instruction and the return", status == 0 && count == 2U);
	}

	expect_one("immediates: x - 0", program, first, 5U, 0U, 5U);
	count = unit_length(program->module, first, &status);
	check("immediates: x - 0 in one instruction", status == 0 && count == 2U);
	expect_one("immediates: x - 0x80000000", program, first + 1U, 5U, 0U, 0x80000005U);
	count = unit_length(program->module, first + 1U, &status);
	check("immediates: x - 0x80000000 in one instruction", status == 0 && count == 2U);
	expect_one("immediates: two constants", program, first + 2U, 0U, 0U, 5U);
	count = unit_length(program->module, first + 2U, &status);
	check("immediates: two constants are not folded", status == 0 && count == 3U);
	expect_one("immediates: a constant on the left", program, first + 3U, 4U, 0U, 6U);
	count = unit_length(program->module, first + 3U, &status);
	check("immediates: a constant on the left goes to a register", status == 0 && count == 3U);
	expect_one("immediates: a division", program, first + 4U, 10U, 0U, 3U);
	count = unit_length(program->module, first + 4U, &status);
	check("immediates: a division takes a register", status == 0 && count == 3U);
}

/*
 * A br_if and an if on a comparison of two locals, or on eqz, take the
 * comparison into the branch.  Each comparison is run both ways round (br_if
 * branches when it holds, if branches past its first arm when it does not) on
 * equal values and on a negative one on either side; the answers are worked out
 * by hand, and each unit has one instruction less than with the comparison
 * apart.
 */
static void
test_fused_forms(
	void)
{
	static const struct {
		const char *name;
		uint8_t opcode;
		uint8_t unary;
		uint32_t equal;		/* 3 op 3, or eqz 0 */
		uint32_t negative;	/* 0x80000001 op 3, or eqz 3 */
		uint32_t swapped;	/* 3 op 0x80000001, or eqz 0x80000001 */
	} cases[] = {
		{"fused: eq", WASM_OP_I32_EQ, 0, 1U, 0U, 0U},
		{"fused: ne", WASM_OP_I32_NE, 0, 0U, 1U, 1U},
		{"fused: lt_s", WASM_OP_I32_LT_S, 0, 0U, 1U, 0U},
		{"fused: lt_u", WASM_OP_I32_LT_U, 0, 0U, 0U, 1U},
		{"fused: gt_s", WASM_OP_I32_GT_S, 0, 0U, 0U, 1U},
		{"fused: gt_u", WASM_OP_I32_GT_U, 0, 0U, 1U, 0U},
		{"fused: le_s", WASM_OP_I32_LE_S, 0, 1U, 1U, 0U},
		{"fused: le_u", WASM_OP_I32_LE_U, 0, 1U, 0U, 1U},
		{"fused: ge_s", WASM_OP_I32_GE_S, 0, 1U, 0U, 1U},
		{"fused: ge_u", WASM_OP_I32_GE_U, 0, 1U, 1U, 0U},
		{"fused: eqz", WASM_OP_I32_EQZ, 1, 1U, 0U, 0U}
	};
	static struct text text;
	struct program *program;
	uint8_t body[32];
	uint64_t first[3];
	uint64_t second[3];
	uint32_t expected[3];
	uint32_t number;
	uint32_t index;
	uint32_t way;
	uint32_t form;
	uint32_t count;
	size_t size;
	int status;

	text_begin(&text);
	number = sizeof(cases) / sizeof(cases[0]);
	for (index = 0U; index < number; index++) {
		/* Form 0: br_if out of a block, past the return of 0, to the 1. */
		size = 0U;
		body[size++] = WASM_OP_BLOCK;
		body[size++] = 0x40U;
		body[size++] = WASM_OP_LOCAL_GET;
		body[size++] = 0U;
		if (cases[index].unary == 0U) {
			body[size++] = WASM_OP_LOCAL_GET;
			body[size++] = 1U;
		}

		body[size++] = cases[index].opcode;
		body[size++] = WASM_OP_BR_IF;
		body[size++] = 0U;
		body[size++] = WASM_OP_I32_CONST;
		body[size++] = 0U;
		body[size++] = WASM_OP_RETURN;
		body[size++] = WASM_OP_END;
		body[size++] = WASM_OP_I32_CONST;
		body[size++] = 1U;
		body[size++] = WASM_OP_END;
		text_function(&text, "ii", "i", "", body, size);

		/* Form 1: if with a value. */
		size = 0U;
		body[size++] = WASM_OP_LOCAL_GET;
		body[size++] = 0U;
		if (cases[index].unary == 0U) {
			body[size++] = WASM_OP_LOCAL_GET;
			body[size++] = 1U;
		}

		body[size++] = cases[index].opcode;
		body[size++] = WASM_OP_IF;
		body[size++] = 0x7fU;
		body[size++] = WASM_OP_I32_CONST;
		body[size++] = 1U;
		body[size++] = WASM_OP_ELSE;
		body[size++] = WASM_OP_I32_CONST;
		body[size++] = 0U;
		body[size++] = WASM_OP_END;
		body[size++] = WASM_OP_END;
		text_function(&text, "ii", "i", "", body, size);
	}

	program = program_new(&text, "fused");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("fused: every unit passes the check", program);
	for (index = 0U; index < number; index++) {
		first[0] = 3U;
		second[0] = 3U;
		first[1] = 0x80000001U;
		second[1] = 3U;
		first[2] = 3U;
		second[2] = 0x80000001U;
		if (cases[index].unary != 0U) {
			first[0] = 0U;
			first[1] = 3U;
			first[2] = 0x80000001U;
		}

		expected[0] = cases[index].equal;
		expected[1] = cases[index].negative;
		expected[2] = cases[index].swapped;
		for (form = 0U; form < 2U; form++) {
			for (way = 0U; way < 3U; way++)
				expect_one(cases[index].name, program, 2U * index + form, first[way], second[way], expected[way]);
			count = unit_length(program->module, 2U * index + form, &status);
			check("fused: the comparison is in the branch", status == 0 && count == 5U);
		}
	}
}

/*
 * Where the comparison's value is read again, or something comes between it
 * and the branch, the comparison stays an instruction of its own; and the
 * branches that carry values, return, loop or follow copies go the right way.
 */
static void
test_unfused_forms(
	void)
{
	static struct text text;
	struct program *program;
	uint32_t count;
	uint32_t wanted;
	int status;

	text_begin(&text);
	(void)text_type(&text, "i", "");

	/* 0: tee: the result is read again after the branch. */
	FUNCTION(&text, "ii", "i", "i",
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_LT_S, WASM_OP_LOCAL_TEE, 2,
		 WASM_OP_BR_IF, 0, WASM_OP_END, WASM_OP_LOCAL_GET, 2, WASM_OP_END);

	/* 1: the result is used twice: kept, and the branch reads the local. */
	FUNCTION(&text, "ii", "i", "i",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_LT_S, WASM_OP_LOCAL_TEE, 2,
		 WASM_OP_LOCAL_GET, 2, WASM_OP_BR_IF, 0, WASM_OP_DROP, WASM_OP_I32_CONST, 9, WASM_OP_END, WASM_OP_END);

	/* 2: a value below the if is copied into its register between the comparison and the branch. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_LT_S,
		 WASM_OP_IF, 0x7f, WASM_OP_I32_CONST, 0xe4, 0x00, WASM_OP_ELSE, WASM_OP_I32_CONST, 0xc8, 0x01, WASM_OP_END,
		 WASM_OP_I32_ADD, WASM_OP_END);

	/* 3: a loop's label between the comparison and the br_if. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_BLOCK, 0x40, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_LT_S,
		 WASM_OP_LOOP, 0, WASM_OP_BR_IF, 1, WASM_OP_I32_CONST, 1, WASM_OP_RETURN, WASM_OP_END,
		 WASM_OP_END, WASM_OP_I32_CONST, 0, WASM_OP_END);

	/* 4: a loop's backward branch: counts to the parameter. */
	FUNCTION(&text, "i", "i", "i",
		 WASM_OP_LOOP, 0x40, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_LOCAL_TEE, 1,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_LT_U, WASM_OP_BR_IF, 0, WASM_OP_END, WASM_OP_LOCAL_GET, 1, WASM_OP_END);

	/* 5: a br_if of the function, which returns when the comparison holds. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_I32_CONST, 1, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_LT_S, WASM_OP_BR_IF, 0,
		 WASM_OP_DROP, WASM_OP_I32_CONST, 0, WASM_OP_END);

	/* 6: a br_if carrying a value that is a local, so the copy is after the branch. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_LT_S,
		 WASM_OP_BR_IF, 0, WASM_OP_DROP, WASM_OP_I32_CONST, 9, WASM_OP_END, WASM_OP_END);

	program = program_new(&text, "unfused");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("unfused: every unit passes the check", program);
	expect_one("unfused: tee when it holds", program, 0U, 1U, 2U, 1U);
	expect_one("unfused: tee when it does not", program, 0U, 2U, 1U, 0U);
	/* The local is zeroed, then the comparison, the branch and the return. */
	wanted = 4U;
	if (wasm_test_retarget == 0)
		wanted = 5U;
	count = unit_length(program->module, 0U, &status);
	check("unfused: tee keeps the comparison", status == 0 && count == wanted);
	expect_one("unfused: used twice when it holds", program, 1U, 1U, 2U, 1U);
	expect_one("unfused: used twice when it does not", program, 1U, 2U, 1U, 9U);
	expect_one("unfused: an if with a value below, first arm", program, 2U, 1U, 2U, 101U);
	expect_one("unfused: an if with a value below, other arm", program, 2U, 7U, 2U, 207U);
	count = unit_length(program->module, 2U, &status);
	check("unfused: a copy keeps the comparison", status == 0 && count == 8U);
	expect_one("unfused: a loop label, taken", program, 3U, 1U, 2U, 0U);
	expect_one("unfused: a loop label, not taken", program, 3U, 2U, 1U, 1U);
	count = unit_length(program->module, 3U, &status);
	check("unfused: a loop label keeps the comparison", status == 0 && count == 6U);
	expect_one("unfused: a backward compare-and-branch", program, 4U, 100000U, 0U, 100000U);
	/* The local zeroed, the addition, the compare-and-branch and the return. */
	count = unit_length(program->module, 4U, &status);
	wanted = 4U;
	if (wasm_test_retarget == 0)
		wanted = 5U;
	check("unfused: the backward branch takes the comparison in", status == 0 && count == wanted);
	expect_one("unfused: a return when it holds", program, 5U, 1U, 2U, 1U);
	expect_one("unfused: a return when it does not", program, 5U, 2U, 1U, 0U);
	count = unit_length(program->module, 5U, &status);
	check("unfused: a return takes the comparison in", status == 0 && count == 5U);
	expect_one("unfused: a carried value when it holds", program, 6U, 1U, 2U, 1U);
	expect_one("unfused: a carried value when it does not", program, 6U, 2U, 1U, 9U);
}

/*
 * A result written into its local by the instruction that made it: the same
 * answers as with a copy, where the local is read by that instruction, where
 * an older value of the local waits on the stack and where a label comes
 * between.
 */
static void
test_retarget(
	void)
{
	static const uint8_t in_table[] = {0};
	static struct text text;
	struct program *program;
	uint64_t arguments[3];
	uint64_t results[1];
	uint32_t count;
	uint32_t wanted;
	int status;

	test_memory_object.size = VM_RAW_PAGE_BYTES;
	memset(test_memory, 0, sizeof(test_memory));
	text_begin(&text);
	text.memory_pages = 1U;
	text_global(&text, 'i', 1U, 7);
	text_table(&text, 'r', 2U, 0U);
	text_elements(&text, 0U, 0U, 0U, in_table, 1U);
	(void)text_type(&text, "i", "i");
	(void)text_type(&text, "i", "");

	/* 0: x = x + 1. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 1: the older x waits on the stack: x + (x + 1). */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_LOCAL_SET, 0,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_ADD, WASM_OP_END);

	/* 2: a label between: 7 when the second is not zero, twice the first when it is. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_I32_CONST, 7, WASM_OP_LOCAL_GET, 1, WASM_OP_BR_IF, 0, WASM_OP_DROP,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 2, WASM_OP_I32_MUL, WASM_OP_END,
		 WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 3: a loop's label between: counts from p + 1 to 10. */
	FUNCTION(&text, "i", "i", "i",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_LOOP, 1,
		 WASM_OP_LOCAL_SET, 1, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 10, WASM_OP_I32_LT_U,
		 WASM_OP_IF, 0x40, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_BR, 1, WASM_OP_END,
		 WASM_OP_END, WASM_OP_LOCAL_GET, 1, WASM_OP_END);

	/* 4: the arms of an if between. */
	FUNCTION(&text, "ii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_IF, 0x7f, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_ELSE, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_CONST, 2, WASM_OP_I32_ADD, WASM_OP_END,
		 WASM_OP_LOCAL_SET, 1, WASM_OP_LOCAL_GET, 1, WASM_OP_END);

	/* 5: a load whose address is the local written; 6: a store to make it from. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_LOAD, 2, 4, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);
	FUNCTION(&text, "ii", "", "", WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_I32_STORE, 2, 0, WASM_OP_END);

	/* 7: both operands are the local written. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_MUL, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 8: select into the local it chooses by. */
	FUNCTION(&text, "iii", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, WASM_OP_SELECT, WASM_OP_LOCAL_SET, 2,
		 WASM_OP_LOCAL_GET, 2, WASM_OP_END);

	/* 9: global.get; 10: memory.size; 11: table.size. */
	FUNCTION(&text, "", "i", "i", WASM_OP_GLOBAL_GET, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);
	FUNCTION(&text, "", "i", "i", WASM_OP_MEMORY_SIZE, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);
	FUNCTION(&text, "", "i", "i", 0xfc, 0x10, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 12: ref.func; 13: ref.null over it; 14: table.get. */
	FUNCTION(&text, "", "i", "r", WASM_OP_REF_FUNC, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);
	FUNCTION(&text, "", "i", "r",
		 WASM_OP_REF_FUNC, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_REF_NULL, 0x70, WASM_OP_LOCAL_SET, 0,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);
	FUNCTION(&text, "", "i", "r",
		 WASM_OP_I32_CONST, 0, WASM_OP_TABLE_GET, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_END);

	/* 15: ref.is_null into a number; 16: select of references into one of them. */
	FUNCTION(&text, "x", "i", "i",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_REF_IS_NULL, WASM_OP_LOCAL_SET, 1, WASM_OP_LOCAL_GET, 1, WASM_OP_END);
	FUNCTION(&text, "xxi", "x", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 1, WASM_OP_LOCAL_GET, 2, WASM_OP_SELECT_TYPED, 1, 0x6f,
		 WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 17: tee: twice x + 5. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 5, WASM_OP_I32_ADD, WASM_OP_LOCAL_TEE, 0, WASM_OP_LOCAL_GET, 0,
		 WASM_OP_I32_ADD, WASM_OP_END);

	/* 18: the bits of 1.5 + 2.5 kept through reinterpret. */
	FUNCTION(&text, "", "i", "i",
		 WASM_OP_F32_CONST, 0, 0, 0xc0, 0x3f, WASM_OP_F32_CONST, 0, 0, 0x20, 0x40, WASM_OP_F32_ADD,
		 WASM_OP_I32_REINTERPRET_F32, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 19: the result of a call. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_CALL, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 20: a block that takes the value. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_LOCAL_GET, 0, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD, WASM_OP_BLOCK, 1, WASM_OP_LOCAL_SET, 0, WASM_OP_END,
		 WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	/* 21: memory.grow's old size. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_I32_CONST, 1, WASM_OP_MEMORY_GROW, 0, WASM_OP_LOCAL_SET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_END);

	program = program_new(&text, "retarget");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("retarget: every unit passes the check", program);
	expect_one("retarget: x = x + 1", program, 0U, 41U, 0U, 42U);
	wanted = 2U;
	if (wasm_test_retarget == 0)
		wanted = 3U;
	count = unit_length(program->module, 0U, &status);
	check("retarget: x = x + 1 in one instruction before the return", status == 0 && count == wanted);
	expect_one("retarget: the older value stays", program, 1U, 20U, 0U, 41U);
	expect_one("retarget: a branch past the multiply", program, 2U, 5U, 1U, 7U);
	expect_one("retarget: the multiply", program, 2U, 5U, 0U, 10U);
	expect_one("retarget: a loop counts", program, 3U, 3U, 0U, 10U);
	expect_one("retarget: a loop once", program, 3U, 20U, 0U, 21U);
	expect_one("retarget: the first arm", program, 4U, 1U, 10U, 11U);
	expect_one("retarget: the other arm", program, 4U, 0U, 10U, 12U);
	arguments[0] = 64U;
	arguments[1] = 1234U;
	status = program_run(program, 6U, arguments, results);
	check("retarget: the store", status == 0);
	expect_one("retarget: a load into its address", program, 5U, 60U, 0U, 1234U);
	expect_one("retarget: a square", program, 7U, 9U, 0U, 81U);
	arguments[0] = 4U;
	arguments[1] = 5U;
	arguments[2] = 1U;
	status = program_run(program, 8U, arguments, results);
	check("retarget: select takes the first", status == 0 && results[0] == 4U);
	arguments[2] = 0U;
	status = program_run(program, 8U, arguments, results);
	check("retarget: select takes the second", status == 0 && results[0] == 5U);
	expect_one("retarget: global.get", program, 9U, 0U, 0U, 7U);
	expect_one("retarget: memory.size", program, 10U, 0U, 0U, 1U);
	expect_one("retarget: table.size", program, 11U, 0U, 0U, 2U);
	expect_one("retarget: ref.func", program, 12U, 0U, 0U, 0U);
	expect_one("retarget: ref.null over it", program, 13U, 0U, 0U, 1U);
	expect_one("retarget: table.get", program, 14U, 0U, 0U, 0U);
	test_arguments[0] = VM_VALUE_TRUE;
	status = program_run(program, 15U, arguments, results);
	check("retarget: ref.is_null", status == 0 && results[0] == 0U);
	test_arguments[1] = VM_VALUE_FALSE;
	arguments[0] = 0U;
	status = program_run(program, 16U, arguments, results);
	check("retarget: a select of references", status == 0 && test_results[0] == VM_VALUE_FALSE);
	expect_one("retarget: tee", program, 17U, 16U, 0U, 42U);
	expect_one("retarget: reinterpret", program, 18U, 0U, 0U, 0x40800000U);
	expect_one("retarget: a call's result", program, 19U, 1U, 0U, 2U);
	expect_one("retarget: a block's parameter", program, 20U, 6U, 0U, 7U);
	expect_one("retarget: memory.grow", program, 21U, 0U, 0U, 1U);
	test_memory_object.size = VM_RAW_PAGE_BYTES;
}

/*
 * Each byte of a few modules changed in turn: the module is refused, or each
 * of its functions is translated and passes the check.
 */
static void
test_mutants(
	void)
{
	struct wasm_module *module;
	struct wasm_error error;
	uint8_t *bytes;
	uint8_t original;
	const char *path;
	FILE *cases;
	char *line;
	char *hex;
	size_t room;
	size_t size;
	size_t at;
	size_t index;
	ssize_t got;
	unsigned value;
	unsigned which;
	unsigned kind;
	unsigned long eligible;
	unsigned long changed;
	unsigned long accepted;
	unsigned long functions;
	uint32_t function;
	int answer;
	int status;
	int good;
	int defined;

	/* The modules the groups ran, then, from the specification's tests, one in every so many of the small ones with functions. */
	path = getenv("WASM_SPEC_CASES");
	cases = NULL;
	if (path != NULL && path[0] != '\0')
		cases = fopen(path, "r");
	line = NULL;
	room = 0U;
	eligible = 0UL;
	while (cases != NULL && test_corpus_count < TEST_MUTANTS) {
		got = getline(&line, &room, cases);
		if (got < 0)
			break;

		line[strcspn(line, "\n")] = '\0';
		hex = strchr(line, ' ');
		if (hex == NULL)
			continue;
		hex++;
		size = strlen(hex) / 2U;
		if (size < TEST_MUTANT_SMALLEST || size > TEST_MUTANT_LARGEST)
			continue;

		bytes = malloc(size);
		if (bytes == NULL)
			exit(2);
		for (index = 0U; index < size; index++) {
			if (sscanf(hex + index * 2U, "%2x", &value) != 1)
				exit(2);
			bytes[index] = (uint8_t)value;
		}

		module = NULL;
		status = wasm_module_read(bytes, size, &module, &error);
		if (status == 0)
			status = wasm_module_check(module, &error);
		defined = 0;
		if (status == 0 && module->function_count > module->imported_functions)
			defined = 1;
		wasm_module_free(module);
		if (defined != 0 && eligible++ % 17UL == 0UL)
			corpus_add(bytes, size);
		free(bytes);
	}

	free(line);
	if (cases != NULL)
		fclose(cases);

	/* Each byte of each, one more, inverted and zero. */
	good = 1;
	changed = 0UL;
	accepted = 0UL;
	functions = 0UL;
	for (which = 0U; which < test_corpus_count; which++) {
		bytes = test_corpus[which].data;
		size = test_corpus[which].size;
		for (at = 0U; at < size; at++) {
			original = bytes[at];
			for (kind = 0U; kind < 3U; kind++) {
				if (kind == 0U) {
					bytes[at] = (uint8_t)(original + 1U);
				} else if (kind == 1U) {
					bytes[at] = (uint8_t)~original;
				} else {
					bytes[at] = 0U;
				}

				changed++;
				module = NULL;
				status = wasm_module_read(bytes, size, &module, &error);
				if (status == 0)
					status = wasm_module_check(module, &error);
				if (status != 0) {
					wasm_module_free(module);
					continue;
				}

				accepted++;
				for (function = module->imported_functions; function < module->function_count; function++) {
					status = unit_check(module, function, &answer);
					functions++;
					if (status != 0) {
						printf("  module %u, byte %zu changed to %u: function %u fails\n", which, at,
						       (unsigned)bytes[at], (unsigned)function);
						good = 0;
					}
				}

				wasm_module_free(module);
			}

			bytes[at] = original;
		}
	}

	printf("mutants: %u modules, %lu changed, %lu accepted, %lu functions translated\n", test_corpus_count, changed, accepted,
	       functions);
	check("mutants: every accepted one translates and passes the check", good != 0 && accepted > 0UL);
}

/* Where the registers are, what is copied only when it must be, and what is written for a few instructions. */
static void
test_layout(
	void)
{
	static struct text text;
	struct program *program;
	struct vm_code model;
	uint32_t type_ids[TEST_TYPES];
	uint32_t count;
	int status;

	memset(type_ids, 0, sizeof(type_ids));
	text_begin(&text);

	/* 0: number parameters i32 and i64 and the i32 local, then the stack; references after them. */
	FUNCTION(&text, "ixI", "ixI", "xi",
		 WASM_OP_LOCAL_GET, 4, WASM_OP_LOCAL_GET, 3, WASM_OP_LOCAL_GET, 2, WASM_OP_END);

	/* 1: a br whose value is where the label wants it. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_LOCAL_GET, 0, WASM_OP_LOCAL_GET, 0, WASM_OP_I32_ADD, WASM_OP_BR, 0,
		 WASM_OP_END, WASM_OP_END);

	/* 2: br_table with every target at one height. */
	FUNCTION(&text, "i", "i", "",
		 WASM_OP_BLOCK, 0x7f, WASM_OP_BLOCK, 0x7f, WASM_OP_BLOCK, 0x7f,
		 WASM_OP_I32_CONST, 0xe4, 0x00, WASM_OP_LOCAL_GET, 0, WASM_OP_BR_TABLE, 2, 0, 1, 2,
		 WASM_OP_END, WASM_OP_I32_CONST, 1, WASM_OP_I32_ADD,
		 WASM_OP_END, WASM_OP_I32_CONST, 10, WASM_OP_I32_ADD,
		 WASM_OP_END, WASM_OP_END);

	/* 3: a loop that only branches back to itself; translated and checked, not run. */
	FUNCTION(&text, "", "", "", WASM_OP_LOOP, 0x40, WASM_OP_BR, 0, WASM_OP_END, WASM_OP_END);

	program = program_new(&text, "layout");
	text_free(&text);
	if (program == NULL)
		return;

	check_units("layout: every unit passes the check", program);
	status = wasm_function_compile(program->module, 0U, type_ids, &model);
	check("layout: five number registers and three reference ones",
	      status == 0 && model.raw_numbers == 5U && model.register_count == 8U);
	if (status == 0)
		wasm_compiled_free(&model);
	count = unit_length(program->module, 1U, &status);
	check("layout: no copy for a value in place", status == 0 && count == 3U);
	count = unit_length(program->module, 2U, &status);
	check("layout: br_table straight to targets in place", status == 0 && count == 5U);
}

/* A function that needs more registers or words than a code unit has is E2BIG, one just inside is not. */
static void
test_limits(
	void)
{
	static struct text text;
	struct wasm_module *module;
	struct blob body;
	uint32_t type;
	uint32_t index;
	uint32_t levels;
	uint32_t pass;
	int status;
	int answer;
	int wanted;

	/* 50000 locals and a stack of 15535 values fill the registers exactly; one more does not fit. */
	for (pass = 0U; pass < 2U; pass++) {
		text_begin(&text);
		type = text_type(&text, "", "");
		memset(&body, 0, sizeof(body));
		for (index = 0U; index < 15535U + pass; index++) {
			blob_byte(&body, WASM_OP_I32_CONST);
			blob_byte(&body, 0U);
		}

		for (index = 0U; index < 15535U + pass; index++)
			blob_byte(&body, WASM_OP_DROP);
		blob_byte(&body, WASM_OP_END);
		(void)text_function_long(&text, type, 50000U, 0U, &body);
		free(body.data);
		module = text_module(&text, "limits: registers");
		text_free(&text);
		if (module == NULL)
			return;

		status = unit_check(module, 0U, &answer);
		wanted = 0;
		if (pass != 0U)
			wanted = E2BIG;
		check("limits: registers at the limit", status == 0 && answer == wanted);
		wasm_module_free(module);
	}

	/* Locals of both kinds and a number stack that fit one by one but not together. */
	text_begin(&text);
	type = text_type(&text, "", "");
	memset(&body, 0, sizeof(body));
	for (index = 0U; index < 20000U; index++) {
		blob_byte(&body, WASM_OP_I32_CONST);
		blob_byte(&body, 0U);
	}

	for (index = 0U; index < 20000U; index++)
		blob_byte(&body, WASM_OP_DROP);
	blob_byte(&body, WASM_OP_END);
	(void)text_function_long(&text, type, 40000U, 10000U, &body);
	free(body.data);
	module = text_module(&text, "limits: both kinds");
	text_free(&text);
	if (module == NULL)
		return;

	status = unit_check(module, 0U, &answer);
	check("limits: registers of both kinds together", status == 0 && answer == E2BIG);
	wasm_module_free(module);

	/* Nested blocks of 1000 results with a br_table to each: 8000 levels fit, 9000 are past 2^24 words. */
	for (pass = 0U; pass < 2U; pass++) {
		levels = 8000U + pass * 1000U;
		text_begin(&text);
		type = text_type_long(&text, 1000U);
		(void)text_type(&text, "", "");
		memset(&body, 0, sizeof(body));
		for (index = 0U; index < levels; index++) {
			blob_byte(&body, WASM_OP_I32_CONST);
			blob_byte(&body, 0U);
			blob_byte(&body, WASM_OP_BLOCK);
			blob_byte(&body, (uint8_t)type);
		}

		for (index = 0U; index < 1000U; index++) {
			blob_byte(&body, WASM_OP_I32_CONST);
			blob_byte(&body, 0U);
		}

		blob_byte(&body, WASM_OP_I32_CONST);
		blob_byte(&body, 0U);
		blob_byte(&body, WASM_OP_BR_TABLE);
		blob_unsigned(&body, levels);
		for (index = 0U; index < levels; index++)
			blob_unsigned(&body, index);
		blob_unsigned(&body, 0U);
		for (index = 0U; index < levels; index++) {
			blob_byte(&body, WASM_OP_END);
			blob_byte(&body, WASM_OP_UNREACHABLE);
		}

		blob_byte(&body, WASM_OP_END);
		(void)text_function_long(&text, 1U, 0U, 0U, &body);
		free(body.data);
		module = text_module(&text, "limits: words");
		text_free(&text);
		if (module == NULL)
			return;

		status = unit_check(module, 0U, &answer);
		wanted = 0;
		if (pass != 0U)
			wanted = E2BIG;
		check("limits: words at the limit", status == 0 && answer == wanted);
		wasm_module_free(module);
	}
}

/*
 * A module of one function for the timing: 0 is nested blocks, 1 locals read
 * onto the stack and then each written, 2 blocks over many values, 3 a
 * br_table of many targets; size is how many of the thing there are.
 */
static struct wasm_module *
time_module(
	unsigned shape,
	uint32_t size)
{
	static struct text text;
	struct wasm_module *module;
	struct blob body;
	uint32_t type;
	uint32_t index;
	uint32_t locals;

	text_begin(&text);
	type = text_type(&text, "", "");
	memset(&body, 0, sizeof(body));
	locals = 0U;
	switch (shape) {
	case 0U:
		for (index = 0U; index < size; index++) {
			blob_byte(&body, WASM_OP_BLOCK);
			blob_byte(&body, 0x40U);
		}

		for (index = 0U; index < size; index++)
			blob_byte(&body, WASM_OP_END);
		break;
	case 1U:
		locals = size;
		for (index = 0U; index < size; index++) {
			blob_byte(&body, WASM_OP_LOCAL_GET);
			blob_unsigned(&body, index);
		}

		for (index = 0U; index < size; index++) {
			blob_byte(&body, WASM_OP_I32_CONST);
			blob_byte(&body, 1U);
			blob_byte(&body, WASM_OP_LOCAL_SET);
			blob_unsigned(&body, index);
		}

		for (index = 0U; index < size; index++)
			blob_byte(&body, WASM_OP_DROP);
		break;
	case 2U:
		/* A third as many values as blocks. */
		for (index = 0U; index < size / 3U; index++) {
			blob_byte(&body, WASM_OP_I32_CONST);
			blob_byte(&body, 0U);
		}

		for (index = 0U; index < size; index++) {
			blob_byte(&body, WASM_OP_BLOCK);
			blob_byte(&body, 0x40U);
			blob_byte(&body, WASM_OP_END);
		}

		for (index = 0U; index < size / 3U; index++)
			blob_byte(&body, WASM_OP_DROP);
		break;
	default:
		for (index = 0U; index < 8U; index++) {
			blob_byte(&body, WASM_OP_BLOCK);
			blob_byte(&body, 0x40U);
		}

		blob_byte(&body, WASM_OP_I32_CONST);
		blob_byte(&body, 0U);
		blob_byte(&body, WASM_OP_BR_TABLE);
		blob_unsigned(&body, size);
		for (index = 0U; index < size; index++)
			blob_unsigned(&body, index % 8U);
		blob_unsigned(&body, 0U);
		for (index = 0U; index < 8U; index++)
			blob_byte(&body, WASM_OP_END);
		break;
	}

	blob_byte(&body, WASM_OP_END);
	(void)text_function_long(&text, type, locals, 0U, &body);
	free(body.data);
	module = text_module(&text, "time");
	text_free(&text);
	return module;
}

/* The least processor time of one translation in seconds, of several runs; negative when it fails. */
static double
time_translation(
	const struct wasm_module *module)
{
	static const uint32_t type_ids[TEST_TYPES];
	struct timespec before;
	struct timespec after;
	struct vm_code model;
	double seconds;
	double least;
	unsigned run;
	int status;

	least = 1e9;
	for (run = 0U; run < 7U; run++) {
		(void)clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before);
		status = wasm_function_compile(module, 0U, type_ids, &model);
		(void)clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
		if (status != 0)
			return -1.0;
		wasm_compiled_free(&model);
		seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
		if (seconds < least)
			least = seconds;
	}

	return least;
}

/* Twice the size takes at most two and a half times the time. */
static void
test_time(
	void)
{
	static const char *const names[] = {
		"time: nested blocks",
		"time: locals read and then written",
		"time: blocks over many values",
		"time: a br_table of many targets"
	};
	static const uint32_t sizes[] = {50000U, 15000U, 50000U, 500000U};
	struct wasm_module *half;
	struct wasm_module *whole;
	double first;
	double second;
	unsigned shape;

	for (shape = 0U; shape < 4U; shape++) {
		half = time_module(shape, sizes[shape]);
		whole = time_module(shape, sizes[shape] * 2U);
		if (half == NULL || whole == NULL)
			return;

		first = time_translation(half);
		second = time_translation(whole);
		printf("  %s: %.2f ms for %u, %.2f ms for %u\n", names[shape], first * 1000.0, (unsigned)sizes[shape], second * 1000.0,
		       (unsigned)(sizes[shape] * 2U));
		check(names[shape], first > 0.0 && second > 0.0 && second <= first * 2.5);
		wasm_module_free(half);
		wasm_module_free(whole);
	}
}

/* Each allocation of a translation fails in turn: ENOMEM, no model, and nothing kept (the leak check sees it). */
static void
test_memory_failure(
	void)
{
	static struct text text;
	static const uint32_t type_ids[TEST_TYPES];
	struct wasm_module *module;
	struct blob body;
	struct vm_code model;
	uint32_t type;
	uint32_t index;
	long which;
	long last;
	int status;
	int good;

	/* Deep blocks with branches out of them, a br_table, many values, constants, locals and references. */
	text_begin(&text);
	type = text_type(&text, "", "");
	memset(&body, 0, sizeof(body));
	for (index = 0U; index < 200U; index++) {
		blob_byte(&body, WASM_OP_BLOCK);
		blob_byte(&body, 0x40U);
		blob_byte(&body, WASM_OP_I32_CONST);
		blob_byte(&body, 1U);
		blob_byte(&body, WASM_OP_BR_IF);
		blob_byte(&body, 0U);
	}

	blob_byte(&body, WASM_OP_I32_CONST);
	blob_byte(&body, 3U);
	blob_byte(&body, WASM_OP_BR_TABLE);
	blob_unsigned(&body, 100U);
	for (index = 0U; index < 100U; index++)
		blob_unsigned(&body, index);
	blob_unsigned(&body, 0U);
	for (index = 0U; index < 200U; index++)
		blob_byte(&body, WASM_OP_END);
	for (index = 0U; index < 200U; index++) {
		blob_byte(&body, WASM_OP_LOCAL_GET);
		blob_unsigned(&body, 10U);
	}

	blob_byte(&body, WASM_OP_I32_CONST);
	blob_byte(&body, 1U);
	blob_byte(&body, WASM_OP_LOCAL_SET);
	blob_unsigned(&body, 10U);
	for (index = 0U; index < 200U; index++)
		blob_byte(&body, WASM_OP_DROP);
	blob_byte(&body, WASM_OP_LOCAL_GET);
	blob_unsigned(&body, 100U);
	blob_byte(&body, WASM_OP_DROP);
	blob_byte(&body, WASM_OP_END);
	(void)text_function_long(&text, type, 100U, 20U, &body);
	free(body.data);
	module = text_module(&text, "memory failure");
	text_free(&text);
	if (module == NULL)
		return;

	good = 1;
	last = 0;
	for (which = 1; which < 10000; which++) {
		test_countdown = which;
		memset(&model, 0xff, sizeof(model));
		status = wasm_function_compile(module, 0U, type_ids, &model);
		if (test_countdown != 0) {
			/* No allocation failed: the translation must succeed. */
			test_countdown = 0;
			if (status != 0)
				good = 0;
			wasm_compiled_free(&model);
			break;
		}

		last = which;
		if (status != ENOMEM || model.words != NULL || model.word_count != 0U)
			good = 0;
	}

	printf("  %ld allocations failed one at a time\n", last);
	check("memory failure: every allocation", good != 0 && last > 8 && which < 10000);
	wasm_module_free(module);
}

/*
 * try, catch, catch_all, rethrow, delegate and throw in a function with
 * locals of both kinds, so that the reference registers are moved past the
 * number registers: each word after an exception instruction is read and each
 * reference register it names looked at, the unit is checked, and each
 * allocation of the translation is made to fail, the list of handlers growing
 * more than once.
 */
static void
test_exceptions(
	void)
{
	/* Types [externref] -> [externref] and [i32, externref] -> []; one function of the first; a tag of the second. */
	static const uint8_t header[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
	static const uint8_t types[] = {0x60, 0x01, 0x6f, 0x01, 0x6f, 0x60, 0x02, 0x7f, 0x6f, 0x00};
	static const uint8_t functions[] = {0x00};
	static const uint8_t tags[] = {0x00, 0x01};
	/* A try that delegates to its try, whose catch and catch_all take and rethrow the exception. */
	static const uint8_t nest[] = {
		0x06, 0x40, 0x06, 0x40, 0x20, 0x01, 0x41, 0x01, 0x6a, 0x21, 0x01, 0x18, 0x00,
		0x07, 0x00, 0x21, 0x02, 0x21, 0x01, 0x19, 0x09, 0x00, 0x0b
	};
	/* A throw caught by its tag, then a delegation out of the function, then the result. */
	static const uint8_t tail[] = {
		0x06, 0x40, 0x41, 0x07, 0x20, 0x02, 0x08, 0x00, 0x07, 0x00, 0x21, 0x02, 0x1a, 0x0b,
		0x06, 0x40, 0x20, 0x01, 0x41, 0x01, 0x6a, 0x21, 0x01, 0x18, 0x00,
		0x20, 0x00, 0x0b
	};
	static const uint32_t type_ids[TEST_TYPES];
	struct vm_raw_instance instance;
	struct wasm_module *module;
	struct wasm_error error;
	struct vm_code model;
	struct blob body;
	struct blob code;
	struct blob bytes;
	struct blob section;
	uint32_t index;
	uint32_t offset;
	uint32_t next;
	uint32_t operation;
	uint32_t length;
	uint32_t tests;
	uint32_t takes;
	uint32_t throws;
	uint32_t again;
	uint32_t bad;
	uint32_t reference;
	long which;
	long last;
	int status;
	int good;

	/* The body: the locals i32 and externref, a hundred nests and the rest. */
	memset(&body, 0, sizeof(body));
	blob_byte(&body, 2U);
	blob_byte(&body, 1U);
	blob_byte(&body, 0x7fU);
	blob_byte(&body, 1U);
	blob_byte(&body, 0x6fU);
	for (index = 0U; index < 100U; index++)
		blob_bytes(&body, nest, sizeof(nest));
	blob_bytes(&body, tail, sizeof(tail));
	memset(&code, 0, sizeof(code));
	blob_unsigned(&code, body.size);
	blob_bytes(&code, body.data, body.size);

	memset(&bytes, 0, sizeof(bytes));
	blob_bytes(&bytes, header, sizeof(header));
	memset(&section, 0, sizeof(section));
	blob_bytes(&section, types, sizeof(types));
	blob_section(&bytes, 1U, 2U, &section);
	section.size = 0U;
	blob_bytes(&section, functions, sizeof(functions));
	blob_section(&bytes, 3U, 1U, &section);
	section.size = 0U;
	blob_bytes(&section, tags, sizeof(tags));
	blob_section(&bytes, 13U, 1U, &section);
	blob_section(&bytes, 10U, 1U, &code);

	module = NULL;
	status = wasm_module_read(bytes.data, bytes.size, &module, &error);
	if (status == 0)
		status = wasm_module_check(module, &error);
	free(body.data);
	free(code.data);
	free(section.data);
	free(bytes.data);
	if (status != 0) {
		printf("  exceptions: %s\n", error.text);
		check("exceptions: the module", 0);
		return;
	}

	status = wasm_function_compile(module, 0U, type_ids, &model);
	check("exceptions: translated", status == 0);
	if (status != 0) {
		wasm_module_free(module);
		return;
	}

	/* Each instruction of exceptions, its operands and what comes after it. */
	tests = 0U;
	takes = 0U;
	throws = 0U;
	again = 0U;
	good = 1;
	for (offset = 0U; offset < model.word_count; offset += length) {
		operation = model.words[offset] & 0xFFFFU;
		length = vm_raw_ops[operation].words;
		if (operation == VM_RAW_BR_TABLE)
			length = model.words[offset + 1U] + 3U;
		if (operation == VM_RAW_TAG_TEST) {
			/* The exception is a reference register, and a branch on the answer follows. */
			tests++;
			next = offset + length;
			reference = model.words[offset + 1U] & 0xFFFFU;
			if (reference < model.raw_numbers || reference >= model.register_count || model.words[offset + 2U] != 0U)
				good = 0;
			if ((model.words[next] & 0xFFFFU) != VM_RAW_BR_UNLESS || (model.words[next] >> 16) != (model.words[offset] >> 16))
				good = 0;
		} else if (operation == VM_RAW_TAG_TAKE) {
			takes++;
			reference = model.words[offset + 2U] & 0xFFFFU;
			if (reference < model.raw_numbers || reference >= model.register_count)
				good = 0;
			reference = model.words[offset + 2U] >> 16;
			if (reference < model.raw_numbers || reference >= model.register_count)
				good = 0;
		} else if (operation == VM_RAW_THROW) {
			throws++;
			reference = model.words[offset + 2U];
			if (reference < model.raw_numbers || reference >= model.register_count)
				good = 0;
		} else if (operation == VM_RAW_THROW_REF) {
			again++;
			reference = model.words[offset] >> 16;
			if (reference < model.raw_numbers || reference >= model.register_count)
				good = 0;
		}
	}

	/* A hundred nests of a test, a take and a rethrow; then a throw, its catch with its own throw again, and the pad at the end. */
	check("exceptions: operands", good != 0);
	check("exceptions: instructions", tests == 101U && takes == 101U && throws == 1U && again == 102U);

	/* A range for each try's body and for each delegating one. */
	check("exceptions: handlers", model.handler_count == 202U);
	memset(&instance, 0, sizeof(instance));
	instance.function_count = module->function_count;
	instance.tag_count = module->tag_count;
	bad = 0U;
	status = vm_raw_check(&model, &instance, &bad);
	if (status != 0)
		printf("  exceptions: refused at word %u of %u\n", (unsigned)bad, (unsigned)model.word_count);
	check("exceptions: the unit", status == 0);
	wasm_compiled_free(&model);

	/* Each allocation fails in turn. */
	good = 1;
	last = 0;
	for (which = 1; which < 10000; which++) {
		test_countdown = which;
		memset(&model, 0xff, sizeof(model));
		status = wasm_function_compile(module, 0U, type_ids, &model);
		if (test_countdown != 0) {
			/* No allocation failed: the translation must succeed. */
			test_countdown = 0;
			if (status != 0)
				good = 0;
			wasm_compiled_free(&model);
			break;
		}

		last = which;
		if (status != ENOMEM || model.words != NULL || model.handlers != NULL)
			good = 0;
	}

	printf("  %ld allocations of a try's translation failed one at a time\n", last);
	check("exceptions: every allocation", good != 0 && last > 8 && which < 10000);
	wasm_module_free(module);
}

/* Every function of every module of the specification's tests that the validator accepts. */
static void
test_specification(
	void)
{
	const char *path;
	FILE *cases;
	struct wasm_module *module;
	struct wasm_error error;
	uint8_t *bytes;
	char *line;
	char *hex;
	size_t room;
	size_t size;
	size_t index;
	unsigned long modules;
	unsigned long refused;
	unsigned long translated;
	unsigned long too_big;
	uint32_t function;
	ssize_t got;
	unsigned value;
	int answer;
	int status;
	int good;

	path = getenv("WASM_SPEC_CASES");
	if (path == NULL || path[0] == '\0') {
		printf("SKIP specification (no cases)\n");
		return;
	}

	cases = fopen(path, "r");
	if (cases == NULL) {
		check("specification: the cases are read", 0);
		return;
	}

	line = NULL;
	room = 0U;
	modules = 0UL;
	refused = 0UL;
	translated = 0UL;
	too_big = 0UL;
	good = 1;
	for (;;) {
		got = getline(&line, &room, cases);
		if (got < 0)
			break;

		line[strcspn(line, "\n")] = '\0';
		hex = strchr(line, ' ');
		if (hex == NULL)
			continue;
		*hex = '\0';
		hex++;
		size = strlen(hex) / 2U;
		bytes = malloc(size + 1U);
		if (bytes == NULL)
			exit(2);
		for (index = 0U; index < size; index++) {
			if (sscanf(hex + index * 2U, "%2x", &value) != 1)
				exit(2);
			bytes[index] = (uint8_t)value;
		}

		module = NULL;
		status = wasm_module_read(bytes, size, &module, &error);
		if (status == 0)
			status = wasm_module_check(module, &error);
		free(bytes);
		if (status != 0) {
			refused++;
			wasm_module_free(module);
			continue;
		}

		modules++;
		for (function = module->imported_functions; function < module->function_count; function++) {
			status = unit_check(module, function, &answer);
			if (status != 0) {
				printf("  %s: function %u fails\n", line, (unsigned)function);
				good = 0;
			}

			if (answer == 0) {
				translated++;
			} else if (answer == E2BIG) {
				too_big++;
				printf("  %s: function %u is E2BIG\n", line, (unsigned)function);
			}
		}

		wasm_module_free(module);
	}

	free(line);
	fclose(cases);
	printf("specification: %lu modules (%lu refused by the reader or validator); functions: %lu translated, %lu too big\n",
	       modules, refused, translated, too_big);
	check("specification: every unit passes the check", good != 0 && translated > 0UL);
}
