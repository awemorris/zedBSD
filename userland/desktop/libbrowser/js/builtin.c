/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The built-in objects of a realm (plan/ws074/design.md §12.3): the
 * installer that puts them on the global object, and the helpers the
 * groups share to make functions, constructors and properties.
 *
 * The Error objects come first, so a failure while the others are made is
 * already an Error; then Object, Function, Boolean, Number, Math and the
 * global functions.  Array, String and JSON arrive in ws074-p046.
 */

#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int builtin_install_all(struct vm_realm *realm);
static int builtin_install_lazy(struct vm_realm *realm);
static int builtin_path_value(struct vm_realm *realm, struct vm_object *object, const char *path, vm_value *value);
static void builtin_frame_hide(struct vm_realm *realm, struct vm_object *object, const char *name);

/* Where the realm's built-ins are when it is made (from the global object), by JS_PRIMORDIAL_*; NULL for the ones not found by a name. */
static const char *const builtin_primordial_paths[JS_PRIMORDIALS] = {
	[JS_PRIMORDIAL_CALL] = "Function.prototype.call",
	[JS_PRIMORDIAL_BIND] = "Function.prototype.bind",
	[JS_PRIMORDIAL_WEAK_MAP] = "WeakMap",
	[JS_PRIMORDIAL_WEAK_MAP_GET] = "WeakMap.prototype.get",
	[JS_PRIMORDIAL_WEAK_MAP_SET] = "WeakMap.prototype.set",
	[JS_PRIMORDIAL_CREATE] = "Object.create",
	[JS_PRIMORDIAL_DEFINE_PROPERTY] = "Object.defineProperty",
	[JS_PRIMORDIAL_GET_PROTOTYPE_OF] = "Object.getPrototypeOf",
	[JS_PRIMORDIAL_GET_OWN_PROPERTY_DESCRIPTOR] = "Object.getOwnPropertyDescriptor",
	[JS_PRIMORDIAL_SET_PROTOTYPE_OF] = "Object.setPrototypeOf",
	[JS_PRIMORDIAL_OBJECT_PROTOTYPE] = "Object.prototype",
	[JS_PRIMORDIAL_CONSTRUCT] = "Reflect.construct",
	[JS_PRIMORDIAL_PROMISE] = "Promise",
	[JS_PRIMORDIAL_PROMISE_REJECT] = "Promise.reject",
	[JS_PRIMORDIAL_PROMISE_RESOLVE] = "Promise.resolve",
	[JS_PRIMORDIAL_TYPE_ERROR] = "TypeError",
	[JS_PRIMORDIAL_RANGE_ERROR] = "RangeError",
	[JS_PRIMORDIAL_REFERENCE_ERROR] = "ReferenceError",
	[JS_PRIMORDIAL_ERROR] = "Error",
	[JS_PRIMORDIAL_STRING] = "String",
	[JS_PRIMORDIAL_APPLY] = "Reflect.apply",
	[JS_PRIMORDIAL_PROXY] = "Proxy",
	[JS_PRIMORDIAL_REFLECT_GET] = "Reflect.get",
	[JS_PRIMORDIAL_REFLECT_SET] = "Reflect.set",
	[JS_PRIMORDIAL_REFLECT_HAS] = "Reflect.has",
	[JS_PRIMORDIAL_REFLECT_OWN_KEYS] = "Reflect.ownKeys",
	[JS_PRIMORDIAL_REFLECT_DELETE_PROPERTY] = "Reflect.deleteProperty",
	[JS_PRIMORDIAL_REFLECT_DEFINE_PROPERTY] = "Reflect.defineProperty",
	[JS_PRIMORDIAL_NUMBER_TO_PRECISION] = "Number.prototype.toPrecision"
};

/*
 * Installs the built-in objects on a realm's global object.  They are made
 * among the old cells: they live as long as the realm, and C structures keep
 * the intrinsics by their addresses.
 */
int
js_install_builtins(
	struct vm_realm *realm)
{
	int error;

