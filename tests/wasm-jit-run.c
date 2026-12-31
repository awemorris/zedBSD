/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the random modules of tests/wasm-jit-modules.py on libbrowser and
 * writes what each call did, one line each: the seed, the function, the set of
 * arguments, the result's 64 bits or the error thrown, the fuel and the four
 * globals after it, and the memory's size and the FNV-1a of all its bytes.
 * Every export f0..f7 is called with six sets of arguments from the edges of
 * the widths and of the floating-point formats, with "reset" before each call.
 * The lines of one run of the
 * engine are compared with those of another with the machine code on.  The
 * last line of the standard error has how many units were given machine code,
 * how often it was entered and how often the code memory was flushed.
 *   wasm-jit-run MODULES
 */

#include "vm/internal.h"
#include "vm/vm.h"
#include "vm/core.h"
#include "vm/raw.h"
#include "js/builtin.h"
#include "base/base.h"
#include "base/stats.h"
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

#if !VM_HEAP_NEW
#error "this runner is for the heap of vm/cell.h"
#endif

/* The functions of a module, the sets of arguments of each, and the most parameters one has. */
#define RUN_FUNCTIONS		8U
#define RUN_SETS		6U
#define RUN_PARAMETERS		4U

/* How many modules run between two full collections. */
#define RUN_COLLECT_EVERY	16U

/* The values the runner keeps pinned. */
enum {
	RUN_SLOT_INSTANCE,
	RUN_SLOT_FUNCTION,
	RUN_SLOT_MEMORY,
	RUN_SLOTS
};

static struct vm_heap *run_heap;
static struct vm_realm *run_realm;
static vm_value run_slots[RUN_SLOTS];
static vm_value run_references[1];
static struct wasm_shared_module *run_shared;

/* The edges the integer arguments are taken from. */
static const uint64_t run_edges[] = {
	0U, 1U, 0xFFFFFFFFFFFFFFFFULL, 31U, 32U, 33U, 63U, 64U, 0x7FFFFFFFULL,
	0x80000000ULL, 0xFFFFULL, 0x10000ULL, 0x7FFFFFFFFFFFFFFFULL, 0x8000000000000000ULL
};

/*
 * The edges of the f32 arguments: 0, -0, 1, -1, 0.5, -1.5, 2^31, 2^32, 2^63,
 * 2^64, both infinities, the canonical NaN and a negative one with a payload.
 */
static const uint64_t run_edges32f[] = {
	0x00000000ULL, 0x80000000ULL, 0x3F800000ULL, 0xBF800000ULL, 0x3F000000ULL, 0xBFC00000ULL, 0x4F000000ULL,
	0x4F800000ULL, 0x5F000000ULL, 0x5F800000ULL, 0x7F800000ULL, 0xFF800000ULL, 0x7FC00000ULL, 0xFFC00001ULL
};

/* The edges of the f64 arguments: the same numbers, with 2^32 - 1 for 2^32. */
static const uint64_t run_edges64f[] = {
	0x0000000000000000ULL, 0x8000000000000000ULL, 0x3FF0000000000000ULL, 0xBFF0000000000000ULL,
	0x3FE0000000000000ULL, 0xBFF8000000000000ULL, 0x41E0000000000000ULL, 0x41EFFFFFFFE00000ULL,
	0x43E0000000000000ULL, 0x43F0000000000000ULL, 0x7FF0000000000000ULL, 0xFFF0000000000000ULL,
	0x7FF8000000000000ULL, 0xFFF8000000000001ULL
};

static void run_module(unsigned long seed, const unsigned char *bytes, size_t size);
static int run_export(const char *name, uint32_t *entry);
static int run_call(const char *name, uint64_t *values);
static void run_one(unsigned long seed, uint32_t function, uint32_t set);
static void run_outcome(int status, uint64_t result);
static void run_text(const char *property, char *text, size_t room);
static void run_memory(void);
static uint64_t run_word(const char *name);
static void run_collect(void);
static unsigned char *run_hex(const char *text, size_t *size);

/*
 * Makes a heap and a realm, then runs every module of the file.
 */
