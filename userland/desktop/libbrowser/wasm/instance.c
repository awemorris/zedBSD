/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Making instances of WebAssembly (wasm/instance.h).
 *
 * An instance is made in the order of the specification: every import is
 * checked against what the module declares before anything is made or
 * written; then the table of functions (empty), the tables, the memory, the
 * tags and the globals; then the references of every segment of elements; then the
 * active segments of elements and of data are written in order, each dropped
 * once written; and the start function is called.  A segment that does not
 * fit, or a start function that traps, ends the making with what was written
 * before it left in place, which shows through what the module imports.
 *
 * A function the module defines has one value for each instance, made when it
 * is first needed and compiled when it is first called (host.c).
 */

#include "vm/internal.h"
#include "wasm/instance.h"
#include "wasm/reader.h"
#include "wasm/store.h"
#include "wasm/validate.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INSTANCE_MESSAGE_ROOM	192U

static void instance_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void instance_finalize(struct vm_heap *heap, struct vm_native *native);
static struct wasm_instance *instance_of(vm_value value);
static int instance_match(struct vm_realm *realm, const char *who, const struct wasm_shared_module *shared, const vm_value *imports);
static int instance_match_function(struct vm_realm *realm, const char *who, const struct wasm_shared_module *shared, uint32_t number, vm_value value);
static int instance_match_table(struct vm_realm *realm, const char *who, const struct wasm_module *module, uint32_t number, vm_value value);
static int instance_match_memory(struct vm_realm *realm, const char *who, const struct wasm_module *module, uint32_t number, vm_value value);
static int instance_match_global(struct vm_realm *realm, const char *who, const struct wasm_module *module, uint32_t number, vm_value value);
static int instance_match_tag(struct vm_realm *realm, const char *who, const struct wasm_shared_module *shared, uint32_t number, vm_value value);
static int instance_link_text(struct vm_realm *realm, const char *text);
static int instance_allocate(struct wasm_instance *instance, struct wasm_shared_module *shared);
static int instance_imports(struct vm_realm *realm, struct wasm_instance *instance, const vm_value *imports);
static int instance_definitions(struct vm_realm *realm, const char *who, struct wasm_instance *instance);
static int instance_segments(struct vm_realm *realm, struct wasm_instance *instance);
static int instance_segment(struct vm_realm *realm, struct wasm_instance *instance, uint32_t number, uint64_t *stack);
static int instance_write_elements(struct vm_realm *realm, const char *who, struct wasm_instance *instance);
static int instance_write_data(struct vm_realm *realm, const char *who, struct wasm_instance *instance);
static int instance_start(struct vm_realm *realm, struct wasm_instance *instance);
static int instance_expression(struct vm_realm *realm, struct wasm_instance *instance, struct wasm_span span, uint64_t *number, vm_value *reference);
static int instance_constant(struct vm_realm *realm, struct wasm_instance *instance, struct wasm_reader *reader, uint64_t *stack, uint64_t *number, vm_value *reference);