	/* Every cell of the built-ins is made old; their native functions show a frame in a call stack. */
	vm_heap_pretenure_begin(realm->heap);
	realm->builtin_frames = 1;
	error = builtin_install_all(realm);
	realm->builtin_frames = 0;
	vm_heap_pretenure_end(realm->heap);
	if (error != 0)
		return error;

	/* Except the ones V8 shows no frame for either (those that only pass a call on, and the Array and Proxy constructors). */
	builtin_frame_hide(realm, realm->function_prototype, "call");
	builtin_frame_hide(realm, realm->function_prototype, "apply");
	builtin_frame_hide(realm, realm->global, "Reflect.apply");
	builtin_frame_hide(realm, realm->global, "Reflect.construct");
	builtin_frame_hide(realm, realm->global, "Array");
	builtin_frame_hide(realm, realm->global, "Proxy");

	/* The intrinsic objects grew as they were filled. */
	vm_realm_follow(realm);

	/* Succeeded: the realm has its built-ins. */
	return 0;
}

/*
 * Prepares the realm's global object for the names whose values are made at
 * their first read (JS_BUILTIN_LAZY_*): the object finds its realm through
 * its internal value (a window's global object does so already), its
 * slots may hold values made later, and the realm's maker is the
 * language's.  Then keeps, in VM_INTRINSIC_PRIMORDIALS, the built-ins as
 * they are now, which the built-ins written in the language take when they
 * run later instead of reading what a script may have replaced.
 */
static int
builtin_install_lazy(
	struct vm_realm *realm)
{
	vm_value values[JS_PRIMORDIALS];
	struct vm_object *global;
	struct vm_object *anchor;
	vm_value array;
	unsigned index;
	size_t mark;
	size_t slot;
	int error;

	/* The global object, whose names' values the realm's maker makes. */
	global = vm_object_now(realm->global);
	if (!vm_value_is_cell(global->internal))
		global->internal = vm_value_cell(realm);
	vm_heap_barrier_value(realm->heap, &global->cell, global->internal);

	/* The anchor names the realm too, whether or not the global already did. */
	anchor = vm_object_now(realm->anchor);
	anchor->internal = vm_value_cell(realm);
	vm_heap_barrier(realm->heap, &anchor->cell, realm);
	global->flags |= VM_OBJECT_LAZY_SLOTS;
	realm->lazy_make = js_builtin_lazy_make;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	for (slot = 0; slot < JS_PRIMORDIALS; slot++)
		values[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, values, JS_PRIMORDIALS);

