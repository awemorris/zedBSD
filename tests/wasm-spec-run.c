/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the commands tests/wasm-spec-commands.py makes of the specification's
 * tests of WebAssembly, on libbrowser's modules and instances, with no
 * JavaScript: the arguments and results are converted as JavaScript's
 * interface does it, the imports come from a registry of each file's and from
 * the functions, globals, table and memory of "spectest".  Each check is one
 * line, "pass", "fail" or "unread" (a module it depends on was refused), with
 * the file, the number of the check in the file and its line; a refused module
 * is "refused" with its line.  The last line has the totals.
 *   wasm-spec-run COMMANDS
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
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !VM_HEAP_NEW
#error "this runner is for the heap of vm/cell.h"
#endif

/* The most names of modules and instances, and of registered ones, in a file. */
#define RUN_NAMES		4096U
#define RUN_REGISTERED		64U

/* The most instances kept alive in a file, imports of a module, and objects of each kind. */
#define RUN_SLOTS		2048U
#define RUN_IMPORTS		256U
#define RUN_OBJECTS		1024U

/* The most arguments, results and words of a command. */
#define RUN_VALUES		64U
#define RUN_WORDS		8U

/* What became of a module or an instance. */
enum run_state {
	RUN_OK,
	RUN_FAILED,	/* an instance that threw: the name of its error is kept */
	RUN_UNREAD	/* a module that was refused, or what depends on one */
};

/* What a name of a file means: a module, or an instance. */
struct run_entry {
	char name[32];
	int is_instance;
	enum run_state state;
	struct wasm_shared_module *shared;	/* the module's, or the instance's */
	uint32_t slot;				/* the instance's value */
	char error[32];				/* what a failed instance threw */
};

/* A name an instance is registered by. */
struct run_registered {
	uint8_t *bytes;
	size_t length;
	struct run_entry *instance;
};

/* A value as JavaScript would see it. */
enum run_kind {
	RUN_NUMBER,
	RUN_BIGINT,
	RUN_REFERENCE
};

struct run_value {
	enum run_kind kind;
	double number;
	int64_t big;
	vm_value reference;
};

/* The imports of "spectest" that are functions, by the number their callee is. */
static const char *const run_functions[] = {
	"print", "print_i32", "print_i64", "print_i32_f32", "print_f64_f64", "print_f32", "print_f64",
	"hostref", "eq_ref", "externref", "is_externref", "is_funcref", "eq_externref", "eq_funcref"
};

enum {
	RUN_PRINTS = 7,
	RUN_HOSTREF = 7,
	RUN_EQ_REF,
	RUN_EXTERNREF,
	RUN_IS_EXTERNREF,
	RUN_IS_FUNCREF,
	RUN_EQ_EXTERNREF,
	RUN_EQ_FUNCREF,
	RUN_FUNCTION_COUNT
};

/* The commands, by their first word. */
static const char *const run_commands[] = {
	"file", "reset", "module", "alias", "register", "invalid", "instance", "inline",
	"unlinkable", "uninstantiable", "return", "trap", "exhaust", "exception", "run"
};

enum {
	RUN_FILE,
	RUN_RESET,
	RUN_MODULE,
	RUN_ALIAS,
	RUN_REGISTER,
	RUN_INVALID,
	RUN_INSTANCE,
	RUN_INLINE,
	RUN_UNLINKABLE,
	RUN_UNINSTANTIABLE,
	RUN_RETURN,
	RUN_TRAP,
	RUN_EXHAUST,
	RUN_EXCEPTION,
	RUN_RUN,
	RUN_COMMAND_COUNT
};

static struct vm_heap *run_heap;
static struct vm_realm *run_realm;

/* The file's names and registry. */
static struct run_entry run_entries[RUN_NAMES];
static uint32_t run_entry_count;
static struct run_registered run_registry[RUN_REGISTERED];
static uint32_t run_registered_count;

/* The values the runner holds, pinned. */
static vm_value run_slots[RUN_SLOTS];
static uint32_t run_slot_count;
static vm_value run_imports[RUN_IMPORTS];
static vm_value run_hostrefs[RUN_OBJECTS];
static vm_value run_externrefs[RUN_OBJECTS];
static vm_value run_table;
static vm_value run_memory;
static vm_value run_function;
static vm_value run_arguments[RUN_VALUES];
static vm_value run_results[RUN_VALUES];

/* The file read, the number of the check in it, and the totals. */
static char run_file[256];
static unsigned run_number;
static unsigned long run_passes;
static unsigned long run_fails;
static unsigned long run_unreads;