/* The class of an instance's body: it traces what it reaches and frees its arrays. */
static const struct vm_native_class instance_class = {
	{ "wasm-instance", instance_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	instance_finalize,
	NULL,
	0U
};

/*
 * Takes a module, which wasm_module_check passed, to be shared by instances,
 * and numbers each of its types.
 *
 * On success the module is the shared one's, which starts with one user.
 * Returns 0, or an errno value, and the module stays the caller's.  Any
 * thread may call it.
 */
int
wasm_module_share(
	struct wasm_module *module,
	struct wasm_shared_module **shared)
{
	const struct wasm_signature *signature;
	struct wasm_shared_module *made;
	uint32_t index;
	int status;

	/* Nothing is made yet. */
	*shared = NULL;

	/* The shared module and the numbers of its types. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->type_numbers = calloc((size_t)module->type_count + 1U, sizeof(*made->type_numbers));
	if (made->type_numbers == NULL) {
		free(made);
		return ENOMEM;
	}

	/* One number for each type, the same as every other module's type of the same values. */
	for (index = 0U; index < module->type_count; index++) {
		signature = &module->types[index];
		status = wasm_type_number(module->value_types + signature->first, signature->parameters, signature->results,
		    &made->type_numbers[index]);
		if (status != 0) {
			free(made->type_numbers);
			free(made);
			return status;
		}
	}

	/* Succeeded: the module is shared, with its first user. */
	made->module = module;
	made->uses = 1;
	*shared = made;
	return 0;
}

/*
 * Takes one more use of a shared module, for a holder of its own, which gives
 * it up with wasm_shared_module_release.  Any thread may take one.
 */
void
wasm_shared_module_keep(
	struct wasm_shared_module *shared)
{
	/* The caller's own use keeps the module alive meanwhile. */
	portable_atomic_fetch_add(&shared->uses, 1, PORTABLE_RELAXED);
}

/*
 * Gives up one use of a shared module, and frees it and the module with the
 * last.  NULL does nothing.
 */
void
wasm_shared_module_release(
	struct wasm_shared_module *shared)
{
	int uses;

	/* There is none. */
	if (shared == NULL)
		return;

	/* The others still use it; they may be on other threads. */
	uses = portable_atomic_fetch_sub(&shared->uses, 1, PORTABLE_ACQ_REL);
	if (uses != 1)
		return;

	/* The last: the module and the numbers. */
	wasm_module_free(shared->module);
	free(shared->type_numbers);
	free(shared);
}

/*
 * Makes a body with no module and nothing in it, which the loop may be given:
 * its host is this part's and its memory is none.
 *
 * The value of its cell is stored in result, which the caller has pinned.
 * Returns 0, or ENOMEM.  It never collects.
 */
int
wasm_instance_body_new(
	struct vm_heap *heap,
	vm_value *result)
{
	struct wasm_instance *instance;
	struct vm_native *native;

	/* The body is all zero after its header. */
	native = vm_native_new(heap, &instance_class, sizeof(*instance));
	if (native == NULL)
		return ENOMEM;

	/* What an empty one has. */
	instance = (struct wasm_instance *)(void *)native;
	instance->raw.host = &wasm_instance_host;
	instance->raw.memory = &vm_raw_no_memory;
	instance->memory = VM_VALUE_EMPTY;
	instance->callee = VM_VALUE_EMPTY;

	/* Succeeded: the value of the body. */
	*result = vm_value_cell(native);
	return 0;
}

/* Tells whether a value is a function of WebAssembly's, compiled or not. */
int
wasm_value_is_function(
	vm_value value)
{
	const struct vm_cell *cell;
	const struct vm_code *code;
	int is_cell;

	/* A number or a constant is no function. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* Nor is a cell of another type. */
	cell = vm_value_as_cell(value);
	if (cell->type != &vm_function_type)
		return 0;

	/* A function of JavaScript's or a native one has no code of WebAssembly's. */
	code = vm_function_fixed_part(value)->code;
	if (code == NULL || (code->flags & VM_CODE_WASM) == 0U)
		return 0;

	/* It is one. */
	return 1;
}

/*
 * Makes an instance of a shared module with its imports, and runs its start
 * function; the messages of its errors are headed "WebAssembly.Instance()".
 *
 * imports has a value for each import of the module, in slots the collector
 * knows.  The instance's value is stored in result, which the caller has
 * pinned; on a failure result is undefined.  Returns 0, VM_THROWN with a
 * LinkError, a RuntimeError or what the start function threw, or an errno
 * value.  It may collect.
 */
int
wasm_instance_new(
	struct vm_realm *realm,
	struct wasm_shared_module *shared,
	const vm_value *imports,
	vm_value *result)
{
	int status;

	/* The constructor's name heads the messages. */
	status = wasm_instance_new_for(realm, "WebAssembly.Instance()", shared, imports, result);
	if (status != 0)
		return status;

	/* Succeeded: the instance. */
	return 0;
}

/*
 * Makes an instance as wasm_instance_new does, with who heading the messages
 * of the errors.
 */
int
wasm_instance_new_for(
	struct vm_realm *realm,
	const char *who,
	struct wasm_shared_module *shared,
	const vm_value *imports,
	vm_value *result)
{
	struct vm_heap *heap;
	struct wasm_instance *instance;
	vm_value self;
	size_t mark;
	int status;

	/* Nothing is made yet. */
	*result = VM_VALUE_UNDEFINED;

	/* The imports fit before anything is made. */
	status = instance_match(realm, who, shared, imports);
	if (status != 0)
		return status;

	/* The instance, held while it is made. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &self);
	status = wasm_instance_body_new(heap, &self);
	if (status != 0) {
		vm_pin_leave(heap, mark);
		return status;
	}

	/* The body is fixed, so its address holds while it is pinned. */
	instance = (struct wasm_instance *)(void *)vm_value_as_cell(self);
	status = instance_allocate(instance, shared);
	if (status == 0)
		status = instance_imports(realm, instance, imports);
	if (status == 0)
		status = instance_definitions(realm, who, instance);
	if (status == 0)
		status = instance_segments(realm, instance);
	if (status == 0)
		status = instance_write_elements(realm, who, instance);
	if (status == 0)
		status = instance_write_data(realm, who, instance);
	if (status == 0)
		status = instance_start(realm, instance);
	if (status == 0)
		*result = self;
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the instance. */
	return 0;
}

/*
 * Gives the value of an export of an instance, by its place in the module's
 * list of exports: a function, or the body of a table, the memory, a global or
 * a tag.
 *
 * instance is a slot the collector knows.  Stored in result, which the caller
 * has pinned.  Returns 0, EINVAL (no instance, or no such export), or an
 * errno value.  A function is made when it is not there; it may collect.
 */
int
wasm_instance_export(
	struct vm_realm *realm,
	const vm_value *instance,
	uint32_t index,
	vm_value *result)
{
	struct wasm_instance *own;
	const struct wasm_module *module;
	const struct wasm_export *entry;
	int status;

	/* Nothing yet. */
	*result = VM_VALUE_UNDEFINED;

	/* The instance and the export. */
	own = instance_of(*instance);
	if (own == NULL || own->shared == NULL)
		return EINVAL;
	module = own->shared->module;
	if (index >= module->export_count)
		return EINVAL;
	entry = &module->exports[index];

	/* What the export names. */
	switch (entry->kind) {
	case WASM_KIND_FUNCTION:
		status = wasm_instance_function(realm, own, entry->index);
		if (status != 0)
			return status;
		*result = own->raw.functions[entry->index];
		break;
	case WASM_KIND_TABLE:
		*result = own->table_values[entry->index];
		break;
	case WASM_KIND_MEMORY:
		*result = own->memory;
		break;
	case WASM_KIND_TAG:
		*result = own->tag_values[entry->index];
		break;
	default:
		*result = own->global_values[entry->index];
		break;
	}

	/* Succeeded: the value of the export. */
	return 0;
}

/*
 * Throws the LinkError of an import of a module: who, the import's number and
 * the names it is taken by, then text.
 *
 * Returns VM_THROWN, or ENOMEM when the message cannot be made.
 */
int
wasm_instance_link_error(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	uint32_t number,
	const char *text)
{
	const struct wasm_import *import;
	char *message;
	size_t room;
	int status;

	/* Room for the names, which may be any length, and the rest. */
	import = &module->imports[number];
	room = strlen(who) + strlen(text) + import->module.length + import->name.length + INSTANCE_MESSAGE_ROOM;
	message = malloc(room);
	if (message == NULL)
		return ENOMEM;

	/* The message, as browsers write it. */
	snprintf(message, room, "%s: Import #%u \"%.*s\" \"%.*s\": %s", who, (unsigned)number,
	    (int)import->module.length, (const char *)module->bytes + import->module.offset,
	    (int)import->name.length, (const char *)module->bytes + import->name.offset, text);
	status = instance_link_text(realm, message);
	free(message);

	/* Thrown. */
	return status;
}

/* Reports the body of the instance an object a script sees shows, or NULL. */
struct wasm_instance *
wasm_instance_of_object(
	vm_value value)
{
	struct vm_native *native;

	/* The body of the object, when it is an instance's. */
	native = vm_native_of(value, &instance_class);
	if (native == NULL)
		return NULL;

	/* It is the body. */
	return (struct wasm_instance *)(void *)native;
}

/* Visits what an instance's body reaches. */
static void
instance_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_instance *instance;
	uint32_t index;

	/* The memory, the callee and the exports; an empty slot is passed over. */
	instance = (struct wasm_instance *)(void *)cell;
	vm_visit_value(visitor, &instance->exports);
	vm_visit_value(visitor, &instance->memory);
	vm_visit_value(visitor, &instance->callee);

	/* The functions, tables, globals and tags, whose counts are set with their arrays. */
	vm_visit_values(visitor, instance->raw.functions, instance->raw.function_count);
	vm_visit_values(visitor, instance->table_values, instance->raw.table_count);
	vm_visit_values(visitor, instance->global_values, instance->raw.global_count);
	vm_visit_values(visitor, instance->tag_values, instance->raw.tag_count);

	/* The references left of each segment. */
	for (index = 0U; index < instance->raw.element_count; index++)
		vm_visit_values(visitor, instance->elements[index].items, instance->elements[index].count);
}

