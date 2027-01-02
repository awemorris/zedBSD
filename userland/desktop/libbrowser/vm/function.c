/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Functions: the function cell, native functions, bytecode functions and the
 * closures a script makes with their environments, calling one, and throwing.
 *
 * A function is an object with its realm and what runs when it is called:
 * a native function, or a code unit that the interpreter runs.  A closure
 * also holds the environment of the code that made it, where the variables
 * it shares with that code live.
 */

#define VM_SLOT_API 1

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Trace declarations are required by the cell-type initializers below. */
static void function_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void function_visit_stale(struct vm_visitor *visitor, struct vm_cell *cell);
#endif
static void function_env_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void function_import_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void function_script_source_trace(struct vm_visitor *visitor, struct vm_cell *cell);

/* The cell type of functions: objects that also hold their realm's objects through the realm's tracer. */
const struct vm_cell_type vm_function_type = {
#if VM_HEAP_NEW
	"function", function_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT, NULL, function_visit_stale, NULL
#else
	"function", function_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT
#endif
};

/* The cell type of environments: they hold their parent and their slots. */
const struct vm_cell_type vm_env_type = {
	"environment", function_env_trace, NULL, VM_CELL_SIZED
};

/* The cell type of script source metadata: it keeps its script's URLs alive, and nothing else (made old: it lives as long as its script's code). */
const struct vm_cell_type vm_script_source_type = {
	"script source", function_script_source_trace, NULL, VM_CELL_PRETENURE
};

/* An import binding keeps the target module environment alive (made old: it lives as long as its module). */
const struct vm_cell_type vm_import_binding_type = {
	"import binding", function_import_trace, NULL, VM_CELL_PRETENURE
};

static int function_init(struct vm_realm *realm, struct vm_function *function);
static int function_add_prototype(struct vm_realm *realm, const vm_value *function);
static int function_add_generator_prototype(struct vm_realm *realm, const vm_value *function);
static int function_define_first(struct vm_heap *heap, const vm_value *object, unsigned which, uint32_t slot, vm_key key, const vm_value *value, uint32_t attributes);
static int function_default_prototype(struct vm_realm *realm, vm_value target, vm_value fallback, vm_value *prototype);
static PORTABLE_ALWAYS_INLINE int function_call(struct vm_realm *realm, const vm_value *callee, const vm_value *this_value, const vm_value *args, unsigned count, vm_value *result);
static PORTABLE_ALWAYS_INLINE int function_construct(struct vm_realm *realm, const vm_value *constructor, const vm_value *args, unsigned count, const vm_value *new_target, vm_value *result);
static int function_proxy_invoke(struct vm_realm *realm, vm_value callee, vm_value receiver, const vm_value *args, unsigned count, vm_value new_target, int construct, vm_value *result);
static int function_run_native(struct vm_realm *realm, vm_native native, const vm_value *callee, const vm_value *this_value, const vm_value *args, unsigned count, const vm_value *new_target, vm_value *result);
static int function_run_reactions(struct vm_realm *realm, int status, vm_value *result);
static void function_transfer_exception(struct vm_realm *caller, struct vm_realm *callee, int status);

/*
 * Makes the function of a native C function, with its realm and its name and
 * length properties, which are configurable and neither writable nor
 * enumerable.
 */
