/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Functions: the function cell, native
 * functions, bytecode functions and the closures a script makes with their
 * environments, calling one, and throwing.
 *
 * A function is an object with its realm and what runs when it is called:
 * a native function, or a code unit that the interpreter runs.  A closure
 * also holds the environment of the code that made it, where the variables
 * it shares with that code live.
 */

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many cells an invocation retains without allocating: the realm, the callee, the receiver and a few arguments. */
#define FUNCTION_ROOTS_FIXED	8U

/*
 * Temporary invocation ownership includes direct arguments and collectible
 * realms.  cells is fixed (the invocation's own array, on its C stack) when
 * they fit, else a calloc'd array.
 */
struct function_roots {
	struct vm_heap *heap;
	struct vm_cell **cells;
	size_t count;
	int traced;
	struct vm_cell *fixed[FUNCTION_ROOTS_FIXED];
};

/* One Proxy invocation snapshots revocable edges and owns fresh trap methods and argument lists. */
struct function_proxy_roots {
	struct vm_realm *realm;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value list;
};

/* Trace declarations are required by the cell-type initializers below. */
static void function_trace(struct vm_heap *heap, struct vm_cell *cell);
static void function_env_trace(struct vm_heap *heap, struct vm_cell *cell);
static void function_import_trace(struct vm_heap *heap, struct vm_cell *cell);
static void function_script_source_trace(struct vm_heap *heap, struct vm_cell *cell);

