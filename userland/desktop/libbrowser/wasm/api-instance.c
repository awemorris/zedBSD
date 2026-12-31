/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Instance (wasm/api.h): the reading of a module's imports from
 * the object a script gives, the making of the instance, its exports object,
 * and the objects scripts see of the memories, tables and globals it exports.
 *
 * Every import is read, in the module's order, before anything is made: each
 * takes the object of the module name and its member anew, so a getter runs
 * each time.  The values read are kept by a body of their own until the
 * instance has them: the function of WebAssembly's for a function, and the
 * body for a table, a memory or a global, which for a global given as a
 * number, a reference or a function is a new one that cannot be changed.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/store.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a TypeError's text beside the module name it quotes. */
#define API_IMPORT_MESSAGE_ROOM	96U

/* What heads the messages of the constructor. */
static const char instance_who[] = "WebAssembly.Instance()";

/* What a number of a script's that cannot be a global of a number's type is told. */
static const char global_value_text[] = "global import must be a number, valid Wasm reference, or WebAssembly.Global object";

static void imports_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void imports_finalize(struct vm_heap *heap, struct vm_native *native);
static int instance_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int instance_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int instance_exports_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int api_read_import(struct vm_realm *realm, const char *who, const struct wasm_shared_module *shared, const vm_value *object,
    struct wasm_api_imports *body, uint32_t number);
static int api_take_function(struct vm_realm *realm, const char *who, const struct wasm_shared_module *shared,
    struct wasm_api_imports *body, uint32_t number, const vm_value *value);
static int api_take_table(struct vm_realm *realm, const char *who, const struct wasm_module *module, struct wasm_api_imports *body,
    uint32_t number, const vm_value *value);
static int api_take_memory(struct vm_realm *realm, const char *who, const struct wasm_module *module, struct wasm_api_imports *body,
    uint32_t number, const vm_value *value);
static int api_take_global(struct vm_realm *realm, const char *who, const struct wasm_module *module, struct wasm_api_imports *body,
    uint32_t number, const vm_value *value);
static void api_take_tag(struct vm_realm *realm, struct wasm_api_imports *body, uint32_t number, const vm_value *value);
static int api_import_type_error(struct vm_realm *realm, const char *who, const struct wasm_module *module, uint32_t number);
static int api_name_key(struct vm_realm *realm, const struct wasm_module *module, const struct wasm_span *span, vm_value *key);
static int api_exports(struct vm_realm *realm, const struct wasm_module *module, const vm_value *instance, vm_value *space);
static int api_export_one(struct vm_realm *realm, const struct wasm_module *module, const vm_value *instance, uint32_t index,
    const vm_value *space);