int
vm_function_new_native(
	struct vm_realm *realm,
	const char *name,
	unsigned length,
	vm_native native,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_function *function;
	vm_value made;
	vm_value text;
	vm_value arity;
	vm_key key;
	size_t mark;
	int error;

	/* The function is read again after each allocation that follows its own. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	vm_pin_local(heap, &text);

	/* The cell, whose other fields are zero, with room for the length and the name. */
	function = (struct vm_function *)(void *)vm_object_alloc(heap, &vm_function_type, VM_SLOT_BASE(struct vm_function), VM_KIND_FUNCTION, 2U, 0U);
	if (function == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	made = vm_value_cell(function);

	/* An object of this realm, which keeps the realm when that is a cell. */
	error = function_init(realm, function);
	if (error != 0)
		goto cleanup;
	function->native = native;

	/* Records the native argument count without writable or enumerable attributes. */
	key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);
	arity = vm_value_int32((int32_t)length);
	error = function_define_first(heap, &made, VM_FIRST_LENGTH, 0U, key, &arity, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* The name. */
	error = vm_string_new_utf8(heap, name, strlen(name), &text);
	if (error != 0)
		goto cleanup;
	key = vm_common_key(heap, VM_COMMON_KEY_NAME);
	error = function_define_first(heap, &made, VM_FIRST_NAME, 1U, key, &text, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* Only a whole function is given to the caller. */
	*result = made;

cleanup:
	/* A function that is not whole is nobody's. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the function. */
	return 0;
}

/*
 * Makes the function of a checked code unit, with no environment; its name
 * and its length come from the code.  What the makers of vm/core.h say holds
 * for it.
 */
int
vm_function_new(
	struct vm_realm *realm,
	struct vm_code *code,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_function *function;
	vm_value kept;
	vm_value made;
	vm_value arity;
	vm_value name;
	vm_key key;
	uint32_t length;
	uint32_t slots;
	size_t mark;
	int error;

	/* The code, which the function keeps only once it is made, and the function. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept);
	vm_pin_local(heap, &made);
	vm_keep(&kept, code);

	/* Few functions get other properties than the length, the name and, where they make objects, the prototype. */
	slots = 2U;
	if ((code->flags & (VM_CODE_CONSTRUCTOR | VM_CODE_GENERATOR)) != 0U)
		slots = 3U;

	/* The cell, whose other fields are zero. */
	function = (struct vm_function *)(void *)vm_object_alloc(heap, &vm_function_type, VM_SLOT_BASE(struct vm_function), VM_KIND_FUNCTION, slots, 0U);
	if (function == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	made = vm_value_cell(function);

	/* An object of this realm, which keeps the realm when that is a cell. */
	error = function_init(realm, function);
	if (error != 0)
		goto cleanup;
	function->code = code;

	/* Explicit length metadata excludes parameters after the first default or rest. */
	length = code->parameter_count;
	if ((code->flags & VM_CODE_LENGTH) != 0U)
		length = code->length;

	/* Defines the ordinary configurable length. */
	key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);
	arity = vm_value_int32((int32_t)length);
	error = function_define_first(heap, &made, VM_FIRST_LENGTH, 0U, key, &arity, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* Code without a name gets the empty one, for all its functions. */
	if (code->name == NULL) {
		code->name = vm_string_fixed_utf8(heap, "", 0);
		if (code->name == NULL) {
			error = ENOMEM;
			goto cleanup;
		}
		vm_heap_barrier(heap, &code->cell, code->name);
	}

	/* The name, which the code keeps. */
	key = vm_common_key(heap, VM_COMMON_KEY_NAME);
	name = vm_value_cell(code->name);
	error = function_define_first(heap, &made, VM_FIRST_NAME, 1U, key, &name, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* An empty name is the default one until something defines name again (a call stack then shows the inferred name). */
	if (code->name->length == 0U)
		vm_object_of(made)->flags |= VM_OBJECT_DEFAULT_NAME;

	/* Only a whole function is given to the caller. */
	*result = made;

cleanup:
	/* The code is the function's now, or the caller's alone again. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the function. */
	return 0;
}

/*
 * Makes a bytecode closure with its realm, code unit and captured environment.
 *
 * The environment may be NULL. Constructible code gives its closure a
 * prototype object. Returns NULL on allocation failure; the closure is good
 * until the caller's next call that may collect.
 */
struct vm_function *
vm_closure_create(
	struct vm_realm *realm,
	struct vm_code *code,
	struct vm_env *env)
{
	struct vm_heap *heap;
	struct vm_function *function;
	struct vm_object *parent;
	vm_value captured;
	vm_value made;
	size_t mark;
	int error;

	/* The environment is the closure's only once that is made. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	captured = vm_value_cell(env);
	vm_pin_argument(heap, &captured);
	vm_pin_local(heap, &made);

	/* Creates the function before allocating any private constructor prototype. */
	function = NULL;
	error = vm_function_new(realm, code, &made);
	if (error != 0)
		goto cleanup;

	/* The environment, from here on the closure's. */
	function = vm_function_of(made);
	function->env = vm_env_of(captured);
	vm_heap_barrier(heap, &function->object.cell, function->env);

	/* Ordinary constructors own a private prototype; class setup provides its own. */
	if ((code->flags & VM_CODE_CONSTRUCTOR) != 0U && (code->flags & VM_CODE_CLASS) == 0U) {
		error = function_add_prototype(realm, &made);
		if (error != 0)
			goto cleanup;
	}

	/* A generator keeps its private prototype. */
	if ((code->flags & VM_CODE_GENERATOR) != 0U) {
		error = function_add_generator_prototype(realm, &made);
		if (error != 0)
			goto cleanup;
	}

	/* A generator and an async function inherit from the realm's prototype of their kind, where the realm has it. */
	parent = NULL;
	if ((code->flags & (VM_CODE_GENERATOR | VM_CODE_ASYNC)) == (VM_CODE_GENERATOR | VM_CODE_ASYNC)) {
		parent = realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE];
	} else if ((code->flags & VM_CODE_GENERATOR) != 0U) {
		parent = realm->intrinsics[VM_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE];
	} else if ((code->flags & VM_CODE_ASYNC) != 0U) {
		parent = realm->intrinsics[VM_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE];
	}

	/* That prototype may be younger than the closure. */
	function = vm_function_of(made);
	if (parent != NULL) {
		vm_object_put_prototype(heap, &function->object, parent);
	}

cleanup:
	/* The environment is the closure's now, or the caller's alone again. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return NULL;

	/* Succeeded: the complete closure owns its code, environment and prototype. */
	return function;
}

/*
 * Makes an environment of count slots, each undefined, inside another (NULL
 * for none); what the makers of vm/core.h say holds for it.
 */
int
vm_env_new(
	struct vm_heap *heap,
	struct vm_env *parent,
	uint32_t count,
	vm_value *result)
{
	struct vm_env *env;
	vm_value outer;
	vm_value *slots;
	size_t slot_count;
	size_t capacity;
	size_t size;
	size_t mark;
	uint32_t index;

	/* Rejects a slot count whose complete allocation would overflow the host's size type. */
	slot_count = count;
	capacity = (SIZE_MAX - sizeof(*env)) / sizeof(vm_value);
	if (slot_count > capacity)
		return ENOMEM;

	/* The parent is read again after the allocation, which may collect. */
	mark = vm_pin_enter(heap);
	outer = vm_value_cell(parent);
	vm_pin_argument(heap, &outer);

	/* The header and the slots. */
	size = sizeof(*env) + slot_count * sizeof(vm_value);
	env = vm_heap_alloc(heap, &vm_env_type, size);
	if (env == NULL) {
		vm_pin_leave(heap, mark);
		return ENOMEM;
	}

	/* The parent, and the slots as the program sees them first. */
	env->parent = vm_env_of(outer);
	env->count = count;
	slots = vm_env_slots(env);
	for (index = 0; index < count; index++)
		slots[index] = VM_VALUE_UNDEFINED;

	/* Succeeded: the caller has the environment. */
	*result = vm_value_cell(env);
	vm_pin_leave(heap, mark);
	return 0;
}

/*
 * Finds the slots of an environment.
 */
vm_value *
vm_env_slots(
	struct vm_env *env)
{
	/* Succeeded: the slots follow the environment header. */
	return (vm_value *)(env + 1);
}

/* Makes one indirect reference to a module's exported environment slot. */
struct vm_import_binding *
vm_import_binding_create(
	struct vm_heap *heap,
	struct vm_env *env,
	uint32_t slot)
{
	struct vm_import_binding *binding;
	vm_value target;
	size_t mark;

	/* A link always names a real slot. */
	if (env == NULL || slot >= env->count)
		return NULL;

	/* The environment is read again after the allocation, which may collect. */
	mark = vm_pin_enter(heap);
	target = vm_value_cell(env);
	vm_pin_argument(heap, &target);
	binding = vm_heap_alloc(heap, &vm_import_binding_type, sizeof(*binding));
	if (binding != NULL) {
		binding->env = vm_env_of(target);
		binding->slot = slot;
	}
	vm_pin_leave(heap, mark);

	/* The binding, or NULL without memory. */
	return binding;
}

/*
 * Tells whether a value can be called.
 */
int
vm_value_is_callable(
	vm_value value)
{
	struct vm_cell *cell;
	struct vm_object *object;
	struct vm_proxy *proxy;
	int is_cell;
	int is_object;

	/* Primitive values have no internal Call method. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_function_type)
		return 1;

	/* A Proxy retains its creation-time Call slot after target and handler revocation. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PROXY)
		return 0;
	proxy = (struct vm_proxy *)object;

	/* Succeeded: only the immutable native slot determines Proxy callability. */
	return proxy->callable;
}

/*
 * Tells whether a value can construct with new.
 *
 * Bytecode must permit construction; natives need construction behavior.
 */
int
vm_value_is_constructor(
	vm_value value)
{
	struct vm_function *function;
	struct vm_object *object;
	int callable;

	/* Only functions construct. */
	callable = vm_value_is_callable(value);
	if (!callable)
		return 0;

	/* Proxy Construct classification is immutable and never reads a vm_function layout. */
	object = vm_object_of(value);
	if (object->kind == VM_KIND_PROXY)
		return ((struct vm_proxy *)object)->constructor;

	/* A code unit that can (but not in a function made a method), or a native constructor. */
	function = vm_function_of(value);
	if ((function->object.reserved & VM_FUNCTION_METHOD) != 0U)
		return 0;
	if (function->code != NULL &&
	    (function->code->flags & VM_CODE_CONSTRUCTOR) != 0U) {
		/* Succeeded: the bytecode explicitly permits construction. */
		return 1;
	}

	/* A native without construction behavior cannot be used with new. */
	if (function->construct == NULL)
		return 0;

	/* Succeeded: the native supplies its construction behavior. */
	return 1;
}

/*
 * Makes an ordinary function of the browser's own code a method, as the
 * accessors and methods of the browser's interfaces are: it cannot be used
 * with new and has no prototype property.  Any other function is left as
 * it is.
 */
int
vm_function_make_method(
	struct vm_heap *heap,
	struct vm_function *function)
{
	vm_value owner;
	vm_key key;
	size_t mark;
	int deleted;
	int error;

	/* The function in use, for the caller may have one that was replaced. */
	function = vm_function_of(vm_value_cell(function));

	/* Only an ordinary function of the browser's own code (not a class's constructor) changes. */
	if (function->code == NULL ||
	    (function->code->flags & (VM_CODE_BROWSER | VM_CODE_CONSTRUCTOR | VM_CODE_CLASS)) != (VM_CODE_BROWSER | VM_CODE_CONSTRUCTOR) ||
	    (function->object.reserved & VM_FUNCTION_METHOD) != 0U)
		return 0;

	/* The function is read again after each of the two changes. */
	mark = vm_pin_enter(heap);
	owner = vm_value_cell(function);
	vm_pin_argument(heap, &owner);

	/* Its prototype property, which a script cannot delete, is made configurable and deleted. */
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);
	error = vm_property_put_own(heap, &owner, key, &vm_undefined_slot, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);
	error = vm_object_delete(heap, vm_object_of(owner), key, &deleted);
	if (error != 0)
		goto cleanup;

	/* Only now is it marked, so a failure leaves it as it was to be tried again. */
	vm_object_of(owner)->reserved |= VM_FUNCTION_METHOD;

cleanup:
	/* The function is the caller's alone again. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the function is a method. */
	return 0;
}

/*
 * Finds a new object's prototype through GetPrototypeFromConstructor.
 *
 * Uses new.target's prototype property or a realm-specific fallback, which
 * may be NULL.  The prototype is good until the caller's next call that may
 * collect; after a failure it is not written.
 */
int
vm_construct_prototype(
	struct vm_realm *realm,
	vm_value new_target,
	struct vm_object *fallback,
	struct vm_object **prototype)
{
	struct vm_heap *heap;
	struct vm_property property;
	struct vm_object *target;
	vm_value chosen;
	vm_value value;
	vm_key key;
	size_t mark;
	int is_object;
	int found;
	int status;

	/* An object property of new.target's own, read with no getter, allocates and runs nothing. */
	heap = realm->heap;
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);
	is_object = vm_value_is_object(new_target);
	if (is_object) {
		target = vm_object_of(new_target);
		if (target->kind != VM_KIND_PROXY && target->native_operations == NULL &&
		    (target->flags & VM_OBJECT_LAZY_SLOTS) == 0U) {
			found = vm_object_get_own_ordinary(target, key, &property);
			if (found && (property.attributes & VM_PROPERTY_ACCESSOR) == 0U &&
			    vm_value_is_object(*property.value)) {
				*prototype = vm_object_of(*property.value);
				return 0;
			}
		}
	}

	/* A getter may run any script: the target and the fallback are kept over it. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &new_target);
	chosen = vm_value_cell(fallback);
	vm_pin_argument(heap, &chosen);
	vm_pin_local(heap, &value);

	/* The property, as the script sees it. */
	status = vm_property_get(realm, &new_target, key, &value);
	if (status != 0)
		goto cleanup;

	/* An object is the prototype; otherwise the default is the one of the target's own realm. */
	is_object = vm_value_is_object(value);
	if (is_object) {
		chosen = value;
	} else {
		status = function_default_prototype(realm, new_target, chosen, &chosen);
		if (status != 0)
			goto cleanup;
	}

	/* The caller has the object, or NULL when that is the fallback. */
	*prototype = NULL;
	if (chosen != VM_VALUE_EMPTY)
		*prototype = vm_object_of(chosen);

cleanup:
	/* The prototype is the caller's to keep. */
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the prototype is there for the caller's next allocation. */
	return 0;
}

/*
 * Makes a constructor's receiver from its prototype property.
 *
 * Uses Object.prototype when the constructor's property is not an object.
 */
int
vm_construct_this(
	struct vm_realm *realm,
	vm_value constructor,
	vm_value *object)
{
	struct vm_object *prototype;
	int status;

	/* The prototype. */
	status = vm_construct_prototype(realm, constructor, realm->object_prototype, &prototype);
	if (status != 0)
		return status;

	/* The object. */
	status = vm_object_new(realm->heap, prototype, object);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the new object. */
	return 0;
}

/*
 * Calls a function for C code, which vm_function_call and the same with a
 * cover come to: the call is counted for as long as it runs, by the cover
 * (vm/gc.h).  name is the function that calls.
 *
 * Returns 0, VM_THROWN with the realm's exception set, or an errno value.
 */
int
vm_function_call_from(
	struct vm_cover cover,
	const char *name,
	struct vm_realm *realm,
	const vm_value *callee,
	const vm_value *this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_segment_call call;
	struct vm_agent *agent;
	int status;

	/* The C code that calls waits while the function runs. */
	agent = realm->heap->agent;
	vm_segment_enter(agent, cover, name, &call);
	status = function_call(realm, callee, this_value, args, count, result);
	vm_segment_leave(agent, &call);
	if (status != 0)
		return status;

	/* Succeeded: the caller has what the function returned. */
	return 0;
}

/*
 * Calls a function from the engine's own bytecode or JIT instruction paths,
 * which hold no unpinned fixed cell across the call, without altering the
 * caller's cover or uncovered call count.
 */
int
vm_function_call_engine(
	struct vm_realm *realm,
	const vm_value *callee,
	const vm_value *this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	status = function_call(realm, callee, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has what the function returned. */
	return 0;
}

/*
 * Constructs an object for C code, counted as vm_function_call_from counts a
 * call.  Returns 0, VM_THROWN or an errno value.
 */
int
vm_function_construct_from(
	struct vm_cover cover,
	const char *name,
	struct vm_realm *realm,
	const vm_value *constructor,
	const vm_value *args,
	unsigned count,
	const vm_value *new_target,
	vm_value *result)
{
	struct vm_segment_call call;
	struct vm_agent *agent;
	int status;

	/* The C code that constructs waits while the constructor runs. */
	agent = realm->heap->agent;
	vm_segment_enter(agent, cover, name, &call);
	status = function_construct(realm, constructor, args, count, new_target, result);
	vm_segment_leave(agent, &call);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the constructor's object. */
	return 0;
}

/*
 * Constructs an object from the engine's own bytecode instruction paths, as
 * vm_function_call_engine calls a function.
 */
int
vm_function_construct_engine(
	struct vm_realm *realm,
	const vm_value *constructor,
	const vm_value *args,
	unsigned count,
	const vm_value *new_target,
	vm_value *result)
{
	int status;

	status = function_construct(realm, constructor, args, count, new_target, result);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the constructor's object. */
	return 0;
}

/*
 * Calls a function with its receiver and arguments and stores its result; a
 * value that is none is a TypeError of the caller's realm.  The call is not
 * counted here: the engine's own code, which keeps no cell over it, comes
 * straight here.  It is inlined, so that a counted call has one C frame.
 *
 * Returns 0, VM_THROWN with the realm's exception set, or an errno value.
 */
static PORTABLE_ALWAYS_INLINE int
function_call(
	struct vm_realm *realm,
	const vm_value *callee,
	const vm_value *this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_object *object;
	struct vm_function *function;
	struct vm_realm *entered;
	struct vm_realm *saved_caller;
	vm_value inputs[2];
	size_t mark;
	int callable;
	int status;

	/* The result may be the slot of either input, which are not read there any more. */
	inputs[0] = *callee;
	inputs[1] = *this_value;
	*result = VM_VALUE_UNDEFINED;

	/* The refusal is the same TypeError a bytecode call of the value throws. */
	callable = vm_value_is_callable(inputs[0]);
	if (!callable)
		return vm_throw_type_error(realm, "value is not a function");

	/* The function keeps its realm, whose exception is read when it has returned. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local_values(heap, inputs, 2U);

	/* An exotic callable uses its own dispatch before any ordinary function fields are inspected. */
	object = vm_object_of(inputs[0]);
	if (object->kind == VM_KIND_PROXY) {
		status = function_proxy_invoke(realm, inputs[0], inputs[1], args, count, VM_VALUE_UNDEFINED, 0, result);
		goto cleanup;
	}

	/* A class constructor is not to be called without new. */
	function = vm_function_of(inputs[0]);
	if (function->code != NULL && (function->code->flags & VM_CODE_CLASS) != 0U) {
		status = vm_throw_class_call(realm, function);
		goto cleanup;
	}

	/* Script code, a suspended function's too, runs in the function's own realm. */
	if (function->code != NULL) {
		entered = function->realm;
		status = vm_interpret(entered, function, inputs[1], args, count, result);
		if (status != 0)
			function_transfer_exception(realm, entered, status);
		goto cleanup;
	}

	/* A native-less function cannot be executed. */
	if (function->native == NULL) {
		status = ENOSYS;
		goto cleanup;
	}

	/* A bound function forwards from the caller's realm; any other native runs in the realm it was made in. */
	entered = function->realm;
	if (function->bound_target != VM_VALUE_UNDEFINED)
		entered = realm;

	/* The native is told which realm called it. */
	saved_caller = entered->caller;
	entered->caller = realm;
	status = function_run_native(entered, function->native, &inputs[0], &inputs[1], args, count, &vm_undefined_slot, result);
	entered->caller = saved_caller;
	if (status != 0)
		function_transfer_exception(realm, entered, status);

cleanup:
	/* A foreign exception has reached the caller, who may let the function go now. */
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has what the function returned. */
	return 0;
}

/*
 * Constructs an object with a constructor, as new does, for new_target
 * (usually the constructor itself).
 *
 * Bytecode runs with a new receiver from new.target's prototype; a native
 * makes its own.  Like function_call, it is not counted here, and it is
 * inlined.  Returns 0, VM_THROWN or an errno value.
 */
static PORTABLE_ALWAYS_INLINE int
function_construct(
	struct vm_realm *realm,
	const vm_value *constructor,
	const vm_value *args,
	unsigned count,
	const vm_value *new_target,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_object *object;
	struct vm_function *function;
	struct vm_realm *entered;
	struct vm_object *prototype;
	vm_value inputs[2];
	vm_value made;
	size_t mark;
	int is_constructor;
	int status;

	/* The result may be the slot of either input, which are not read there any more. */
	inputs[0] = *constructor;
	inputs[1] = *new_target;
	*result = VM_VALUE_UNDEFINED;

	/* A value that does not construct is a TypeError of the caller's realm. */
	is_constructor = vm_value_is_constructor(inputs[0]);
	if (!is_constructor)
		return vm_throw_type_error(realm, "value is not a constructor");

	/* The constructor keeps its realm, whose exception is read when it has returned. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local_values(heap, inputs, 2U);
	vm_pin_local(heap, &made);

	/* An exotic constructor forwards the original new.target through its own Construct method. */
	object = vm_object_of(inputs[0]);
	if (object->kind == VM_KIND_PROXY) {
		status = function_proxy_invoke(realm, inputs[0], VM_VALUE_UNDEFINED, args, count, inputs[1], 1, result);
		goto cleanup;
	}

	/* A bound function forwards from the caller's realm; any other native makes its object in its own. */
	function = vm_function_of(inputs[0]);
	entered = function->realm;
	if (function->code == NULL) {
		if (function->bound_target != VM_VALUE_UNDEFINED)
			entered = realm;
		status = function_run_native(entered, function->construct, &inputs[0], &vm_undefined_slot, args, count, &inputs[1], result);
		if (status != 0)
			function_transfer_exception(realm, entered, status);
		goto cleanup;
	}

	/* A derived constructor's super call supplies this; for any other the object is made before its code runs. */
	made = VM_VALUE_EMPTY;
	if ((function->code->flags & VM_CODE_DERIVED) == 0U) {
		/* Ordinary construction resolves new.target before entering the constructor's execution context. */
		status = vm_construct_prototype(realm, inputs[1], realm->object_prototype, &prototype);
		if (status != 0)
			goto cleanup;

		/* The realms of a heap share it. */
		status = vm_object_new(heap, prototype, &made);
		if (status != 0)
			goto cleanup;
	}

	/* Runs the constructor without losing its realm or new.target. */
	status = vm_interpret_construct(entered, vm_function_of(inputs[0]), made, args, count, inputs[1], result);
	if (status != 0)
		function_transfer_exception(realm, entered, status);

cleanup:
	/* A foreign exception has reached the caller, who may let the constructor go now. */
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the constructor's object. */
	return 0;
}

/*
 * Stores a thrown value in the realm's pending exception.
 *
 * Returns VM_THROWN for the caller to propagate through its failure path.
 */
int
vm_throw(
	struct vm_realm *realm,
	vm_value exception)
{
	/* The exception waits in the realm for whoever catches it. */
	realm->exception = exception;

	/* Reports that a value was thrown. */
	return VM_THROWN;
}

/*
 * Finds where an exception left the bytecode it was thrown in.
 *
 * Returns 1 with the source line and column of the instruction that threw
 * it (or that called the native function that did), or 0 when the realm
 * has no place for that exception.
 */
int
vm_throw_site(
	const struct vm_realm *realm,
	vm_value exception,
	uint32_t *line,
	uint32_t *column)
{
	/* The place recorded is another exception's, or not known. */
	if (!vm_same_object(realm->throw_value, exception))
		return 0;
	if (realm->throw_line == 0)
		return 0;

	/* Succeeded: the place the exception was thrown from. */
	*line = realm->throw_line;
	*column = realm->throw_column;
	return 1;
}

/* Reports the function names a new exception was thrown through (innermost first), or an empty text. */
const char *
vm_throw_stack(
	const struct vm_realm *realm,
	vm_value exception)
{
	if (!vm_same_object(realm->throw_value, exception))
		return "";
	return realm->throw_stack;
}

/*
 * Makes the metadata of a script (see struct vm_script_source): its URL and
 * the base URL of its import() calls (each NULL when not known) and
 * VM_SOURCE_* flags.  The strings stay where they are.  Returns NULL without
 * memory.
 */
struct vm_script_source *
vm_script_source_create(
	struct vm_heap *heap,
	struct vm_string *url,
	struct vm_string *base,
	uint32_t flags)
{
	struct vm_script_source *source;
	vm_value kept[2];
	size_t mark;

	/* The strings stay reachable while the cell is allocated, which may collect. */
	mark = vm_pin_enter(heap);
	vm_keep(&kept[0], url);
	vm_keep(&kept[1], base);
	vm_pin_local_values(heap, kept, 2U);
	source = vm_heap_alloc(heap, &vm_script_source_type, sizeof(*source));
	vm_pin_leave(heap, mark);
	if (source == NULL)
		return NULL;

	/* What is known of the script, and nothing of a maker yet. */
	source->url = url;
	source->base = base;
	source->flags = flags;
	source->origin_name = NULL;
	source->origin_source = VM_VALUE_UNDEFINED;
	source->origin_line = 0;
	source->origin_column = 0;

	/* Succeeded: the metadata, not yet attached to any function. */
	return source;
}

/*
 * Records where code made at run time was made, in its source metadata: the
 * name of the function that made it (NULL for an anonymous one), the source
 * metadata of that function (undefined when it has none) and the position of
 * the call that made it (line 0 when not known).  A call stack names the
 * code's frames after it, as V8 does ("eval at NAME (WHERE)").
 */
void
vm_script_source_set_origin(
	struct vm_heap *heap,
	struct vm_script_source *source,
	struct vm_string *name,
	vm_value origin,
	uint32_t line,
	uint32_t column)
{
	/* The maker and its script, kept by the old cell. */
	source->origin_name = name;
	if (name != NULL)
		vm_heap_barrier(heap, &source->cell, &name->cell);
	vm_write(heap, source, &source->origin_source, origin);

	/* The place of the call. */
	source->origin_line = line;
	source->origin_column = column;

	/* Succeeded: the origin is recorded. */
	return;
}

/*
 * Reads function->source (or a frame's) as script source metadata; NULL
 * when the value is not one (undefined when the function has none).
 */
const struct vm_script_source *
vm_script_source_of(
	vm_value source)
{
	struct vm_cell *cell;
	int managed;

	/* Only a cell can be one. */
	managed = vm_value_is_cell(source);
	if (!managed)
		return NULL;

	/* Only this type of cell is, whatever else the embedder keeps there. */
	cell = vm_value_as_cell(source);
	if (cell->type != &vm_script_source_type)
		return NULL;

	/* Succeeded: the metadata. */
	return (const struct vm_script_source *)cell;
}

/*
 * Reports the name a function is known by in a call stack (V8's debug
 * name), a string: the name data property it has or inherits, when that is a
 * string (VM_VALUE_EMPTY when the string is empty, unless it is the empty
 * name the function was made with); else the name its code was given, or,
 * when that is empty, the name inferred from what the function was assigned
 * to; VM_VALUE_EMPTY when it has none.  Nothing is run: a getter is not
 * called, and nothing is allocated.
 */
vm_value
vm_function_debug_value(
	struct vm_heap *heap,
	struct vm_function *function)
{
	struct vm_property property;
	struct vm_object *holder;
	vm_value key;
	unsigned depth;
	int found;
	int is_string;

	/* The function in use, for the caller may have one that was replaced. */
	function = vm_function_of(vm_value_cell(function));

	/* The name data property, from the nearest object of the chain that has the key (a proxy ends the search). */
	key = vm_common_key(heap, VM_COMMON_KEY_NAME);
	holder = &function->object;
	depth = 0;
	while (holder != NULL && depth < 64U) {
		if (holder->kind == VM_KIND_PROXY)
			break;
		found = vm_object_get_own_ordinary(holder, key, &property);
		if (found > 0) {
			/* An accessor, or a value that is no string, gives no name from the property. */
			if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
				break;
			is_string = vm_value_is_string(*property.value);
			if (!is_string)
				break;
			if (vm_text_length(vm_text_of(*property.value)) != 0U)
				return *property.value;

			/* An empty name that was defined is the name; the default one says nothing (V8 skips its accessor). */
			if (holder != &function->object || (function->object.flags & VM_OBJECT_DEFAULT_NAME) == 0U)
				return VM_VALUE_EMPTY;
			break;
		}
		holder = vm_object_prototype(holder);
		depth++;
	}

	/* Else the name the code was given. */
	if (function->code == NULL)
		return VM_VALUE_EMPTY;
	if (function->code->name != NULL && function->code->name->length != 0U)
		return vm_value_cell(function->code->name);

	/* Else the name inferred from what it was assigned to. */
	if (function->code->inferred_name != NULL && function->code->inferred_name->length != 0U)
		return vm_value_cell(function->code->inferred_name);
	return VM_VALUE_EMPTY;
}

/*
 * Invokes a Proxy's Call or Construct: the trap of its handler, or, with no
 * trap, its target with the original receiver, arguments and new.target.  It
 * keeps nothing over them but what is pinned, so they are a part of the call
 * of the Proxy and are not counted again.
 */
static int
function_proxy_invoke(
	struct vm_realm *realm,
	vm_value callee,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value new_target,
	int construct,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_proxy *proxy;
	struct vm_object *object;
	const char *method_name;
	vm_value handler;
	vm_value method;
	vm_value list;
	vm_value trap_args[3];
	vm_key key;
	vm_key index_key;
	unsigned index;
	size_t mark;
	int is_object;
	int status;

	/* The caller's values, which are kept over the traps, and an array of the arguments. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &callee);
	vm_pin_argument(heap, &receiver);
	vm_pin_argument(heap, &new_target);
	vm_pin_local(heap, &handler);
	vm_pin_local(heap, &method);
	vm_pin_local(heap, &list);

	/* What the trap is given. */
	trap_args[0] = VM_VALUE_UNDEFINED;
	trap_args[1] = VM_VALUE_UNDEFINED;
	trap_args[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(heap, trap_args, 3U);

	/* A missing trap can follow nested immutable Proxy targets without consuming another C recursion frame. */
	for (;;) {
		proxy = (struct vm_proxy *)vm_object_of(callee);
		if (proxy->handler == VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "Cannot invoke a revoked Proxy");
			goto cleanup;
		}

		/* Both edges are read before the lookup of the trap, whose getter can revoke the Proxy. */
		handler = proxy->handler;
		callee = proxy->target;

		/* The trap's name. */
		method_name = "apply";
		if (construct)
			method_name = "construct";
		key = vm_key_from_ascii(heap, method_name);
		if (key == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto cleanup;
		}

		/* A nullish method falls back; every other value must be callable before any argument Array is allocated. */
		status = vm_method_get(realm, &handler, key, &method);
		if (status != 0)
			goto cleanup;
		if (method != VM_VALUE_UNDEFINED)
			break;

		/* The target of a Proxy without the trap may be a Proxy itself. */
		object = vm_object_of(callee);
		if (object->kind == VM_KIND_PROXY)
			continue;

		/* Forwards exactly the original receiver or new.target to the final target operation. */
		if (construct) {
			status = function_construct(realm, &callee, args, count, &new_target, result);
		} else {
			status = function_call(realm, &callee, &receiver, args, count, result);
		}
		goto cleanup;
	}

	/* The trap receives a new dense Array of the arguments. */
	status = vm_array_new(heap, realm->array_prototype, &list);
	if (status != 0)
		goto cleanup;

	/* Own default data properties cannot invoke inherited Array prototype setters. */
	for (index = 0; index < count; index++) {
		index_key = vm_value_int32((int32_t)index);
		status = vm_property_put_own(heap, &list, index_key, &args[index], VM_PROPERTY_DEFAULT);
		if (status != 0)
			goto cleanup;
	}

	/* Apply and Construct share the handler as this but have distinct specified argument positions. */
	trap_args[0] = callee;
	if (construct) {
		trap_args[1] = list;
		trap_args[2] = new_target;
	} else {
		trap_args[1] = receiver;
		trap_args[2] = list;
	}

	/* Invokes the trap with its handler and three arguments. */
	status = function_call(realm, &method, &handler, trap_args, 3, result);
	if (status != 0)
		goto cleanup;

	/* Only an object is what a construct trap may return. */
	is_object = vm_value_is_object(*result);
	if (construct && !is_object) {
		*result = VM_VALUE_UNDEFINED;
		status = vm_throw_type_error(realm, "Proxy construct trap must return an object");
	}

cleanup:
	/* The target or the trap has run, and every refusal is reported. */
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the complete Call or Construct result. */
	return 0;
}

/*
 * Finds the default prototype of a direct function target's own realm: the
 * one that is to that realm what fallback (an object, or the value of no
 * cell) is to realm.  *prototype may be the slot of fallback.
 */
static int
function_default_prototype(
	struct vm_realm *realm,
	vm_value target,
	vm_value fallback,
	vm_value *prototype)
{
	struct vm_object *object;
	struct vm_proxy *proxy;
	struct vm_function *function;
	struct vm_realm *target_realm;
	unsigned index;
	int callable;
	int same;
	int status;

	/* Host-provided nonfunctions retain the explicit default chosen by their caller. */
	*prototype = fallback;
	callable = vm_value_is_callable(target);
	if (!callable)
		return 0;

	/* GetFunctionRealm follows immutable Proxy and bound targets without interpreting JS private data. */
	for (;;) {
		object = vm_object_of(target);
		if (object->kind == VM_KIND_PROXY) {
			proxy = (struct vm_proxy *)object;
			if (proxy->handler == VM_VALUE_NULL)
				return vm_throw_type_error(realm, "Cannot obtain realm of a revoked Proxy");

			/* The target chain cannot change through user-visible assignments. */
			target = proxy->target;
			continue;
		}

		/* Every remaining callable belongs to the actual ordinary function cell layout. */
		function = vm_function_of(target);
		if (function->bound_target == VM_VALUE_UNDEFINED)
			break;
		target = function->bound_target;
	}

	/* The common same-realm case requires no intrinsic translation. */
	target_realm = function->realm;
	if (target_realm == realm)
		return 0;

	/* Translate foundational prototypes stored outside the intrinsic registry. */
	same = vm_same_object(fallback, vm_value_cell(realm->object_prototype));
	if (same) {
		*prototype = vm_value_cell(target_realm->object_prototype);
		return 0;
	}

	/* A function default retains the target realm's Function.prototype identity. */
	same = vm_same_object(fallback, vm_value_cell(realm->function_prototype));
	if (same) {
		*prototype = vm_value_cell(target_realm->function_prototype);
		return 0;
	}

	/* An array default retains the target realm's Array.prototype identity. */
	same = vm_same_object(fallback, vm_value_cell(realm->array_prototype));
	if (same) {
		*prototype = vm_value_cell(target_realm->array_prototype);
		return 0;
	}

	/* Each registered default intrinsic retains its logical identity in the target realm. */
	for (index = 0; index < VM_INTRINSICS; index++) {
		if (realm->intrinsics[index] == NULL)
			continue;
		same = vm_same_object(fallback, vm_value_cell(realm->intrinsics[index]));
		if (!same)
			continue;

		/* A part the target realm has not made yet is made now where it can be, which may collect. */
		if (target_realm->intrinsics[index] == NULL && target_realm->intrinsic_make != NULL) {
			status = target_realm->intrinsic_make(target_realm, index);
			if (status != 0)
				return status;
		}

		/* One that still has no prototype there is stood for by the caller's, which *prototype holds. */
		if (target_realm->intrinsics[index] != NULL)
			*prototype = vm_value_cell(target_realm->intrinsics[index]);
		return 0;
	}

	/* Succeeded: a host-specific fallback remains the explicitly supplied object. */
	return 0;
}

/*
 * Runs a native in its execution realm, with the realm's callee and
 * new.target set aside meanwhile.
 *
 * The callee, the receiver and new_target are slots none of which is the
 * result's.  The frame keeps all the native was given for as long as it runs
 * (vm_natives_trace), and is the stretch of C code whose cover the native may
 * ask for (vm_cover_native).
 */
static int
function_run_native(
	struct vm_realm *realm,
	vm_native native,
	const vm_value *callee,
	const vm_value *this_value,
	const vm_value *args,
	unsigned count,
	const vm_value *new_target,
	vm_value *result)
{
	struct vm_native_frame frame;
	struct vm_segment *outer_segment;
	struct vm_agent *agent;
	struct vm_heap *heap;
	vm_value outer[2];
	uint64_t queued;
	size_t mark;
	int status;

	/* A native nested too deep for the C stack is a stack overflow for the script. */
	status = vm_stack_step(realm);
	if (status != 0)
		return status;

	/* The native's frame, above the bytecode frame that runs now, for a call stack captured while it runs. */
	frame.outer = realm->natives;
	frame.function = vm_function_of(*callee);
	frame.this_value = *this_value;
	frame.run = realm->running;
	frame.base = 0;
	frame.flags = *new_target != VM_VALUE_UNDEFINED ? VM_FRAME_CONSTRUCT : 0U;
	if (realm->running != NULL)
		frame.base = vm_running_base(realm);

	/* The arguments, and the result, none yet. */
	*result = VM_VALUE_UNDEFINED;
	frame.args = args;
	frame.count = count;
	frame.result = result;

	/* The stretch of C code that begins, which nobody asked a cover of yet. */
	heap = realm->heap;
	agent = heap->agent;
	outer_segment = agent->segment;
	frame.segment.native = native;
	frame.segment.number = 0U;
	agent->segment = &frame.segment;

	/* What the realm says of the native that runs already, below the pins of this one. */
	queued = heap->reactions_queued;
	mark = vm_pin_enter(heap);
	outer[0] = realm->callee;
	outer[1] = realm->new_target;
	vm_pin_local_values(heap, outer, 2U);

	/* From here on the realm's own visit reaches the frame. */
	realm->callee = *callee;
	realm->new_target = *new_target;
	realm->natives = &frame;
	heap->native_depth++;
	status = native(realm, frame.this_value, args, count, result);

	/* The native took off its own pins at most: with fewer left than it was given, a caller's value was in no slot meanwhile. */
	assert(heap->head.pin_count > mark);

	/* Lets the suspended outer native observe its original invocation again. */
	agent->segment = outer_segment;
	heap->native_depth--;
	realm->natives = frame.outer;
	realm->callee = outer[0];
	realm->new_target = outer[1];
	vm_pin_leave(heap, mark);

	/* The reactions the native left for its end, a stretch of C code of their own, with a number from the first. */
	if (heap->reactions_queued != queued && heap->reactions != NULL) {
		agent->segments++;
		frame.segment.native = NULL;
		frame.segment.number = agent->segments;
		agent->segment = &frame.segment;
		status = function_run_reactions(realm, status, result);
		agent->segment = outer_segment;
	}
	if (status != 0)
		return status;

	/* Succeeded: the native produced its result with the outer state intact. */
	return 0;
}

/*
 * Runs what a native that ended with status left for its end, and reports
 * how the call ends: a failure of the native's stays the call's.
 */
static int
function_run_reactions(
	struct vm_realm *realm,
	int status,
	vm_value *result)
{
	struct vm_heap *heap;
	size_t mark;

	/* What a failed native left in the slot is no result. */
	heap = realm->heap;
	if (status != 0) {
		(void)heap->reactions(realm, heap->reactions_context, 1);
		return status;
	}

	/* The result is kept from here too: its slot may be where nothing else looks (vm_natives_trace). */
	mark = vm_pin_enter(heap);
	vm_pin_local_values(heap, result, 1U);
	status = heap->reactions(realm, heap->reactions_context, 0);
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the reactions ran, and the result is the native's. */
	return 0;
}

/*
 * Keeps what the native functions that run in a realm were given.
 *
 * Each function, receiver, argument and result is marked by value, which
 * leaves its cell where it is.  The arguments may be registers of the calling
 * frame, slots the collector may move a cell out of, while a native may have
 * copied them into C memory that no scan sees
 * (Function.prototype.bind copies them into a calloc'd list before it
 * allocates).  The result is its caller's slot, and may be where nothing else
 * looks (an element of a list in C memory that is not counted yet), while a
 * native may make its result there and let what runs meanwhile collect.
 *
 * In the test of moving in which the C stack keeps nothing (VM_GC_TEST_STACK)
 * all but the arguments are visited as slots, and the arguments not at all: a
 * caller that forgot to pin them is to be noticed.
 */
void
vm_natives_trace(
	struct vm_heap *heap,
	struct vm_realm *realm)
{
	struct vm_native_frame *frame;
	unsigned index;
#if !VM_HEAP_NEW
	int strict;

	/* Only the programs of that test have the switch. */
	strict = 0;
#if VM_GC_TEST_STACK
	if (heap->move_blind != 0U)
		strict = 1;
#endif
#endif

	/* Each native, innermost first. */
	for (frame = realm->natives; frame != NULL; frame = frame->outer) {
#if VM_HEAP_NEW
		/* The new heap moves cells out of native frame slots directly. */
		VM_HEAP_VISIT_FIELD(heap, frame->function);
		vm_heap_visit_value(heap, &frame->this_value);
		for (index = 0; index < frame->count; index++)
			vm_heap_visit_value(heap, (vm_value *)(uintptr_t)&frame->args[index]);
		vm_heap_visit_value(heap, frame->result);
#else
		/* The test's way. */
		if (strict) {
			VM_HEAP_VISIT_FIELD(heap, frame->function);
			vm_heap_visit_value(heap, &frame->this_value);
			vm_heap_visit_value(heap, frame->result);
			continue;
		}

		/* Every other program's. */
		vm_heap_mark(heap, &frame->function->object.cell);
		vm_heap_mark_value(heap, frame->this_value);
		for (index = 0; index < frame->count; index++)
			vm_heap_mark_value(heap, frame->args[index]);
		vm_heap_mark_value(heap, *frame->result);
#endif
	}
}

/*
 * Runs a native function for C code, with the arguments the code was itself
 * given, and a result that is a pinned slot or the code's own result.
 *
 * A native may leave its pins to whoever calls it (vm/gc.h).  A call of a
 * script's comes through function_run_native, which takes them off, and so
 * does this.  The receiver is pinned here, so that a body it owns is there
 * for as long as the native runs.  The native runs as a part of its caller:
 * callee, new.target and the native frames of the realm stay the caller's.
 * What the caller holds is not known here, so the call is counted as one
 * without a cover, and the native may ask for one of its own.
 *
 * Returns what the native returned.
 */
int
vm_native_run(
	struct vm_realm *realm,
	vm_native native,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_segment_call call;
	struct vm_segment segment;
	struct vm_agent *agent;
	struct vm_heap *heap;
	size_t mark;
	int status;

	/* The receiver, below the native's own pins. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &this_value);

	/* The caller waits, and a stretch of C code begins. */
	agent = heap->agent;
	vm_segment_enter(agent, VM_COVER_NONE, __func__, &call);
	segment.native = native;
	segment.number = 0U;
	agent->segment = &segment;

	/* The native itself, which took off its own pins at most: without the receiver's, the receiver was in no slot meanwhile. */
	status = native(realm, this_value, args, count, result);
	assert(heap->head.pin_count > mark);
	vm_segment_leave(agent, &call);

	/* Its pins, and the receiver's. */
	vm_pin_leave(heap, mark);
	return status;
}

/* Moves a foreign thrown value and its source metadata to the catching realm. */
static void
function_transfer_exception(
	struct vm_realm *caller,
	struct vm_realm *callee,
	int status)
{
	/* Ordinary failures carry no JavaScript exception. */
	if (status != VM_THROWN)
		return;

	/* A same-realm call already published its exception in the right place. */
	if (caller == callee)
		return;

	/* Transfers the actual object rather than constructing a caller-realm copy. */
	caller->exception = callee->exception;
	caller->throw_value = callee->throw_value;
	caller->throw_source = callee->throw_source;
	caller->throw_line = callee->throw_line;
	caller->throw_column = callee->throw_column;
	memcpy(caller->throw_stack, callee->throw_stack, sizeof(caller->throw_stack));

	/* The caller now owns the pending throw; the callee no longer retains it. */
	callee->exception = VM_VALUE_UNDEFINED;
	callee->throw_value = VM_VALUE_UNDEFINED;
	callee->throw_source = VM_VALUE_UNDEFINED;
	callee->throw_line = 0;
	callee->throw_column = 0;
	callee->throw_stack[0] = '\0';

	/* Succeeded: the foreign exception is pending only in its caller. */
	return;
}

/*
 * Moves what a run in another realm threw to the realm that entered it
 * from C (nothing for another status, or for the same realm).
 */
void
vm_transfer_exception(
	struct vm_realm *caller,
	struct vm_realm *callee,
	int status)
{
	/* The same transfer as a call into a foreign function. */
	function_transfer_exception(caller, callee, status);
}

/*
 * Calls an ordinary native function of the calling frame's own realm from
 * bytecode and stores its result.
 *
 * The callee, receiver and arguments are registers of the calling frame on
 * the realm's VM stack, which the collector visits while the native runs.
 * Returns 0, VM_THROWN with the realm's exception set, or an errno value.
 */
int
vm_call_native_frame(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_heap *heap;
	struct vm_realm *saved_caller;
	vm_value inputs[2];
	size_t mark;
	int status;

	/* A native-less function cannot be executed. */
	*result = VM_VALUE_UNDEFINED;
	if (function->native == NULL)
		return ENOSYS;

	/* The function and the receiver, whose registers the result may be written to. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	inputs[0] = vm_value_cell(function);
	inputs[1] = this_value;
	vm_pin_local_values(heap, inputs, 2U);

	/* The native runs in the caller's realm, which is its own, and is told who called it. */
	saved_caller = realm->caller;
	realm->caller = realm;
	status = function_run_native(realm, function->native, &inputs[0], &inputs[1], args, count, &vm_undefined_slot, result);
	realm->caller = saved_caller;
	vm_pin_leave(heap, mark);
	return status;
}

/*
 * Constructs with an ordinary native constructor of the calling frame's own
 * realm from bytecode, new.target and arguments in the frame's registers.
 */
int
vm_construct_native_frame(
	struct vm_realm *realm,
	struct vm_function *function,
	const vm_value *args,
	unsigned count,
	vm_value new_target,
	vm_value *result)
{
	struct vm_heap *heap;
	vm_value inputs[2];
	size_t mark;
	int status;

	/* The constructor and new.target, whose registers the result may be written to. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	inputs[0] = vm_value_cell(function);
	inputs[1] = new_target;
	vm_pin_local_values(heap, inputs, 2U);

	/* The native makes the object itself. */
	*result = VM_VALUE_UNDEFINED;
	status = function_run_native(realm, function->construct, &inputs[0], &vm_undefined_slot, args, count, &inputs[1], result);
	vm_pin_leave(heap, mark);
	return status;
}

/* Marks a function's environment, code, data and collectible child realm. */
static void
function_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_function *function;

	/* The object's shape, prototype, slots and elements; a stale one has only the function that took its place. */
	vm_object_trace(visitor, cell);
	if ((cell->gc & VM_GC_STALE) != 0U)
		return;

	/* The code unit it runs, the environment it runs in, and its data. */
	function = (struct vm_function *)cell;
	if ((function->object.reserved & VM_FUNCTION_REALM_CELL) != 0U)
		vm_visit_fixed(visitor, &function->realm->cell);
	if (function->code != NULL)
		vm_visit_fixed(visitor, (struct vm_cell *)function->code);
	if (function->env != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, function->env);
	vm_visit_value(visitor, &function->data);

	/* BoundTargetFunction is a VM-owned immutable slot used independently of native call data. */
	vm_visit_value(visitor, &function->bound_target);

	/* The embedding owns source interpretation; functions only retain its managed value. */
	vm_visit_value(visitor, &function->source);
	vm_visit_value(visitor, &function->scope);

	/* Succeeded: the function's owned graph was marked. */
	return;
}

#if VM_HEAP_NEW
/* Visits what a stale function still answers for: its closure environment, which a running frame may read. */
static void
function_visit_stale(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_function *function;

	function = (struct vm_function *)cell;
	if (function->env != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, function->env);
}
#endif

/* Marks the URLs a source metadata cell holds. */
static void
function_script_source_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_script_source *source;

	/* The URLs are the only cells it refers to; it holds no Document and no realm. */
	source = (struct vm_script_source *)cell;
	if (source->url != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, source->url);
	if (source->base != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, source->base);

	/* Where code made at run time was made: the maker's name and its script's metadata. */
	if (source->origin_name != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, source->origin_name);
	vm_visit_value(visitor, &source->origin_source);

	/* Succeeded: the URL is kept. */
	return;
}