/* The cell type of functions: objects that also hold their realm's objects through the realm's tracer. */
const struct vm_cell_type vm_function_type = {
	"function", function_trace, vm_object_finalize, VM_CELL_LAZY_SWEEP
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

static int function_retain(struct vm_realm *realm, const vm_value *values, unsigned value_count, const vm_value *args, unsigned count, struct function_roots *roots);
static void function_release(struct function_roots *roots);
static void function_roots_trace(struct vm_heap *heap, void *context);
static int function_add_prototype(struct vm_realm *realm, struct vm_function *function);
static int function_add_generator_prototype(struct vm_realm *realm, struct vm_function *function);
static int function_define_first(struct vm_heap *heap, struct vm_object *object, unsigned which, uint32_t slot, vm_value key, vm_value value, uint32_t attributes);
static int function_default_prototype(struct vm_realm *realm, vm_value target, struct vm_object *fallback, struct vm_object **prototype);
static void function_proxy_trace(struct vm_heap *heap, void *context);
static int function_proxy_invoke(struct vm_realm *realm, vm_value callee, vm_value receiver, const vm_value *args, unsigned count, vm_value new_target, int construct, vm_value *result);
static int function_run_native(struct vm_realm *realm, struct vm_function *function, vm_native native, vm_value this_value, const vm_value *args, unsigned count, vm_value new_target, vm_value *result);
static void function_transfer_exception(struct vm_realm *caller, struct vm_realm *callee, int status);

/*
 * Makes a native function with its realm, name and length properties.
 *
 * The configurable properties are neither writable nor enumerable.
 * Returns NULL when allocation or root registration fails.
 */
struct vm_function *
vm_function_create_native(
	struct vm_realm *realm,
	const char *name,
	unsigned length,
	vm_native native)
{
	struct vm_heap *heap;
	struct vm_function *function;
	struct vm_string *text;
	struct vm_cell *roots[3];
	vm_value key;
	unsigned index;
	unsigned registered;
	int error;

	/* Retains a collectible realm before the first allocation and both unpublished cells. */
	heap = realm->heap;
	function = NULL;
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;

	/* Collectible realms need an explicit input edge before the function can own them. */
	if (realm->managed)
		roots[0] = &realm->cell;

	/* The acquisition count owns only slots successfully inserted into the heap registry. */
	registered = 0;
	for (index = 0; index < 3U; index++) {
		error = vm_heap_add_root_fast(heap, &roots[index]);
		if (error != 0)
			goto cleanup;

		/* Cleanup owns this slot only after the heap registry has acquired it. */
		registered++;
	}

	/* Allocates the function before publishing its shape or native state. */
	function = vm_heap_alloc(heap, &vm_function_type, sizeof(*function));
	if (function == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Protects the newborn while initialization may allocate a cold root shape. */
	roots[1] = &function->object.cell;
	function->bound_target = VM_VALUE_UNDEFINED;
	error = vm_object_init(heap, &function->object, realm->function_prototype);
	if (error != 0)
		goto cleanup;

	/* Retains only collectible realms without consulting retired manual owners. */
	function->realm = realm;

	/* The completed function supplies the durable edge only for collectible realms. */
	if (realm->managed)
		function->realm_owner = &realm->cell;

	/* Initializes the native entry point and its ordinary function state. */
	function->native = native;
	function->object.kind = VM_KIND_FUNCTION;
	function->data = VM_VALUE_UNDEFINED;
	function->source = VM_VALUE_UNDEFINED;
	function->scope = VM_VALUE_UNDEFINED;

	/* The length key, then its configurable property. */
	key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);

	/* Records the native argument count without writable or enumerable attributes. */
	error = function_define_first(heap, &function->object, VM_FIRST_LENGTH, 0U, key, vm_value_int32((int32_t)length), VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* Allocates the name before protecting it across subsequent key and shape allocations. */
	text = vm_string_from_utf8(heap, name, strlen(name));
	if (text == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Keeps the private name alive until its completed property owns it. */
	roots[2] = &text->cell;
	key = vm_common_key(heap, VM_COMMON_KEY_NAME);

	/* Publishes the name. */
	error = function_define_first(heap, &function->object, VM_FIRST_NAME, 1U, key, vm_value_cell(text), VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

cleanup:
	/* Releases only registrations acquired by this invocation on every outcome. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(heap, &roots[registered]);
	}

	/* Failed construction publishes no partially initialized result. */
	if (error != 0)
		return NULL;

	/* Succeeded: the complete native function owns its realm and name. */
	return function;
}

/*
 * Makes a bytecode function from a realm and a checked code unit.
 *
 * Its name and length come from the code. Returns NULL on allocation failure.
 */
struct vm_function *
vm_function_create(
	struct vm_realm *realm,
	struct vm_code *code)
{
	struct vm_heap *heap;
	struct vm_function *function;
	struct vm_cell *roots[3];
	vm_value key;
	vm_value name;
	uint32_t length;
	unsigned index;
	unsigned registered;
	int error;

	/* Retains the input code, collectible realm and unpublished function for the whole factory. */
	heap = realm->heap;
	function = NULL;
	roots[0] = &code->cell;
	roots[1] = NULL;
	roots[2] = NULL;

	/* A collectible input realm cannot rely on an unpublished function's future edge. */
	if (realm->managed)
		roots[1] = &realm->cell;

	/* Only completed registry insertions belong to the factory's cleanup path. */
	registered = 0;
	for (index = 0; index < 3U; index++) {
		error = vm_heap_add_root_fast(heap, &roots[index]);
		if (error != 0)
			goto cleanup;

		/* Cleanup owns this slot only after the heap registry has acquired it. */
		registered++;
	}

	/* Allocates a function without borrowing conservative caller retention. */
	function = vm_heap_alloc(heap, &vm_function_type, sizeof(*function));
	if (function == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Protects the partially initialized cell before any shape allocation. */
	roots[2] = &function->object.cell;
	function->bound_target = VM_VALUE_UNDEFINED;
	error = vm_object_init(heap, &function->object, realm->function_prototype);
	if (error != 0)
		goto cleanup;

	/* Retains only collectible realms without consulting retired manual owners. */
	function->realm = realm;

	/* The completed function supplies the durable edge only for collectible realms. */
	if (realm->managed)
		function->realm_owner = &realm->cell;

	/* Initializes the bytecode entry point and its ordinary function state. */
	function->code = code;
	function->object.kind = VM_KIND_FUNCTION;
	function->data = VM_VALUE_UNDEFINED;
	function->source = VM_VALUE_UNDEFINED;
	function->scope = VM_VALUE_UNDEFINED;

	/* Uses the parameter count before a default or rest parameter when the code records it. */
	length = code->parameter_count;

	/* Explicit length metadata excludes parameters after the first default or rest. */
	if ((code->flags & VM_CODE_LENGTH) != 0U)
		length = code->length;
	key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);

	/* Defines the ordinary configurable length. */
	error = function_define_first(heap, &function->object, VM_FIRST_LENGTH, 0U, key, vm_value_int32((int32_t)length), VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* Uses the code-owned name, creating an empty string only when necessary. */
	name = VM_VALUE_EMPTY;
	if (code->name != NULL)
		name = vm_value_cell(code->name);
	if (name == VM_VALUE_EMPTY) {
		code->name = vm_string_from_utf8(heap, "", 0);
		if (code->name == NULL) {
			error = ENOMEM;
			goto cleanup;
		}

		/* The already rooted code now owns the generated name. */
		vm_heap_barrier(heap, &code->cell, code->name);
		name = vm_value_cell(code->name);
	}

	/* The name key, with the protected name published next. */
	key = vm_common_key(heap, VM_COMMON_KEY_NAME);

	/* Completes the bytecode function's name property. */
	error = function_define_first(heap, &function->object, VM_FIRST_NAME, 1U, key, name, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* An empty name is the default one until something defines name again (a call stack then shows the inferred name). */
	if (code->name->length == 0U)
		function->object.flags |= VM_OBJECT_DEFAULT_NAME;

cleanup:
	/* No input or partially initialized function remains pinned after return. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(heap, &roots[registered]);
	}

	/* Failed construction publishes no partially initialized result. */
	if (error != 0)
		return NULL;

	/* Succeeded: the function owns its checked code unit and name. */
	return function;
}

/*
 * Makes a bytecode closure with its realm, code unit and captured environment.
 *
 * The environment may be NULL. Constructible code gives its closure a
 * prototype object. Returns NULL on allocation failure.
 */
struct vm_function *
vm_closure_create(
	struct vm_realm *realm,
	struct vm_code *code,
	struct vm_env *env)
{
	struct vm_heap *heap;
	struct vm_function *function;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int error;

	/* Retains the captured environment while the bytecode factory owns code and realm inputs. */
	heap = realm->heap;
	function = NULL;
	roots[0] = NULL;
	roots[1] = NULL;

	/* A captured environment needs ownership before the inner bytecode factory allocates. */
	if (env != NULL)
		roots[0] = &env->cell;

	/* Only completed environment/output registrations belong to cleanup. */
	registered = 0;
	for (index = 0; index < 2U; index++) {
		error = vm_heap_add_root_fast(heap, &roots[index]);
		if (error != 0)
			goto cleanup;

		/* Cleanup owns this slot only after the heap registry has acquired it. */
		registered++;
	}

	/* Creates the function before allocating any private constructor prototype. */
	function = vm_function_create(realm, code);
	if (function == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Publishes the captured environment under a root retained until all properties are complete. */
	roots[1] = &function->object.cell;
	function->env = env;
	vm_heap_barrier(heap, &function->object.cell, env);

	/* Ordinary constructors own a private prototype; class setup provides its own. */
	if ((code->flags & VM_CODE_CONSTRUCTOR) != 0U && (code->flags & VM_CODE_CLASS) == 0U) {
		error = function_add_prototype(realm, function);
		if (error != 0)
			goto cleanup;
	}

	/* A generator keeps its private prototype and inherits from the realm's generator function prototype. */
	if ((code->flags & VM_CODE_GENERATOR) != 0U) {
		error = function_add_generator_prototype(realm, function);
		if (error != 0)
			goto cleanup;

		/* The completed generator properties permit publishing its intrinsic parent. */
		if ((code->flags & VM_CODE_ASYNC) != 0U) {
			if (realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE] != NULL)
				function->object.prototype = realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE];
		} else if (realm->intrinsics[VM_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE] != NULL) {
			function->object.prototype = realm->intrinsics[VM_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE];
		}
	}

	/* An async function inherits from the realm's async function prototype. */
	if ((code->flags & VM_CODE_ASYNC) != 0U && (code->flags & VM_CODE_GENERATOR) == 0U &&
	    realm->intrinsics[VM_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE] != NULL)
		function->object.prototype = realm->intrinsics[VM_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE];

	/* The prototype chosen above was older than the function's properties. */
	vm_heap_barrier(heap, &function->object.cell, function->object.prototype);

cleanup:
	/* Removes only this factory's successful root registrations. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(heap, &roots[registered]);
	}

	/* Failed construction publishes no partially initialized result. */
	if (error != 0)
		return NULL;

	/* Succeeded: the complete closure owns its code, environment and prototype. */
	return function;
}

/*
 * Makes an environment with a parent and initialized undefined slots.
 *
 * The parent may be NULL. Returns NULL on allocation or size overflow.
 */
struct vm_env *
vm_env_create(
	struct vm_heap *heap,
	struct vm_env *parent,
	uint32_t count)
{
	struct vm_env *env;
	struct vm_cell *root;
	vm_value *slots;
	size_t slot_count;
	size_t capacity;
	size_t size;
	uint32_t index;
	int error;

	/* Rejects a slot count whose complete allocation would overflow the host's size type. */
	slot_count = count;
	capacity = (SIZE_MAX - sizeof(*env)) / sizeof(vm_value);
	if (slot_count > capacity)
		return NULL;

	/* Retains an otherwise unowned parent before the allocation can trigger collection. */
	root = NULL;

	/* A non-null parent is the factory's only allocating input. */
	if (parent != NULL)
		root = &parent->cell;

	/* Acquire parent ownership before requesting the complete child allocation. */
	error = vm_heap_add_root_fast(heap, &root);
	if (error != 0)
		return NULL;

	/* Allocates the header and slots before releasing temporary parent ownership. */
	size = sizeof(*env) + slot_count * sizeof(vm_value);
	env = vm_heap_alloc(heap, &vm_env_type, size);
	if (env == NULL) {
		vm_heap_remove_root_fast(heap, &root);
		return NULL;
	}

	/* The checked child can retain its parent without any intervening allocation. */
	vm_heap_remove_root_fast(heap, &root);

	/* Publishes the parent and slot count without a further allocation. */
	env->parent = parent;
	env->count = count;
	slots = vm_env_slots(env);
	for (index = 0; index < count; index++)
		slots[index] = VM_VALUE_UNDEFINED;

	/* Succeeded: the environment retains its parent and initialized slots. */
	return env;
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
	struct vm_cell *root;
	int status;

	/* A link always names a real slot; retain the target across allocation. */
	if (env == NULL || slot >= env->count)
		return NULL;
	root = &env->cell;
	status = vm_heap_add_root_fast(heap, &root);
	if (status != 0)
		return NULL;
	binding = vm_heap_alloc(heap, &vm_import_binding_type, sizeof(*binding));
	vm_heap_remove_root_fast(heap, &root);
	if (binding == NULL)
		return NULL;
	binding->env = env;
	binding->slot = slot;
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
	object = (struct vm_object *)cell;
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
	object = (struct vm_object *)vm_value_as_cell(value);
	if (object->kind == VM_KIND_PROXY)
		return ((struct vm_proxy *)object)->constructor;

	/* A code unit that can (but not in a function made a method), or a native constructor. */
	function = (struct vm_function *)vm_value_as_cell(value);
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
	vm_value key;
	int deleted;
	int error;

	/* Only an ordinary function of the browser's own code (not a class's constructor) changes. */
	if (function->code == NULL ||
	    (function->code->flags & (VM_CODE_BROWSER | VM_CODE_CONSTRUCTOR | VM_CODE_CLASS)) != (VM_CODE_BROWSER | VM_CODE_CONSTRUCTOR) ||
	    (function->object.reserved & VM_FUNCTION_METHOD) != 0U)
		return 0;

	/* Its prototype property, which a script cannot delete, is made configurable and deleted; only then is it marked, so a failure leaves it as it was to be tried again. */
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);
	error = vm_object_define(heap, &function->object, key, VM_VALUE_UNDEFINED, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return error;
	error = vm_object_delete(heap, &function->object, key, &deleted);
	if (error != 0)
		return error;
	function->object.reserved |= VM_FUNCTION_METHOD;
	return 0;
}

/*
 * Finds a new object's prototype through GetPrototypeFromConstructor.
 *
 * Uses new.target's prototype property or a realm-specific fallback.
 */
int
vm_construct_prototype(
	struct vm_realm *realm,
	vm_value new_target,
	struct vm_object *fallback,
	struct vm_object **prototype)
{
	struct function_roots roots;
	struct vm_property property;
	struct vm_object *target;
	vm_value inputs[2];
	vm_value key;
	vm_value value;
	int is_object;
	int found;
	int status;

	/* An object property of new.target's own, read with no getter, allocates and runs nothing: no roots. */
	key = vm_common_key(realm->heap, VM_COMMON_KEY_PROTOTYPE);
	is_object = vm_value_is_object(new_target);
	if (is_object) {
		target = (struct vm_object *)vm_value_as_cell(new_target);
		if (target->kind != VM_KIND_PROXY && target->native_operations == NULL &&
		    (target->flags & VM_OBJECT_LAZY_SLOTS) == 0U) {
			found = vm_object_get_own_ordinary(target, key, &property);
			if (found && (property.attributes & VM_PROPERTY_ACCESSOR) == 0U &&
			    vm_value_is_object(*property.value)) {
				*prototype = (struct vm_object *)vm_value_as_cell(*property.value);
				return 0;
			}
		}
	}

	/* Direct GetPrototypeFromConstructor callers may have no VM execution frame. */
	inputs[0] = new_target;
	inputs[1] = VM_VALUE_UNDEFINED;
	if (fallback != NULL)
		inputs[1] = vm_value_cell(fallback);
	status = function_retain(realm, inputs, 2, NULL, 0, &roots);
	if (status != 0)
		return status;

	/* The prototype key, while the target and fallback are preserved. */
	*prototype = fallback;

	/* The getter may invoke script, reenter native code or collect the heap. */
	status = vm_get(realm, new_target, key, &value);
	if (status != 0)
		goto cleanup;

	/* Uses an explicit object prototype or the target realm's default intrinsic. */
	is_object = vm_value_is_object(value);
	if (is_object) {
		*prototype = (struct vm_object *)vm_value_as_cell(value);
	} else {
		status = function_default_prototype(realm, new_target, fallback, prototype);
		if (status != 0)
			goto cleanup;
	}

cleanup:
	/* No temporary target, fallback or realm root remains after the lookup. */
	function_release(&roots);
	if (status != 0)
		return status;

	/* Succeeded: the prototype is available before the caller's next allocation. */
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
	struct vm_object *made;
	int status;

	/* The prototype. */
	status = vm_construct_prototype(realm, constructor, realm->object_prototype, &prototype);
	if (status != 0)
		return status;

	/* The object. */
	made = vm_object_create(realm->heap, prototype);
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: the new object. */
	*object = vm_value_cell(made);
	return 0;
}

/*
 * Calls a function with its receiver and arguments and stores its result.
 *
 * Returns 0, VM_THROWN with the realm's exception set, or an errno value.
 */
int
vm_call(
	struct vm_realm *realm,
	vm_value callee,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_function *function;
	struct vm_realm *native_realm;
	struct vm_realm *saved_caller;
	struct vm_object *object;
	struct function_roots roots;
	vm_value inputs[2];
	int callable;
	int status;

	/* Rejects a non-callable value with a TypeError in the caller's realm. */
	*result = VM_VALUE_UNDEFINED;
	callable = vm_value_is_callable(callee);
	if (!callable) {
		/* Error construction may collect an otherwise unowned managed caller realm. */
		status = function_retain(realm, NULL, 0, NULL, 0, &roots);
		if (status != 0)
			return status;

		/* The refusal is the same TypeError a bytecode call of the value throws. */
		status = vm_throw_type_error(realm, "value is not a function");
		goto cleanup;
	}

	/* Retains the direct callee, receiver, arguments and caller realm across reentrant execution. */
	inputs[0] = callee;
	inputs[1] = this_value;
	status = function_retain(realm, inputs, 2, args, count, &roots);
	if (status != 0)
		return status;

	/* An exotic callable uses its own dispatch before any ordinary function fields are inspected. */
	object = (struct vm_object *)vm_value_as_cell(callee);
	if (object->kind == VM_KIND_PROXY) {
		status = function_proxy_invoke(realm, callee, this_value, args, count, VM_VALUE_UNDEFINED, 0, result);
		goto cleanup;
	}

	/* Rejects a class constructor invoked without new. */
	function = (struct vm_function *)vm_value_as_cell(callee);
	if (function->code != NULL &&
	    (function->code->flags & VM_CODE_CLASS) != 0U) {
		status = vm_throw_class_call(realm, function);
		if (status != 0)
			goto cleanup;

		/* Successful refusal still completes through the same ownership cleanup. */
		goto cleanup;
	}

	/* Runs script code in the callee's realm, including suspended functions. */
	if (function->code != NULL) {
		status = vm_interpret(
		    function->realm,
		    function,
		    this_value,
		    args,
		    count,
		    result);
		if (status != 0) {
			function_transfer_exception(realm, function->realm, status);
			goto cleanup;
		}
	} else {
		/* A native-less function cannot be executed. */
		if (function->native == NULL) {
			status = ENOSYS;
			goto cleanup;
		}

		/* Preserves the native caller's callee and construction state. */
		/* Bound forwarding has no execution context of its own; ordinary natives enter their creation realm. */
		native_realm = function->realm;
		if (function->bound_target != VM_VALUE_UNDEFINED)
			native_realm = realm;
		saved_caller = native_realm->caller;
		native_realm->caller = realm;
		status = function_run_native(
		    native_realm,
		    function,
		    function->native,
		    this_value,
		    args,
		    count,
		    VM_VALUE_UNDEFINED,
		    result);
		native_realm->caller = saved_caller;
		if (status != 0) {
			function_transfer_exception(realm, native_realm, status);
			goto cleanup;
		}
	}

cleanup:
	/* Unwinds direct input ownership after any foreign exception has reached its caller. */
	function_release(&roots);
	if (status != 0)
		return status;

	/* Succeeded: the callee's result is available in the caller. */
	return 0;
}

/*
 * Constructs an object with a constructor and new.target from C.
 *
 * Bytecode runs with a new receiver from new.target's prototype; a native
 * makes its own. Returns 0, VM_THROWN or an errno value.
 */
int
vm_construct(
	struct vm_realm *realm,
	vm_value constructor,
	const vm_value *args,
	unsigned count,
	vm_value new_target,
	vm_value *result)
{
	struct vm_function *function;
	struct vm_realm *native_realm;
	struct vm_object *object;
	struct function_roots roots;
	vm_value inputs[2];
	struct vm_object *prototype;
	struct vm_object *made;
	int is_constructor;
	int status;

	/* Rejects a non-constructor in the caller's realm. */
	*result = VM_VALUE_UNDEFINED;
	is_constructor = vm_value_is_constructor(constructor);
	if (!is_constructor) {
		/* Error construction may collect an otherwise unowned managed caller realm. */
		status = function_retain(realm, NULL, 0, NULL, 0, &roots);
		if (status != 0)
			return status;

		/* Preserve the existing TypeError refusal before validating direct arguments. */
		status = vm_throw_type_error(realm, "value is not a constructor");
		if (status != 0)
			goto cleanup;

		/* Successful refusal uses the same temporary realm ownership cleanup. */
		goto cleanup;
	}

	/* Constructor input ownership begins before any prototype getter or receiver allocation. */
	inputs[0] = constructor;
	inputs[1] = new_target;
	status = function_retain(realm, inputs, 2, args, count, &roots);
	if (status != 0)
		return status;

	/* An exotic constructor forwards the original new.target through its own Construct method. */
	object = (struct vm_object *)vm_value_as_cell(constructor);
	if (object->kind == VM_KIND_PROXY) {
		status = function_proxy_invoke(realm, constructor, VM_VALUE_UNDEFINED, args, count, new_target, 1, result);
		goto cleanup;
	}

	/* A native constructor creates its object in its own realm. */
	function = (struct vm_function *)vm_value_as_cell(constructor);
	if (function->code == NULL) {
		/* Bound forwarding has no execution context of its own; ordinary natives enter their creation realm. */
		native_realm = function->realm;
		if (function->bound_target != VM_VALUE_UNDEFINED)
			native_realm = realm;
		status = function_run_native(
		    native_realm,
		    function,
		    function->construct,
		    VM_VALUE_UNDEFINED,
		    args,
		    count,
		    new_target,
		    result);
		if (status != 0) {
			function_transfer_exception(realm, native_realm, status);
			goto cleanup;
		}
	} else if ((function->code->flags & VM_CODE_DERIVED) != 0U) {
		/* A derived constructor's super call supplies this. */
		status = vm_interpret_construct(
		    function->realm,
		    function,
		    VM_VALUE_EMPTY,
		    args,
		    count,
		    new_target,
		    result);
		if (status != 0) {
			function_transfer_exception(realm, function->realm, status);
			goto cleanup;
		}
	} else {
		/* Ordinary construction resolves new.target before entering the callee's execution context. */
		status = vm_construct_prototype(
		    realm,
		    new_target,
		    realm->object_prototype,
		    &prototype);
		if (status != 0)
			goto cleanup;

		/* Makes the ordinary constructor's receiver in the shared heap. */
		made = vm_object_create(function->realm->heap, prototype);
		if (made == NULL) {
			status = ENOMEM;
			goto cleanup;
		}

		/* Runs the constructor without losing its realm or new.target. */
		status = vm_interpret_construct(
		    function->realm,
		    function,
		    vm_value_cell(made),
		    args,
		    count,
		    new_target,
		    result);
		if (status != 0) {
			function_transfer_exception(realm, function->realm, status);
			goto cleanup;
		}
	}

cleanup:
	/* Releases direct constructor inputs only after execution and exception transfer finish. */
	function_release(&roots);
	if (status != 0)
		return status;

	/* Succeeded: the constructor's object is available to the caller. */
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
	if (realm->throw_value != exception)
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
	if (realm->throw_value != exception)
		return "";
	return realm->throw_stack;
}

/*
 * Makes the metadata of a script (see struct vm_script_source): its URL and
 * the base URL of its import() calls (each NULL when not known) and
 * VM_SOURCE_* flags.  Returns NULL without memory.
 */
struct vm_script_source *
vm_script_source_create(
	struct vm_heap *heap,
	struct vm_string *url,
	struct vm_string *base,
	uint32_t flags)
{
	struct vm_script_source *source;
	struct vm_cell *roots[2];
	unsigned registered;
	unsigned index;

	/* The strings stay reachable while the cell is allocated, which may collect. */
	roots[0] = NULL;
	roots[1] = NULL;
	if (url != NULL)
		roots[0] = &url->cell;
	if (base != NULL)
		roots[1] = &base->cell;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		if (vm_heap_add_root_fast(heap, &roots[index]) != 0)
			break;
		registered++;
	}
	source = NULL;
	if (registered == 2U)
		source = vm_heap_alloc(heap, &vm_script_source_type, sizeof(*source));
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(heap, &roots[registered]);
	}
	if (source == NULL)
		return NULL;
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
	source->origin_source = origin;
	source->origin_line = line;
	source->origin_column = column;
	if (name != NULL)
		vm_heap_barrier(heap, &source->cell, &name->cell);
	vm_heap_barrier_value(heap, &source->cell, origin);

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
 * name): the name data property it has or inherits, when that is a string
 * (NULL when the string is empty, unless it is the empty name the function
 * was made with); else the name its code was given, or, when that is
 * empty, the name inferred from what the function was assigned to; NULL
 * when it has none.  Nothing is run: a getter is not called, and nothing is
 * allocated.
 */
struct vm_string *
vm_function_debug_name(
	struct vm_heap *heap,
	struct vm_function *function)
{
	struct vm_property property;
	struct vm_object *holder;
	struct vm_string *name;
	vm_value key;
	unsigned depth;
	int found;
	int is_string;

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
			name = (struct vm_string *)vm_value_as_cell(*property.value);
			if (name->length != 0U)
				return name;

			/* An empty name that was defined is the name; the default one says nothing (V8 skips its accessor). */
			if (holder != &function->object || (function->object.flags & VM_OBJECT_DEFAULT_NAME) == 0U)
				return NULL;
			break;
		}
		holder = holder->prototype;
		depth++;
	}

	/* Else the name the code was given. */
	if (function->code == NULL)
		return NULL;
	if (function->code->name != NULL && function->code->name->length != 0U)
		return function->code->name;

	/* Else the name inferred from what it was assigned to. */
	if (function->code->inferred_name != NULL && function->code->inferred_name->length != 0U)
		return function->code->inferred_name;
	return NULL;
}

/* Owns direct invocation values without depending on conservative C-stack scanning. */
static int
function_retain(
	struct vm_realm *realm,
	const vm_value *values,
	unsigned value_count,
	const vm_value *args,
	unsigned count,
	struct function_roots *roots)
{
	vm_value value;
	size_t total;
	size_t capacity;
	size_t index;
	int is_cell;
	int status;

	/* Initializes resumable cleanup before validating or allocating the temporary slot array. */
	roots->heap = realm->heap;
	roots->cells = NULL;
	roots->count = 0;
	roots->traced = 0;

	/* Nonempty direct argument lists must have actual storage to snapshot into roots. */
	if (count != 0 && args == NULL)
		return EINVAL;

	/* Bounds the complete realm, fixed-input and argument root array on this host. */
	capacity = SIZE_MAX / sizeof(*roots->cells);
	total = value_count;
	if (total >= capacity)
		return ENOMEM;
	total++;

	/* The remaining root-array capacity must hold every direct argument. */
	if ((size_t)count > capacity - total)
		return ENOMEM;
	total += count;

	/* A few cells fit the invocation's own array; more take an allocation. */
	if (total <= FUNCTION_ROOTS_FIXED) {
		memset(roots->fixed, 0, sizeof(roots->fixed));
		roots->cells = roots->fixed;
	} else {
		roots->cells = calloc(total, sizeof(*roots->cells));
		if (roots->cells == NULL)
			return ENOMEM;
	}

	/* Manual realms have their permanent tracer; collectible realms require an invocation edge. */
	if (realm->managed)
		roots->cells[0] = &realm->cell;

	/* Snapshot fixed values and arguments before registration can fail partway. */
	for (index = 1; index < total; index++) {
		if (index <= value_count) {
			value = values[index - 1];
		} else {
			value = args[index - value_count - 1];
		}

		/* Only actual cells enter the collector's pointer-root registry. */
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			roots->cells[index] = vm_value_as_cell(value);
	}

	/*
	 * The cells are marked by value, never moved: the caller's argument
	 * list (which may be C memory) still holds them.  Registration uses
	 * ordinary C allocation, so no VM participant can collect during
	 * acquisition.
	 */
	roots->count = total;
	status = vm_heap_add_tracer_fast(roots->heap, function_roots_trace, roots);
	if (status != 0) {
		function_release(roots);
		return status;
	}
	roots->traced = 1;

	/* Succeeded: all direct cell inputs and the collectible realm have invocation ownership. */
	return 0;
}

/* Marks the cells an invocation retains, by value (pinned where they are). */
static void
function_roots_trace(
	struct vm_heap *heap,
	void *context)
{
	struct function_roots *roots;
	size_t index;

	roots = context;
	for (index = 0; index < roots->count; index++)
		vm_heap_mark(heap, roots->cells[index]);
}

/* Releases only roots acquired by the matching invocation's successful registrations. */
static void
function_release(
	struct function_roots *roots)
{
	/* Remove the tracer before releasing the C storage it reads. */
	if (roots->traced) {
		vm_heap_remove_tracer_fast(roots->heap, function_roots_trace, roots);
		roots->traced = 0;
	}

	/* Root storage is no longer referenced by the collector registry (the fixed array is the invocation's own). */
	if (roots->cells != roots->fixed)
		free(roots->cells);
	roots->cells = NULL;

	/* Succeeded: invocation ownership no longer keeps any VM cell alive. */
	return;
}

/* Retain snapshotted protocol participants and unpublished callback inputs across reentrant code. */
static void
function_proxy_trace(
	struct vm_heap *heap,
	void *context)
{
	struct function_proxy_roots *roots;

	/* Only initialized tagged fields and a collectible caller realm enter this native ownership frame. */
	roots = context;
	if (roots->realm->managed)
		vm_heap_mark(heap, &roots->realm->cell);
	vm_heap_mark_value(heap, roots->target);
	vm_heap_mark_value(heap, roots->handler);
	vm_heap_mark_value(heap, roots->method);
	vm_heap_mark_value(heap, roots->list);

	/* Succeeded: every initialized invocation snapshot contributes its collector edge. */
	return;
}

/* Invoke Proxy Call or Construct using actual traps and the original argument and new.target values. */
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
	struct function_proxy_roots roots;
	struct vm_proxy *proxy;
	struct vm_object *object;
	struct vm_object *list;
	vm_value key;
	vm_value index_key;
	const char *method_name;
	vm_value trap_args[3];
	unsigned index;
	int is_object;
	int status;

	/* The outer dispatcher owns direct arguments while this frame owns revocable snapshots and fresh VM results. */
	roots.realm = realm;
	roots.target = callee;
	roots.handler = VM_VALUE_UNDEFINED;
	roots.method = VM_VALUE_UNDEFINED;
	roots.list = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, function_proxy_trace, &roots);
	if (status != 0)
		return status;

	/* A missing trap can follow nested immutable Proxy targets without consuming another C recursion frame. */
	for (;;) {
		proxy = (struct vm_proxy *)vm_value_as_cell(roots.target);
		if (proxy->handler == VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "Cannot invoke a revoked Proxy");
			goto cleanup;
		}

		/* Snapshot both original edges before GetMethod can revoke the record or collect its previous target. */
		roots.handler = proxy->handler;
		roots.target = proxy->target;
		method_name = "apply";
		if (construct)
			method_name = "construct";
		key = vm_key_from_ascii(realm->heap, method_name);
		if (key == VM_VALUE_EMPTY) {
			status = ENOMEM;
			goto cleanup;
		}

		/* A nullish method falls back; every other value must be callable before any argument Array is allocated. */
		status = vm_get_method(realm, roots.handler, key, &roots.method);
		if (status != 0)
			goto cleanup;
		if (roots.method == VM_VALUE_UNDEFINED) {
			object = (struct vm_object *)vm_value_as_cell(roots.target);
			if (object->kind == VM_KIND_PROXY)
				continue;

			/* Forward exactly the original receiver or new.target to the final target operation. */
			if (construct) {
				status = vm_construct(realm, roots.target, args, count, new_target, result);
			} else {
				status = vm_call(realm, roots.target, receiver, args, count, result);
			}

			/* Retire the fallback snapshot through the common cleanup path. */
			goto cleanup;
		}

		/* A real trap receives a newly allocated dense Array owned before the first element definition. */
		list = vm_array_create(realm->heap, realm->array_prototype);
		if (list == NULL) {
			status = ENOMEM;
			goto cleanup;
		}

		/* Publish ownership of the fresh Array before defining its elements. */
		roots.list = vm_value_cell(list);

		/* Own default data properties cannot invoke inherited Array prototype setters. */
		for (index = 0; index < count; index++) {
			index_key = vm_value_int32((int32_t)index);
			status = vm_object_define(realm->heap, list, index_key, args[index], VM_PROPERTY_DEFAULT);
			if (status != 0)
				goto cleanup;
		}

		/* Apply and Construct share handler this but have distinct specified argument positions. */
		trap_args[0] = roots.target;
		if (construct) {
			trap_args[1] = roots.list;
			trap_args[2] = new_target;
		} else {
			trap_args[1] = receiver;
			trap_args[2] = roots.list;
		}

		/* Invoke the selected trap with its specified handler receiver and three arguments. */
		status = vm_call(realm, roots.method, roots.handler, trap_args, 3, result);
		if (status != 0)
			goto cleanup;
		if (construct) {
			is_object = vm_value_is_object(*result);
			if (!is_object) {
				/* An unused primitive result need not survive the TypeError allocation. */
				*result = VM_VALUE_UNDEFINED;
				status = vm_throw_type_error(realm, "Proxy construct trap must return an object");
				goto cleanup;
			}
		}

		/* A successful trap result needs no later allocation before returning to the original caller. */
		goto cleanup;
	}

	/* Retire snapshots only after target or trap execution and all refusal reporting have finished. */