/* The class of the body of the imports read: it visits the values and frees their array. */
static const struct vm_native_class imports_class = {
	{ "wasm-imports", imports_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	imports_finalize,
	NULL,
	0U
};

/*
 * Puts Instance, with its prototype and its exports getter, on the namespace
 * object, a slot the collector knows.
 *
 * The prototype becomes the realm's intrinsic.  Returns 0, or an errno value.
 */
int
wasm_api_install_instance(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	vm_value prototype;
	size_t mark;
	int status;

	/* Keeps in a slot the prototype while the calls may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);

	/* The prototype, with its Symbol.toStringTag, kept among the intrinsics. */
	status = vm_object_new(realm->heap, realm->object_prototype, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_tag(realm, vm_object_of(prototype), "WebAssembly.Instance");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	realm->intrinsics[VM_INTRINSIC_WASM_INSTANCE_PROTOTYPE] = vm_object_of(prototype);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Instance", 1, instance_call, instance_construct,
	    vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The exports, an accessor scripts enumerate. */
	status = js_builtin_accessor_flags(realm, vm_object_of(prototype), "exports", instance_exports_get, NULL,
	    VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Instance. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads the imports of a module from object, a slot the collector knows
 * (undefined when none was given), into a new body whose value is put in
 * result, a slot the caller has pinned.  who heads the messages.
 *
 * Returns 0, VM_THROWN with a TypeError, a LinkError or what a getter threw,
 * or an errno value.
 */
int
wasm_api_read_imports(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_shared_module *shared,
	const vm_value *object,
	vm_value *result)
{
	const struct wasm_module *module;
	struct wasm_api_imports *body;
	struct vm_native *native;
	uint32_t number;
	int status;

	/* A module that imports anything needs the object. */
	module = shared->module;
	if (module->import_count != 0U && *object == VM_VALUE_UNDEFINED) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, "Imports argument must be present and must be an object");
		return status;
	}

	/* The body of the values, which the caller's slot keeps. */
	native = vm_native_new(realm->heap, &imports_class, sizeof(*body));
	if (native == NULL)
		return ENOMEM;
	*result = vm_value_cell(native);
	body = (struct wasm_api_imports *)(void *)native;

	/* One place for each import, all empty until read. */
	body->values = calloc((size_t)module->import_count + 1U, sizeof(*body->values));
	if (body->values == NULL)
		return ENOMEM;
	body->count = module->import_count;

	/* Reads each in the module's order. */
	for (number = 0U; number < module->import_count; number++) {
		status = api_read_import(realm, who, shared, object, body, number);
		if (status != 0)
			return status;
	}

	/* Succeeded: every import is read. */
	return 0;
}

/*
 * Makes an instance of the imports a body holds, whose value imports is a slot
 * the collector knows, runs its start function, makes its exports and the
 * object of the prototype that shows it.  who heads the messages.
 *
 * Returns 0 with the object in result, a slot the caller has pinned, or what
 * stopped the making.  It may collect and runs the start function.
 */
int
wasm_api_instance_new(
	struct vm_realm *realm,
	const char *who,
	struct wasm_shared_module *shared,
	const vm_value *imports,
	struct vm_object *prototype,
	vm_value *result)
{
	const struct wasm_api_imports *read;
	struct wasm_instance *instance;
	vm_value prototype_value;
	vm_value body;
	vm_value exports;
	vm_value made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &exports);
	vm_pin_local(realm->heap, &made);

	/* The instance of the values read, and its start. */
	read = (const struct wasm_api_imports *)(const void *)vm_value_as_cell(*imports);
	status = wasm_instance_new_for(realm, who, shared, read->values, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The exports, which the instance keeps. */
	status = api_exports(realm, shared->module, &body, &exports);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	instance = (struct wasm_instance *)(void *)vm_value_as_cell(body);
	vm_native_write(realm->heap, &instance->raw.native, &instance->exports, exports);

	/* The object that shows the instance. */
	status = vm_object_new(realm->heap, vm_object_of(prototype_value), &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_native_tie(realm->heap, &instance->raw.native, &vm_object_of(made)->cell);
	*result = made;

	/* Succeeded: the instance has its object. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes, the first time, the object scripts see of the body of a memory, a
 * table or a global, and reports the same one afterwards.  body is a slot the
 * collector knows.
 *
 * The prototype is the realm's of the kind.  Returns 0 with the object in
 * result, EINVAL for another body or a realm without the prototypes, or an
 * errno value.
 */
int
wasm_api_store_object(
	struct vm_realm *realm,
	const vm_value *body,
	vm_value *result)
{
	struct vm_native *native;
	struct vm_object *prototype;
	vm_value made;
	const void *memory;
	const void *table;
	const void *variable;
	const void *tag;
	int which;
	size_t mark;
	int status;

	/* The one made before, which a script may have added properties to since. */
	native = (struct vm_native *)(void *)vm_value_as_cell(*body);
	if (native->object != VM_VALUE_EMPTY) {
		*result = vm_value_newest(native->object);
		return 0;
	}

	/* The prototype of the body's kind. */
	memory = wasm_memory_of(*body);
	table = wasm_table_of(*body);
	variable = wasm_variable_of(*body);
	tag = wasm_tag_of(*body);
	if (memory != NULL) {
		which = VM_INTRINSIC_WASM_MEMORY_PROTOTYPE;
	} else if (table != NULL) {
		which = VM_INTRINSIC_WASM_TABLE_PROTOTYPE;
	} else if (variable != NULL) {
		which = VM_INTRINSIC_WASM_GLOBAL_PROTOTYPE;
	} else if (tag != NULL) {
		which = VM_INTRINSIC_WASM_TAG_PROTOTYPE;
	} else {
		return EINVAL;
	}
	prototype = realm->intrinsics[which];

	/* A realm with no prototype of tags shows a tag by a plain object. */
	if (prototype == NULL && tag != NULL)
		prototype = realm->object_prototype;
	if (prototype == NULL)
		return EINVAL;

	/* The object, tied to the body so that each body has one. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	status = vm_object_new(realm->heap, prototype, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_native_tie(realm->heap, native, &vm_object_of(made)->cell);
	*result = made;

	/* Succeeded: the object shows the body. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Visits the values read, those not yet read being empty. */
static void
imports_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_api_imports *body;

	/* The count is set with the array. */
	body = (struct wasm_api_imports *)(void *)cell;
	vm_visit_values(visitor, body->values, body->count);
}

/* Frees the array of a dead body of imports. */
static void
imports_finalize(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct wasm_api_imports *body;

	/* The heap counts nothing of it. */
	(void)heap;

	/* NULL for a body that never got its array. */
	body = (struct wasm_api_imports *)(void *)native;
	free(body->values);
}

/* WebAssembly.Instance() without new, which is a TypeError. */
static int
instance_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	/* The class is only constructed. */
	status = wasm_api_throw(realm, VM_ERROR_TYPE, instance_who, "WebAssembly.Instance must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Instance(module, imports): an instance of the module with the imports. */
static int
instance_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_shared_module *shared;
	struct vm_object *prototype;
	const vm_value *object;
	vm_value new_target;
	vm_value prototype_value;
	vm_value imports;
	vm_value value;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &imports);
	new_target = realm->new_target;

	/* The first argument is a Module. */
	value = js_argument(args, count, 0);
	shared = wasm_api_module_of(value);
	if (shared == NULL) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, instance_who, "Argument 0 must be a WebAssembly.Module");
		return status;
	}

	/* The second, when given, is an object or a function. */
	value = js_argument(args, count, 1);
	is_object = vm_value_is_object(value);
	if (value != VM_VALUE_UNDEFINED && !is_object) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, instance_who, "Argument 1 must be an object");
		return status;
	}
	object = &vm_undefined_slot;
	if (count > 1U)
		object = &args[1];

	/* The prototype of the class constructed, which reading may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_INSTANCE_PROTOTYPE], &prototype);
	if (status != 0)
		return status;
	prototype_value = vm_value_cell(prototype);

	/* A use of the module of its own while scripts run, given back at the end. */
	portable_atomic_fetch_add(&shared->uses, 1, PORTABLE_RELAXED);
	status = wasm_api_read_imports(realm, instance_who, shared, object, &imports);
	if (status == 0)
		status = wasm_api_instance_new(realm, instance_who, shared, &imports, vm_object_of(prototype_value), result);
	wasm_shared_module_release(shared);
	if (status != 0)
		return status;

	/* Succeeded: the result is the Instance. */
	return 0;
}