/* Marks what an environment refers to: its parent and the values in its slots. */
static void
function_env_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_env *env;
	vm_value *slots;

	/* The parent. */
	env = (struct vm_env *)cell;
	if (env->parent != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, env->parent);

	/* Each slot's value. */
	slots = vm_env_slots(env);
	vm_visit_values(visitor, slots, env->count);

	/* Succeeded: the parent and initialized environment slots were marked. */
	return;
}

/* Marks an import's target environment; its slot is traced by that environment. */
static void
function_import_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_import_binding *binding;

	binding = (struct vm_import_binding *)cell;
	if (binding->env != NULL)
		VM_HEAP_VISIT_FIELD(visitor->heap, binding->env);
}

/*
 * Gives a new function, whose fields are zero, what every function has: an
 * empty object of its realm's function prototype, and its realm.  Nothing in
 * it collects.
 */
static int
function_init(
	struct vm_realm *realm,
	struct vm_function *function)
{
	int error;

	/* Every slot holds a value before a collection can look at it. */
	function->bound_target = VM_VALUE_UNDEFINED;
	function->data = VM_VALUE_UNDEFINED;
	function->source = VM_VALUE_UNDEFINED;
	function->scope = VM_VALUE_UNDEFINED;

	/* The empty shape and the prototype. */
	error = vm_object_init(realm->heap, &function->object, VM_SLOT_BASE(struct vm_function), realm->function_prototype);
	if (error != 0)
		return error;