/* Frees the arrays of a dead instance and gives up its module. */
static void
instance_finalize(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct wasm_instance *instance;
	uint32_t index;

	/* The heap counts nothing of them. */
	(void)heap;

	/* A body that is all zero has no arrays; a count is set only once its arrays are. */
	instance = (struct wasm_instance *)(void *)native;
	for (index = 0U; index < instance->raw.element_count; index++)
		free(instance->elements[index].items);
	free(instance->elements);
	free(instance->data_dropped);
	free(instance->raw.functions);
	free(instance->raw.tables);
	free(instance->table_values);
	free(instance->raw.globals);
	free(instance->global_values);
	free(instance->tag_values);
	wasm_shared_module_release(instance->shared);
}

/* Reports the instance body a value is, or NULL. */
static struct wasm_instance *
instance_of(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* A number or a constant is no body. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return NULL;

	/* A cell of another type is not one either. */
	cell = vm_value_as_cell(value);
	if (cell->type != &instance_class.cell)
		return NULL;

	/* It is the body. */
	return (struct wasm_instance *)(void *)cell;
}

/* Checks every import against what the module declares, writing nothing: 0, or VM_THROWN with a LinkError. */
static int
instance_match(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_shared_module *shared,
	const vm_value *imports)
{
	const struct wasm_module *module;
	uint32_t number;
	int status;

	/* Each import, in the module's order. */
	module = shared->module;
	for (number = 0U; number < module->import_count; number++) {
		status = 0;
		switch (module->imports[number].kind) {
		case WASM_KIND_FUNCTION:
			status = instance_match_function(realm, who, shared, number, imports[number]);
			break;
		case WASM_KIND_TABLE:
			status = instance_match_table(realm, who, module, number, imports[number]);
			break;
		case WASM_KIND_MEMORY:
			status = instance_match_memory(realm, who, module, number, imports[number]);
			break;
		case WASM_KIND_TAG:
			status = instance_match_tag(realm, who, shared, number, imports[number]);
			break;
		default:
			status = instance_match_global(realm, who, module, number, imports[number]);
			break;
		}
		if (status != 0)
			return status;
	}

	/* Succeeded: they all fit. */
	return 0;
}