cleanup:
	vm_heap_remove_tracer_fast(realm->heap, function_proxy_trace, &roots);
	if (status != 0)
		return status;

	/* Succeeded: the original caller receives the complete Call or Construct result. */
	return 0;
}

/* Resolves a default intrinsic in a direct function target's own realm. */
static int
function_default_prototype(
	struct vm_realm *realm,
	vm_value target,
	struct vm_object *fallback,
	struct vm_object **prototype)
{
	struct vm_cell *cell;
	struct vm_object *object;
	struct vm_proxy *proxy;
	struct vm_function *function;
	struct vm_realm *target_realm;
	unsigned index;
	int callable;
	int status;

	/* Host-provided nonfunctions retain the explicit default chosen by their caller. */
	*prototype = fallback;
	callable = vm_value_is_callable(target);
	if (!callable)
		return 0;

	/* GetFunctionRealm follows immutable Proxy and bound targets without interpreting JS private data. */
	for (;;) {
		cell = vm_value_as_cell(target);
		object = (struct vm_object *)cell;
		if (object->kind == VM_KIND_PROXY) {
			proxy = (struct vm_proxy *)object;
			if (proxy->handler == VM_VALUE_NULL) {
				status = vm_throw_type_error(realm, "Cannot obtain realm of a revoked Proxy");
				if (status != 0)
					return status;

				/* Succeeded: the VM accepted the revocation exception report. */
				return 0;
			}

			/* The target chain cannot change through user-visible assignments. */
			target = proxy->target;
			continue;
		}

		/* Every remaining callable belongs to the actual ordinary function cell layout. */
		function = (struct vm_function *)cell;
		if (function->bound_target != VM_VALUE_UNDEFINED) {
			target = function->bound_target;
			continue;
		}

		break;
	}