	/* The realm, which the function keeps when that is a cell; one that is none may be freed before the function. */
	function->realm = realm;
	if (realm->managed)
		function->object.reserved |= VM_FUNCTION_REALM_CELL;

	/* Succeeded: the function has no code, native or property yet. */
	return 0;
}

/* Gives a constructor, a new closure in a slot, its prototype object, whose constructor property points back. */
static int
function_add_prototype(
	struct vm_realm *realm,
	const vm_value *function)
{
	struct vm_heap *heap;
	vm_value prototype;
	vm_key key;
	size_t mark;
	int error;

	/* The prototype is nobody's until the function has it. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &prototype);

	/* An ordinary object of the realm. */
	error = vm_object_new(heap, realm->object_prototype, &prototype);
	if (error != 0)
		goto cleanup;

	/* Defines the reciprocal writable and configurable constructor property. */
	key = vm_common_key(heap, VM_COMMON_KEY_CONSTRUCTOR);
	error = function_define_first(heap, &prototype, VM_FIRST_CONSTRUCTOR, 0U, key, function, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* Publishes the private prototype with the ordinary writable-only descriptor. */
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);
	error = function_define_first(heap, function, VM_FIRST_PROTOTYPE, 2U, key, &prototype, VM_PROPERTY_WRITABLE);

cleanup:
	/* The function has the prototype, or nobody. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the function owns its completed prototype. */
	return 0;
}