/* An imported function is one of WebAssembly's of the very type the module declares. */
static int
instance_match_function(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_shared_module *shared,
	uint32_t number,
	vm_value value)
{
	const struct wasm_module *module;
	const struct wasm_function *function;
	const struct vm_code *code;
	int is_function;
	int matches;
	int status;

	/* The type the module declares for it. */
	module = shared->module;
	function = &module->functions[module->imports[number].index];

	/* A function of WebAssembly's of the same number of type. */
	matches = 0;
	is_function = wasm_value_is_function(value);
	if (is_function != 0) {
		code = vm_function_fixed_part(value)->code;
		if (code->raw_type == shared->type_numbers[function->type])
			matches = 1;
	}

	/* It is not. */
	if (matches == 0) {
		status = wasm_instance_link_error(realm, who, module, number, "imported function does not match the expected type");
		return status;
	}

	/* Succeeded: it fits. */
	return 0;
}

/* An imported table holds references of the declared type, and is at least as large and no looser a limit. */
static int
instance_match_table(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	uint32_t number,
	vm_value value)
{
	const struct wasm_table_type *declared;
	const struct wasm_table *table;
	char text[INSTANCE_MESSAGE_ROOM];
	uint32_t index;
	int is_function;
	int matches;
	int status;

	/* A table of the same type of reference. */
	declared = &module->tables[module->imports[number].index];
	table = wasm_table_of(value);
	matches = 0;
	if (table != NULL && table->type == declared->element)
		matches = 1;

	/* A table of functions holds only nulls and functions, which the code calls without a look. */
	if (matches != 0 && table->type == WASM_TYPE_FUNCREF) {
		for (index = 0U; index < table->raw.count; index++) {
			if (table->raw.items[index] == VM_VALUE_NULL)
				continue;
			is_function = wasm_value_is_function(table->raw.items[index]);
			if (is_function == 0) {
				matches = 0;
				break;
			}
		}
	}

	/* The type is wrong. */
	if (matches == 0) {
		status = wasm_instance_link_error(realm, who, module, number, "imported table does not match the expected type");
		return status;
	}

	/* Its size is at least the declared least. */
	if (table->raw.count < declared->limits.minimum) {
		snprintf(text, sizeof(text), "%s: table import %u is smaller than initial %u, got %u", who,
		    (unsigned)number, (unsigned)declared->limits.minimum, (unsigned)table->raw.count);
		status = instance_link_text(realm, text);
		return status;
	}

	/* A declared most: the table has one, and it is no larger. */
	if (declared->limits.maximum == WASM_NONE)
		return 0;
	if (table->maximum == WASM_NONE) {
		snprintf(text, sizeof(text), "%s: table import %u has no maximum length; required: %u", who,
		    (unsigned)number, (unsigned)declared->limits.maximum);
		status = instance_link_text(realm, text);
		return status;
	}
	if (table->maximum > declared->limits.maximum) {
		snprintf(text, sizeof(text),
		    "%s: table import %u has a larger maximum size %u than the module's declared maximum %u", who,
		    (unsigned)number, (unsigned)table->maximum, (unsigned)declared->limits.maximum);
		status = instance_link_text(realm, text);
		return status;
	}

	/* Succeeded: it fits. */
	return 0;
}

/* An imported memory has at least the declared pages now and no looser a most. */
static int
instance_match_memory(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	uint32_t number,
	vm_value value)
{
	const struct wasm_memory *memory;
	char text[INSTANCE_MESSAGE_ROOM];
	uint32_t pages;
	int status;

	/* A memory. */
	memory = wasm_memory_of(value);
	if (memory == NULL) {
		status = wasm_instance_link_error(realm, who, module, number, "memory import must be a WebAssembly.Memory object");
		return status;
	}

	/* Its size now is at least the declared least. */
	pages = memory->block->pages;
	if (pages < module->memory.minimum) {
		snprintf(text, sizeof(text), "memory import has %u pages which is smaller than the declared initial of %u",
		    (unsigned)pages, (unsigned)module->memory.minimum);
		status = wasm_instance_link_error(realm, who, module, number, text);
		return status;
	}

	/* A declared most: the memory has one, and it is no larger. */
	if (module->memory.maximum == WASM_NONE)
		return 0;
	if (memory->maximum == WASM_NONE) {
		snprintf(text, sizeof(text), "memory import has no maximum limit, expected at most %u", (unsigned)module->memory.maximum);
		status = wasm_instance_link_error(realm, who, module, number, text);
		return status;
	}
	if (memory->maximum > module->memory.maximum) {
		snprintf(text, sizeof(text), "memory import has a larger maximum size %u than the module's declared maximum %u",
		    (unsigned)memory->maximum, (unsigned)module->memory.maximum);
		status = wasm_instance_link_error(realm, who, module, number, text);
		return status;
	}

	/* Succeeded: it fits. */
	return 0;
}