	/* The common same-realm case requires no intrinsic translation. */
	target_realm = function->realm;
	if (target_realm == realm)
		return 0;

	/* Translate foundational prototypes stored outside the intrinsic registry. */
	if (fallback == realm->object_prototype) {
		*prototype = target_realm->object_prototype;
		return 0;
	}

	/* A function default retains the target realm's Function.prototype identity. */
	if (fallback == realm->function_prototype) {
		*prototype = target_realm->function_prototype;
		return 0;
	}

	/* An array default retains the target realm's Array.prototype identity. */
	if (fallback == realm->array_prototype) {
		*prototype = target_realm->array_prototype;
		return 0;
	}

	/* Each registered default intrinsic retains its logical identity in the target realm. */
	for (index = 0; index < VM_INTRINSICS; index++) {
		if (realm->intrinsics[index] == NULL)
			continue;
		if (fallback == realm->intrinsics[index]) {
			*prototype = target_realm->intrinsics[index];
			return 0;
		}
	}

	/* Succeeded: a host-specific fallback remains the explicitly supplied object. */
	return 0;
}

/*
 * What a running native invocation keeps by value: the callee and new.target
 * it set aside, its arguments and its result.  The arguments may be registers
 * of the calling frame, slots the collector may move a cell out of, while a
 * native may have copied them into C memory that no scan sees
 * (Function.prototype.bind copies them into a calloc'd list before it
 * allocates); marking them by value keeps every argument where it is until the
 * native returns.
 *
 * A native may make its result in the slot it is given and let what runs
 * meanwhile collect.  The slot is its caller's, and may be where nothing else
 * looks (an element of a list in C memory that is not counted yet): what is
 * in it is kept from here, by value, for as long as the native runs.
 */