	/* The built-ins found by their names from the global object. */
	for (index = 0; index < JS_PRIMORDIALS; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (builtin_primordial_paths[index] == NULL)
			continue;
		error = builtin_path_value(realm, realm->global, builtin_primordial_paths[index], &values[index]);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The ones that have no name: %IteratorPrototype% and the well-known symbols. */
	values[JS_PRIMORDIAL_ITERATOR_PROTOTYPE] = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ITERATOR_PROTOTYPE]);
	values[JS_PRIMORDIAL_SYMBOL_ITERATOR] = vm_symbol_key(realm, VM_SYMBOL_ITERATOR);
	values[JS_PRIMORDIAL_SYMBOL_TO_STRING_TAG] = vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG);
	values[JS_PRIMORDIAL_SYMBOL_DISPOSE] = vm_symbol_key(realm, VM_SYMBOL_DISPOSE);
	values[JS_PRIMORDIAL_SYMBOL_ASYNC_DISPOSE] = vm_symbol_key(realm, VM_SYMBOL_ASYNC_DISPOSE);

	/*
	 * The bound functions they use, bound now, before any script can replace
	 * the names and lengths a bind reads: call bound to itself (which calls
	 * a function with a this and arguments), and Promise's reject and resolve
	 * bound to Promise.
	 */
	error = vm_call(realm, values[JS_PRIMORDIAL_BIND], values[JS_PRIMORDIAL_CALL], &values[JS_PRIMORDIAL_CALL], 1, &values[JS_PRIMORDIAL_CALL_UNCURRIED]);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_call(realm, values[JS_PRIMORDIAL_BIND], values[JS_PRIMORDIAL_PROMISE_REJECT], &values[JS_PRIMORDIAL_PROMISE], 1, &values[JS_PRIMORDIAL_PROMISE_REJECT_BOUND]);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_call(realm, values[JS_PRIMORDIAL_BIND], values[JS_PRIMORDIAL_PROMISE_RESOLVE], &values[JS_PRIMORDIAL_PROMISE], 1, &values[JS_PRIMORDIAL_PROMISE_RESOLVE_BOUND]);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The natives Iterator's helper objects' next and return are, which run the part's when it is made. */
	error = js_builtin_iterator_helper_natives(realm, &values[JS_PRIMORDIAL_HELPER_NEXT], &values[JS_PRIMORDIAL_HELPER_RETURN]);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Kept in an array no script can reach (undefined until the array is made). */
	array = VM_VALUE_UNDEFINED;
	error = js_builtin_array(realm, values, JS_PRIMORDIALS, &array);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_PRIMORDIALS] = vm_object_of(array);

	/* Succeeded: the realm makes the language's names at their first read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads the value under a dotted path of own data properties from a
 * built-in object ("Object.create"): 0, or EINVAL when a step is not there
 * or is an accessor, or an error of the read.
 */