/* An imported global has the declared type and may change as declared. */
static int
instance_match_global(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	uint32_t number,
	vm_value value)
{
	const struct wasm_global *declared;
	const struct wasm_variable *variable;
	int is_function;
	int status;

	/* A global. */
	declared = &module->globals[module->imports[number].index];
	variable = wasm_variable_of(value);
	if (variable == NULL) {
		status = wasm_instance_link_error(realm, who, module, number, "imported global does not match the expected type");
		return status;
	}

	/* One that the module may change is changeable, and the reverse. */
	if (variable->changes != declared->changes) {
		status = wasm_instance_link_error(realm, who, module, number, "imported global does not match the expected mutability");
		return status;
	}

	/* The same type. */
	if (variable->type != declared->type) {
		status = wasm_instance_link_error(realm, who, module, number, "imported global does not match the expected type");
		return status;
	}

	/* A global of a function holds null or a function, which the code calls without a look. */
	if (variable->type == WASM_TYPE_FUNCREF && variable->reference != VM_VALUE_NULL) {
		is_function = wasm_value_is_function(variable->reference);
		if (is_function == 0) {
			status = wasm_instance_link_error(realm, who, module, number, "imported global does not match the expected type");
			return status;
		}
	}

	/* Succeeded: it fits. */
	return 0;
}

/* An imported tag is a tag of the very type the module declares. */
static int
instance_match_tag(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_shared_module *shared,
	uint32_t number,
	vm_value value)
{
	const struct wasm_module *module;
	const struct wasm_tag *declared;
	const struct wasm_tag_body *tag;
	int status;

	/* A tag. */
	module = shared->module;
	declared = &module->tags[module->imports[number].index];
	tag = wasm_tag_of(value);
	if (tag == NULL) {
		status = wasm_instance_link_error(realm, who, module, number, "tag import requires a WebAssembly.Tag");
		return status;
	}

	/* Of the same number of type. */
	if (tag->type_number != shared->type_numbers[declared->type]) {
		status = wasm_instance_link_error(realm, who, module, number, "imported tag does not match the expected type");
		return status;
	}

	/* Succeeded: it fits. */
	return 0;
}

/* Throws a LinkError with a message. */
static int
instance_link_text(
	struct vm_realm *realm,
	const char *text)
{
	int status;

	/* The error. */
	status = wasm_throw(realm, WASM_ERROR_LINK, text);
	return status;
}

/*
 * Gives a body its module and the arrays its module asks for; the counts the
 * loop's check reads are set with them.  0 or ENOMEM.  It never collects.
 */
static int
instance_allocate(
	struct wasm_instance *instance,
	struct wasm_shared_module *shared)
{
	const struct wasm_module *module;
	vm_value *functions;
	vm_value *table_values;
	vm_value *global_values;
	vm_value *tag_values;
	struct vm_raw_table **tables;
	uint64_t **globals;
	struct wasm_segment *elements;

	/* The module, one more user of it. */
	module = shared->module;
	wasm_shared_module_keep(shared);
	instance->shared = shared;

	/* The functions, all empty. */
	functions = calloc((size_t)module->function_count + 1U, sizeof(*functions));
	if (functions == NULL)
		return ENOMEM;
	instance->raw.functions = functions;
	instance->raw.function_count = module->function_count;

	/* The tables: what the loop reaches and the bodies. */
	tables = calloc((size_t)module->table_count + 1U, sizeof(*tables));
	if (tables == NULL)
		return ENOMEM;
	instance->raw.tables = tables;
	table_values = calloc((size_t)module->table_count + 1U, sizeof(*table_values));
	if (table_values == NULL)
		return ENOMEM;
	instance->table_values = table_values;
	instance->raw.table_count = module->table_count;

	/* The globals: where their bits are, and the bodies. */
	globals = calloc((size_t)module->global_count + 1U, sizeof(*globals));
	if (globals == NULL)
		return ENOMEM;
	instance->raw.globals = globals;
	global_values = calloc((size_t)module->global_count + 1U, sizeof(*global_values));
	if (global_values == NULL)
		return ENOMEM;
	instance->global_values = global_values;
	instance->raw.global_count = module->global_count;

	/* The tags' bodies. */
	tag_values = calloc((size_t)module->tag_count + 1U, sizeof(*tag_values));
	if (tag_values == NULL)
		return ENOMEM;
	instance->tag_values = tag_values;
	instance->raw.tag_count = module->tag_count;

	/* The segments. */
	elements = calloc((size_t)module->element_count + 1U, sizeof(*elements));
	if (elements == NULL)
		return ENOMEM;
	instance->elements = elements;
	instance->raw.element_count = module->element_count;
	instance->data_dropped = calloc((size_t)module->data_count + 1U, sizeof(*instance->data_dropped));
	if (instance->data_dropped == NULL)
		return ENOMEM;
	instance->raw.data_count = module->data_count;

