/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Global (wasm/api.h): the constructor, value and valueOf.
 *
 * The body of a global (wasm/table.c) holds 64 bits of a number or one
 * reference.  The code of a module reads the place of the bits, which never
 * moves, so a write from a script is seen at once, even during a call.  A
 * global of funcref (which scripts name anyfunc) holds the function of
 * WebAssembly's inside or a null.  A global of exnref is a null to a script,
 * which neither reads nor writes it.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/reader.h"
#include "wasm/store.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* What heads the messages of the constructor and of each member. */
static const char global_who[] = "WebAssembly.Global()";
static const char global_value_of_who[] = "WebAssembly.Global.valueOf()";
static const char global_get_who[] = "get WebAssembly.Global.value";
static const char global_set_who[] = "set WebAssembly.Global.value";

/* The same of an exnref's refusals, with the texts Chromium gives. */
static const char global_get_exception_who[] = "get WebAssembly.Global.value)";
static const char global_set_exception_who[] = "set WebAssembly.Global.value)";

/* A name a descriptor gives a type of value by. */
struct global_type_name {
	const char *name;
	uint8_t type;
};

/* The types a script may make a global of, by the names it gives them. */
static const struct global_type_name global_type_names[] = {
	{ "i32", WASM_TYPE_I32 },
	{ "i64", WASM_TYPE_I64 },
	{ "f32", WASM_TYPE_F32 },
	{ "f64", WASM_TYPE_F64 },
	{ "externref", WASM_TYPE_EXTERNREF },
	{ "anyfunc", WASM_TYPE_FUNCREF },
	{ "exnref", WASM_TYPE_EXNREF }
};