int
main(
	int argc,
	char **argv)
{
	FILE *input;
	char *line;
	char *space;
	unsigned char *bytes;
	unsigned long seed;
	size_t room;
	size_t size;
	ssize_t length;
	uint32_t slot;
	uint32_t modules;
	int status;
	int64_t units;
	int64_t enters;
	int64_t flushes;

	/* The file of the modules. */
	if (argc != 2)
		return 2;
	input = fopen(argv[1], "r");
	if (input == NULL) {
		perror(argv[1]);
		return 2;
	}

	/* The threads the numbers of types are kept behind, the heap and the realm. */
	status = browser_threads_set(browser_threads_posix());
	if (status != 0)
		return 2;
	status = vm_heap_create(&run_heap, 0);
	if (status != 0)
		return 2;
	vm_heap_set_stack_base(run_heap, __builtin_frame_address(0));
	status = vm_realm_create(run_heap, &run_realm);
	if (status != 0)
		return 2;
	status = js_install_builtins(run_realm);
	if (status != 0)
		return 2;
	for (slot = 0U; slot < RUN_SLOTS; slot++) {
		status = vm_pin_global(run_heap, &run_slots[slot]);
		if (status != 0)
			return 2;
	}
	status = vm_pin_global(run_heap, &run_references[0]);
	if (status != 0)
		return 2;

	/* Each line is a seed and a module's bytes. */
	line = NULL;
	room = 0U;
	modules = 0U;
	for (;;) {
		length = getline(&line, &room, input);
		if (length < 0)
			break;
		if (length > 0 && line[length - 1] == '\n')
			line[length - 1] = '\0';
		space = strchr(line, ' ');
		if (space == NULL)
			return 2;
		*space = '\0';
		seed = strtoul(line, NULL, 10);
		bytes = run_hex(space + 1, &size);
		if (bytes == NULL)
			return 2;
		run_module(seed, bytes, size);
		free(bytes);
		modules++;
		if (modules % RUN_COLLECT_EVERY == 0U)
			run_collect();
	}
	free(line);
	fclose(input);

	/* Everything goes with the heap. */
	memset(run_slots, 0, sizeof(run_slots));
	vm_realm_destroy(run_realm);
	vm_heap_destroy(run_heap);

	/* How many units were given machine code, how often it was entered and how often flushed, which the heap's end counted. */
	units = wb_stats_get(WB_STAT_JS_JIT_BASELINE_COUNT);
	enters = wb_stats_get(WB_STAT_JS_JIT_ENTER_COUNT);
	flushes = wb_stats_get(WB_STAT_JS_JIT_FLUSH_COUNT);
	fprintf(stderr, "units %lld enters %lld flushes %lld\n", (long long)units, (long long)enters, (long long)flushes);

	/* Succeeded: every module ran. */
	return 0;
}

/* Reads, checks and instantiates one module, then calls its functions; a module the engine refuses is a fault of the generator. */
static void
run_module(
	unsigned long seed,
	const unsigned char *bytes,
	size_t size)
{
	struct wasm_module *module;
	struct wasm_error error;
	vm_value imports[1];
	uint32_t function;
	uint32_t set;
	uint32_t entry;
	int status;

	/* The module's sections and functions, shared. */
	status = wasm_module_read(bytes, size, &module, &error);
	if (status != 0) {
		printf("%lu refused: read %d %u %s\n", seed, status, (unsigned)error.offset, error.text);
		exit(2);
	}
	status = wasm_module_check(module, &error);
	if (status != 0) {
		printf("%lu refused: check %d %u %s\n", seed, status, (unsigned)error.offset, error.text);
		exit(2);
	}
	status = wasm_module_share(module, &run_shared);
	if (status != 0)
		exit(2);

	/* The instance, and the memory it exports. */
	imports[0] = VM_VALUE_EMPTY;
	run_slots[RUN_SLOT_INSTANCE] = VM_VALUE_EMPTY;
	status = wasm_instance_new(run_realm, run_shared, imports, &run_slots[RUN_SLOT_INSTANCE]);
	if (status != 0) {
		printf("%lu refused: instance %d\n", seed, status);
		exit(2);
	}
	status = run_export("mem", &entry);
	if (status != 0)
		exit(2);
	status = wasm_instance_export(run_realm, &run_slots[RUN_SLOT_INSTANCE], entry, &run_slots[RUN_SLOT_MEMORY]);
	if (status != 0)
		exit(2);

	/* Every function with every set of arguments. */
	for (function = 0U; function < RUN_FUNCTIONS; function++) {
		for (set = 0U; set < RUN_SETS; set++)
			run_one(seed, function, set);
	}

	/* The module goes once its instance does. */
	run_slots[RUN_SLOT_INSTANCE] = VM_VALUE_EMPTY;
	run_slots[RUN_SLOT_FUNCTION] = VM_VALUE_EMPTY;
	run_slots[RUN_SLOT_MEMORY] = VM_VALUE_EMPTY;
	wasm_shared_module_release(run_shared);
}

