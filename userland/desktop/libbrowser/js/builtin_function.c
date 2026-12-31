/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Function: the constructor (a function made from source text in the
 * global scope) and Function.prototype's call, apply, bind and toString;
 * and the same constructor for the other kinds of functions, which only
 * those functions' prototypes lead to (GeneratorFunction, AsyncFunction
 * and AsyncGeneratorFunction).
 *
 * A bound function is a native function whose data is an internal array:
 * its target, the bound this and the bound arguments.  toString gives a
 * script function's source text, and native code for every other function.
 */

#include "js/builtin.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The slots of a bound function's data array before its bound arguments. */
#define FUNCTION_BOUND_TARGET	0U
#define FUNCTION_BOUND_THIS	1U
#define FUNCTION_BOUND_ARGS	2U

/* The kinds of functions made from source text (a constructor's data is its kind): the names, the starts of their sources and what they inherit from. */
static const char *const function_kind_names[] = { "Function", "GeneratorFunction", "AsyncFunction", "AsyncGeneratorFunction" };
static const char *const function_kind_starts[] = { "(function", "(function*", "(async function", "(async function*" };
static const unsigned function_kind_prototypes[] = { 0, VM_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE, VM_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE, VM_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE };

static int function_source_text(struct vm_realm *realm, const struct vm_code *code, vm_value *result);
static int function_has_instance(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_call_constructor(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_code_string(struct vm_realm *realm, vm_value value, vm_value *string, int *trusted);
static int function_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_apply(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_bind(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_bound_data(struct vm_realm *realm, vm_value target, const vm_value *args, unsigned count, vm_value *array);
static int function_to_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_bound_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_bound_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_bound_arguments(struct vm_function *bound, const vm_value *args, unsigned count, vm_value **all, unsigned *all_count);
static int function_bound_name(struct vm_realm *realm, vm_value target, vm_value *name);
static int function_append_text(struct wb_units *units, const char *text);
static int function_params_are_simple(const uint16_t *units, size_t length);
static int function_validate_expression(struct vm_realm *realm, const uint16_t *units, size_t length);

static int function_bound_length(struct vm_realm *realm, vm_value target, unsigned bound_count, vm_value *length);

/*
 * Installs Function and Function.prototype's methods.
 */
int
js_builtin_install_function(
	struct vm_realm *realm)
{
	vm_value constructor;
	vm_value has_instance;
	vm_value other;
	vm_value prototype;
	vm_value other_prototype;
	vm_value accessor;
	struct vm_cell *temporary;
	vm_value thrower;
	int kind;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &accessor);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &has_instance);
	vm_pin_local(realm->heap, &other);
	vm_pin_local(realm->heap, &other_prototype);
	vm_pin_local(realm->heap, &prototype);

	/* The constructor over the realm's Function.prototype (called or constructed alike). */
	prototype = vm_value_cell(realm->function_prototype);
	error = js_builtin_constructor(realm, "Function", 1, function_call_constructor, function_call_constructor, vm_object_of(prototype), &made);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	constructor = vm_value_cell(made);
	vm_function_of(constructor)->data = vm_value_int32(0);

	/* The prototype's methods. */
	error = js_builtin_method(realm, vm_object_of(prototype), "apply", 2, function_apply);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_method(realm, vm_object_of(prototype), "bind", 1, function_bind);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_method(realm, vm_object_of(prototype), "call", 1, function_call);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = js_builtin_method(realm, vm_object_of(prototype), "toString", 0, function_to_string);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Retain unpublished method and accessor cells before their property keys allocate. */
	temporary = NULL;
	error = vm_heap_add_root(realm->heap, &temporary);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Symbol.hasInstance (neither writable, enumerable nor configurable), which instanceof recognizes. */
	error = js_builtin_function(realm, "[Symbol.hasInstance]", 1, function_has_instance, NULL, &made);
	if (error != 0)
		goto cleanup;
	has_instance = vm_value_cell(made);
	temporary = vm_value_as_cell(has_instance);
	error = js_builtin_symbol_value(realm, vm_object_of(prototype), VM_SYMBOL_HAS_INSTANCE, has_instance, 0);
	if (error != 0)
		goto cleanup;
	realm->intrinsics[VM_INTRINSIC_HAS_INSTANCE] = vm_object_of(has_instance);
	temporary = NULL;

	/* caller and arguments: accessors that throw (AddRestrictedFunctionProperties). */
	thrower = vm_value_cell(realm->intrinsics[VM_INTRINSIC_THROW_TYPE_ERROR]);
	accessor = vm_value_cell(vm_accessor_create(realm->heap, thrower, thrower));
	if (accessor == VM_VALUE_EMPTY) {
		error = ENOMEM;
		goto cleanup;
	}

	/* The first property definition can allocate before publishing the accessor. */
	temporary = vm_value_as_cell(accessor);
	error = js_builtin_value(realm, vm_object_of(prototype), "caller", accessor, VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		goto cleanup;
	error = js_builtin_value(realm, vm_object_of(prototype), "arguments", accessor, VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);

	/* The other kinds' prototypes, and their constructors, which inherit from Function and are not globals. */
	for (kind = 1; error == 0 && kind < 4; kind++) {
		other_prototype = vm_value_cell(vm_object_create(realm->heap, vm_object_of(prototype)));
		if (other_prototype == VM_VALUE_EMPTY) {
			error = ENOMEM;
			goto cleanup;
		}
		realm->intrinsics[function_kind_prototypes[kind]] = vm_object_of(other_prototype);
		error = js_builtin_function(realm, function_kind_names[kind], 1, function_call_constructor, function_call_constructor, &made);
		if (error != 0)
			goto cleanup;
		other = vm_value_cell(made);
		temporary = vm_value_as_cell(other);
		vm_function_of(other)->data = vm_value_int32(kind);
		vm_object_put_prototype(realm->heap, &vm_function_now(vm_function_of(other))->object, vm_object_of(constructor));
		error = js_builtin_value(realm, vm_object_of(other), "prototype", other_prototype, 0);
		if (error == 0)
			error = js_builtin_value(realm, vm_object_of(other_prototype), "constructor", other, VM_PROPERTY_CONFIGURABLE);
	}

cleanup:
	/* Publication has transferred ownership, or an error ends this attempt. */
	vm_heap_remove_root(realm->heap, &temporary);

	/* Report a failed installation without claiming all methods exist. */
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: Function is installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Function(p1, ..., pn, body): a function of the constructor's kind made from the parameters and the body, in the global scope. */
static int
function_call_constructor(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_heap *heap;
	struct wb_units source;
	struct wb_units param_check;
	struct wb_units display;
	struct vm_function *callee;
	struct vm_function *made;
	struct vm_object *fallback;
	struct vm_object *prototype;
	struct vm_string *text;
	struct vm_string *display_text;
	struct vm_string *anon_name;
	vm_value new_target;
	vm_value part_val;
	vm_value text_val;
	vm_value made_val;
	vm_value display_val;
	vm_value name_val;
	vm_value name_key;
	size_t mark;
	size_t part_length;
	size_t params_start;
	size_t params_end;
	size_t body_start;
	unsigned index;
	int kind;
	int simple_params;
	int trusted;
	unsigned how;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Captures the constructor kind and new.target before any argument conversion or script runs. */
	heap = realm->heap;
	callee = js_builtin_callee(realm);
	kind = vm_value_as_int32(callee->data);
	new_target = realm->new_target;
	if (new_target == VM_VALUE_UNDEFINED)
		new_target = vm_value_cell(callee);

	/* Pins every heap value that must survive argument conversion, evaluation, and prototype lookup. */
	wb_units_init(&source);
	wb_units_init(&param_check);
	wb_units_init(&display);
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &new_target);
	vm_pin_local(heap, &part_val);
	vm_pin_local(heap, &text_val);
	vm_pin_local(heap, &made_val);
	vm_pin_local(heap, &display_val);
	vm_pin_local(heap, &name_val);

	/* Every part must stand for code by itself, and there must be one, for the host to take the whole as trusted. */
	trusted = 0;
	if (count > 0)
		trusted = 1;

	/* Builds an anonymous function expression without an inner name binding: (function (p1,...,pn\n) {\nbody\n}). */
	status = function_append_text(&source, function_kind_starts[kind]);
	if (status == 0)
		status = function_append_text(&source, " (");
	if (status != 0)
		goto cleanup;
	params_start = source.length;
	for (index = 0; index + 1U < count; index++) {
		if (index > 0) {
			status = function_append_text(&source, ",");
			if (status != 0)
				goto cleanup;
		}

		/* Each parameter is converted before the next one is observed. */
		status = function_code_string(realm, args[index], &part_val, &trusted);
		if (status != 0)
			goto cleanup;
		part_length = vm_text_length(vm_text_of(part_val));
		status = vm_string_room(realm, source.length, part_length);
		if (status != 0)
			goto cleanup;
		status = vm_text_append_units(vm_text_of(part_val), &source);
		if (status != 0)
			goto cleanup;
	}
	params_end = source.length;

	/* Marks the boundary between the parameter list and the body. */
	status = function_append_text(&source, "\n) {\n");
	if (status != 0)
		goto cleanup;
	body_start = source.length;

	/* Appends the function body when provided. */
	if (count > 0) {
		status = function_code_string(realm, args[count - 1U], &part_val, &trusted);
		if (status != 0)
			goto cleanup;
		part_length = vm_text_length(vm_text_of(part_val));
		status = vm_string_room(realm, source.length, part_length);
		if (status != 0)
			goto cleanup;
		status = vm_text_append_units(vm_text_of(part_val), &source);
		if (status != 0)
			goto cleanup;
	}

	/* Closes the function expression. */
	status = function_append_text(&source, "\n})");
	if (status != 0)
		goto cleanup;

	/* Builds and keeps a fixed UTF-16 source string for evaluation. */
	status = vm_string_room(realm, source.length, 0);
	if (status != 0)
		goto cleanup;
	text = vm_string_fixed_units(heap, source.data, source.length);
	if (text == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	vm_keep(&text_val, text);

	/* Builds the source under the name "anonymous", which the policy's report and Function.prototype.toString show. */
	status = function_append_text(&display, function_kind_starts[kind]);
	if (status == 0)
		status = function_append_text(&display, " anonymous(");
	if (status == 0)
		status = wb_units_append(&display, source.data + params_start, source.length - params_start);
	if (status != 0)
		goto cleanup;
	status = vm_string_room(realm, display.length, 0);
	if (status != 0)
		goto cleanup;
	display_text = vm_string_fixed_units(heap, display.data, display.length);
	if (display_text == NULL) {
		status = ENOMEM;
		goto cleanup;
	}
	vm_keep(&display_val, display_text);

	/* Checks the host's compile-strings policy once, before parsing parameters and body. */
	if (realm->compile_strings != NULL) {
		how = VM_COMPILE_FUNCTION;
		if (trusted)
			how |= VM_COMPILE_TRUSTED;
		status = realm->compile_strings(realm, display_text, how);
		if (status != 0)
			goto cleanup;
	}

	/* Parses the parameters alone with an empty body unless they cannot leave the parameter list. */
	simple_params = function_params_are_simple(source.data + params_start, params_end - params_start);
	if (!simple_params) {
		status = wb_units_append(&param_check, source.data + 1U, body_start - 1U);
		if (status == 0)
			status = function_append_text(&param_check, "\n}");
		if (status != 0)
			goto cleanup;
		status = function_validate_expression(realm, param_check.data, param_check.length);
		if (status != 0)
			goto cleanup;
	}

	/* Parses the full function source as one complete function expression before evaluation. */
	status = function_validate_expression(realm, source.data + 1U, source.length - 2U);
	if (status != 0)
		goto cleanup;

	/* Evaluates the anonymous function expression in the global scope. */
	status = js_builtin_evaluate_dynamic(realm, text, 0, &made_val);
	if (status != 0)
		goto cleanup;

	/* Materializes a lazy stub before replacing its source text with the anonymous display form. */
	made = vm_function_of(made_val);
	if (made->code != NULL && (made->code->flags & VM_CODE_LAZY) != 0U && realm->lazy_compile != NULL) {
		status = realm->lazy_compile(realm, made->code);
		if (status != 0)
			goto cleanup;
	}

	/* Resolves the prototype from new.target after parsing succeeds, with the kind's fallback. */
	if (kind == 0)
		fallback = realm->function_prototype;
	else
		fallback = realm->intrinsics[function_kind_prototypes[kind]];
	status = vm_construct_prototype(realm, new_target, fallback, &prototype);
	if (status != 0)
		goto cleanup;

	/* Installs the resolved prototype on the constructed function. */
	made = vm_function_of(made_val);
	vm_object_put_prototype(heap, &made->object, prototype);

	/* Attaches the display source text, without its outer parentheses, to the function's code unit. */
	made = vm_function_of(made_val);
	made->code->source = display_text;
	made->code->source_start = 1U;
	made->code->source_end = display_text->length - 1U;
	vm_heap_barrier(heap, &made->code->cell, &display_text->cell);

	/* Sets the function's own name property and debug name to "anonymous" without an inner binding. */
	status = js_builtin_string(realm, "anonymous", &name_val);
	if (status != 0)
		goto cleanup;
	made = vm_function_of(made_val);
	anon_name = (struct vm_string *)vm_value_as_cell(name_val);
	made->code->name = anon_name;
	vm_heap_barrier(heap, &made->code->cell, &anon_name->cell);
	made->object.flags &= ~VM_OBJECT_DEFAULT_NAME;
	name_key = vm_key_from_ascii(heap, "name");
	if (name_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	status = vm_property_put_own(heap, &made_val, name_key, &name_val, VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		goto cleanup;

	/* Publishes the completed function. */
	*result = made_val;

cleanup:
	/* Releases GC pins and native source buffers on success and every failure. */
	vm_pin_leave(heap, mark);
	wb_units_release(&display);
	wb_units_release(&param_check);
	wb_units_release(&source);

	/* Parsing, prototype lookup, or evaluation failure cannot publish a constructed function. */
	if (status != 0)
		return status;

	/* Succeeded: the function. */
	return 0;
}

/* The string of one argument of Function: the code the host says the value stands for (which the argument keeps), else its ToString, which clears *trusted. */
static int
function_code_string(
	struct vm_realm *realm,
	vm_value value,
	vm_value *string,
	int *trusted)
{
	vm_value code;
	int is_string;
	int is_code;
	int status;

	/* A value that stands for code gives it as it is, whatever its toString was made. */
	is_string = vm_value_is_string(value);
	is_code = 0;
	code = VM_VALUE_UNDEFINED;
	if (!is_string && realm->code_like != NULL)
		is_code = realm->code_like(realm, value, &code);
	if (is_code) {
		*string = code;
		return 0;
	}

	/* Anything else is converted. */
	*trusted = 0;
	status = vm_value_to_string(realm, value, string);
	if (status != 0)
		return status;

	/* Succeeded: the string. */
	return 0;
}

/* Reports whether parameter text contains only ASCII identifier characters, commas, spaces and tabs. */
static int
function_params_are_simple(
	const uint16_t *units,
	size_t length)
{
	size_t index;
	uint16_t unit;

	/* Rejects any character that could close the parameter list or start a comment or literal. */
	for (index = 0; index < length; index++) {
		unit = units[index];
		if ((unit >= 'a' && unit <= 'z') || (unit >= 'A' && unit <= 'Z') ||
		    (unit >= '0' && unit <= '9') || unit == '_' || unit == '$' ||
		    unit == ',' || unit == ' ' || unit == '\t')
			continue;
		return 0;
	}

	/* Every unit is safe to validate in a single parse with the body. */
	return 1;
}

/* Validates that units parse as one standalone function expression with nothing after it. */
static int
function_validate_expression(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t length)
{
	struct js_program program;
	struct js_syntax_error error;
	int kind;
	int status;

	/* Parses the units as one standalone function expression. */
	status = js_parse_function_expression(units, length, &program, &error);
	if (status == 0) {
		js_program_release(&program);
		return 0;
	}

	/* Translates syntax and nesting errors into the corresponding JS error object. */
	if (status == EINVAL) {
		kind = js_syntax_error_kind(&error);
		status = vm_throw_error(realm, kind, error.message);
		return status;
	}

	/* Propagates an allocation failure. */
	return status;
}

/* Function.prototype.call(thisArg, ...args). */
static int
function_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	int callable;
	int status;

	/* Only a function can be called. */
	callable = vm_value_is_callable(this_value);
	if (!callable) {
		status = vm_throw_type_error(realm, "Function.prototype.call called on a value that is not a function");
		return status;
	}

	/* Pins the callee slot and covers the call (args are already in the caller's pinned slots). */
	cover = vm_cover_native(realm, function_call);
	vm_pin_argument(realm->heap, &this_value);

	/* The call with the rest of the arguments. */
	if (count == 0) {
		status = vm_function_call_covered(cover, realm, &this_value, &vm_undefined_slot, NULL, 0, result);
	} else {
		status = vm_function_call_covered(cover, realm, &this_value, &args[0], args + 1, count - 1U, result);
	}

	/* Reports a failed call. */
	if (status != 0)
		return status;

	/* Succeeded: the function's result. */
	return 0;
}

/* Function.prototype.apply(thisArg, argArray): the arguments from an array-like object. */
static int
function_apply(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct vm_pin_vector pin;
	vm_value *list;
	vm_value receiver;
	vm_value array;
	vm_value value;
	size_t allocation_count;
	size_t filled;
	size_t mark;
	uint32_t length;
	uint32_t index;
	int callable;
	int is_object;
	int status;

	/* Only a function can be called. */
	callable = vm_value_is_callable(this_value);
	if (!callable) {
		status = vm_throw_type_error(realm, "Function.prototype.apply was called on a value that is not a function");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	cover = vm_cover_native(realm, function_apply);
	receiver = js_argument(args, count, 0);
	vm_pin_local(realm->heap, &array);
	vm_pin_argument(realm->heap, &receiver);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &value);

	/* No array: no arguments. */
	array = js_argument(args, count, 1);
	if (array == VM_VALUE_UNDEFINED || array == VM_VALUE_NULL) {
		status = vm_function_call_covered(cover, realm, &this_value, &receiver, NULL, 0, result);
		return status;
	}

	/* An array-like object's elements (CreateListFromArrayLike). */
	is_object = vm_value_is_object(array);
	if (!is_object) {
		status = vm_throw_type_error(realm, "CreateListFromArrayLike called on non-object");
		return status;
	}

	/* The list's length. */
	status = js_builtin_length(realm, array, &length);
	if (status != 0)
		return status;
	allocation_count = (size_t)length;
	if (allocation_count > SIZE_MAX / sizeof(vm_value) - 1U)
		return EOVERFLOW;
	allocation_count++;
	list = calloc(allocation_count, sizeof(vm_value));
	if (list == NULL)
		return ENOMEM;

	/* Returned getter values may have no other owner before the call. */
	mark = vm_pin_enter(realm->heap);
	filled = 0;
	vm_pin_vector(realm->heap, &pin, &list, &filled);
	for (index = 0; index < length; index++) {
		status = vm_get(realm, array, vm_value_int32((int32_t)index), &value);
		if (status != 0)
			goto cleanup;

		/* The list holds the value before the next getter, which may collect. */
		list[index] = value;
		filled = (size_t)index + 1U;
	}

	/* The call. */
	status = vm_function_call_covered(cover, realm, &this_value, &receiver, list, length, result);

cleanup:
	/* The list is no slot of the collector's before it is freed. */
	vm_pin_leave(realm->heap, mark);
	free(list);

	/* A getter or call failure does not publish the function result. */
	if (status != 0)
		return status;

	/* Succeeded: the function's result. */
	return 0;
}

/* Function.prototype.bind(thisArg, ...args): a bound function. */
static int
function_bind(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value prototype;
	vm_value bound;
	struct vm_cell *roots[5];
	vm_native construct;
	vm_value data_array;
	vm_value prototype_value;
	vm_value length;
	vm_value name;
	unsigned bound_count;
	unsigned index;
	unsigned registered;
	int callable;
	int constructor;
	struct vm_function *made;
	int status;

	/* Only a function can be bound. */
	callable = vm_value_is_callable(this_value);
	if (!callable) {
		status = vm_throw_type_error(realm, "Bind must be called on a function");
		return status;
	}

	/* How many arguments are bound: those after the this. */
	bound_count = 0;
	if (count > 1U)
		bound_count = count - 1U;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &bound);
	vm_pin_local(realm->heap, &data_array);
	vm_pin_local(realm->heap, &length);
	vm_pin_local(realm->heap, &name);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_argument(realm->heap, &this_value);

	/* Retain the collectible realm, private data array and unpublished bound function. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = NULL;
	roots[2] = NULL;
	roots[3] = NULL;
	roots[4] = NULL;
	registered = 0;
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup releases only acquired registrations. */
		registered++;
	}

	/* The data: the target, the bound this and the bound arguments. */
	status = function_bound_data(realm, this_value, args, count, &data_array);
	if (status != 0)
		goto cleanup;
	roots[1] = vm_value_as_cell(data_array);

	/* BoundFunctionCreate observes the actual target prototype before length or name properties. */
	status = vm_get_prototype(realm, vm_object_of(this_value), &prototype_value);
	if (status != 0)
		goto cleanup;
	prototype = VM_VALUE_EMPTY;
	if (prototype_value != VM_VALUE_NULL) {
		prototype = vm_value_cell(vm_object_of(prototype_value));
		roots[3] = vm_value_as_cell(prototype);
	}

	/* The bound function: a constructor when its target is one, with the target's prototype. */
	constructor = vm_value_is_constructor(this_value);
	construct = NULL;
	if (constructor)
		construct = function_bound_construct;
	status = js_builtin_function(realm, "", 0, function_bound_call, construct, &made);
	if (status != 0)
		goto cleanup;
	bound = vm_value_cell(made);
	roots[2] = vm_value_as_cell(bound);
	vm_function_of(bound)->data = data_array;
	vm_function_of(bound)->bound_target = this_value;
	if (prototype != VM_VALUE_EMPTY) {
		vm_object_put_prototype(realm->heap, vm_object_of(bound), vm_object_of(prototype));
	} else {
		/* The target has none, and so has the bound function, which was made with Function.prototype. */
		vm_object_put_prototype(realm->heap, vm_object_of(bound), NULL);
	}
	vm_heap_barrier_value(realm->heap, vm_value_as_cell(bound), data_array);
	vm_heap_barrier_value(realm->heap, vm_value_as_cell(bound), this_value);

	/* Its length and name from the target's. */
	name = VM_VALUE_UNDEFINED;
	status = function_bound_length(realm, this_value, bound_count, &length);
	if (status != 0)
		goto cleanup;
	status = js_builtin_value(realm, vm_object_of(bound), "length", length, VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		goto cleanup;

	/* The name getter can run user code while the bound result is unpublished. */
	status = function_bound_name(realm, this_value, &name);
	if (status != 0)
		goto cleanup;
	roots[4] = vm_value_as_cell(name);
	status = js_builtin_value(realm, vm_object_of(bound), "name", name, VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		goto cleanup;

	/* Succeeded: the bound function. */
	*result = bound;
	status = 0;

cleanup:
	/* No root points into this native frame after return. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* A failed bind never publishes the incomplete native function. */
	if (status != 0)
		return status;

	/* Succeeded: the caller owns the fully bound function. */
	return 0;
}

/* Makes the array a bound function keeps: its target, its this and the arguments of bind after the this. */
static int
function_bound_data(
	struct vm_realm *realm,
	vm_value target,
	const vm_value *args,
	unsigned count,
	vm_value *array)
{
	struct vm_pin_vector pin;
	vm_value *data;
	size_t total;
	size_t mark;
	unsigned index;
	int status;

	/* Room for the two values and the bound arguments. */
	total = FUNCTION_BOUND_ARGS;
	if (count > 1U)
		total += (size_t)count - 1U;
	data = calloc(total, sizeof(*data));
	if (data == NULL)
		return ENOMEM;

	/* The values. */
	data[FUNCTION_BOUND_TARGET] = target;
	data[FUNCTION_BOUND_THIS] = js_argument(args, count, 0);
	for (index = 1; index < count; index++)
		data[FUNCTION_BOUND_ARGS + index - 1U] = args[index];

	/* The array of them, which are slots until it holds them. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_vector(realm->heap, &pin, &data, &total);
	status = js_builtin_array(realm, data, (uint32_t)total, array);
	vm_pin_leave(realm->heap, mark);
	free(data);

	/* Succeeded or not: the array's own result. */
	return status;
}

/* Function.prototype.toString(): a script function's source text, native code for any other. */
static int
function_to_string(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *object;
	struct wb_buffer text;
	struct vm_string *name;
	vm_value key;
	vm_value value;
	int callable;
	int is_string;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a function has a source text. */
	callable = vm_value_is_callable(this_value);
	if (!callable) {
		status = vm_throw_type_error(realm, "Function.prototype.toString requires that 'this' be a Function");
		return status;
	}

	/* A callable Proxy exposes native function syntax without consulting any user-visible property. */
	object = vm_object_of(this_value);
	if (object->kind == VM_KIND_PROXY) {
		status = js_builtin_string(realm, "function () { [native code] }", result);
		if (status != 0)
			return status;

		/* Succeeded: revoked callable Proxies have the same non-observing native form. */
		return 0;
	}

	/* A bound function has the native form without a name, as V8 gives it. */
	if (object->kind == VM_KIND_FUNCTION && ((struct vm_function *)object)->bound_target != VM_VALUE_UNDEFINED) {
		status = js_builtin_string(realm, "function () { [native code] }", result);
		return status;
	}

	/* A script function (a class too) has the source text it was compiled from. */
	if (object->kind == VM_KIND_FUNCTION && ((struct vm_function *)object)->code != NULL &&
	    ((struct vm_function *)object)->code->source != NULL) {
		status = function_source_text(realm, ((struct vm_function *)object)->code, result);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &value);

	/* function NAME() { [native code] } (a class of the browser's own code too), the name when it is a string. */
	wb_buffer_init(&text);
	status = wb_buffer_append_string(&text, "function ");
	if (status != 0)
		goto cleanup;
	key = vm_key_from_ascii(realm->heap, "name");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* A user-defined name getter may fail before text conversion. */
	status = vm_get(realm, this_value, key, &value);
	if (status != 0)
		goto cleanup;
	is_string = vm_value_is_string(value);
	if (is_string) {
		name = (struct vm_string *)vm_value_as_cell(value);
		status = vm_string_to_utf8(name, &text);
		if (status != 0)
			goto cleanup;
	}

	/* The rest of the text, as a string. */
	status = wb_buffer_append_string(&text, "() { [native code] }");
	if (status != 0)
		goto cleanup;
	status = js_builtin_string(realm, wb_buffer_string(&text), result);

cleanup:
	/* No native text buffer survives either successful output or failure. */
	wb_buffer_release(&text);

	/* A name getter or native-text conversion error is returned immediately. */
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	return 0;
}

/* Calls a bound function: its target with the bound this and the bound arguments before the given ones. */
static int
function_bound_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct vm_pin_vector pin;
	struct vm_function *bound;
	struct vm_object *data;
	vm_value target;
	vm_value bound_this;
	vm_value *all;
	size_t listed;
	size_t mark;
	unsigned all_count;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The bound function and its data. */
	cover = vm_cover_native(realm, function_bound_call);
	bound = js_builtin_callee(realm);
	data = vm_object_of(bound->data);

	/* All the arguments, then the target's call. */
	status = function_bound_arguments(bound, args, count, &all, &all_count);
	if (status != 0)
		return status;
	target = vm_object_elements(vm_object_now(data))[FUNCTION_BOUND_TARGET];
	bound_this = vm_object_elements(vm_object_now(data))[FUNCTION_BOUND_THIS];
	mark = vm_pin_enter(realm->heap);
	listed = all_count;
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &bound_this);
	vm_pin_vector(realm->heap, &pin, &all, &listed);
	status = vm_function_call_covered(cover, realm, &target, &bound_this, all, all_count, result);
	vm_pin_leave(realm->heap, mark);
	free(all);
	if (status != 0)
		return status;

	/* Succeeded: the target's result. */
	return 0;
}

/* Constructs with a bound function: the target, new.target the target when it was the bound function. */
static int
function_bound_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct vm_pin_vector pin;
	struct vm_function *bound;
	struct vm_object *data;
	vm_value target;
	vm_value new_target;
	vm_value self;
	vm_value *all;
	size_t listed;
	size_t mark;
	unsigned all_count;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The bound function, its data and new.target. */
	cover = vm_cover_native(realm, function_bound_construct);
	bound = js_builtin_callee(realm);
	data = vm_object_of(bound->data);
	new_target = realm->new_target;
	self = vm_value_cell(bound);
	if (vm_same_object(new_target, self))
		new_target = vm_object_elements(data)[FUNCTION_BOUND_TARGET];

	/* All the arguments, then the target's construction. */
	status = function_bound_arguments(bound, args, count, &all, &all_count);
	if (status != 0)
		return status;
	target = vm_object_elements(vm_object_now(data))[FUNCTION_BOUND_TARGET];
	mark = vm_pin_enter(realm->heap);
	listed = all_count;
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &new_target);
	vm_pin_vector(realm->heap, &pin, &all, &listed);
	status = vm_function_construct_covered(cover, realm, &target, all, all_count, &new_target, result);
	vm_pin_leave(realm->heap, mark);
	free(all);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	return 0;
}

/* Makes the argument list of a bound function's call: the bound arguments, then the given ones (malloc'd). */
static int
function_bound_arguments(
	struct vm_function *bound,
	const vm_value *args,
	unsigned count,
	vm_value **all,
	unsigned *all_count)
{
	struct vm_object *data;
	size_t allocation_count;
	unsigned bound_count;
	unsigned index;

	/* The list, which the caller pins before it calls anything that may collect. */
	data = vm_object_of(vm_function_now(bound)->data);
	bound_count = data->length - FUNCTION_BOUND_ARGS;
	if (count > UINT_MAX - bound_count)
		return EOVERFLOW;
	*all_count = bound_count + count;
	allocation_count = (size_t)*all_count;
	if (allocation_count > SIZE_MAX / sizeof(vm_value) - 1U)
		return EOVERFLOW;
	allocation_count++;
	*all = calloc(allocation_count, sizeof(vm_value));
	if (*all == NULL)
		return ENOMEM;

	/* The bound ones, then the given ones. */
	for (index = 0; index < bound_count; index++)
		(*all)[index] = vm_object_elements(data)[FUNCTION_BOUND_ARGS + index];
	for (index = 0; index < count; index++)
		(*all)[bound_count + index] = args[index];

	/* Succeeded: the list. */
	return 0;
}

/* Finds a bound function's length: the target's own number length less the bound arguments, at least 0. */
static int
function_bound_length(
	struct vm_realm *realm,
	vm_value target,
	unsigned bound_count,
	vm_value *length)
{
	struct vm_descriptor descriptor;
	vm_value key;
	vm_value value;
	double number;
	int found;
	int is_number;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &descriptor.getter);
	vm_pin_local(realm->heap, &descriptor.setter);
	vm_pin_local(realm->heap, &descriptor.value);
	vm_pin_argument(realm->heap, &target);
	vm_pin_local(realm->heap, &value);

	/* 0 unless the target has its own length. */
	*length = vm_value_int32(0);
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get_own_property(realm, vm_object_of(target), key, &descriptor, &found);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A missing descriptor follows the absence path after errors have been excluded. */
	if (!found)
		return vm_pin_return(realm->heap, mark, 0);

	/* The target's length, when a number. */
	status = vm_get(realm, target, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	is_number = vm_value_is_number(value);
	if (!is_number)
		return vm_pin_return(realm->heap, mark, 0);

	/* Infinity stays; -Infinity is 0; otherwise the integer less the bound arguments. */
	number = vm_value_as_number(value);
	if (number == INFINITY) {
		*length = value;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The integer less the bound arguments. */
	status = js_builtin_integer(realm, value, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	number -= (double)bound_count;
	if (number < 0.0)
		number = 0.0;

	/* Succeeded: the length. */
	*length = vm_value_number(number);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a bound function's name: "bound " and the target's name when it is a string. */
static int
function_bound_name(
	struct vm_realm *realm,
	vm_value target,
	vm_value *name)
{
	vm_value key;
	vm_value value;
	vm_value prefix;
	vm_value joined;
	int is_string;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &joined);
	vm_pin_local(realm->heap, &prefix);
	vm_pin_local(realm->heap, &value);

	/* The target's name, or the empty string. */
	key = vm_key_from_ascii(realm->heap, "name");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, target, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	is_string = vm_value_is_string(value);
	if (!is_string) {
		status = js_builtin_string(realm, "", &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Joins the prefix with the target's name. */
	status = vm_string_new_utf8(realm->heap, "bound ", 6, &prefix);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_value_concat(realm, prefix, value, &joined);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the caller receives the completed bound name. */
	*name = joined;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Appends ASCII text to a list of UTF-16 units. */
static int
function_append_text(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;
	int error;

	/* Each character as a unit. */
	error = 0;
	for (; error == 0 && *text != '\0'; text++) {
		unit = (uint16_t)(unsigned char)*text;
		error = wb_units_append(units, &unit, 1);
	}

	/* Reports a list that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the text is appended. */
	return 0;
}

/* Function.prototype[Symbol.hasInstance](value): whether the value is an instance of this by its prototype chain. */
static int
function_has_instance(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* OrdinaryHasInstance. */
	status = vm_ordinary_has_instance(realm, this_value, js_argument(args, count, 0), result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* Makes the string of a code unit's source text. */
static int
function_source_text(
	struct vm_realm *realm,
	const struct vm_code *code,
	vm_value *result)
{
	struct vm_string *text;
	size_t length;

	/* The range of the source string, in the source's own form. */
	length = (size_t)(code->source_end - code->source_start);
	if ((code->source->flags & VM_STRING_WIDE) != 0U)
		text = vm_string_from_units(realm->heap, vm_string_units(code->source) + code->source_start, length);
	else
		text = vm_string_from_latin1(realm->heap, vm_string_latin1(code->source) + code->source_start, length);
	if (text == NULL)
		return ENOMEM;

	/* Succeeded: the text. */
	*result = vm_value_cell(text);
	return 0;
}