static int global_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_value_of(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int global_read(struct vm_realm *realm, const char *who, const char *exception_who, vm_value this_value, vm_value *result);
static int global_type(struct vm_realm *realm, const vm_value *descriptor, uint8_t *type);
static int global_start(struct vm_realm *realm, uint8_t type, const vm_value *args, unsigned count, uint64_t *bits,
    vm_value *reference);
static int global_member(struct vm_realm *realm, const vm_value *descriptor, const char *name, vm_value *value);
static int global_refused(struct vm_realm *realm, const char *who, const char *text);

/*
 * Puts Global, with its prototype's valueOf and value, on the namespace
 * object, a slot the collector knows.  The prototype is the intrinsic made
 * before, so the objects instances export are of this class.  Returns 0, or
 * an errno value.
 */
int
wasm_api_install_global(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	struct vm_object *intrinsic;
	vm_value prototype;
	size_t mark;
	int status;

	/* The prototype of the objects of globals' bodies is made already. */
	intrinsic = realm->intrinsics[VM_INTRINSIC_WASM_GLOBAL_PROTOTYPE];
	if (intrinsic == NULL)
		return EINVAL;

	/* Keeps in a slot the prototype while the calls may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);
	prototype = vm_value_cell(intrinsic);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Global", 1, global_call, global_construct,
	    vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* valueOf. */
	status = wasm_api_add_function(realm, &prototype, "valueOf", 0, global_value_of);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* value, an accessor scripts enumerate. */
	status = js_builtin_accessor_flags(realm, vm_object_of(prototype), "value", global_value_get, global_value_set,
	    VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Global. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* WebAssembly.Global() without new, which is a TypeError. */
static int
global_call(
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
	status = global_refused(realm, global_who, "WebAssembly.Global must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Global(descriptor, value): a global of the descriptor's type, and the object that shows it. */
static int
global_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *prototype;
	struct wasm_variable *variable;
	const vm_value *descriptor;
	vm_value new_target;
	vm_value prototype_value;
	vm_value mutable_value;
	vm_value reference;
	vm_value body;
	vm_value made;
	uint64_t bits;
	uint8_t type;
	uint8_t changes;
	size_t mark;
	int is_object;
	int is_mutable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &mutable_value);
	vm_pin_local(realm->heap, &reference);
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &made);
	new_target = realm->new_target;

	/* The descriptor is an object or a function. */
	descriptor = &vm_undefined_slot;
	if (count > 0U)
		descriptor = &args[0];
	is_object = vm_value_is_object(*descriptor);
	if (!is_object) {
		status = global_refused(realm, global_who, "Argument 0 must be a global descriptor");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Its members, read in the order scripts see: mutable, then value (whose reading gives the type). */
	type = 0U;
	status = global_member(realm, descriptor, "mutable", &mutable_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	is_mutable = vm_to_boolean(mutable_value);
	changes = 0U;
	if (is_mutable)
		changes = 1U;
	status = global_type(realm, descriptor, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The prototype of the class constructed, which reading may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_GLOBAL_PROTOTYPE], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype_value = vm_value_cell(prototype);

	/* The first value, whose conversion may run a script. */
	bits = 0U;
	reference = VM_VALUE_NULL;
	status = global_start(realm, type, args, count, &bits, &reference);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The body of the global, then the object that shows it. */
	status = wasm_variable_new(realm->heap, type, changes, bits, reference, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_object_new(realm->heap, vm_object_of(prototype_value), &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	variable = wasm_variable_of(body);
	vm_native_tie(realm->heap, &variable->native, &vm_object_of(made)->cell);
	*result = made;

	/* Succeeded: the result is the Global. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Global.prototype.valueOf(): the value. */
static int
global_value_of(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The value of the global. */
	status = global_read(realm, global_value_of_who, global_value_of_who, this_value, result);

	/* Reports the reading. */
	return status;
}

/* get Global.prototype.value: the value. */
static int
global_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The value of the global. */
	status = global_read(realm, global_get_who, global_get_exception_who, this_value, result);

	/* Reports the reading. */
	return status;
}

/* set Global.prototype.value: converts the value, then writes it; a global that cannot change converts nothing. */
static int
global_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_variable *variable;
	vm_value given;
	vm_value reference;
	uint64_t bits;
	uint8_t type;
	size_t mark;
	int is_reference;
	int status;

	/* Only a Global has a value, and only a mutable one takes another, before the argument is touched. */
	variable = wasm_variable_of_object(this_value);
	if (variable == NULL) {
		status = global_refused(realm, global_set_who, "Receiver is not a WebAssembly.Global");
		return status;
	}
	if (variable->changes == 0U) {
		status = global_refused(realm, global_set_who, "Can't set the value of an immutable global.");
		return status;
	}
	type = variable->type;

	/* Keeps in slots the object and the reference while the conversion may run a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &reference);
	given = js_argument(args, count, 0);

	/* The value converted as the type says; an undefined function reference is refused like any other value. */
	bits = 0U;
	reference = VM_VALUE_NULL;
	if (type == WASM_TYPE_FUNCREF) {
		status = wasm_api_reference(realm, global_set_who, "", "", type, given, &reference);
	} else if (type == WASM_TYPE_EXNREF) {
		status = wasm_api_reference(realm, global_set_exception_who, "", "", type, given, &reference);
	} else {
		status = wasm_api_from_js(realm, type, given, &bits, &reference);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* One write, after every conversion: the number where the code reads it, or the reference. */
	variable = wasm_variable_of_object(this_value);
	is_reference = wasm_type_is_reference(type);
	if (is_reference != 0) {
		vm_native_write(realm->heap, &variable->native, &variable->reference, reference);
	} else {
		variable->bits = bits;
	}
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the global has the value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Puts the value of the global this_value shows into result, or throws the
 * TypeError of who for another value, or that of exception_who for a global of
 * exnref.
 */
static int
global_read(
	struct vm_realm *realm,
	const char *who,
	const char *exception_who,
	vm_value this_value,
	vm_value *result)
{
	struct wasm_variable *variable;
	int status;

	/* Only the object of a global has a value. */
	variable = wasm_variable_of_object(this_value);
	if (variable == NULL) {
		status = global_refused(realm, who, "Receiver is not a WebAssembly.Global");
		return status;
	}

	/* An exception's reference is no value of a script's. */
	if (variable->type == WASM_TYPE_EXNREF) {
		status = global_refused(realm, exception_who, "invalid type exnref");
		return status;
	}

	/* The number or the reference as scripts see it. */
	status = wasm_api_to_js(realm, variable->type, variable->bits, variable->reference, result);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* Reads value of a descriptor, a slot, into type: one of the names a global may be made of. */
static int
global_type(
	struct vm_realm *realm,
	const vm_value *descriptor,
	uint8_t *type)
{
	const struct vm_string *string;
	vm_value value;
	vm_value name;
	size_t index;
	size_t mark;
	int equal;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &name);

	/* The member, and its name as a string, which an undefined one has too. */
	status = global_member(realm, descriptor, "value", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);

	/* The type of the name. */
	for (index = 0U; index < sizeof(global_type_names) / sizeof(global_type_names[0]); index++) {
		equal = vm_string_equal_ascii(string, global_type_names[index].name);
		if (equal) {
			*type = global_type_names[index].type;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}

	/* A vector has no value of a script's; any other name is no type. */
	equal = vm_string_equal_ascii(string, "v128");
	if (equal) {
		status = global_refused(realm, global_who, "A global of type 'v128' cannot be created in JavaScript");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = global_refused(realm, global_who, "Descriptor property 'value' must be a WebAssembly type");

	/* Reports the throw. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Converts the second argument of the constructor to the first value of a
 * global of a type, into bits or reference, a pinned slot.  Without one, a
 * number is 0, an externref undefined and a funcref or exnref null.
 */
static int
global_start(
	struct vm_realm *realm,
	uint8_t type,
	const vm_value *args,
	unsigned count,
	uint64_t *bits,
	vm_value *reference)
{
	vm_value given;
	vm_value unused;
	int status;

	/* Any value is an externref, one not given included. */
	given = js_argument(args, count, 1);
	if (type == WASM_TYPE_EXTERNREF) {
		*reference = given;
		return 0;
	}

	/* A function's or exception's reference is null without a value; an undefined one given is refused. */
	if (type == WASM_TYPE_FUNCREF || type == WASM_TYPE_EXNREF) {
		if (count < 2U)
			return 0;
		status = wasm_api_reference(realm, global_who, "", "", type, given, reference);
		return status;
	}

	/* A number is 0 without a value, or converted as its type says. */
	if (given == VM_VALUE_UNDEFINED)
		return 0;
	status = wasm_api_from_js(realm, type, given, bits, &unused);

	/* Reports the conversion. */
	return status;
}

/* Reads a member of a descriptor, a slot, into value, a pinned slot. */
static int
global_member(
	struct vm_realm *realm,
	const vm_value *descriptor,
	const char *name,
	vm_value *value)
{
	vm_key key;
	int status;

	/* The key is an atom, which the collector never takes. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The member, which a getter may answer. */
	status = vm_get(realm, *descriptor, key, value);

	/* Reports the reading. */
	return status;
}

/* Throws the TypeError of who with a text; VM_THROWN or an errno value. */
static int
global_refused(
	struct vm_realm *realm,
	const char *who,
	const char *text)
{
	int status;

	/* The error. */
	status = wasm_api_throw(realm, VM_ERROR_TYPE, who, text);

	/* Reports the throw. */
	return status;
}