/* Finds an export of the running module by its name: 0 with its number. */
static int
run_export(
	const char *name,
	uint32_t *entry)
{
	const struct wasm_module *module;
	const struct wasm_export *export;
	uint32_t index;
	size_t length;
	int same;

	/* The export of the name. */
	module = run_shared->module;
	length = strlen(name);
	for (index = 0U; index < module->export_count; index++) {
		export = &module->exports[index];
		if (export->name.length != length)
			continue;
		same = memcmp(module->bytes + export->name.offset, name, length);
		if (same != 0)
			continue;
		*entry = index;
		return 0;
	}

	printf("missing export: %s\n", name);
	return ENOENT;
}

/* Calls an exported function: values holds its numbers, in order, and gets the number it gives. */
static int
run_call(
	const char *name,
	uint64_t *values)
{
	const struct wasm_module *module;
	struct vm_raw_values arguments;
	struct vm_raw_values results;
	uint64_t numbers[RUN_PARAMETERS];
	uint64_t shape;
	uint32_t entry;
	uint32_t type;
	int status;

	/* The function and its shape. */
	status = run_export(name, &entry);
	if (status != 0)
		exit(2);
	status = wasm_instance_export(run_realm, &run_slots[RUN_SLOT_INSTANCE], entry, &run_slots[RUN_SLOT_FUNCTION]);
	if (status != 0)
		exit(2);
	module = run_shared->module;
	type = module->functions[module->exports[entry].index].type;
	shape = wasm_signature_shape(module, type);

	/* The call, which writes the result only when it succeeds. */
	arguments.numbers = values;
	arguments.references = run_references;
	results.numbers = numbers;
	results.references = run_references;
	status = vm_raw_call(run_realm, run_slots[RUN_SLOT_FUNCTION], shape, arguments, results);
	if (status == 0 && ((shape >> 16) & 0xFFFFU) != 0U)
		values[0] = numbers[0];
	return status;
}

/* One function called with one set of arguments, and its line. */
static void
run_one(
	unsigned long seed,
	uint32_t function,
	uint32_t set)
{
	const struct wasm_module *module;
	const struct wasm_signature *signature;
	uint64_t values[RUN_PARAMETERS];
	char name[8];
	uint32_t entry;
	uint32_t edge;
	uint32_t index;
	uint32_t type;
	uint32_t float_edge;
	uint8_t kind;
	int status;

	/* The fuel is filled. */
	status = run_call("reset", values);
	if (status != 0) {
		printf("%lu reset: %d\n", seed, status);
		exit(2);
	}

	/* The arguments, from the edges, cut to the width of each parameter. */
	snprintf(name, sizeof(name), "f%u", (unsigned)function);
	status = run_export(name, &entry);
	if (status != 0)
		exit(2);
	module = run_shared->module;
	type = module->functions[module->exports[entry].index].type;
	signature = &module->types[type];
	memset(values, 0, sizeof(values));
	for (index = 0U; index < signature->parameters; index++) {
		edge = (set * 7U + index * 3U + function) % (uint32_t)(sizeof(run_edges) / sizeof(run_edges[0]));
		values[index] = run_edges[edge];
		kind = module->value_types[signature->first + index];
		if (kind == 0x7FU)
			values[index] &= 0xFFFFFFFFULL;

		/* A floating-point parameter takes an edge of its format, which steps by 5 to take 6 different ones. */
		float_edge = (set * 5U + index * 3U + function) % (uint32_t)(sizeof(run_edges32f) / sizeof(run_edges32f[0]));
		if (kind == 0x7DU)
			values[index] = run_edges32f[float_edge];
		if (kind == 0x7CU)
			values[index] = run_edges64f[float_edge];
	}

	/* The call and what it did. */
	printf("%lu %s %u ", seed, name, (unsigned)set);
	status = run_call(name, values);
	run_outcome(status, values[0]);
	printf(" fuel %llx g0 %llx g1 %llx g2 %llx g3 %llx", (unsigned long long)run_word("fuel"),
	    (unsigned long long)run_word("g0"), (unsigned long long)run_word("g1"),
	    (unsigned long long)run_word("g2"), (unsigned long long)run_word("g3"));
	run_memory();
	printf("\n");
}

