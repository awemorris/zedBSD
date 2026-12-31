/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Module and WebAssembly.validate (wasm/api.h): the reading of
 * the module in the bytes a script gives, the Module object and its static
 * exports, imports and customSections.
 *
 * The bytes are copied as they are read, so that what the script does to its
 * buffer afterwards changes no module.  A Module object has a body that holds
 * a use of the shared module, which the body gives back when it is collected.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/validate.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The offset of an error that is at no place of the module's bytes. */
#define API_NO_OFFSET		WASM_NONE

/* The room of an error's text with its offset. */
#define API_TEXT_ROOM		(WASM_ERROR_TEXT + 32U)

/* The body of a Module object: the use of the shared module it holds. */
struct wasm_module_body {
	struct vm_native native;
	struct wasm_shared_module *shared;	/* NULL until it is taken */
};

/* The names a script is told the kinds of what a module imports and exports by, by enum wasm_kind. */
static const char *const module_kind_names[] = { "function", "table", "memory", "global", "tag" };

static void module_finalize(struct vm_heap *heap, struct vm_native *native);
static size_t module_external(const struct vm_native *native);
static int module_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_exports(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_imports(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_custom_sections(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int api_read(struct vm_realm *realm, const char *who, vm_value source, struct wasm_module **module, struct wasm_error *error);
static int api_argument_module(struct vm_realm *realm, const char *who, const vm_value *args, unsigned count, struct wasm_shared_module **shared);
static int api_describe(struct vm_realm *realm, const struct wasm_module *module, int imports, vm_value *result);
static int api_describe_one(struct vm_realm *realm, const struct wasm_module *module, const vm_value *item, const struct wasm_span *from, const struct wasm_span *name, enum wasm_kind kind);
static int api_put_text(struct vm_realm *realm, const vm_value *item, const char *key, const char *bytes, size_t length);

/* The class of a Module's body: it owns a use of the shared module, whose bytes it counts for the heap. */
static const struct vm_native_class module_class = {
	{ "wasm-module", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	module_finalize,
	module_external,
	VM_NATIVE_OWNED
};

/*
 * Puts Module, with its prototype and its static functions, on the namespace
 * object, a slot the collector knows.
 *
 * The prototype becomes the realm's intrinsic.  Returns 0, or an errno value.
 */
int
wasm_api_install_module(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	vm_value prototype;
	vm_value made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &made);

	/* The prototype, with its Symbol.toStringTag, kept among the intrinsics. */
	status = vm_object_new(realm->heap, realm->object_prototype, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_tag(realm, vm_object_of(prototype), "WebAssembly.Module");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	realm->intrinsics[VM_INTRINSIC_WASM_MODULE_PROTOTYPE] = vm_object_of(prototype);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Module", 1, module_call, module_construct, vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_value_cell(constructor);

	/* The static functions, in the order scripts see them. */
	status = wasm_api_add_function(realm, &made, "imports", 1, module_imports);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_add_function(realm, &made, "exports", 1, module_exports);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_add_function(realm, &made, "customSections", 2, module_custom_sections);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Module. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* WebAssembly.validate(bytes): whether the bytes are a module that compiles. */
int
wasm_api_validate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_module *module;
	struct wasm_error error;
	vm_value source;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Reads and checks the module; only a wrong argument is thrown. */
	source = js_argument(args, count, 0);
	status = api_read(realm, "WebAssembly.validate()", source, &module, &error);
	if (status == EINVAL) {
		*result = VM_VALUE_FALSE;
		return 0;
	}
	if (status != 0)
		return status;

	/* The module was only checked. */
	wasm_module_free(module);
	*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is true. */
	return 0;
}

/*
 * Reads and checks the module in the bytes of source, a value a script gave.
 * who heads the messages ("WebAssembly.Module()").
 *
 * Returns 0 with a use of the module, VM_THROWN with a TypeError or a
 * RangeError for the argument or a CompileError for the bytes, or an errno
 * value.  It runs no script.
 */
int
wasm_api_compile(
	struct vm_realm *realm,
	const char *who,
	vm_value source,
	struct wasm_shared_module **shared)
{
	struct wasm_module *module;
	struct wasm_error error;
	int status;

	/* Nothing is made yet. */
	*shared = NULL;

	/* Reads and checks it; a module that does not compile is a CompileError. */
	status = api_read(realm, who, source, &module, &error);
	if (status == EINVAL) {
		status = wasm_api_compile_error(realm, who, &error);
		return status;
	}
	if (status != 0)
		return status;

	/* The module, shared, with its first use. */
	status = wasm_module_share(module, shared);
	if (status != 0) {
		wasm_module_free(module);
		return status;
	}

	/* Succeeded: the caller holds the use. */
	return 0;
}

/*
 * Throws the CompileError of what is wrong with a module's bytes, with the
 * offset when it has one.  who heads the message.  Returns VM_THROWN or an
 * errno value.
 */
int
wasm_api_compile_error(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_error *error)
{
	char text[API_TEXT_ROOM];
	int status;

	/* An error at no place of the bytes is told as it is. */
	if (error->offset == API_NO_OFFSET) {
		status = wasm_api_throw(realm, VM_ERROR_WASM_COMPILE, who, error->text);
		return status;
	}

	/* The others end with where it is. */
	snprintf(text, sizeof(text), "%s @+%u", error->text, (unsigned)error->offset);
	status = wasm_api_throw(realm, VM_ERROR_WASM_COMPILE, who, text);

	/* Reports the throw. */
	return status;
}

/*
 * Makes a Module object of a prototype, which takes the use of shared on
 * success.
 *
 * Returns 0 with the object, or an errno value; the use stays the caller's
 * then.  The prototype is read after calls that may collect, so it is kept in
 * a slot here.
 */
int
wasm_api_module_new(
	struct vm_realm *realm,
	struct wasm_shared_module *shared,
	struct vm_object *prototype,
	vm_value *result)
{
	struct wasm_module_body *body;
	vm_value prototype_value;
	vm_value made;
	size_t mark;
	size_t size;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &made);

	/* Makes the place of the body before the object. */
	status = vm_native_room(realm->heap);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The object, and then its body, with nothing between them and the tie. */
	status = vm_object_new(realm->heap, vm_object_of(prototype_value), &made);
	if (status != 0) {
		vm_native_room_end(realm->heap);
		return vm_pin_return(realm->heap, mark, status);
	}

	body = (struct wasm_module_body *)vm_native_new(realm->heap, &module_class, sizeof(*body));
	if (body == NULL) {
		vm_native_room_end(realm->heap);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}

	/* The body takes the use, is tied to the object, and counts the module's bytes. */
	body->shared = shared;
	size = shared->module->size;
	vm_native_tie(realm->heap, &body->native, &vm_object_of(made)->cell);
	vm_heap_external(realm->heap, (ptrdiff_t)size);
	*result = made;

	/* Succeeded: the object holds the module. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the module of a Module object, or NULL for a value that is none. */
struct wasm_shared_module *
wasm_api_module_of(
	vm_value value)
{
	struct wasm_module_body *body;

	/* The body of the object's, when it is a Module's. */
	body = (struct wasm_module_body *)vm_native_of(value, &module_class);
	if (body == NULL)
		return NULL;

	/* Reports the module the body holds. */
	return body->shared;
}

/*
 * Makes a Module object of the realm's own class, which shares the module of
 * another.
 *
 * Returns 0 with the object, or an errno value.  The object takes a use of its
 * own; the caller's stays the caller's.
 */
int
wasm_api_module_copy(
	struct vm_realm *realm,
	struct wasm_shared_module *shared,
	vm_value *result)
{
	struct vm_object *prototype;
	int status;

	/* A realm that has not read its WebAssembly object makes the prototype now. */
	status = wasm_api_intrinsic(realm, VM_INTRINSIC_WASM_MODULE_PROTOTYPE);
	if (status != 0)
		return status;

	/* A script may have taken Module away before its prototype was made. */
	prototype = realm->intrinsics[VM_INTRINSIC_WASM_MODULE_PROTOTYPE];
	if (prototype == NULL)
		return EINVAL;

	/* The object takes a use, which is given back when it cannot be made. */
	wasm_shared_module_keep(shared);
	status = wasm_api_module_new(realm, shared, prototype, result);
	if (status != 0)
		wasm_shared_module_release(shared);

	/* Succeeded, or the error of the making. */
	return status;
}

/* Frees what a dead Module body owns: its bytes are no longer counted and its use is given back. */
static void
module_finalize(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct wasm_module_body *body;
	size_t size;

	/* A body without a module owns nothing. */
	body = (struct wasm_module_body *)native;
	if (body->shared == NULL)
		return;

	/* The bytes are read before the use is given back, which may free the module. */
	size = body->shared->module->size;
	vm_heap_external(heap, -(ptrdiff_t)size);
	wasm_shared_module_release(body->shared);
	body->shared = NULL;
}

/* Reports the bytes a Module's body keeps outside the heap. */
static size_t
module_external(
	const struct vm_native *native)
{
	const struct wasm_module_body *body;

	/* A body without a module keeps none. */
	body = (const struct wasm_module_body *)native;
	if (body->shared == NULL)
		return 0U;

	/* Reports the module's bytes. */
	return body->shared->module->size;
}

/* WebAssembly.Module() without new, which is a TypeError. */
static int
module_call(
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
	status = wasm_api_throw(realm, VM_ERROR_TYPE, "WebAssembly.Module()", "WebAssembly.Module must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Module(bytes): the module of the bytes. */
static int
module_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_shared_module *shared;
	struct vm_object *prototype;
	vm_value new_target;
	vm_value prototype_value;
	vm_value source;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &prototype_value);
	new_target = realm->new_target;

	/* The policy is asked before the argument is looked at. */
	status = wasm_api_allowed(realm, "WebAssembly.Module()");
	if (status != 0)
		return status;

	/* The module of the argument's bytes. */
	source = js_argument(args, count, 0);
	status = wasm_api_compile(realm, "WebAssembly.Module()", source, &shared);
	if (status != 0)
		return status;

	/* The prototype of the class constructed, which reading may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_MODULE_PROTOTYPE], &prototype);
	if (status != 0) {
		wasm_shared_module_release(shared);
		return status;
	}
	prototype_value = vm_value_cell(prototype);

	/* The object, which takes the use. */
	status = wasm_api_module_new(realm, shared, vm_object_of(prototype_value), result);
	if (status != 0) {
		wasm_shared_module_release(shared);
		return status;
	}

	/* Succeeded: the result is the Module. */
	return 0;
}

/* WebAssembly.Module.exports(module): what the module exports, as new objects. */
static int
module_exports(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_shared_module *shared;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The module of the argument, which the argument's slot keeps. */
	status = api_argument_module(realm, "WebAssembly.Module.exports()", args, count, &shared);
	if (status != 0)
		return status;

	/* The descriptions. */
	status = api_describe(realm, shared->module, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the result is the array. */
	return 0;
}

/* WebAssembly.Module.imports(module): what the module imports, as new objects. */
static int
module_imports(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_shared_module *shared;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The module of the argument, which the argument's slot keeps. */
	status = api_argument_module(realm, "WebAssembly.Module.imports()", args, count, &shared);
	if (status != 0)
		return status;

	/* The descriptions. */
	status = api_describe(realm, shared->module, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the result is the array. */
	return 0;
}

/* WebAssembly.Module.customSections(module, name): the bytes of each custom section of the name. */
static int
module_custom_sections(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_shared_module *shared;
	const struct wasm_module *module;
	const struct wasm_custom *custom;
	vm_value array;
	vm_value wanted;
	vm_value text;
	vm_value buffer;
	vm_value name;
	uint32_t index;
	uint32_t found;
	int same;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The module of the argument, which the argument's slot keeps. */
	status = api_argument_module(realm, "WebAssembly.Module.customSections()", args, count, &shared);
	if (status != 0)
		return status;
	module = shared->module;

	/* The name is asked for. */
	name = js_argument(args, count, 1);
	if (name == VM_VALUE_UNDEFINED) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, "WebAssembly.Module.customSections()", "Argument 1 is required");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &wanted);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &text);
	vm_pin_local(realm->heap, &buffer);

	/* The name as a string, which may run a script. */
	status = vm_value_to_string(realm, args[1], &wanted);
	if (status != 0)
		return status;

	/* The answer. */
	status = vm_array_new(realm->heap, realm->array_prototype, &array);
	if (status != 0)
		return status;

	/* Copies each section whose name has the same characters into a buffer of its own. */
	found = 0U;
	for (index = 0U; index < module->custom_count; index++) {
		custom = &module->customs[index];

		/* The section's name as a string. */
		status = vm_string_new_utf8(realm->heap, (const char *)module->bytes + custom->name.offset, custom->name.length, &text);
		if (status != 0)
			return status;
		same = vm_text_equal(vm_text_of(text), vm_text_of(wanted));
		if (!same)
			continue;

		/* A new ArrayBuffer of its bytes, as the next element. */
		status = js_typed_buffer_from(realm, module->bytes + custom->bytes.offset, custom->bytes.length, &buffer);
		if (status != 0)
			return status;
		status = vm_property_put_own(realm->heap, &array, vm_value_int32((int32_t)found), &buffer, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return status;
		found++;
	}

	/* Succeeded: the result is the array. */
	*result = array;
	return 0;
}

/*
 * Reads and checks the module in the bytes of source.  who heads the thrown
 * messages.
 *
 * Returns 0 with the module, which the caller frees or shares; EINVAL with
 * the error for bytes that are no module (no offset for no bytes at all);
 * VM_THROWN with a TypeError or a RangeError for an argument that is wrong;
 * or an errno value.  Nothing here allocates in the heap or runs a script
 * between the reading of the argument's bytes and the module's copy of them.
 */
static int
api_read(
	struct vm_realm *realm,
	const char *who,
	vm_value source,
	struct wasm_module **module,
	struct wasm_error *error)
{
	unsigned char *bytes;
	size_t length;
	char text[API_TEXT_ROOM];
	struct wasm_module *made;
	int buffers;
	int status;

	/* The bytes of an ArrayBuffer, a typed array or a DataView. */
	buffers = js_typed_bytes(source, &bytes, &length);
	if (!buffers) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, "Argument 0 must be a buffer source");
		return status;
	}

	/* No bytes (a detached buffer has none either) are no module. */
	if (length == 0U) {
		memset(error, 0, sizeof(*error));
		error->offset = API_NO_OFFSET;
		snprintf(error->text, sizeof(error->text), "BufferSource argument is empty");
		return EINVAL;
	}

	/* A module too large to read on the page's thread is refused before it is copied. */
	if (length > WASM_API_MAX_BYTES) {
		snprintf(text, sizeof(text), "buffer source exceeds maximum size of %u (is %zu)", (unsigned)WASM_API_MAX_BYTES, length);
		status = wasm_api_throw(realm, VM_ERROR_RANGE, who, text);
		return status;
	}

	/* Reads the module, which copies the bytes. */
	status = wasm_module_read(bytes, length, &made, error);
	if (status != 0)
		return status;

	/* Checks its functions and expressions. */
	status = wasm_module_check(made, error);
	if (status != 0) {
		wasm_module_free(made);
		return status;
	}

	/* Succeeded: the caller has the module. */
	*module = made;
	return 0;
}

/* Takes the module of a static function's first argument, which a TypeError refuses when it is no Module. */
static int
api_argument_module(
	struct vm_realm *realm,
	const char *who,
	const vm_value *args,
	unsigned count,
	struct wasm_shared_module **shared)
{
	vm_value value;
	int status;

	/* The argument's module. */
	value = js_argument(args, count, 0);
	*shared = wasm_api_module_of(value);
	if (*shared == NULL) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, "Argument 0 must be a WebAssembly.Module");
		return status;
	}

	/* Succeeded: the module. */
	return 0;
}