static int
builtin_path_value(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *path,
	vm_value *value)
{
	struct vm_property property;
	char step[32];
	const char *dot;
	size_t length;
	vm_value key;
	int found;

	/* Each step of the path, from the object. */
	*value = vm_value_cell(object);
	for (;;) {
		if (!vm_value_is_object(*value))
			return EINVAL;
		dot = strchr(path, '.');
		length = strlen(path);
		if (dot != NULL)
			length = (size_t)(dot - path);
		if (length >= sizeof(step))
			return EINVAL;
		memcpy(step, path, length);
		step[length] = '\0';
		key = vm_key_from_ascii(realm->heap, step);
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		found = vm_object_get_own(realm->heap, vm_object_of(*value), key, &property);
		if (found < 0)
			return vm_lookup_status(found);
		if (found == 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
			return EINVAL;
		*value = *property.value;
		if (dot == NULL)
			break;
		path = dot + 1;
	}

	/* Succeeded: the value at the end of the path. */
	return 0;
}

/*
 * Makes the value of one of the language's names made at its first read
 * (JS_BUILTIN_LAZY_*): the realm's maker, or what a host's maker passes the
 * numbers below JS_BUILTIN_LAZY_COUNT to.  The built-ins written in the
 * language are compiled and run then, the first time in the realm.  0, or
 * an error number (EINVAL for a number that is not the language's).
 */
int
js_builtin_lazy_make(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	int error;

	/* The part written in the language that makes the name's value. */
	switch (number) {
	case JS_BUILTIN_LAZY_ITERATOR:
		error = js_builtin_iterator_make(realm, value);
		break;
	case JS_BUILTIN_LAZY_SUPPRESSED_ERROR:
	case JS_BUILTIN_LAZY_DISPOSABLE_STACK:
	case JS_BUILTIN_LAZY_ASYNC_DISPOSABLE_STACK:
		error = js_builtin_resource_make(realm, number, value);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports why the value could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the name's value. */
	return 0;
}

/*
 * Gives the values a built-in written in the language makes in a realm (an
 * array, kept as the intrinsic which): compiles its source text the first
 * time in the heap, and runs it the first time in the realm, giving it the
 * built-ins the realm was made with (VM_INTRINSIC_PRIMORDIALS).  The cells
 * it makes live as long as the realm, so they are made old.  0 with *part,
 * or an error number (VM_THROWN with the exception the run threw).
 */
int
js_builtin_part(
	struct vm_realm *realm,
	int which,
	const char *source,
	size_t size,
	struct vm_object **part)
{
	vm_value function;
	vm_value argument;
	vm_value made;
	size_t mark;
	int error;

	/* The values made already. */
	*part = realm->intrinsics[which];
	if (*part != NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &made);

	/* The code kept for the heap, or compiled now, run over the built-ins the realm was made with. */
	vm_heap_pretenure_begin(realm->heap);
	error = js_builtin_evaluate_part(realm, source, source, size, &function);
	if (error == 0) {
		argument = vm_value_cell(realm->intrinsics[VM_INTRINSIC_PRIMORDIALS]);
		error = vm_call(realm, function, VM_VALUE_UNDEFINED, &argument, 1, &made);
	}
	vm_heap_pretenure_end(realm->heap);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A run nested in this one may have made the values first: those are the ones the realm keeps. */
	*part = realm->intrinsics[which];
	if (*part != NULL)
		return vm_pin_return(realm->heap, mark, 0);

	/* The array of the values, which only the built-ins read. */
	if (!vm_value_is_object(made))
		return vm_pin_return(realm->heap, mark, EINVAL);
	*part = vm_object_of(made);
	realm->intrinsics[which] = *part;

	/* Succeeded: the part's values. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads a value of a part js_builtin_part gave (an element of its array): 0, or EINVAL when it has none. */
int
js_builtin_part_value(
	struct vm_object *part,
	uint32_t index,
	vm_value *value)
{
	struct vm_property property;
	int found;

	/* The element, which the part, an ordinary object, holds as an own data property. */
	found = vm_object_get_own_ordinary(part, vm_value_int32((int32_t)index), &property);
	if (found < 0)
		return vm_lookup_status(found);
	if (found == 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return EINVAL;
	*value = *property.value;

	/* Succeeded: the value. */
	return 0;
}

/*
 * Makes a built-in function show no frame in a call stack: the function
 * under a dotted path of own data properties from an object (nothing when
 * a step is not there).
 */
static void
builtin_frame_hide(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name)
{
	struct vm_property property;
	char step[32];
	const char *dot;
	size_t length;
	vm_value key;
	vm_value value;
	int found;

	/* Each step of the path, from the object. */
	value = object != NULL ? vm_value_cell(object) : VM_VALUE_UNDEFINED;
	while (vm_value_is_object(value)) {
		dot = strchr(name, '.');
		length = dot != NULL ? (size_t)(dot - name) : strlen(name);
		if (length >= sizeof(step))
			return;
		memcpy(step, name, length);
		step[length] = '\0';
		key = vm_key_from_ascii(realm->heap, step);
		if (key == VM_VALUE_EMPTY)
			return;
		/* A global object's value made later is made, so that the function found is the one script sees. */
		found = vm_object_get_own(realm->heap, vm_object_of(value), key, &property);
		if (found <= 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
			return;
		value = *property.value;
		if (dot == NULL)
			break;
		name = dot + 1;
	}

	/* The function at the end of the path. */
	if (vm_value_is_callable(value))
		(vm_object_of(value))->flags &= ~VM_OBJECT_BUILTIN_FRAME;
}

/* Installs the built-in objects, one family after another. */
static int
builtin_install_all(
	struct vm_realm *realm)
{
	int error;

	/* Installs Error constructors before later failures need native exception objects. */
	error = js_builtin_install_error(realm);
	if (error != 0)
		return error;

	/* Installs the Object prototype foundation used by ordinary builtin objects. */
	error = js_builtin_install_object(realm);
	if (error != 0)
		return error;

	/* Installs callable Function objects after their ordinary object foundation. */
	error = js_builtin_install_function(realm);
	if (error != 0)
		return error;

	/* Installs Symbol keys before subsequent collections use symbolic protocols. */
	error = js_builtin_install_symbol(realm);
	if (error != 0)
		return error;

	/* Installs Array construction and indexed storage operations. */
	error = js_builtin_install_array(realm);
	if (error != 0)
		return error;

	/* Installs String wrappers and native UTF16 operations. */
	error = js_builtin_install_string(realm);
	if (error != 0)
		return error;

	/* Installs regular expression objects after their String inputs are available. */
	error = js_builtin_install_regexp(realm);
	if (error != 0)
		return error;

	/* Installs Date objects and their established native time operations. */
	error = js_builtin_install_date(realm);
	if (error != 0)
		return error;

	/* Installs structured JSON conversion after its object and string dependencies. */
	error = js_builtin_install_json(realm);
	if (error != 0)
		return error;

	/* Installs Boolean wrappers and their primitive conversions. */
	error = js_builtin_install_boolean(realm);
	if (error != 0)
		return error;

	/* Installs Number wrappers and numeric conversion methods. */
	error = js_builtin_install_number(realm);
	if (error != 0)
		return error;

	/* Installs BigInt beside Number. */
	error = js_builtin_install_bigint(realm);
	if (error != 0)
		return error;

	/* Installs ArrayBuffer, the typed arrays and DataView (their prelude needs Array, Object and Symbol). */
	error = js_builtin_install_typed(realm);
	if (error != 0)
		return error;

	/* Installs the shared Math operations after numeric objects are ready. */
	error = js_builtin_install_math(realm);
	if (error != 0)
		return error;

	/* Installs ordinary global conversion and evaluation functions. */
	error = js_builtin_install_global(realm);
	if (error != 0)
		return error;

	/* Installs URI encoding and decoding on the completed global object. */
	error = js_builtin_install_uri(realm);
	if (error != 0)
		return error;

	/* Installs the iterator prototype foundation for iterable builtin protocols. */
	error = js_builtin_install_iterator(realm);
	if (error != 0)
		return error;

	/* Installs Promise objects and their existing microtask protocol. */
	error = js_builtin_install_promise(realm);
	if (error != 0)
		return error;

	/* Installs generator objects and their suspended execution protocol. */
	error = js_builtin_install_generator(realm);
	if (error != 0)
		return error;

	/* Installs keyed collections after iterator and Symbol foundations. */
	error = js_builtin_install_collection(realm);
	if (error != 0)
		return error;

	/* Installs native Proxy after its callable, Array and property-protocol foundations are complete. */
	error = js_builtin_install_proxy(realm);
	if (error != 0)
		return error;

	/* Installs Reflect, whose functions call the same internal methods as Proxy's traps. */
	error = js_builtin_install_reflect(realm);
	if (error != 0)
		return error;

	/* Publishes builtin type tags only after all referenced objects exist. */
	error = js_builtin_install_tags(realm);
	if (error != 0)
		return error;

	/* Prepares the names made at their first read, and keeps the built-ins the ones written in the language use then. */
	error = builtin_install_lazy(realm);
	if (error != 0)
		return error;

	/* Installs Iterator.prototype's helpers and the name Iterator, whose part written in the language waits for its first use. */
	error = js_builtin_install_iterator_helpers(realm);
	if (error != 0)
		return error;

	/* Installs the names SuppressedError and the disposable stacks, which are made at their first read. */
	error = js_builtin_install_resource(realm);
	if (error != 0)
		return error;

	/* Succeeded: the realm has its built-ins. */
	return 0;
}

/*
 * Creates a realm's native function with its name and arity.
 *
 * An optional constructor entry supplies the operation run by new.
 */
int
js_builtin_function(
	struct vm_realm *realm,
	const char *name,
	unsigned length,
	vm_native native,
	vm_native construct,
	struct vm_function **function)
{
	struct vm_function *made;

	/* The function. */
	made = vm_function_create_native(realm, name, length, native);
	if (made == NULL)
		return ENOMEM;

	/* Gives the allocated native function its established constructor entry point. */
	made->construct = construct;

	/* A function of the language's own built-ins shows its frame in a call stack. */
	if (realm->builtin_frames)
		made->object.flags |= VM_OBJECT_BUILTIN_FRAME;

	/* Publishes only the fully initialized native function. */
	*function = vm_function_now(made);

	/* Succeeded: the caller receives its owned function cell. */
	return 0;
}

/*
 * Defines a non-enumerable native method on an ordinary object.
 *
 * The property remains writable and configurable.
 */
int
js_builtin_method(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	unsigned length,
	vm_native native)
{
	struct vm_function *function;
	vm_value object_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* The function. */
	error = js_builtin_function(realm, name, length, native, NULL, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The property. */
	error = js_builtin_value(realm, vm_object_of(object_value), name, vm_value_cell(function), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the method is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Defines a property of a built-in object by an ASCII name.
 */
int
js_builtin_value(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	vm_value value,
	uint32_t attributes)
{
	vm_value key;
	int error;

	/* The name's key. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The property. */
	error = vm_object_define(realm->heap, object, key, value, attributes);
	if (error != 0)
		return error;

	/* Succeeded: the property is defined. */
	return 0;
}

/*
 * Defines a configurable native accessor on an ordinary object.
 *
 * Its non-enumerable descriptor has a getter and an optional setter.
 */
int
js_builtin_accessor(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	vm_native getter,
	vm_native setter)
{
	/* The built-ins' accessors do not enumerate. */
	return js_builtin_accessor_flags(realm, object, name, getter, setter, VM_PROPERTY_CONFIGURABLE);
}

/*
 * Defines a native accessor with a getter and an optional setter.
 *
 * attributes holds the descriptor's enumerable and configurable flags.
 */
int
js_builtin_accessor_flags(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	vm_native getter,
	vm_native setter,
	uint32_t attributes)
{
	vm_value getter_function;
	struct vm_function *setter_function;
	struct vm_accessor *accessor;
	char accessor_name[80];
	vm_value setter_value;
	int printed;
	struct vm_function *made;
	vm_value object_value;
	size_t mark;
	int error;

	/* The getter, named "get NAME". */
	printed = snprintf(accessor_name, sizeof(accessor_name), "get %s", name);
	if (printed < 0)
		return EIO;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter_function);
	object_value = vm_value_cell(object);
	vm_pin_argument(realm->heap, &object_value);

	/* Creates the getter only after its existing bounded name format succeeds. */
	error = js_builtin_function(realm, accessor_name, 0, getter, NULL, &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	getter_function = vm_value_cell(made);

	/* The setter, named "set NAME", when there is one. */
	setter_value = VM_VALUE_UNDEFINED;
	if (setter != NULL) {
		/* Formats the optional setter's existing bounded native name. */
		printed = snprintf(accessor_name, sizeof(accessor_name), "set %s", name);
		if (printed < 0)
			return vm_pin_return(realm->heap, mark, EIO);

		/* Creates the setter after its native name is available. */
		error = js_builtin_function(realm, accessor_name, 1, setter, NULL, &setter_function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);

		/* The completed setter value is retained by the following accessor factory. */
		setter_value = vm_value_cell(setter_function);
	}

	/* The pair as the property. */
	accessor = vm_accessor_create(realm->heap, getter_function, setter_value);
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Publishes the completed getter/setter pair under its actual property name. */
	error = js_builtin_value(realm, vm_object_of(object_value), name, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | attributes);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the accessor is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Records in the source metadata of code made at run time where it was made:
 * the bytecode frame that runs (in the calling realm, when this one runs
 * none), its function's name and source metadata, and the place it stands
 * at (the call of eval or of the Function constructor).
 */
void
js_builtin_source_origin(
	struct vm_realm *realm,
	struct vm_script_source *made)
{
	struct vm_function *maker;
	uint32_t line;
	uint32_t column;

	/* The frame that made the code. */
	maker = vm_running_frame(realm, &line, &column);
	if (maker == NULL && realm->caller != NULL && realm->caller != realm)
		maker = vm_running_frame(realm->caller, &line, &column);
	if (maker == NULL)
		return;

	/* Its name, its script, and the place (nothing here allocates). */
	vm_script_source_set_origin(realm->heap, made, vm_function_debug_name(realm->heap, maker), maker->source, line, column);
}

/*
 * Installs a built-in constructor and its reciprocal prototype properties.
 *
 * The constructor's prototype property cannot change; the constructor
 * is published on both its prototype and the global object.
 */
int
js_builtin_constructor(
	struct vm_realm *realm,
	const char *name,
	unsigned length,
	vm_native native,
	vm_native construct,
	struct vm_object *prototype,
	struct vm_function **function)
{
	vm_value made;
	struct vm_function *made_function;
	vm_value prototype_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(realm->heap, &prototype_value);

	/* The function. */
	error = js_builtin_function(realm, name, length, native, construct, &made_function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	made = vm_value_cell(made_function);

	/* Its prototype, and the prototype's constructor. */
	error = js_builtin_value(realm, vm_object_of(made), "prototype", prototype_value, 0);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Gives the prototype its reciprocal non-enumerable constructor property. */
	error = js_builtin_value(realm, vm_object_of(prototype_value), "constructor", made, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The global. */
	error = js_builtin_value(realm, realm->global, name, made, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Publishes the constructor after its prototype and global properties are installed. */
	*function = vm_function_now(vm_function_of(made));

	/* Succeeded: the caller receives the installed constructor. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reports the native function the realm is running (its callee).
 */
struct vm_function *
js_builtin_callee(
	const struct vm_realm *realm)
{
	struct vm_function *callee;

	/* The caller set it before the call. */
	callee = vm_function_of(realm->callee);

	/* Succeeded: the caller receives the native function for the current call. */
	return callee;
}

/*
 * Makes a string value from UTF-8 text.
 */
int
js_builtin_string(
	struct vm_realm *realm,
	const char *text,
	vm_value *value)
{
	struct vm_string *string;

	/* The string. */
	string = vm_string_from_utf8(realm->heap, text, strlen(text));
	if (string == NULL)
		return ENOMEM;

	/* Publishes the completed native string as its ordinary boxed value. */
	*value = vm_value_cell(string);

	/* Succeeded: the caller receives the converted UTF8 string. */
	return 0;
}

/*
 * Makes an array of values while retaining every input and the unpublished Array.
 *
 * The input cells are kept alive through root slots, which the collector may
 * move a cell out of, but the elements are installed from values itself, so
 * every cell in values must stay where it is until this returns: values must
 * be on the C stack (pinned by the scan) or hold cells pinned by value (a
 * native's arguments, or a copy a tracer marks with vm_heap_mark_value).
 * An array in C heap memory that nothing marks by value is not allowed.
 */
int
js_builtin_array(
	struct vm_realm *realm,
	const vm_value *values,
	uint32_t count,
	vm_value *array)
{
	vm_value made;
	struct vm_cell **roots;
	size_t root_count;
	size_t root_index;
	size_t registered;
	uint32_t index;
	int error;
	size_t mark;
	int is_cell;

	/* Reject missing elements or root-array size overflow before any allocation. */
	if (count != 0 && values == NULL)
		return EINVAL;

	/* Reserves one representable root slot beyond all caller input cells. */
	root_count = (size_t)count;
	if (root_count == SIZE_MAX)
		return EOVERFLOW;

	/* Includes the unpublished Array without overflowing its C allocation size. */
	root_count++;
	if (root_count > SIZE_MAX / sizeof(*roots))
		return EOVERFLOW;

	/* Every input cell survives Array creation before its element can be installed. */
	roots = calloc(root_count, sizeof(*roots));
	if (roots == NULL)
		return ENOMEM;

	/* Records every cell input before the Array factory can trigger collection. */
	for (index = 0; index < count; index++) {
		/* Non-cell values need no collector root in their corresponding slot. */
		is_cell = vm_value_is_cell(values[index]);
		if (is_cell)
			roots[index] = vm_value_as_cell(values[index]);
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);

	/* Reserve one last slot for the Array before any VM allocation. */
	registered = 0;
	error = 0;
	for (root_index = 0; root_index < root_count; root_index++) {
		/* Registers each stable C slot before any VM allocation starts. */
		error = vm_heap_add_root(realm->heap, &roots[root_index]);
		if (error != 0)
			goto cleanup;

		/* Only successfully registered slots carry a later removal obligation. */
		registered++;
	}

	/* The factory's own roots cover construction; this caller then retains its result. */
	made = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (made == VM_VALUE_EMPTY) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Retains the newly allocated Array through every property installation. */
	roots[count] = vm_value_as_cell(made);

	/* Assigns every element before the Array can escape to its caller. */
	for (index = 0; index < count; index++) {
		/* Each original input value enters its corresponding native indexed property. */
		error = vm_object_define(realm->heap, vm_object_of(made), vm_value_int32((int32_t)index), values[index], VM_PROPERTY_DEFAULT);
		if (error != 0)
			goto cleanup;
	}

	/* Publishes only the fully populated Array. */
	*array = made;

cleanup:
	/* Every registered temporary slot is released, including failed property creation. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* The C-side slot table no longer carries any collector roots. */
	free(roots);

	/* Propagate the original allocation or element-definition failure. */
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: only the returned Array owns its input values. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Converts a value to its integer-or-infinity representation.
 *
 * NaN becomes zero and the remaining numbers truncate towards zero.
 */
int
js_builtin_integer(
	struct vm_realm *realm,
	vm_value value,
	double *integer)
{
	double number;
	int status;

	/* The number. */
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		return status;

	/* NaN is zero; infinities stay; the rest lose their fraction (and -0 its sign). */
	if (number != number) {
		*integer = 0.0;
		return 0;
	}

	/* The whole part (a -0 is 0). */
	*integer = trunc(number);

	/* Both zero signs use the existing positive-zero integer convention. */
	if (*integer == 0.0)
		*integer = 0.0;

	/* Succeeded: the integer. */
	return 0;
}

/*
 * LengthOfArrayLike: the length property converted by ToLength, from 0 up to 2^53 - 1.
 *
 * Unlike js_builtin_length, a length of 2^31 or more is accepted.
 */
int
js_builtin_to_length(
	struct vm_realm *realm,
	vm_value object,
	uint64_t *length)
{
	vm_value key;
	vm_value value;
	double number;
	size_t mark;
	int status;

	/* The length property. */
	*length = 0;
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_LENGTH);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* Reads the length. */
	status = vm_get(realm, object, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* As an integer, below zero as zero and above 2^53 - 1 as 2^53 - 1. */
	status = js_builtin_integer(realm, value, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (number <= 0.0)
		return vm_pin_return(realm->heap, mark, 0);
	if (number > 9007199254740991.0)
		number = 9007199254740991.0;

	/* Succeeded: the length. */
	*length = (uint64_t)number;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads an array-like object's accepted native list length.
 *
 * The converted length property is capped at the engine's Array bound.
 */
int
js_builtin_length(
	struct vm_realm *realm,
	vm_value object,
	uint32_t *length)
{
	vm_value key;
	vm_value value;
	double number;
	size_t mark;
	int status;

	/* The length property. */
	*length = 0;
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_LENGTH);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* Reads the length. */
	status = vm_get(realm, object, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* As an integer from 0 up (the engine's lists stop at 2^31). */
	status = js_builtin_integer(realm, value, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Nonpositive array-like lengths have the existing zero result. */
	if (number <= 0.0)
		return vm_pin_return(realm->heap, mark, 0);

	/* The engine's established list bound remains an explicit range refusal. */
	if (number > 2147483647.0) {
		status = vm_throw_range_error(realm, "Invalid array length");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the bound refusal follows the existing native throw contract. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* Publishes the completed representable array-like length. */
	*length = (uint32_t)number;

	/* Succeeded: the caller receives the accepted native list length. */
	return vm_pin_return(realm->heap, mark, 0);
}