/*
 * Defines one of the first properties of a new function or of its prototype
 * object (which, at slot), taking the shape the heap remembers for it when
 * there is one.  The object must have just the properties before it.
 */
static int
function_define_first(
	struct vm_heap *heap,
	const vm_value *object,
	unsigned which,
	uint32_t slot,
	vm_key key,
	const vm_value *value,
	uint32_t attributes)
{
	struct vm_shape *shape;
	int error;

	/* The shape the object must have now: the root for a first property, else the one before it. */
	shape = vm_shape_root(heap, VM_SLOT_BASE(struct vm_function));
	if (which == VM_FIRST_CONSTRUCTOR)
		shape = vm_shape_root(heap, VM_SLOT_BASE(struct vm_object));
	if (which == VM_FIRST_NAME)
		shape = heap->first_shapes[VM_FIRST_LENGTH];
	if (which == VM_FIRST_PROTOTYPE)
		shape = heap->first_shapes[VM_FIRST_NAME];
	assert(vm_object_of(*object)->shape == shape);

	/* A shape remembered takes the property in one step. */
	shape = heap->first_shapes[which];
	if (shape != NULL) {
		error = vm_object_add_shaped(heap, vm_object_of(*object), shape, vm_slot_at_number(shape, slot), *value);
		if (error != 0)
			return error;
		return 0;
	}

	/* The first time, the property is defined as any other, and its shape remembered. */
	error = vm_property_put_own(heap, object, key, value, attributes);
	if (error != 0)
		return error;
	/* The next function is given this shape, so it is no object's alone (a function takes no layout of its own). */
	assert(!vm_shape_is_own(vm_object_of(*object)->shape));
	heap->first_shapes[which] = vm_object_of(*object)->shape;

	/* Succeeded: the property is there and its shape is remembered. */
	return 0;
}