	/* Succeeded: the arrays are there. */
	return 0;
}

/* Puts the imports, which fit, in their places.  Nothing collects. */
static int
instance_imports(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	const vm_value *imports)
{
	struct vm_heap *heap;
	const struct wasm_module *module;
	const struct wasm_import *import;
	struct wasm_table *table;
	struct wasm_memory *memory;
	struct wasm_variable *variable;
	uint32_t number;
	uint32_t index;
	int is_reference;

	/* Each import goes where its index says. */
	heap = realm->heap;
	module = instance->shared->module;
	for (number = 0U; number < module->import_count; number++) {
		import = &module->imports[number];
		index = import->index;
		switch (import->kind) {
		case WASM_KIND_FUNCTION:
			vm_native_write(heap, &instance->raw.native, &instance->raw.functions[index], imports[number]);
			break;
		case WASM_KIND_TABLE:
			table = wasm_table_of(imports[number]);
			vm_native_write(heap, &instance->raw.native, &instance->table_values[index], imports[number]);
			instance->raw.tables[index] = &table->raw;
			break;
		case WASM_KIND_MEMORY:
			memory = wasm_memory_of(imports[number]);
			vm_native_write(heap, &instance->raw.native, &instance->memory, imports[number]);
			instance->raw.memory = &memory->block->raw;
			break;
		case WASM_KIND_TAG:
			vm_native_write(heap, &instance->raw.native, &instance->tag_values[index], imports[number]);
			break;
		default:
			variable = wasm_variable_of(imports[number]);
			vm_native_write(heap, &instance->raw.native, &instance->global_values[index], imports[number]);
			is_reference = wasm_type_is_reference(variable->type);
			if (is_reference == 0)
				instance->raw.globals[index] = &variable->bits;
			break;
		}
	}

	/* Succeeded: the imports are in. */
	return 0;
}

/* Makes the tables, the memory, the tags and the globals the module defines. */
static int
instance_definitions(
	struct vm_realm *realm,
	const char *who,
	struct wasm_instance *instance)
{
	struct vm_heap *heap;
	const struct wasm_module *module;
	const struct wasm_table_type *type;
	const struct wasm_global *global;
	struct wasm_memory *memory;
	struct wasm_variable *variable;
	struct wasm_table *table;
	char text[INSTANCE_MESSAGE_ROOM];
	uint64_t bits;
	vm_value reference;
	vm_value made;
	uint32_t index;
	size_t mark;
	int is_reference;
	int status;

	/* What is made is held until it is in the instance. */
	heap = realm->heap;
	module = instance->shared->module;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &reference);
	vm_pin_local(heap, &made);
	status = 0;

	/* The tables, of nulls. */
	for (index = module->imported_tables; status == 0 && index < module->table_count; index++) {
		type = &module->tables[index];
		status = wasm_table_new(heap, type->element, type->limits, VM_VALUE_NULL, &made);
		if (status == 0) {
			table = wasm_table_of(made);
			vm_native_write(heap, &instance->raw.native, &instance->table_values[index], made);
			instance->raw.tables[index] = &table->raw;
		}
	}

	/* The memory, which may be larger than can be had: a RangeError, and the page goes on. */
	if (status == 0 && module->has_memory != 0U && module->memory_imported == 0U) {
		status = wasm_memory_new(heap, module->memory, &made);
		if (status == ENOMEM) {
			snprintf(text, sizeof(text), "%s: Out of memory: Cannot allocate Wasm memory for new instance", who);
			status = vm_throw_range_error(realm, text);
		}
		if (status == 0) {
			memory = wasm_memory_of(made);
			vm_native_write(heap, &instance->raw.native, &instance->memory, made);
			instance->raw.memory = &memory->block->raw;
		}
	}

	/* The tags, each a body of its own, which no other instance has. */
	for (index = module->imported_tags; status == 0 && index < module->tag_count; index++) {
		status = wasm_tag_new(heap, instance->shared->type_numbers[module->tags[index].type], 0, &made);
		if (status == 0)
			vm_native_write(heap, &instance->raw.native, &instance->tag_values[index], made);
	}

	/* The globals, in order: each expression sees the globals before it. */
	for (index = module->imported_globals; status == 0 && index < module->global_count; index++) {
		global = &module->globals[index];
		bits = 0U;
		reference = VM_VALUE_NULL;
		status = instance_expression(realm, instance, global->start, &bits, &reference);
		if (status != 0)
			break;
		status = wasm_variable_new(heap, global->type, global->changes, bits, reference, &made);
		if (status == 0) {
			variable = wasm_variable_of(made);
			vm_native_write(heap, &instance->raw.native, &instance->global_values[index], made);
			is_reference = wasm_type_is_reference(global->type);
			if (is_reference == 0)
				instance->raw.globals[index] = &variable->bits;
		}
	}
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: they are made. */
	return 0;
}

/* Makes the references of every segment of elements that is written or kept. */
static int
instance_segments(
	struct vm_realm *realm,
	struct wasm_instance *instance)
{
	const struct wasm_module *module;
	const struct wasm_elements *elements;
	uint64_t *stack;
	uint32_t index;
	int status;