struct function_invocation {
	vm_value saved[2];
	const vm_value *args;
	unsigned count;
	const vm_value *result;
};

/* Marks, by value (pinned where they are), what a running native invocation keeps. */
static void
function_invocation_trace(
	struct vm_heap *heap,
	void *context)
{
	const struct function_invocation *invocation;
	unsigned index;

	invocation = context;
	vm_heap_mark_value(heap, invocation->saved[0]);
	vm_heap_mark_value(heap, invocation->saved[1]);
	for (index = 0; index < invocation->count; index++)
		vm_heap_mark_value(heap, invocation->args[index]);
	if (invocation->result != NULL)
		vm_heap_mark_value(heap, *invocation->result);
}

/* Runs a native in its selected execution realm while retaining scoped callee/new.target state. */
static int
function_run_native(
	struct vm_realm *realm,
	struct vm_function *function,
	vm_native native,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value new_target,
	vm_value *result)
{
	struct vm_native_frame frame;
	struct function_invocation invocation;
	uint64_t queued;
	size_t mark;
	int status;

	/* A native nested too deep for the C stack is a stack overflow for the script. */
	status = vm_stack_check(realm);
	if (status != 0)
		return status;

	/* The native's frame, above the bytecode frame that runs now, for a call stack captured while it runs. */
	frame.outer = realm->natives;
	frame.function = function;
	frame.this_value = this_value;
	frame.run = realm->running;
	frame.base = 0;
	frame.flags = new_target != VM_VALUE_UNDEFINED ? VM_FRAME_CONSTRUCT : 0U;
	if (realm->running != NULL)
		frame.base = vm_running_base(realm);

	/* Retains suspended callee and new.target edges before temporarily replacing them, and pins the arguments and the result, none yet. */
	*result = VM_VALUE_UNDEFINED;
	invocation.saved[0] = realm->callee;
	invocation.saved[1] = realm->new_target;
	invocation.args = args;
	invocation.count = count;
	invocation.result = result;
	queued = realm->heap->reactions_queued;
	status = vm_heap_add_tracer_fast(realm->heap, function_invocation_trace, &invocation);
	if (status != 0)
		return status;

	/* The pins of the native's callers, which are all there are when it returns. */
	mark = vm_pin_enter(realm->heap);

	/*
	 * The function stays alive, and with it its realm (realm_owner), through
	 * the copy in frame.function on the C stack, which the scan pins, as the
	 * receiver in frame.this_value is; vm_call's roots hold them too when it
	 * is the caller.
	 */
	realm->callee = vm_value_cell(function);
	realm->new_target = new_target;
	realm->natives = &frame;
	realm->heap->native_depth++;
	status = native(realm, this_value, args, count, result);

	/* The native took off its own pins at most: with fewer left than it was given, a caller's value was in no slot meanwhile. */
	if (realm->heap->head.pin_count != mark) {
		assert(realm->heap->head.pin_count > mark);
		realm->heap->head.pin_count = mark;
	}
	realm->heap->native_depth--;
	realm->natives = frame.outer;
	if (status != 0) {
		/* What a failed native left in the slot is no result. */
		invocation.result = NULL;
		realm->callee = invocation.saved[0];
		realm->new_target = invocation.saved[1];
		if (realm->heap->reactions_queued != queued && realm->heap->reactions != NULL)
			(void)realm->heap->reactions(realm, realm->heap->reactions_context, 1);
		goto cleanup;
	}

	/* Lets the suspended outer native observe its original invocation again. */
	realm->callee = invocation.saved[0];
	realm->new_target = invocation.saved[1];
	if (realm->heap->reactions_queued != queued && realm->heap->reactions != NULL)
		status = realm->heap->reactions(realm, realm->heap->reactions_context, 0);

cleanup:
	/* Suspended state returns to the realm before temporary roots are released. */
	vm_heap_remove_tracer_fast(realm->heap, function_invocation_trace, &invocation);
	if (status != 0)
		return status;

	/* Succeeded: the native produced its result with the outer state intact. */
	return 0;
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
	struct vm_heap *heap;
	size_t mark;
	int status;

	/* The receiver, below the native's own pins. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &this_value);

	/* The native itself, which took off its own pins at most: without the receiver's, the receiver was in no slot meanwhile. */
	status = native(realm, this_value, args, count, result);
	assert(heap->head.pin_count > mark);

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
 * the realm's VM stack, which the collector visits while the native runs, so
 * the call takes none of vm_call's invocation roots (which copy values that
 * may be anywhere in C memory).  function_run_native still pins the
 * arguments by value, for a native that copies them into C memory before it
 * allocates; the function and the receiver are pinned through its native
 * frame on the C stack.  Returns 0, VM_THROWN with the realm's exception
 * set, or an errno value.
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
	struct vm_realm *saved_caller;
	int status;

	/* A native-less function cannot be executed. */
	*result = VM_VALUE_UNDEFINED;
	if (function->native == NULL)
		return ENOSYS;

	/* The native runs in the caller's realm, which is its own, and is told who called it. */
	saved_caller = realm->caller;
	realm->caller = realm;
	status = function_run_native(realm, function, function->native, this_value, args, count, VM_VALUE_UNDEFINED, result);
	realm->caller = saved_caller;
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
	*result = VM_VALUE_UNDEFINED;
	return function_run_native(realm, function, function->construct, VM_VALUE_UNDEFINED, args, count, new_target, result);
}