/* Makes the array of the descriptions of a module's imports (imports nonzero) or exports, in the module's order. */
static int
api_describe(
	struct vm_realm *realm,
	const struct wasm_module *module,
	int imports,
	vm_value *result)
{
	const struct wasm_import *imported;
	const struct wasm_export *exported;
	vm_value array;
	vm_value item;
	uint32_t index;
	uint32_t total;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &item);

	/* The answer. */
	status = vm_array_new(realm->heap, realm->array_prototype, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The list described. */
	total = module->export_count;
	if (imports)
		total = module->import_count;

	/* Adds one object for each, in the module's order. */
	for (index = 0U; index < total; index++) {
		status = vm_object_new(realm->heap, realm->object_prototype, &item);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Its members, then its place in the array. */
		if (imports) {
			imported = &module->imports[index];
			status = api_describe_one(realm, module, &item, &imported->module, &imported->name, imported->kind);
		} else {
			exported = &module->exports[index];
			status = api_describe_one(realm, module, &item, NULL, &exported->name, exported->kind);
		}
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = vm_property_put_own(realm->heap, &array, vm_value_int32((int32_t)index), &item, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the result is the array. */
	*result = array;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Puts module (when from is given), name and kind on a description's object, a slot the collector knows. */
static int
api_describe_one(
	struct vm_realm *realm,
	const struct wasm_module *module,
	const vm_value *item,
	const struct wasm_span *from,
	const struct wasm_span *name,
	enum wasm_kind kind)
{
	const char *kind_name;
	size_t kind_length;
	int status;

	/* The module an import is from. */
	if (from != NULL) {
		status = api_put_text(realm, item, "module", (const char *)module->bytes + from->offset, from->length);
		if (status != 0)
			return status;
	}

	/* The name. */
	status = api_put_text(realm, item, "name", (const char *)module->bytes + name->offset, name->length);
	if (status != 0)
		return status;

	/* The kind. */
	kind_name = module_kind_names[kind];
	kind_length = strlen(kind_name);
	status = api_put_text(realm, item, "kind", kind_name, kind_length);
	if (status != 0)
		return status;

	/* Succeeded: the members are there. */
	return 0;
}

/* Puts a string of UTF-8 bytes on an object, a slot the collector knows, under an ASCII name. */
static int
api_put_text(
	struct vm_realm *realm,
	const vm_value *item,
	const char *key,
	const char *bytes,
	size_t length)
{
	vm_value text;
	vm_key name;
	size_t mark;
	int status;

	/* Keeps in a slot the string while it is put. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);

	/* The key, an atom, which the collector never takes. */
	name = vm_key_from_ascii(realm->heap, key);
	if (name == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The string, and the property. */
	status = vm_string_new_utf8(realm->heap, bytes, length, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_property_put_own(realm->heap, item, name, &text, VM_PROPERTY_DEFAULT);

	/* Reports the putting. */
	return vm_pin_return(realm->heap, mark, status);
}