	/* Each segment; a declared one is dropped at once and needs no references. */
	module = instance->shared->module;
	for (index = 0U; index < module->element_count; index++) {
		elements = &module->elements[index];
		if (elements->mode == WASM_SEGMENT_DECLARED)
			continue;

		/* The stack of an expression is no deeper than the bytes of the list. */
		stack = malloc(((size_t)elements->items.length + 1U) * sizeof(*stack));
		if (stack == NULL)
			return ENOMEM;
		status = instance_segment(realm, instance, index, stack);
		free(stack);
		if (status != 0)
			return status;
	}

	/* Succeeded: the references are made. */
	return 0;
}

/* Makes the references of one segment of elements, from its expressions or its functions' numbers. */
static int
instance_segment(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	uint32_t number,
	uint64_t *stack)
{
	struct vm_heap *heap;
	const struct wasm_module *module;
	const struct wasm_elements *elements;
	struct wasm_segment *segment;
	struct wasm_reader reader;
	struct wasm_error error;
	uint64_t bits;
	vm_value reference;
	vm_value *items;
	uint32_t index;
	uint32_t function;
	size_t mark;
	int status;

	/* The references, visited as far as they are filled. */
	heap = realm->heap;
	module = instance->shared->module;
	elements = &module->elements[number];
	segment = &instance->elements[number];
	items = calloc((size_t)elements->count + 1U, sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	segment->items = items;

	/* The list of the segment in the module's bytes. */
	memset(&reader, 0, sizeof(reader));
	reader.bytes = module->bytes;
	reader.error = &error;
	reader.at = elements->items.offset;
	reader.end = elements->items.offset + elements->items.length;

	/* Each item: an expression, or the number of a function. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &reference);
	status = 0;
	for (index = 0U; index < elements->count; index++) {
		reference = VM_VALUE_NULL;
		if (elements->expressions != 0U) {
			status = instance_constant(realm, instance, &reader, stack, &bits, &reference);
		} else {
			status = wasm_read_u32(&reader, &function, "function");
			if (status == 0)
				status = wasm_instance_function(realm, instance, function);
			if (status == 0)
				reference = instance->raw.functions[function];
		}
		if (status != 0)
			break;
		vm_native_write(heap, &instance->raw.native, &items[index], reference);
		segment->count = index + 1U;
	}
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the segment has its references. */
	return 0;
}

/* Writes the active segments of elements into their tables in order, and drops those and the declared ones. */
static int
instance_write_elements(
	struct vm_realm *realm,
	const char *who,
	struct wasm_instance *instance)
{
	const struct wasm_module *module;
	const struct wasm_elements *elements;
	struct wasm_segment *segment;
	struct wasm_table *table;
	char text[INSTANCE_MESSAGE_ROOM];
	uint64_t offset;
	vm_value reference;
	uint32_t index;
	int status;

	/* Each segment in the order of the module. */
	module = instance->shared->module;
	for (index = 0U; index < module->element_count; index++) {
		elements = &module->elements[index];
		segment = &instance->elements[index];
		if (elements->mode != WASM_SEGMENT_ACTIVE)
			continue;

		/* Where it goes, an i32. */
		reference = VM_VALUE_NULL;
		status = instance_expression(realm, instance, elements->place, &offset, &reference);
		if (status != 0)
			return status;

		/* The whole segment fits, or nothing of it is written. */
		table = wasm_table_of(instance->table_values[elements->table]);
		status = wasm_table_init(realm->heap, table, (uint32_t)offset, segment->items, segment->count);
		if (status != 0) {
			snprintf(text, sizeof(text), "%s: table index is out of bounds", who);
			status = wasm_throw(realm, WASM_ERROR_RUNTIME, text);
			return status;
		}

		/* It was used. */
		segment->count = 0U;
	}

	/* Succeeded: the segments are in the tables. */
	return 0;
}

/* Writes the active segments of data into the memory in order, and drops them. */
static int
instance_write_data(
	struct vm_realm *realm,
	const char *who,
	struct wasm_instance *instance)
{
	const struct wasm_module *module;
	const struct wasm_data *data;
	char text[INSTANCE_MESSAGE_ROOM];
	uint64_t offset;
	uint64_t size;
	vm_value reference;
	uint32_t index;
	int status;

	/* Each segment in the order of the module. */
	module = instance->shared->module;
	for (index = 0U; index < module->data_count; index++) {
		data = &module->data[index];
		if (data->mode != WASM_SEGMENT_ACTIVE)
			continue;

		/* Where it goes, an i32. */
		reference = VM_VALUE_NULL;
		status = instance_expression(realm, instance, data->place, &offset, &reference);
		if (status != 0)
			return status;

		/* The whole segment fits, or nothing of it is written. */
		size = instance->raw.memory->size;
		if (offset + data->bytes.length > size) {
			snprintf(text, sizeof(text), "%s: data segment %u is out of bounds (offset %u, length %u, memory size %llu)", who,
			    (unsigned)index, (unsigned)offset, (unsigned)data->bytes.length, (unsigned long long)size);
			status = wasm_throw(realm, WASM_ERROR_RUNTIME, text);
			return status;
		}

		/* The bytes; a memory of no page has none to copy to. */
		if (data->bytes.length != 0U)
			memcpy(instance->raw.memory->bytes + offset, module->bytes + data->bytes.offset, data->bytes.length);

		/* It was used. */
		instance->data_dropped[index] = 1U;
	}

	/* Succeeded: the segments are in the memory. */
	return 0;
}

/* Calls the start function, when the module names one. */
static int
instance_start(
	struct vm_realm *realm,
	struct wasm_instance *instance)
{
	struct vm_raw_values none;
	const struct wasm_module *module;
	vm_value function;
	size_t mark;
	int status;

	/* Most modules have none. */
	module = instance->shared->module;
	if (module->start == WASM_NONE)
		return 0;

	/* Its function, held while it runs. */
	status = wasm_instance_function(realm, instance, module->start);
	if (status != 0)
		return status;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	function = instance->raw.functions[module->start];

	/* It takes and gives nothing. */
	none.numbers = NULL;
	none.references = NULL;
	status = vm_raw_call(realm, function, VM_RAW_SHAPE(0U, 0U, 0U, 0U), none, none);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: it ran. */
	return 0;
}

/* Evaluates the constant expression of a span of the module's bytes (with its end). */
static int
instance_expression(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	struct wasm_span span,
	uint64_t *number,
	vm_value *reference)
{
	struct wasm_reader reader;
	struct wasm_error error;
	uint64_t *stack;
	int status;

	/* The stack is no deeper than the bytes of the expression. */
	stack = malloc(((size_t)span.length + 1U) * sizeof(*stack));
	if (stack == NULL)
		return ENOMEM;

	/* The expression in the module's bytes. */
	memset(&reader, 0, sizeof(reader));
	reader.bytes = instance->shared->module->bytes;
	reader.error = &error;
	reader.at = span.offset;
	reader.end = span.offset + span.length;
	status = instance_constant(realm, instance, &reader, stack, number, reference);
	free(stack);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/*
 * Evaluates the constant expression at the reader, which was checked.  A
 * number goes to number, on a stack of numbers that stack has room for; a
 * reference goes to reference, a slot the collector knows (an expression has
 * at most one reference, for no instruction of one takes it).
 */
static int
instance_constant(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	struct wasm_reader *reader,
	uint64_t *stack,
	uint64_t *number,
	vm_value *reference)
{
	const struct wasm_module *module;
	const struct wasm_variable *variable;
	struct wasm_instruction instruction;
	size_t height;
	uint8_t type;
	int is_reference;
	int status;

	/* The instructions up to the end. */
	module = instance->shared->module;
	height = 0U;
	for (;;) {
		status = wasm_instruction_read(reader, &instruction);
		if (status != 0)
			return status;

		/* Each of what a constant expression may have. */
		switch (instruction.info->code) {
		case WASM_OP_I32_CONST:
		case WASM_OP_F32_CONST:
			stack[height++] = (uint32_t)instruction.value;
			break;
		case WASM_OP_I64_CONST:
		case WASM_OP_F64_CONST:
			stack[height++] = instruction.value;
			break;
		case WASM_OP_GLOBAL_GET:
			variable = wasm_variable_of(instance->global_values[instruction.index]);
			type = module->globals[instruction.index].type;
			is_reference = wasm_type_is_reference(type);
			if (is_reference != 0) {
				*reference = variable->reference;
			} else {
				stack[height++] = variable->bits;
			}
			break;
		case WASM_OP_REF_NULL:
			*reference = VM_VALUE_NULL;
			break;
		case WASM_OP_REF_FUNC:
			status = wasm_instance_function(realm, instance, instruction.index);
			if (status != 0)
				return status;
			*reference = instance->raw.functions[instruction.index];
			break;
		case WASM_OP_I32_ADD:
			stack[height - 2U] = (uint32_t)(stack[height - 2U] + stack[height - 1U]);
			height--;
			break;
		case WASM_OP_I32_SUB:
			stack[height - 2U] = (uint32_t)(stack[height - 2U] - stack[height - 1U]);
			height--;
			break;
		case WASM_OP_I32_MUL:
			stack[height - 2U] = (uint32_t)((uint32_t)stack[height - 2U] * (uint32_t)stack[height - 1U]);
			height--;
			break;
		case WASM_OP_I64_ADD:
			stack[height - 2U] += stack[height - 1U];
			height--;
			break;
		case WASM_OP_I64_SUB:
			stack[height - 2U] -= stack[height - 1U];
			height--;
			break;
		case WASM_OP_I64_MUL:
			stack[height - 2U] *= stack[height - 1U];
			height--;
			break;
		case WASM_OP_END:
			*number = 0U;
			if (height != 0U)
				*number = stack[height - 1U];

			/* Succeeded: the expression's value. */
			return 0;
		default:
			return EINVAL;
		}
	}
}