/* Marks a function's environment, code, data and collectible child realm. */
static void
function_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_function *function;

	/* The object's shape, prototype, slots and elements. */
	vm_object_trace(heap, cell);

	/* The code unit it runs, the environment it runs in, and its data. */
	function = (struct vm_function *)cell;
	vm_heap_mark(heap, function->realm_owner);
	if (function->code != NULL)
		vm_heap_mark(heap, (struct vm_cell *)function->code);
	if (function->env != NULL)
		VM_HEAP_VISIT_FIELD(heap, function->env);
	vm_heap_visit_value(heap, &function->data);

	/* BoundTargetFunction is a VM-owned immutable slot used independently of native call data. */
	vm_heap_visit_value(heap, &function->bound_target);

	/* The embedding owns source interpretation; functions only retain its managed value. */
	vm_heap_visit_value(heap, &function->source);
	vm_heap_visit_value(heap, &function->scope);

	/* Succeeded: the function's owned graph was marked. */
	return;
}

/* Marks the URLs a source metadata cell holds. */
static void
function_script_source_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_script_source *source;

	/* The URLs are the only cells it refers to; it holds no Document and no realm. */
	source = (struct vm_script_source *)cell;
	if (source->url != NULL)
		VM_HEAP_VISIT_FIELD(heap, source->url);
	if (source->base != NULL)
		VM_HEAP_VISIT_FIELD(heap, source->base);

	/* Where code made at run time was made: the maker's name and its script's metadata. */
	if (source->origin_name != NULL)
		VM_HEAP_VISIT_FIELD(heap, source->origin_name);
	vm_heap_visit_value(heap, &source->origin_source);

	/* Succeeded: the URL is kept. */
	return;
}