/* Instance.prototype.exports: the exports object of the instance. */
static int
instance_exports_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct wasm_instance *instance;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an Instance has them. */
	instance = wasm_instance_of_object(this_value);
	if (instance == NULL) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, "WebAssembly.Instance.exports()", "Receiver is not a WebAssembly.Instance");
		return status;
	}

	/* The same object at every read. */
	*result = vm_value_newest(instance->exports);

	/* Succeeded: the exports. */
	return 0;
}

/* Reads one import into its place of a body. */
static int
api_read_import(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_shared_module *shared,
	const vm_value *object,
	struct wasm_api_imports *body,
	uint32_t number)
{
	const struct wasm_module *module;
	const struct wasm_import *import;
	vm_value key;
	vm_value holder;
	vm_value value;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	module = shared->module;
	import = &module->imports[number];
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &key);
	vm_pin_local(realm->heap, &holder);
	vm_pin_local(realm->heap, &value);

	/* The object of the module's name. */
	status = api_name_key(realm, module, &import->module, &key);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_property_get(realm, object, key, &holder);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	is_object = vm_value_is_object(holder);
	if (!is_object) {
		status = api_import_type_error(realm, who, module, number);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Its member of the import's name. */
	status = api_name_key(realm, module, &import->name, &key);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_get(realm, holder, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Takes what stands for the value in the module, by the kind of the import. */
	switch (import->kind) {
	case WASM_KIND_FUNCTION:
		status = api_take_function(realm, who, shared, body, number, &value);
		break;
	case WASM_KIND_TABLE:
		status = api_take_table(realm, who, module, body, number, &value);
		break;
	case WASM_KIND_MEMORY:
		status = api_take_memory(realm, who, module, body, number, &value);
		break;
	case WASM_KIND_GLOBAL:
		status = api_take_global(realm, who, module, body, number, &value);
		break;
	case WASM_KIND_TAG:
		api_take_tag(realm, body, number, &value);
		break;
	default:
		status = EINVAL;
		break;
	}

	/* Reports what became of the import. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Puts the function of WebAssembly's of an imported function into the body:
 * the one inside an Exported Function, or else a new one that calls the
 * value, a slot the collector knows.
 */
static int
api_take_function(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_shared_module *shared,
	struct wasm_api_imports *body,
	uint32_t number,
	const vm_value *value)
{
	const struct wasm_module *module;
	const struct wasm_import *import;
	vm_value made;
	uint32_t type;
	int callable;
	size_t mark;
	int status;

	/* A function is called. */
	module = shared->module;
	import = &module->imports[number];
	callable = vm_value_is_callable(*value);
	if (!callable) {
		status = wasm_instance_link_error(realm, who, module, number, "function import requires a callable");
		return status;
	}

	/* The function of WebAssembly's that the value stands for. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	made = wasm_api_function_inside(*value);
	if (made == VM_VALUE_EMPTY) {
		type = shared->type_numbers[module->functions[import->index].type];
		status = wasm_api_import_function(realm, type, import->index, value, &made);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	vm_native_write(realm->heap, &body->native, &body->values[number], made);

	/* Succeeded: the body has the function. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Puts the body of the table an object shows into the body of the values; anything else is a LinkError. */
static int
api_take_table(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	struct wasm_api_imports *body,
	uint32_t number,
	const vm_value *value)
{
	struct wasm_table *table;
	int status;

	/* Only the object of a table stands for one. */
	table = wasm_table_of_object(*value);
	if (table == NULL) {
		status = wasm_instance_link_error(realm, who, module, number, "table import requires a WebAssembly.Table");
		return status;
	}
	vm_native_write(realm->heap, &body->native, &body->values[number], vm_value_cell(table));

	/* Succeeded: the body has the table's. */
	return 0;
}

/* Puts the body of the memory an object shows into the body of the values; anything else is a LinkError. */
static int
api_take_memory(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	struct wasm_api_imports *body,
	uint32_t number,
	const vm_value *value)
{
	struct wasm_memory *memory;
	int status;

	/* Only the object of a memory stands for one. */
	memory = wasm_memory_of_object(*value);
	if (memory == NULL) {
		status = wasm_instance_link_error(realm, who, module, number, "memory import must be a WebAssembly.Memory object");
		return status;
	}
	vm_native_write(realm->heap, &body->native, &body->values[number], vm_value_cell(memory));

	/* Succeeded: the body has the memory's. */
	return 0;
}

/*
 * Puts the body of a global into the body of the values: that of the object
 * of a global, or else a new one that cannot be changed, made of the value
 * when the declared type takes it.  value is a slot the collector knows.
 */
static int
api_take_global(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	struct wasm_api_imports *body,
	uint32_t number,
	const vm_value *value)
{
	const struct wasm_global *declared;
	struct wasm_variable *variable;
	struct vm_bigint *big;
	const char *refused;
	vm_value reference;
	vm_value inside;
	vm_value made;
	uint64_t bits;
	int is_number;
	int status;

	/* The object of a global stands for it; the instance's check sees its type and whether it can be changed. */
	variable = wasm_variable_of_object(*value);
	if (variable != NULL) {
		vm_native_write(realm->heap, &body->native, &body->values[number], vm_value_cell(variable));
		return 0;
	}

	/* A global the module changes must be given as one. */
	declared = &module->globals[module->imports[number].index];
	if (declared->changes != 0U) {
		status = wasm_instance_link_error(realm, who, module, number, "imported mutable global must be a WebAssembly.Global object");
		return status;
	}

	/* What the declared type takes of the value, which is converted without running a script. */
	refused = NULL;
	bits = 0U;
	reference = VM_VALUE_NULL;
	switch (declared->type) {
	case WASM_TYPE_I32:
	case WASM_TYPE_F32:
	case WASM_TYPE_F64:
		is_number = vm_value_is_number(*value);
		if (!is_number)
			refused = global_value_text;
		break;
	case WASM_TYPE_I64:
		big = vm_value_as_bigint(*value);
		if (big == NULL)
			refused = global_value_text;
		break;
	case WASM_TYPE_EXTERNREF:
		break;
	case WASM_TYPE_FUNCREF:
		inside = wasm_api_function_inside(*value);
		if (*value != VM_VALUE_NULL && inside == VM_VALUE_EMPTY)
			refused = "function-typed object must be null (if nullable) or a Wasm function object";
		break;
	default:
		return EINVAL;
	}
	if (refused != NULL) {
		status = wasm_instance_link_error(realm, who, module, number, refused);
		return status;
	}

	/* The number or the reference, as the new global holds it. */
	status = wasm_api_from_js(realm, declared->type, *value, &bits, &reference);
	if (status != 0)
		return status;

	/* The new global, which making does not collect. */
	status = wasm_variable_new(realm->heap, declared->type, 0U, bits, reference, &made);
	if (status != 0)
		return status;
	vm_native_write(realm->heap, &body->native, &body->values[number], made);

	/* Succeeded: the body has the new global's. */
	return 0;
}

/*
 * Puts the body of the tag an object shows into the body of the values; any
 * other value goes in as it is, for the instance's check to refuse.
 */
static void
api_take_tag(
	struct vm_realm *realm,
	struct wasm_api_imports *body,
	uint32_t number,
	const vm_value *value)
{
	struct wasm_tag_body *tag;
	vm_value taken;

	/* The tag inside, or the value itself. */
	tag = wasm_tag_of_object(*value);
	taken = *value;
	if (tag != NULL)
		taken = vm_value_cell(tag);
	vm_native_write(realm->heap, &body->native, &body->values[number], taken);
}

/* Throws the TypeError of an import whose module name has no object. */
static int
api_import_type_error(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_module *module,
	uint32_t number)
{
	const struct wasm_import *import;
	char *text;
	size_t room;
	int status;

	/* Room for the name, which may be any length, and the rest. */
	import = &module->imports[number];
	room = (size_t)import->module.length + API_IMPORT_MESSAGE_ROOM;
	text = malloc(room);
	if (text == NULL)
		return ENOMEM;

	/* The message, as browsers write it. */
	snprintf(text, room, "Import #%u \"%.*s\": module is not an object or function", (unsigned)number,
	    (int)import->module.length, (const char *)module->bytes + import->module.offset);
	status = wasm_api_throw(realm, VM_ERROR_TYPE, who, text);
	free(text);

	/* Reports the throw. */
	return status;
}

/* Makes the property key of a name of the module's bytes, into a slot the collector knows. */
static int
api_name_key(
	struct vm_realm *realm,
	const struct wasm_module *module,
	const struct wasm_span *span,
	vm_value *key)
{
	vm_value text;
	size_t mark;
	int status;

	/* The string of the name, kept while it becomes a key. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);
	status = vm_string_new_utf8(realm->heap, (const char *)module->bytes + span->offset, span->length, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_to_key(realm, text, key);

	/* Reports the key. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Makes the exports object of an instance, whose body value instance is a
 * slot: no prototype, each export a property scripts cannot change, and no
 * property can be added.
 */
static int
api_exports(
	struct vm_realm *realm,
	const struct wasm_module *module,
	const vm_value *instance,
	vm_value *space)
{
	uint32_t index;
	int done;
	int status;

	/* The object with no prototype, which the caller's slot keeps. */
	status = vm_object_new(realm->heap, NULL, space);
	if (status != 0)
		return status;

	/* Puts each export in the module's order. */
	for (index = 0U; index < module->export_count; index++) {
		status = api_export_one(realm, module, instance, index, space);
		if (status != 0)
			return status;
	}

	/* No more properties can be added. */
	status = vm_object_prevent_extensions(vm_object_of(*space), &done);
	if (status != 0)
		return status;

	/* Succeeded: the object is whole. */
	return 0;
}

/* Puts one export on the exports object: a function as scripts see it, or the object of its body. */
static int
api_export_one(
	struct vm_realm *realm,
	const struct wasm_module *module,
	const vm_value *instance,
	uint32_t index,
	const vm_value *space)
{
	const struct wasm_export *entry;
	vm_value item;
	vm_value value;
	vm_value key;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	entry = &module->exports[index];
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &key);

	/* What the instance exports there. */
	status = wasm_instance_export(realm, instance, index, &item);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* What a script sees of it. */
	if (entry->kind == WASM_KIND_FUNCTION) {
		status = wasm_api_function(realm, &item, &value);
	} else {
		status = wasm_api_store_object(realm, &item, &value);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The property, only enumerable. */
	status = api_name_key(realm, module, &entry->name, &key);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_property_put_own(realm->heap, space, key, &value, VM_PROPERTY_ENUMERABLE);

	/* Reports the putting. */
	return vm_pin_return(realm->heap, mark, status);
}