/*
 * Gives a generator function, a new closure in a slot, its prototype object:
 * the prototype of the generators it makes, which inherits from
 * %GeneratorPrototype% and has no constructor property.
 */
static int
function_add_generator_prototype(
	struct vm_realm *realm,
	const vm_value *function)
{
	struct vm_heap *heap;
	struct vm_object *parent;
	vm_value prototype;
	vm_key key;
	uint32_t flags;
	size_t mark;
	int error;

	/* The prototype is nobody's until the function has it. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &prototype);

	/* The realm's prototype of generators, of the function's kind, where the realm has it. */
	flags = vm_function_of(*function)->code->flags;
	parent = realm->intrinsics[VM_INTRINSIC_GENERATOR_PROTOTYPE];
	if ((flags & VM_CODE_ASYNC) != 0U)
		parent = realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE];
	if (parent == NULL)
		parent = realm->object_prototype;

	/* The object. */
	error = vm_object_new(heap, parent, &prototype);
	if (error != 0)
		goto cleanup;

	/* Publishes the private prototype with the ordinary writable-only descriptor. */
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);
	error = vm_property_put_own(heap, function, key, &prototype, VM_PROPERTY_WRITABLE);

cleanup:
	/* The function has the prototype, or nobody. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the function owns its completed prototype. */
	return 0;
}