/* Marks what an environment refers to: its parent and the values in its slots. */
static void
function_env_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_env *env;
	vm_value *slots;
	uint32_t index;

	/* The parent. */
	env = (struct vm_env *)cell;
	if (env->parent != NULL)
		VM_HEAP_VISIT_FIELD(heap, env->parent);

	/* Each slot's value. */
	slots = vm_env_slots(env);
	for (index = 0; index < env->count; index++)
		vm_heap_visit_value(heap, &slots[index]);

	/* Succeeded: the parent and initialized environment slots were marked. */
	return;
}

/* Marks an import's target environment; its slot is traced by that environment. */
static void
function_import_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_import_binding *binding;

	binding = (struct vm_import_binding *)cell;
	if (binding->env != NULL)
		VM_HEAP_VISIT_FIELD(heap, binding->env);
}

/* Gives a constructor its prototype object, whose constructor property points back. */
static int
function_add_prototype(
	struct vm_realm *realm,
	struct vm_function *function)
{
	struct vm_heap *heap;
	struct vm_object *parent;
	struct vm_object *prototype;
	struct vm_cell *root;
	vm_value key;
	int error;

	/* The closure factory owns its function while this helper protects the unpublished prototype. */
	heap = realm->heap;
	root = NULL;
	error = vm_heap_add_root_fast(heap, &root);
	if (error != 0)
		return error;