/* Writes the result of a call, or the error it threw. */
static void
run_outcome(
	int status,
	uint64_t result)
{
	char name[64];
	char message[256];

	/* The number. */
	if (status == 0) {
		printf("=%llx", (unsigned long long)result);
		return;
	}

	/* Another end of the run. */
	if (status != VM_THROWN) {
		printf("status %d", status);
		return;
	}

	/* What was thrown. */
	run_text("name", name, sizeof(name));
	run_text("message", message, sizeof(message));
	run_realm->exception = VM_VALUE_UNDEFINED;
	printf("%s: %s", name, message);
}

/* The text of a property of the exception. */
static void
run_text(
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
	key = vm_key_from_ascii(run_heap, property);
	result = VM_VALUE_UNDEFINED;
	status = vm_property_get(run_realm, &run_realm->exception, key, &result);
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

/* Writes the memory's size and the FNV-1a of its bytes. */
static void
run_memory(
	void)
{
	struct wasm_memory *memory;
	const unsigned char *bytes;
	uint64_t size;
	uint64_t hash;
	uint64_t index;

	/* The block's bytes as they are now. */
	memory = wasm_memory_of(run_slots[RUN_SLOT_MEMORY]);
	if (memory == NULL)
		exit(2);
	bytes = memory->block->raw.bytes;
	size = memory->block->raw.size;
	hash = 0xCBF29CE484222325ULL;
	for (index = 0U; index < size; index++) {
		hash ^= bytes[index];
		hash *= 0x100000001B3ULL;
	}
	printf(" memory %llu %016llx", (unsigned long long)size, (unsigned long long)hash);
}

/* The value of one of the functions that give a global. */
static uint64_t
run_word(
	const char *name)
{
	uint64_t values[RUN_PARAMETERS];
	int status;

	/* The call gives the global. */
	values[0] = 0U;
	status = run_call(name, values);
	if (status != 0) {
		printf("%s: %d\n", name, status);
		exit(2);
	}
	return values[0];
}

/* A full collection, freeing the fixed bodies nothing reaches. */
static void
run_collect(
	void)
{
	struct vm_cover cover;

	/* A cover of a task with no script running above it. */
	cover = vm_cover_task_begin(run_heap);
	vm_heap_collect_covered(run_heap, cover);
	vm_cover_task_end(run_heap, cover);
}

/* The bytes of a line of hexadecimal digits (malloc'd). */
static unsigned char *
run_hex(
	const char *text,
	size_t *size)
{
	unsigned char *bytes;
	size_t length;
	size_t index;
	unsigned value;
	int read;

	/* Two digits a byte. */
	length = strlen(text) / 2U;
	bytes = malloc(length);
	if (bytes == NULL)
		return NULL;
	for (index = 0U; index < length; index++) {
		read = sscanf(text + index * 2U, "%2x", &value);
		if (read != 1) {
			free(bytes);
			return NULL;
		}
		bytes[index] = (unsigned char)value;
	}

	/* Succeeded: the module's bytes. */
	*size = length;
	return bytes;
}