static void report(int passed, unsigned long line, const char *reason);
static void report_unread(unsigned long line);
static void reset_names(void);
static const char *kept_name(const char *name);
static struct run_entry *find_name(const char *name);
static struct run_entry *add_name(const char *name);
static size_t decode_hex(const char *text, uint8_t **bytes);
static int read_module(const char *hex, struct wasm_shared_module **shared, char *error, size_t room);
static void thrown_name(char *name, size_t room);
static vm_value object_of(vm_value *objects, unsigned long number);
static int host_call(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int spectest_value(const struct wasm_shared_module *shared, const struct wasm_import *import, const uint8_t *field, size_t length, vm_value *slot, char *error, size_t room);
static int find_export(const struct wasm_module *module, const uint8_t *name, size_t length, uint32_t *index);
static enum run_state import_values(const struct wasm_shared_module *shared, const struct run_entry *exports, char *error, size_t room);
static void instantiate(struct run_entry *entry, const struct run_entry *module, const struct run_entry *exports);
static int value_arguments(const struct wasm_module *module, uint32_t type, char *text, uint64_t *numbers);
static uint32_t result_values(const struct wasm_module *module, uint32_t type, const uint64_t *numbers, struct run_value *values);
static enum run_state action(char **words, uint32_t count, struct run_value *values, uint32_t *value_count, char *error, size_t room);
static int value_matches(const struct run_value *value, const char *expected);
static int expected_matches(const struct run_value *values, uint32_t count, char *expected, char *reason, size_t room);
static int command_of(const char *word);
static void command(char **words, uint32_t count);

/*
 * Makes a heap and a realm and runs the commands of the file named.
 */
int
main(
	int argc,
	char **argv)
{
	FILE *input;
	char *line;
	char *words[RUN_WORDS];
	char *next;
	size_t room;
	ssize_t length;
	uint32_t count;
	uint32_t index;
	int status;
	int64_t units;
	int64_t enters;

	/* The commands' file. */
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

	/* The pinned values. */
	for (index = 0U; index < RUN_SLOTS && status == 0; index++)
		status = vm_pin_global(run_heap, &run_slots[index]);
	for (index = 0U; index < RUN_IMPORTS && status == 0; index++)
		status = vm_pin_global(run_heap, &run_imports[index]);
	for (index = 0U; index < RUN_OBJECTS && status == 0; index++) {
		status = vm_pin_global(run_heap, &run_hostrefs[index]);
		if (status == 0)
			status = vm_pin_global(run_heap, &run_externrefs[index]);
	}
	for (index = 0U; index < RUN_VALUES && status == 0; index++) {
		status = vm_pin_global(run_heap, &run_arguments[index]);
		if (status == 0)
			status = vm_pin_global(run_heap, &run_results[index]);
	}
	if (status == 0)
		status = vm_pin_global(run_heap, &run_table);
	if (status == 0)
		status = vm_pin_global(run_heap, &run_memory);
	if (status == 0)
		status = vm_pin_global(run_heap, &run_function);
	if (status != 0)
		return 2;

	/* Each command. */
	line = NULL;
	room = 0U;
	for (;;) {
		length = getline(&line, &room, input);
		if (length < 0)
			break;
		if (length > 0 && line[length - 1] == '\n')
			line[length - 1] = '\0';
		count = 0U;
		next = line;
		while (next != NULL && count < RUN_WORDS)
			words[count++] = strsep(&next, " ");
		command(words, count);
	}

	/* The totals. */
	free(line);
	fclose(input);
	reset_names();
	vm_realm_destroy(run_realm);
	vm_heap_destroy(run_heap);
	printf("total pass %lu fail %lu unread %lu\n", run_passes, run_fails, run_unreads);

	/* How many units were given machine code and how often it was entered, which the heap's end counted: for the test of the machine code. */
	units = wb_stats_get(WB_STAT_JS_JIT_BASELINE_COUNT);
	enters = wb_stats_get(WB_STAT_JS_JIT_ENTER_COUNT);
	fprintf(stderr, "units %lld enters %lld\n", (long long)units, (long long)enters);
	return 0;
}

/* One check's line. */
static void
report(
	int passed,
	unsigned long line,
	const char *reason)
{
	/* The number of the check counts from 1 in each file. */
	run_number++;
	if (passed) {
		run_passes++;
		printf("pass %s #%u %lu\n", run_file, run_number, line);
		return;
	}
	run_fails++;
	printf("fail %s #%u %lu %s\n", run_file, run_number, line, reason);
}

/* A check that depends on a module that was refused. */
static void
report_unread(
	unsigned long line)
{
	/* Counted apart. */
	run_number++;
	run_unreads++;
	printf("unread %s #%u %lu\n", run_file, run_number, line);
}

/* Forgets the names, the registry and spectest's table and memory, and collects. */
static void
reset_names(
	void)
{
	struct vm_cover cover;
	uint32_t index;

	/* The modules' uses, the names' and the registry's. */
	for (index = 0U; index < run_entry_count; index++) {
		if (run_entries[index].shared != NULL)
			wasm_shared_module_release(run_entries[index].shared);
	}
	for (index = 0U; index < run_registered_count; index++)
		free(run_registry[index].bytes);
	run_entry_count = 0U;
	run_registered_count = 0U;
	run_slot_count = 0U;
	memset(run_slots, 0, sizeof(run_slots));
	memset(run_imports, 0, sizeof(run_imports));
	run_table = VM_VALUE_EMPTY;
	run_memory = VM_VALUE_EMPTY;

	/* What the instances held goes. */
	cover = vm_cover_task_begin(run_heap);
	vm_heap_collect_covered(run_heap, cover);
	vm_cover_task_end(run_heap, cover);
}

/* The name an entry is kept by: the inline ones are used at once, so each kind shares one. */
static const char *
kept_name(
	const char *name)
{
	int same;

	/* An inline module. */
	same = strncmp(name, "__m", 3U);
	if (same == 0)
		return "__m";

	/* An inline instance. */
	same = strncmp(name, "__i", 3U);
	if (same == 0)
		return "__i";

	return name;
}

/* The entry of a name, or NULL. */
static struct run_entry *
find_name(
	const char *name)
{
	uint32_t index;
	int same;

	/* The latest of the name. */
	name = kept_name(name);
	for (index = run_entry_count; index > 0U; index--) {
		same = strcmp(run_entries[index - 1U].name, name);
		if (same == 0)
			return &run_entries[index - 1U];
	}
	return NULL;
}

/* A new entry of a name; the inline ones reuse theirs. */
static struct run_entry *
add_name(
	const char *name)
{
	struct run_entry *entry;
	int same;

	/* An inline entry that is there is used again. */
	name = kept_name(name);
	entry = NULL;
	same = strncmp(name, "__", 2U);
	if (same == 0)
		entry = find_name(name);
	if (entry != NULL && entry->shared != NULL)
		wasm_shared_module_release(entry->shared);
	if (entry == NULL) {
		if (run_entry_count >= RUN_NAMES) {
			fprintf(stderr, "too many names\n");
			exit(2);
		}
		entry = &run_entries[run_entry_count++];
		entry->slot = UINT32_MAX;
	}

	/* What the entry is, to be filled in. */
	snprintf(entry->name, sizeof(entry->name), "%s", name);
	entry->is_instance = 0;
	entry->state = RUN_OK;
	entry->shared = NULL;
	entry->error[0] = '\0';
	return entry;
}

/* The bytes of "x" and hexadecimal digits, in memory the caller frees. */
static size_t
decode_hex(
	const char *text,
	uint8_t **bytes)
{
	size_t length;
	size_t index;
	unsigned value;
	int matched;

	/* Two digits a byte. */
	length = (strlen(text) - 1U) / 2U;
	*bytes = malloc(length + 1U);
	if (*bytes == NULL)
		exit(2);
	for (index = 0U; index < length; index++) {
		matched = sscanf(text + 1U + index * 2U, "%2x", &value);
		if (matched != 1)
			exit(2);
		(*bytes)[index] = (uint8_t)value;
	}
	(*bytes)[length] = 0U;
	return length;
}

/* Reads, checks and shares the module of hexadecimal bytes: 0, or an errno value with what is wrong. */
static int
read_module(
	const char *hex,
	struct wasm_shared_module **shared,
	char *error,
	size_t room)
{
	struct wasm_module *module;
	struct wasm_error problem;
	uint8_t *bytes;
	size_t length;
	int status;

	/* The module's sections and functions. */
	length = decode_hex(hex, &bytes);
	memset(&problem, 0, sizeof(problem));
	status = wasm_module_read(bytes, length, &module, &problem);
	free(bytes);
	if (status != 0) {
		snprintf(error, room, "read %d %.100s", status, problem.text);
		return status;
	}
	status = wasm_module_check(module, &problem);
	if (status != 0) {
		snprintf(error, room, "check %d %.100s", status, problem.text);
		wasm_module_free(module);
		return status;
	}

	/* To be shared. */
	status = wasm_module_share(module, shared);
	if (status != 0) {
		snprintf(error, room, "share %d", status);
		wasm_module_free(module);
	}
	return status;
}

/* The name of the error thrown, or "exception" for an exception of a tag; the thrown value is cleared. */
static void
thrown_name(
	char *name,
	size_t room)
{
	struct wasm_exception *exception;
	struct wb_buffer buffer;
	vm_value result;
	vm_key key;
	int is_string;
	int status;

	/* An exception of a tag has no name of its own. */
	exception = wasm_exception_of_object(run_realm->exception);
	if (exception != NULL) {
		snprintf(name, room, "exception");
		run_realm->exception = VM_VALUE_UNDEFINED;
		return;
	}

	/* The exception's name property. */
	snprintf(name, room, "?");
	key = vm_key_from_ascii(run_heap, "name");
	result = VM_VALUE_UNDEFINED;
	status = vm_property_get(run_realm, &run_realm->exception, key, &result);
	is_string = vm_value_is_string(result);
	if (status == 0 && is_string) {
		wb_buffer_init(&buffer);
		status = vm_string_to_utf8((struct vm_string *)(void *)vm_value_as_cell(result), &buffer);
		if (status == 0)
			snprintf(name, room, "%.*s", (int)buffer.length, (const char *)buffer.data);
		wb_buffer_release(&buffer);
	}
	run_realm->exception = VM_VALUE_UNDEFINED;
}

/* The object that hostref(n) or externref(n) is, made when first named. */
static vm_value
object_of(
	vm_value *objects,
	unsigned long number)
{
	struct vm_object *object;

	/* One per number. */
	if (number >= RUN_OBJECTS)
		exit(2);
	if (objects[number] == VM_VALUE_EMPTY) {
		object = vm_object_create(run_heap, NULL);
		if (object == NULL)
			exit(2);
		objects[number] = vm_value_cell(object);
	}
	return objects[number];
}

/* The functions of "spectest"; the callee says which. */
static int
host_call(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	uint32_t which;
	uint64_t first;
	vm_value left;
	vm_value right;
	uint32_t index;
	int found;
	int same;

	/* What it was told, read before the results are written over it. */
	(void)realm;
	which = (uint32_t)vm_value_as_int32(callee);
	switch (which) {
	case RUN_HOSTREF:
	case RUN_EXTERNREF:
		first = arguments.numbers[0];
		if (which == RUN_HOSTREF)
			results.references[0] = object_of(run_hostrefs, (unsigned long)(uint32_t)first);
		else
			results.references[0] = object_of(run_externrefs, (unsigned long)(uint32_t)first);
		break;
	case RUN_EQ_REF:
	case RUN_EQ_EXTERNREF:
	case RUN_EQ_FUNCREF:
		left = arguments.references[0];
		right = arguments.references[1];
		same = left == right;
		if (!same)
			same = vm_same_object(left, right);
		results.numbers[0] = (uint64_t)same;
		break;
	case RUN_IS_EXTERNREF:
		left = arguments.references[0];
		found = 0;
		for (index = 0U; index < RUN_OBJECTS; index++) {
			if (run_externrefs[index] == VM_VALUE_EMPTY)
				continue;
			same = vm_same_object(run_externrefs[index], left);
			if (same)
				found = 1;
		}
		results.numbers[0] = (uint64_t)found;
		break;
	case RUN_IS_FUNCREF:
		left = arguments.references[0];
		found = wasm_value_is_function(left);
		results.numbers[0] = (uint64_t)found;
		break;
	default:
		break;
	}
	return 0;
}

/* What "spectest" gives for an import, into a slot: 0, or EINVAL for a LinkError. */
static int
spectest_value(
	const struct wasm_shared_module *shared,
	const struct wasm_import *import,
	const uint8_t *field,
	size_t length,
	vm_value *slot,
	char *error,
	size_t room)
{
	const struct wasm_module *module;
	const struct wasm_global *global;
	struct wasm_limits limits;
	char name[64];
	uint32_t index;
	uint32_t type;
	uint64_t bits;
	double number;
	float single;
	int same;
	int status;

	/* The field as a string. */
	module = shared->module;
	snprintf(name, sizeof(name), "%.*s", (int)length, (const char *)field);
	status = EINVAL;
	switch (import->kind) {
	case WASM_KIND_FUNCTION:
		type = module->functions[import->index].type;
		for (index = 0U; index < RUN_FUNCTION_COUNT; index++) {
			same = strcmp(name, run_functions[index]);
			if (same == 0) {
				status = wasm_host_function_new(run_realm, shared->type_numbers[type], wasm_signature_shape(module, type),
				    host_call, vm_value_int32((int32_t)index), slot);
				break;
			}
		}
		break;
	case WASM_KIND_TABLE:
		same = strcmp(name, "table");
		if (same != 0)
			break;
		if (run_table == VM_VALUE_EMPTY) {
			limits.minimum = 10U;
			limits.maximum = 20U;
			status = wasm_table_new(run_heap, WASM_TYPE_FUNCREF, limits, VM_VALUE_NULL, &run_table);
			if (status != 0)
				break;
		}
		*slot = run_table;
		status = 0;
		break;
	case WASM_KIND_MEMORY:
		same = strcmp(name, "memory");
		if (same != 0)
			break;
		if (run_memory == VM_VALUE_EMPTY) {
			limits.minimum = 1U;
			limits.maximum = 2U;
			status = wasm_memory_new(run_heap, limits, &run_memory);
			if (status != 0)
				break;
		}
		*slot = run_memory;
		status = 0;
		break;
	default:
		global = &module->globals[import->index];
		if (global->changes != 0U)
			break;
		same = strcmp(name, "global_i64");
		if (same == 0) {
			if (global->type != WASM_TYPE_I64)
				break;
			status = wasm_variable_new(run_heap, global->type, 0U, 666U, VM_VALUE_NULL, slot);
			break;
		}
		same = strcmp(name, "global_i32");
		number = 666.0;
		if (same != 0) {
			same = strcmp(name, "global_f32");
			if (same != 0)
				same = strcmp(name, "global_f64");
			if (same != 0)
				break;
			number = 666.6;
		}
		if (global->type == WASM_TYPE_I32) {
			bits = (uint32_t)(int32_t)number;
		} else if (global->type == WASM_TYPE_F32) {
			single = (float)number;
			bits = 0U;
			memcpy(&bits, &single, sizeof(single));
		} else if (global->type == WASM_TYPE_F64) {
			memcpy(&bits, &number, sizeof(number));
		} else {
			break;
		}
		status = wasm_variable_new(run_heap, global->type, 0U, bits, VM_VALUE_NULL, slot);
		break;
	}
	if (status != 0)
		snprintf(error, room, "spectest has no %s of the kind", name);
	return status;
}

/* The export of a module by its name. */
static int
find_export(
	const struct wasm_module *module,
	const uint8_t *name,
	size_t length,
	uint32_t *index)
{
	const struct wasm_export *entry;
	uint32_t at;
	int same;

	/* Each export. */
	for (at = 0U; at < module->export_count; at++) {
		entry = &module->exports[at];
		if (entry->name.length != length)
			continue;
		same = memcmp(module->bytes + entry->name.offset, name, length);
		if (same == 0) {
			*index = at;
			return 1;
		}
	}
	return 0;
}

/*
 * Puts the values of a module's imports into run_imports, from the registry
 * (or, for an inline instance, the exports of one under "module") and from
 * spectest.  A RUN_FAILED is a LinkError.
 */
static enum run_state
import_values(
	const struct wasm_shared_module *shared,
	const struct run_entry *exports,
	char *error,
	size_t room)
{
	const struct wasm_module *module;
	const struct wasm_import *import;
	const struct run_entry *source;
	const uint8_t *where;
	const uint8_t *field;
	uint32_t number;
	uint32_t index;
	uint32_t at;
	int same;
	int status;

	/* Each import in order. */
	module = shared->module;
	if (module->import_count > RUN_IMPORTS) {
		snprintf(error, room, "too many imports");
		return RUN_FAILED;
	}
	for (number = 0U; number < module->import_count; number++) {
		import = &module->imports[number];
		where = module->bytes + import->module.offset;
		field = module->bytes + import->name.offset;
		run_imports[number] = VM_VALUE_EMPTY;

		/* The instance the module's name names. */
		source = NULL;
		for (at = run_registered_count; at > 0U; at--) {
			if (run_registry[at - 1U].length != import->module.length)
				continue;
			same = memcmp(run_registry[at - 1U].bytes, where, import->module.length);
			if (same == 0) {
				source = run_registry[at - 1U].instance;
				break;
			}
		}
		same = -1;
		if (exports != NULL && import->module.length == 6U)
			same = memcmp(where, "module", 6U);
		if (same == 0)
			source = exports;

		/* spectest, when nothing else took the name. */
		same = -1;
		if (source == NULL && import->module.length == 8U)
			same = memcmp(where, "spectest", 8U);
		if (same == 0) {
			status = spectest_value(shared, import, field, import->name.length, &run_imports[number], error, room);
			if (status != 0)
				return RUN_FAILED;
			continue;
		}
		if (source == NULL) {
			snprintf(error, room, "no module of the name");
			return RUN_FAILED;
		}
		if (source->state == RUN_UNREAD)
			return RUN_UNREAD;

		/* Its export of the field. */
		status = find_export(source->shared->module, field, import->name.length, &index);
		if (!status) {
			snprintf(error, room, "no export of the name");
			return RUN_FAILED;
		}
		status = wasm_instance_export(run_realm, &run_slots[source->slot], index, &run_imports[number]);
		if (status != 0) {
			snprintf(error, room, "export %d", status);
			return RUN_FAILED;
		}
	}
	return RUN_OK;
}

/* Makes the instance of a module into an entry; what it threw is kept in the entry. */
static void
instantiate(
	struct run_entry *entry,
	const struct run_entry *module,
	const struct run_entry *exports)
{
	enum run_state state;
	char error[128];
	int status;

	/* The entry is an instance of the module. */
	entry->is_instance = 1;
	if (module == NULL || module->state == RUN_UNREAD) {
		entry->state = RUN_UNREAD;
		return;
	}
	entry->shared = module->shared;
	__atomic_add_fetch(&entry->shared->uses, 1, __ATOMIC_RELAXED);
	if (entry->slot == UINT32_MAX) {
		if (run_slot_count >= RUN_SLOTS) {
			fprintf(stderr, "too many instances\n");
			exit(2);
		}
		entry->slot = run_slot_count++;
	}
	run_slots[entry->slot] = VM_VALUE_EMPTY;

	/* Its imports, then itself. */
	error[0] = '\0';
	state = import_values(entry->shared, exports, error, sizeof(error));
	if (state == RUN_UNREAD) {
		entry->state = RUN_UNREAD;
		return;
	}
	if (state == RUN_FAILED) {
		entry->state = RUN_FAILED;
		snprintf(entry->error, sizeof(entry->error), "LinkError");
		return;
	}
	status = wasm_instance_new(run_realm, entry->shared, run_imports, &run_slots[entry->slot]);
	memset(run_imports, 0, sizeof(run_imports));
	if (status == 0) {
		entry->state = RUN_OK;
		return;
	}
	entry->state = RUN_FAILED;
	if (status == VM_THROWN)
		thrown_name(entry->error, sizeof(entry->error));
	else
		snprintf(entry->error, sizeof(entry->error), "errno %d", status);
}

/* Converts the arguments of a command as JavaScript does for the parameters: 0, or EINVAL for a TypeError. */
static int
value_arguments(
	const struct wasm_module *module,
	uint32_t type,
	char *text,
	uint64_t *numbers)
{
	const struct wasm_signature *signature;
	char *token;
	uint32_t index;
	uint32_t number_count;
	uint32_t reference_count;
	uint8_t kind;
	double value;
	float single;
	uint64_t bits;
	int finite;
	int same;

	/* One token a parameter. */
	signature = &module->types[type];
	number_count = 0U;
	reference_count = 0U;
	for (index = 0U; index < signature->parameters; index++) {
		token = strsep(&text, ",");
		if (token == NULL || index >= RUN_VALUES)
			return EINVAL;
		kind = module->value_types[signature->first + index];
		if (kind == WASM_TYPE_FUNCREF || kind == WASM_TYPE_EXTERNREF) {
			same = strcmp(token, "null");
			if (same == 0)
				run_arguments[reference_count] = VM_VALUE_NULL;
			else if (kind == WASM_TYPE_EXTERNREF && token[0] == 'h')
				run_arguments[reference_count] = object_of(run_hostrefs, strtoul(token + 2, NULL, 10));
			else if (kind == WASM_TYPE_EXTERNREF && token[0] == 'e')
				run_arguments[reference_count] = object_of(run_externrefs, strtoul(token + 2, NULL, 10));
			else
				return EINVAL;
			reference_count++;
			continue;
		}
		if (kind == WASM_TYPE_I64) {
			if (token[0] != 'b')
				return EINVAL;
			numbers[number_count++] = strtoull(token + 2, NULL, 10);
			continue;
		}
		if (token[0] != 'n')
			return EINVAL;
		value = strtod(token + 2, NULL);
		if (kind == WASM_TYPE_I32) {
			/* ToInt32: the truncation modulo 2 to the 32. */
			bits = 0U;
			finite = isfinite(value);
			if (finite) {
				value = fmod(trunc(value), 4294967296.0);
				if (value < 0.0)
					value += 4294967296.0;
				bits = (uint32_t)value;
			}
		} else if (kind == WASM_TYPE_F32) {
			single = (float)value;
			bits = 0U;
			memcpy(&bits, &single, sizeof(single));
		} else {
			memcpy(&bits, &value, sizeof(value));
		}
		numbers[number_count++] = bits;
	}
	return 0;
}

/* The results of a call as JavaScript would see them. */
static uint32_t
result_values(
	const struct wasm_module *module,
	uint32_t type,
	const uint64_t *numbers,
	struct run_value *values)
{
	const struct wasm_signature *signature;
	uint32_t index;
	uint32_t number_count;
	uint32_t reference_count;
	uint8_t kind;
	float single;
	uint32_t low;

	/* Each result of its type. */
	signature = &module->types[type];
	number_count = 0U;
	reference_count = 0U;
	for (index = 0U; index < signature->results && index < RUN_VALUES; index++) {
		kind = module->value_types[signature->first + signature->parameters + index];
		memset(&values[index], 0, sizeof(values[index]));
		values[index].kind = RUN_NUMBER;
		switch (kind) {
		case WASM_TYPE_I32:
			values[index].number = (double)(int32_t)(uint32_t)numbers[number_count++];
			break;
		case WASM_TYPE_I64:
			values[index].kind = RUN_BIGINT;
			values[index].big = (int64_t)numbers[number_count++];
			break;
		case WASM_TYPE_F32:
			low = (uint32_t)numbers[number_count++];
			memcpy(&single, &low, sizeof(single));
			values[index].number = (double)single;
			break;
		case WASM_TYPE_F64:
			memcpy(&values[index].number, &numbers[number_count++], sizeof(double));
			break;
		default:
			values[index].kind = RUN_REFERENCE;
			values[index].reference = run_results[reference_count++];
			break;
		}
	}
	return index;
}

/*
 * Runs a call or a get: words are "call", the instance, the name and the
 * arguments, or "get", the instance and the name.  A RUN_FAILED has the name
 * of the error.
 */
static enum run_state
action(
	char **words,
	uint32_t count,
	struct run_value *values,
	uint32_t *value_count,
	char *error,
	size_t room)
{
	struct run_entry *instance;
	const struct wasm_module *module;
	const struct wasm_export *entry;
	struct wasm_variable *variable;
	struct vm_raw_values arguments;
	struct vm_raw_values results;
	uint64_t numbers[RUN_VALUES];
	uint64_t given[RUN_VALUES];
	uint8_t *name;
	size_t length;
	uint32_t index;
	uint32_t type;
	uint32_t low;
	float single;
	int call;
	int found;
	int status;

	/* The instance, which may be one that failed or depends on a refused module. */
	*value_count = 0U;
	call = strcmp(words[0], "call") == 0;
	instance = find_name(words[1]);
	if (instance == NULL || !instance->is_instance) {
		snprintf(error, room, "no instance %s", words[1]);
		return RUN_FAILED;
	}
	if (instance->state == RUN_UNREAD)
		return RUN_UNREAD;
	if (instance->state == RUN_FAILED) {
		snprintf(error, room, "%s", instance->error);
		return RUN_FAILED;
	}

	/* The export. */
	module = instance->shared->module;
	length = decode_hex(words[2], &name);
	found = find_export(module, name, length, &index);
	free(name);
	if (!found) {
		snprintf(error, room, "TypeError no export");
		return RUN_FAILED;
	}
	entry = &module->exports[index];
	status = wasm_instance_export(run_realm, &run_slots[instance->slot], index, &run_function);
	if (status != 0) {
		snprintf(error, room, "export %d", status);
		return RUN_FAILED;
	}

	/* A global's value. */
	if (!call) {
		if (entry->kind != WASM_KIND_GLOBAL) {
			snprintf(error, room, "not a global");
			return RUN_FAILED;
		}
		variable = wasm_variable_of(run_function);
		memset(values, 0, sizeof(values[0]));
		values[0].kind = RUN_NUMBER;
		if (variable->type == WASM_TYPE_I32) {
			values[0].number = (double)(int32_t)(uint32_t)variable->bits;
		} else if (variable->type == WASM_TYPE_I64) {
			values[0].kind = RUN_BIGINT;
			values[0].big = (int64_t)variable->bits;
		} else if (variable->type == WASM_TYPE_F32) {
			low = (uint32_t)variable->bits;
			memcpy(&single, &low, sizeof(single));
			values[0].number = (double)single;
		} else if (variable->type == WASM_TYPE_F64) {
			memcpy(&values[0].number, &variable->bits, sizeof(double));
		} else {
			values[0].kind = RUN_REFERENCE;
			values[0].reference = variable->reference;
		}
		*value_count = 1U;
		return RUN_OK;
	}

	/* A call: the arguments converted, then the function run. */
	if (entry->kind != WASM_KIND_FUNCTION || count < 4U) {
		snprintf(error, room, "not a function");
		return RUN_FAILED;
	}
	type = module->functions[entry->index].type;
	status = value_arguments(module, type, words[3], numbers);
	if (status != 0) {
		snprintf(error, room, "TypeError argument");
		return RUN_FAILED;
	}
	arguments.numbers = numbers;
	arguments.references = run_arguments;
	results.numbers = given;
	results.references = run_results;
	status = vm_raw_call(run_realm, run_function, wasm_signature_shape(module, type), arguments, results);
	if (status == VM_THROWN) {
		thrown_name(error, room);
		return RUN_FAILED;
	}
	if (status != 0) {
		snprintf(error, room, "errno %d", status);
		return RUN_FAILED;
	}
	*value_count = result_values(module, type, given, values);
	return RUN_OK;
}

/* Tells whether a value is what a token expects, as the tests' harness compares. */
static int
value_matches(
	const struct run_value *value,
	const char *expected)
{
	const vm_value *objects;
	vm_value object;
	double number;
	int is_number;
	int same;

	/* A Number: Object.is's equality, which tells -0 from 0 and holds NaN equal to NaN. */
	if (expected[0] == 'n' && expected[1] == ':') {
		number = strtod(expected + 2, NULL);
		if (value->kind != RUN_NUMBER)
			return 0;
		is_number = isnan(number);
		if (is_number) {
			is_number = isnan(value->number);
			return is_number;
		}
		return memcmp(&number, &value->number, sizeof(number)) == 0;
	}
	if (expected[0] == 'b' && expected[1] == ':')
		return value->kind == RUN_BIGINT && value->big == (int64_t)strtoll(expected + 2, NULL, 10);
	/* hostref(n) or externref(n): the very object. */
	objects = NULL;
	if (expected[0] == 'h')
		objects = run_hostrefs;
	else if (expected[0] == 'e' && expected[1] == ':')
		objects = run_externrefs;
	if (objects != NULL) {
		if (value->kind != RUN_REFERENCE)
			return 0;
		object = object_of((vm_value *)objects, strtoul(expected + 2, NULL, 10));
		same = vm_same_object(value->reference, object);
		return same;
	}
	same = strcmp(expected, "canonical") == 0 || strcmp(expected, "arithmetic") == 0 || strcmp(expected, "anynan") == 0;
	if (same) {
		if (value->kind != RUN_NUMBER)
			return 0;
		is_number = isnan(value->number);
		return is_number;
	}
	same = strcmp(expected, "func") == 0;
	if (same) {
		if (value->kind != RUN_REFERENCE)
			return 0;
		same = wasm_value_is_function(value->reference);
		return same;
	}
	same = strcmp(expected, "extern") == 0;
	if (same)
		return value->kind != RUN_REFERENCE || value->reference != VM_VALUE_NULL;
	same = strcmp(expected, "null") == 0 || strcmp(expected, "refnull") == 0;
	return same && value->kind == RUN_REFERENCE && value->reference == VM_VALUE_NULL;
}

/* Tells whether the values are the expected ones. */
static int
expected_matches(
	const struct run_value *values,
	uint32_t count,
	char *expected,
	char *reason,
	size_t room)
{
	char *token;
	uint32_t index;
	int same;

	/* One token a value. */
	same = strcmp(expected, "-") == 0;
	if (same)
		expected = NULL;
	for (index = 0U; ; index++) {
		token = NULL;
		if (expected != NULL)
			token = strsep(&expected, ",");
		if (token == NULL)
			break;
		if (index >= count) {
			snprintf(reason, room, "%u values given", (unsigned)count);
			return 0;
		}
		same = value_matches(&values[index], token);
		if (!same) {
			snprintf(reason, room, "value %u is not %s (%g %lld)", (unsigned)index, token, values[index].number,
			    (long long)values[index].big);
			return 0;
		}
	}
	if (index != count) {
		snprintf(reason, room, "%u values given", (unsigned)count);
		return 0;
	}
	return 1;
}

/* The command a line's first word names; RUN_COMMAND_COUNT for none. */
static int
command_of(
	const char *word)
{
	int which;
	int same;

	/* Each name in turn. */
	for (which = 0; which < RUN_COMMAND_COUNT; which++) {
		same = strcmp(word, run_commands[which]);
		if (same == 0)
			break;
	}
	return which;
}

/* Runs one command. */
static void
command(
	char **words,
	uint32_t count)
{
	struct run_entry *entry;
	struct run_entry *other;
	struct run_entry *exports;
	struct wasm_shared_module *shared;
	struct run_value values[RUN_VALUES];
	enum run_state state;
	char error[160];
	char reason[256];
	const char *wanted;
	int which;
	int same;
	unsigned long line;
	uint32_t value_count;
	uint8_t *bytes;
	size_t length;
	int status;
	int passed;

	/* The kind of the command. */
	which = command_of(words[0]);
	error[0] = '\0';

	/* A new file: nothing of the last stays. */
	if (which == RUN_FILE) {
		reset_names();
		snprintf(run_file, sizeof(run_file), "%s", words[1]);
		run_number = 0U;
		return;
	}
	if (which == RUN_RESET) {
		reset_names();
		return;
	}

	/* A module, refused or read. */
	if (which == RUN_MODULE && count >= 4U) {
		entry = add_name(words[1]);
		status = read_module(words[2], &entry->shared, error, sizeof(error));
		if (status != 0) {
			entry->state = RUN_UNREAD;
			entry->shared = NULL;
			printf("refused %s %s %s\n", run_file, words[3], error);
		}
		return;
	}
	if (which == RUN_ALIAS) {
		other = find_name(words[2]);
		if (other == NULL)
			return;
		entry = add_name(words[1]);
		entry->is_instance = other->is_instance;
		entry->state = other->state;
		entry->shared = other->shared;
		entry->slot = other->slot;
		snprintf(entry->error, sizeof(entry->error), "%s", other->error);
		if (entry->shared != NULL)
			__atomic_add_fetch(&entry->shared->uses, 1, __ATOMIC_RELAXED);
		return;
	}
	if (which == RUN_REGISTER) {
		other = find_name(words[2]);
		if (other == NULL || other->state == RUN_FAILED || run_registered_count >= RUN_REGISTERED)
			return;
		length = decode_hex(words[1], &bytes);
		run_registry[run_registered_count].bytes = bytes;
		run_registry[run_registered_count].length = length;
		run_registry[run_registered_count].instance = other;
		run_registered_count++;
		return;
	}

	/* A module that must be refused. */
	if (which == RUN_INVALID) {
		line = strtoul(words[2], NULL, 10);
		shared = NULL;
		status = read_module(words[1], &shared, error, sizeof(error));
		if (status == 0)
			wasm_shared_module_release(shared);
		passed = status == EINVAL || status == ENOTSUP;
		if (status == 0)
			snprintf(error, sizeof(error), "not refused");
		report(passed, line, error);
		return;
	}

	/* Instances: a check of their making, or of the error it must be. */
	if (which == RUN_INSTANCE || which == RUN_INLINE) {
		exports = NULL;
		if (which == RUN_INLINE) {
			exports = find_name(words[3]);
			line = strtoul(words[4], NULL, 10);
			if (exports != NULL && exports->state == RUN_FAILED) {
				entry = add_name(words[1]);
				entry->is_instance = 1;
				entry->state = RUN_FAILED;
				snprintf(entry->error, sizeof(entry->error), "%s", exports->error);
				return;
			}
		} else {
			line = strtoul(words[3], NULL, 10);
		}
		other = find_name(words[2]);
		entry = add_name(words[1]);
		if (exports != NULL && exports->state == RUN_UNREAD) {
			entry->is_instance = 1;
			entry->state = RUN_UNREAD;
		} else {
			instantiate(entry, other, exports);
		}
		if (entry->state == RUN_UNREAD)
			report_unread(line);
		else
			report(entry->state == RUN_OK, line, entry->error);
		return;
	}
	if (which == RUN_UNLINKABLE || which == RUN_UNINSTANTIABLE) {
		line = strtoul(words[2], NULL, 10);
		wanted = "RuntimeError";
		if (which == RUN_UNLINKABLE)
			wanted = "LinkError";
		other = find_name(words[1]);
		entry = add_name("__i");
		instantiate(entry, other, NULL);
		if (entry->state == RUN_UNREAD) {
			report_unread(line);
			return;
		}
		same = strcmp(entry->error, wanted);
		passed = entry->state == RUN_FAILED && same == 0;
		if (entry->state == RUN_OK)
			snprintf(entry->error, sizeof(entry->error), "instantiated");
		report(passed, line, entry->error);
		return;
	}

	/* The actions. */
	if (which == RUN_RETURN) {
		line = strtoul(words[1], NULL, 10);
		state = action(words + 3, count - 3U, values, &value_count, error, sizeof(error));
		if (state == RUN_UNREAD)
			report_unread(line);
		else if (state == RUN_FAILED)
			report(0, line, error);
		else {
			passed = expected_matches(values, value_count, words[2], reason, sizeof(reason));
			report(passed, line, reason);
		}
		return;
	}
	line = strtoul(words[1], NULL, 10);
	state = action(words + 2, count - 2U, values, &value_count, error, sizeof(error));
	if (state == RUN_UNREAD) {
		report_unread(line);
		return;
	}
	if (which == RUN_RUN) {
		report(state == RUN_OK, line, error);
		return;
	}
	wanted = "RangeError";
	if (which == RUN_TRAP)
		wanted = "RuntimeError";
	if (which == RUN_EXCEPTION)
		wanted = "exception";
	same = strcmp(error, wanted);
	passed = state == RUN_FAILED && same == 0;
	if (state == RUN_OK)
		snprintf(error, sizeof(error), "returned");
	report(passed, line, error);
}