	/* Chooses the realm's ordinary prototype before allocating the private child. */
	parent = realm->object_prototype;
	prototype = vm_object_create(heap, parent);
	if (prototype == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* The completed object remains protected until the function owns its property. */
	root = &prototype->cell;
	key = vm_common_key(heap, VM_COMMON_KEY_CONSTRUCTOR);

	/* Defines the reciprocal writable and configurable constructor property. */
	error = function_define_first(heap, prototype, VM_FIRST_CONSTRUCTOR, 0U, key, vm_value_cell(function), VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;

	/* The prototype key, to link the private prototype to its function. */
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);

	/* Publishes the private prototype with the ordinary writable-only descriptor. */
	error = function_define_first(heap, &function->object, VM_FIRST_PROTOTYPE, 2U, key, vm_value_cell(prototype), VM_PROPERTY_WRITABLE);
	if (error != 0)
		goto cleanup;

cleanup:
	/* Releases the temporary prototype root on both failure and successful publication. */
	vm_heap_remove_root_fast(heap, &root);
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
	struct vm_object *object,
	unsigned which,
	uint32_t slot,
	vm_value key,
	vm_value value,
	uint32_t attributes)
{
	struct vm_shape *shape;
	int error;

	/* The shape the object must have now: the root for a first property, else the one before it. */
	shape = heap->root_shape;
	if (which == VM_FIRST_NAME)
		shape = heap->first_shapes[VM_FIRST_LENGTH];
	if (which == VM_FIRST_PROTOTYPE)
		shape = heap->first_shapes[VM_FIRST_NAME];
	assert(object->shape == shape);

	/* A shape remembered takes the property in one step. */
	shape = heap->first_shapes[which];
	if (shape != NULL) {
		error = vm_object_add_shaped(heap, object, shape, slot, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* The first time, the property is defined as any other, and its shape remembered. */
	error = vm_object_define(heap, object, key, value, attributes);
	if (error != 0)
		return error;
	heap->first_shapes[which] = object->shape;

	/* Succeeded: the property is there and its shape is remembered. */
	return 0;
}

/*
 * Gives a generator function its prototype object: the prototype of the
 * generators it makes, which inherits from %GeneratorPrototype% and has no
 * constructor property.
 */
static int
function_add_generator_prototype(
	struct vm_realm *realm,
	struct vm_function *function)
{
	struct vm_heap *heap;
	struct vm_object *parent;
	struct vm_object *prototype;
	struct vm_cell *root;
	vm_value key;
	int error;

	/* The closure factory owns its function while this helper protects the unpublished prototype. */
	heap = realm->heap;
	root = NULL;
	error = vm_heap_add_root_fast(heap, &root);
	if (error != 0)
		return error;

	/* Chooses the realm's ordinary prototype before allocating the private child. */
	parent = realm->object_prototype;
	if ((function->code->flags & VM_CODE_ASYNC) != 0U) {
		if (realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE] != NULL)
			parent = realm->intrinsics[VM_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE];
	} else if (realm->intrinsics[VM_INTRINSIC_GENERATOR_PROTOTYPE] != NULL) {
		parent = realm->intrinsics[VM_INTRINSIC_GENERATOR_PROTOTYPE];
	}
	prototype = vm_object_create(heap, parent);
	if (prototype == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* The completed object remains protected until the function owns its property. */
	root = &prototype->cell;
	key = vm_common_key(heap, VM_COMMON_KEY_PROTOTYPE);

	/* Publishes the private prototype with the ordinary writable-only descriptor. */
	error = vm_object_define(heap, &function->object, key, vm_value_cell(prototype), VM_PROPERTY_WRITABLE);
	if (error != 0)
		goto cleanup;

cleanup:
	/* Releases the temporary prototype root on both failure and successful publication. */
	vm_heap_remove_root_fast(heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the function owns its completed prototype. */
	return 0;
}
