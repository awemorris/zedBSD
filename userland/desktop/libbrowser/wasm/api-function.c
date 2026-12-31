/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions of WebAssembly and of scripts across the edge (wasm/api.h):
 * the conversion of values, the Exported Function scripts see of a function of
 * WebAssembly's, and the function of WebAssembly's that calls a function of a
 * script's that a module imports.
 *
 * A function of WebAssembly's never reaches a script: the loop of JavaScript
 * would take its code for its own.  What a script gets is a native function
 * whose data is that function; the function keeps it in the internal slot of
 * its own object, which nothing else uses, so that there is one for each.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/reader.h"
#include "wasm/store.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Why a value cannot cross between a script and a module. */
static const char api_incompatible_text[] = "type incompatibility when transforming from/to JS";

/* The most parameters or results a call keeps on the C stack; a call of more takes memory for them. */
#define API_INLINE_VALUES	8U

/* The bits of the NaN each float type gives a script's NaN. */
#define API_NAN_F32		0x7FC00000U
#define API_NAN_F64		0x7FF8000000000000ULL

/*
 * The body of the function of WebAssembly's that calls a function of a
 * script's: the function, and its type.  The host instance of the function
 * holds it as its callee.
 */
struct function_import {
	struct vm_native native;
	vm_value function;
	uint32_t type_number;
};

/*
 * The places of one call's values: the raw numbers, the references and the
 * values scripts see, each as long as the longer list of the type.  The
 * references and values are pinned while the call runs.
 */
struct api_room {
	uint64_t *numbers;
	vm_value *references;
	vm_value *values;
	void *block;		/* what was allocated, or NULL */
	uint64_t inline_numbers[API_INLINE_VALUES];
	vm_value inline_references[API_INLINE_VALUES];
	vm_value inline_values[API_INLINE_VALUES];
};

static void function_import_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static int function_called(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int function_run(struct vm_realm *realm, const vm_value *inside, const struct wasm_function_type *type, const vm_value *args,
    unsigned count, struct api_room *room, vm_value *result);
static int import_called(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);
static int import_run(struct vm_realm *realm, struct function_import *body, const struct wasm_function_type *type,
    struct vm_raw_values arguments, struct vm_raw_values results, struct api_room *room, vm_value *answer);
static int import_results(struct vm_realm *realm, const struct wasm_function_type *type, struct vm_raw_values results,
    const vm_value *answer);
static int api_from_js(struct vm_realm *realm, uint8_t type, vm_value value, uint64_t *number, vm_value *reference);
static uint64_t api_shape(const struct wasm_function_type *type);
static int api_room_take(struct vm_heap *heap, struct api_room *room, const struct wasm_function_type *type);
static void api_room_give(struct api_room *room);

/* The class of an import's body: it visits the function of the script's. */
static const struct vm_native_class function_import_class = {
	{ "wasm-function-import", function_import_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/*
 * Converts a value of a script's to one of WebAssembly's type: a number goes
 * to *number (an i32 or f32 in its low 32 bits), a reference to *reference.
 *
 * Returns 0, VM_THROWN with what converting threw (which may have run a
 * script), EINVAL for no such type, or an errno value.  A function reference
 * is given as the function of WebAssembly's inside.
 */
int
wasm_api_from_js(
	struct vm_realm *realm,
	uint8_t type,
	vm_value value,
	uint64_t *number,
	vm_value *reference)
{
	size_t mark;
	int status;

	/* The value is kept while converting it runs a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);

	/* Converts it as its type says. */
	status = api_from_js(realm, type, value, number, reference);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the number or the reference is written. */
	return 0;
}

/*
 * Makes the value scripts see of one of WebAssembly's type: number holds a
 * number type's value, reference a reference type's.
 *
 * Returns 0 with the value in result, a slot the caller has pinned, or an
 * errno value.  A BigInt or a function may be made, so it may collect; no
 * script runs.
 */
int
wasm_api_to_js(
	struct vm_realm *realm,
	uint8_t type,
	uint64_t number,
	vm_value reference,
	vm_value *result)
{
	vm_value function;
	uint32_t narrow_bits;
	float narrow;
	double wide;
	size_t mark;
	int status;

	/* Makes what each type is. */
	switch (type) {
	case WASM_TYPE_I32:
		*result = vm_value_int32((int32_t)(uint32_t)number);
		break;
	case WASM_TYPE_I64:
		status = vm_bigint_from_int64(realm->heap, (int64_t)number, result);
		if (status != 0)
			return status;
		break;
	case WASM_TYPE_F32:
		narrow_bits = (uint32_t)number;
		memcpy(&narrow, &narrow_bits, sizeof(narrow));
		*result = vm_value_number((double)narrow);
		break;
	case WASM_TYPE_F64:
		memcpy(&wide, &number, sizeof(wide));
		*result = vm_value_number(wide);
		break;
	case WASM_TYPE_EXTERNREF:
		*result = reference;
		break;
	case WASM_TYPE_FUNCREF:
		/* A null is null; a function is what scripts see of it. */
		if (reference == VM_VALUE_NULL) {
			*result = VM_VALUE_NULL;
			break;
		}
		mark = vm_pin_enter(realm->heap);
		function = reference;
		vm_pin_argument(realm->heap, &function);
		status = wasm_api_function(realm, &function, result);
		vm_pin_leave(realm->heap, mark);
		if (status != 0)
			return status;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the value is made. */
	return 0;
}

/*
 * Makes, the first time, the function scripts see of a function of
 * WebAssembly's, and reports the same one afterwards.  function is a slot the
 * collector knows.
 *
 * The function's name is its number in its module, its length the count of its
 * parameters, and it is no constructor.  Returns 0 with it in result, or an
 * errno value.  It may collect.
 */
int
wasm_api_function(
	struct vm_realm *realm,
	const vm_value *function,
	vm_value *result)
{
	struct wasm_function_type type;
	struct vm_function *shown;
	struct vm_function *own;
	const struct vm_code *code;
	vm_value kept;
	vm_value made;
	char name[16];
	size_t mark;
	int status;

	/* The one made before, which a script may have added properties to since. */
	kept = vm_function_of(*function)->object.internal;
	if (kept != VM_VALUE_EMPTY) {
		*result = vm_value_newest(kept);
		return 0;
	}

	/* The function's type and its number, which its name is. */
	code = vm_function_fixed_part(*function)->code;
	status = wasm_type_of(code->raw_type, &type);
	if (status != 0)
		return status;
	snprintf(name, sizeof(name), "%u", (unsigned)code->lazy_state);

	/* The native function, kept while its slots are filled. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	status = js_builtin_function(realm, name, type.parameters, function_called, NULL, &shown);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	made = vm_value_cell(shown);

	/* It calls the function of WebAssembly's, which keeps it. */
	shown = vm_function_of(made);
	vm_write(realm->heap, shown, &shown->data, *function);
	own = vm_function_of(*function);
	vm_write(realm->heap, own, &own->object.internal, made);

	/* Succeeded: the function scripts see. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the function of WebAssembly's inside one scripts see, or VM_VALUE_EMPTY for any other value. */
vm_value
wasm_api_function_inside(
	vm_value value)
{
	const struct vm_function *function;
	const struct vm_object *object;
	int is_object;

	/* Only a function can be one. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return VM_VALUE_EMPTY;
	object = vm_object_of(value);
	if (object->cell.type != &vm_function_type)
		return VM_VALUE_EMPTY;

	/* Only one made here calls a function of WebAssembly's. */
	function = vm_function_of(value);
	if (function->native != function_called)
		return VM_VALUE_EMPTY;

	/* The function it calls. */
	return function->data;
}

/*
 * Makes a function of WebAssembly's that calls a function of a script's, of
 * the type of type_number, to be imported; index is the number of the import
 * among the module's functions, which names it if it is exported again.
 * callee is a slot the collector knows.
 *
 * Returns 0 with it in result, a slot the caller has pinned, or an errno
 * value.  It may collect.
 */
int
wasm_api_import_function(
	struct vm_realm *realm,
	uint32_t type_number,
	uint32_t index,
	const vm_value *callee,
	vm_value *result)
{
	struct wasm_function_type type;
	struct function_import *body;
	struct vm_native *native;
	vm_value body_value;
	vm_value made;
	uint64_t shape;
	size_t mark;
	int status;

	/* The type's shape. */
	status = wasm_type_of(type_number, &type);
	if (status != 0)
		return status;
	shape = api_shape(&type);

	/* The body and the function, held while each is made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &body_value);
	vm_pin_local(realm->heap, &made);

	/* The body holds the script's function. */
	native = vm_native_new(realm->heap, &function_import_class, sizeof(*body));
	if (native == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	body_value = vm_value_cell(native);
	body = (struct function_import *)(void *)native;
	body->type_number = type_number;
	vm_native_write(realm->heap, native, &body->function, *callee);

	/* The function of WebAssembly's, whose calls go to import_called with the body. */
	status = wasm_host_function_new(realm, type_number, shape, import_called, body_value, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_function_fixed_part(made)->code->lazy_state = index;

	/* Succeeded: the function. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Visits the function of the script's that an import's body holds. */
static void
function_import_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct function_import *body;

	/* The one slot of the body. */
	body = (struct function_import *)(void *)cell;
	vm_visit_value(visitor, &body->function);
}

/* The native of an Exported Function: converts the arguments, runs the function of WebAssembly's and gives its results. */
static int
function_called(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_function_type type;
	struct api_room room;
	const struct vm_code *code;
	vm_value inside;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The function of WebAssembly's, kept while converting the arguments runs a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &inside);
	inside = js_builtin_callee(realm)->data;

	/* Its type, whose bytes last as long as the process. */
	code = vm_function_fixed_part(inside)->code;
	status = wasm_type_of(code->raw_type, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A type with a value scripts never see refuses the call before any argument is converted. */
	if (type.closed != 0U) {
		status = vm_throw_type_error(realm, api_incompatible_text);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The places of the values, held until the call is done. */
	status = api_room_take(realm->heap, &room, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = function_run(realm, &inside, &type, args, count, &room, result);
	vm_pin_leave(realm->heap, mark);
	api_room_give(&room);
	if (status != 0)
		return status;

	/* Succeeded: the results are the value. */
	return 0;
}

/* Converts the arguments of a call, runs the function and converts its results into result. */
static int
function_run(
	struct vm_realm *realm,
	const vm_value *inside,
	const struct wasm_function_type *type,
	const vm_value *args,
	unsigned count,
	struct api_room *room,
	vm_value *result)
{
	struct vm_raw_values arguments;
	vm_value value;
	uint64_t number;
	vm_value reference;
	uint64_t shape;
	uint32_t numbers;
	uint32_t references;
	uint32_t index;
	uint8_t kind;
	int is_reference;
	int status;

	/* The arguments, converted from the left, the numbers and the references each in their own order. */
	numbers = 0U;
	references = 0U;
	for (index = 0U; index < type->parameters; index++) {
		kind = type->types[index];
		is_reference = wasm_type_is_reference(kind);
		value = js_argument(args, count, index);
		if (is_reference) {
			status = wasm_api_from_js(realm, kind, value, &number, &room->references[references]);
			references++;
		} else {
			status = wasm_api_from_js(realm, kind, value, &room->numbers[numbers], &reference);
			numbers++;
		}
		if (status != 0)
			return status;
	}

	/* The call takes and gives its values in the same places. */
	shape = api_shape(type);
	arguments.numbers = room->numbers;
	arguments.references = room->references;
	status = vm_raw_call(realm, *inside, shape, arguments, arguments);
	if (status != 0)
		return status;

	/* No result is undefined. */
	if (type->results == 0U) {
		*result = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* Each result as scripts see it. */
	numbers = 0U;
	references = 0U;
	for (index = 0U; index < type->results; index++) {
		kind = type->types[type->parameters + index];
		is_reference = wasm_type_is_reference(kind);
		number = 0U;
		reference = VM_VALUE_NULL;
		if (is_reference) {
			reference = room->references[references];
			references++;
		} else {
			number = room->numbers[numbers];
			numbers++;
		}
		status = wasm_api_to_js(realm, kind, number, reference, &room->values[index]);
		if (status != 0)
			return status;
	}

	/* One result is its value; more are an array of them. */
	if (type->results == 1U) {
		*result = room->values[0];
		return 0;
	}
	status = js_builtin_array(realm, room->values, type->results, result);
	if (status != 0)
		return status;

	/* Succeeded: the array of the results. */
	return 0;
}

/* What the function of WebAssembly's of an import does: calls the script's function with its arguments. */
static int
import_called(
	struct vm_realm *realm,
	vm_value callee,
	struct vm_raw_values arguments,
	struct vm_raw_values results)
{
	struct function_import *body;
	struct wasm_function_type type;
	struct api_room room;
	vm_value answer;
	size_t mark;
	int status;

	/* The body is fixed and the running function holds it. */
	body = (struct function_import *)(void *)vm_value_as_cell(callee);
	status = wasm_type_of(body->type_number, &type);
	if (status != 0)
		return status;

	/* A type with a value scripts never see refuses the call, and the script's function is not called. */
	if (type.closed != 0U) {
		status = vm_throw_type_error(realm, api_incompatible_text);
		return status;
	}

	/* What the script gives back, and the places of the values. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &answer);
	status = api_room_take(realm->heap, &room, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = import_run(realm, body, &type, arguments, results, &room, &answer);
	vm_pin_leave(realm->heap, mark);
	api_room_give(&room);
	if (status != 0)
		return status;

	/* Succeeded: the results are in the registers. */
	return 0;
}

/*
 * Calls an import's function of a script's with the arguments of the registers
 * and puts what it gives into the results, which are the same registers, so
 * every argument is read before anything is written.
 */
static int
import_run(
	struct vm_realm *realm,
	struct function_import *body,
	const struct wasm_function_type *type,
	struct vm_raw_values arguments,
	struct vm_raw_values results,
	struct api_room *room,
	vm_value *answer)
{
	uint64_t number;
	vm_value reference;
	uint32_t numbers;
	uint32_t references;
	uint32_t index;
	uint8_t kind;
	int is_reference;
	int status;

	/* The arguments as the script sees them. */
	numbers = 0U;
	references = 0U;
	for (index = 0U; index < type->parameters; index++) {
		kind = type->types[index];
		is_reference = wasm_type_is_reference(kind);
		number = 0U;
		reference = VM_VALUE_NULL;
		if (is_reference) {
			reference = arguments.references[references];
			references++;
		} else {
			number = arguments.numbers[numbers];
			numbers++;
		}
		status = wasm_api_to_js(realm, kind, number, reference, &room->values[index]);
		if (status != 0)
			return status;
	}

	/* The call, with no this; what it throws goes on through the code. */
	status = vm_function_call(realm, &body->function, &vm_undefined_slot, room->values, type->parameters, answer);
	if (status != 0)
		return status;

	/* Its answer as the results. */
	status = import_results(realm, type, results, answer);
	if (status != 0)
		return status;

	/* Succeeded: the results are written. */
	return 0;
}

/*
 * Converts what an import's function gave: nothing is read for no result, the
 * value for one, and for more the whole of an iterable of as many values.
 */
static int
import_results(
	struct vm_realm *realm,
	const struct wasm_function_type *type,
	struct vm_raw_values results,
	const vm_value *answer)
{
	vm_value iterator;
	vm_value list;
	vm_value item;
	vm_value reference;
	uint64_t number;
	uint32_t numbers;
	uint32_t references;
	uint32_t length;
	uint32_t index;
	uint8_t kind;
	int is_reference;
	size_t mark;
	int status;

	/* A function of no result does not have its value read. */
	if (type->results == 0U)
		return 0;

	/* One value is converted and written. */
	if (type->results == 1U) {
		kind = type->types[type->parameters];
		is_reference = wasm_type_is_reference(kind);
		status = wasm_api_from_js(realm, kind, *answer, &number, &reference);
		if (status != 0)
			return status;
		if (is_reference) {
			results.references[0] = reference;
		} else {
			results.numbers[0] = number;
		}
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect or run a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &item);

	/* The whole of the iterable, as an array of its own. */
	status = vm_iter_start(realm, *answer, &iterator);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_iter_rest(realm, iterator, &list);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* It has as many values as there are results. */
	length = vm_object_of(list)->length;
	if (length != type->results) {
		status = vm_throw_type_error(realm, "multi-return length mismatch");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Each converted in order, which may run a script, and written. */
	numbers = 0U;
	references = 0U;
	for (index = 0U; index < type->results; index++) {
		kind = type->types[type->parameters + index];
		is_reference = wasm_type_is_reference(kind);
		status = vm_get(realm, list, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = wasm_api_from_js(realm, kind, item, &number, &reference);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (is_reference) {
			results.references[references] = reference;
			references++;
		} else {
			results.numbers[numbers] = number;
			numbers++;
		}
	}

	/* Succeeded: the results are written. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts a value, which the caller keeps, to one of WebAssembly's type. */
static int
api_from_js(
	struct vm_realm *realm,
	uint8_t type,
	vm_value value,
	uint64_t *number,
	vm_value *reference)
{
	vm_value big;
	vm_value inside;
	int32_t whole;
	uint32_t narrow_bits;
	float narrow;
	double wide;
	size_t mark;
	int status;

	/* Converts to what each type is. */
	switch (type) {
	case WASM_TYPE_I32:
		status = vm_to_int32(realm, value, &whole);
		if (status != 0)
			return status;
		*number = (uint32_t)whole;
		break;
	case WASM_TYPE_I64:
		/* A BigInt's low 64 bits; a Number is a TypeError. */
		mark = vm_pin_enter(realm->heap);
		vm_pin_local(realm->heap, &big);
		status = vm_to_bigint(realm, value, &big);
		if (status == 0)
			*number = vm_bigint_to_uint64(vm_bigint_of(big));
		vm_pin_leave(realm->heap, mark);
		if (status != 0)
			return status;
		break;
	case WASM_TYPE_F32:
		status = vm_to_number(realm, value, &wide);
		if (status != 0)
			return status;
		narrow = (float)wide;
		memcpy(&narrow_bits, &narrow, sizeof(narrow_bits));
		if (wide != wide)
			narrow_bits = API_NAN_F32;
		*number = narrow_bits;
		break;
	case WASM_TYPE_F64:
		status = vm_to_number(realm, value, &wide);
		if (status != 0)
			return status;
		memcpy(number, &wide, sizeof(*number));
		if (wide != wide)
			*number = API_NAN_F64;
		break;
	case WASM_TYPE_EXTERNREF:
		*reference = value;
		break;
	case WASM_TYPE_FUNCREF:
		/* A null, or a function of WebAssembly's that a script saw. */
		if (value == VM_VALUE_NULL) {
			*reference = VM_VALUE_NULL;
			break;
		}
		inside = wasm_api_function_inside(value);
		if (inside == VM_VALUE_EMPTY) {
			status = vm_throw_type_error(realm, api_incompatible_text);
			return status;
		}
		*reference = inside;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the value is converted. */
	return 0;
}

/* Reports the shape of a call of a type (VM_RAW_SHAPE): its numbers and references, in and out. */
static uint64_t
api_shape(
	const struct wasm_function_type *type)
{
	uint32_t numbers;
	uint32_t number_results;
	uint32_t references;
	uint32_t reference_results;
	uint32_t index;
	int is_reference;

	/* Counts the parameters of each kind. */
	numbers = 0U;
	references = 0U;
	for (index = 0U; index < type->parameters; index++) {
		is_reference = wasm_type_is_reference(type->types[index]);
		if (is_reference) {
			references++;
		} else {
			numbers++;
		}
	}

	/* And the results of each kind, which follow them. */
	number_results = 0U;
	reference_results = 0U;
	for (index = 0U; index < type->results; index++) {
		is_reference = wasm_type_is_reference(type->types[type->parameters + index]);
		if (is_reference) {
			reference_results++;
		} else {
			number_results++;
		}
	}

	/* The shape of them. */
	return VM_RAW_SHAPE(numbers, number_results, references, reference_results);
}

/*
 * Finds places for as many values as the longer list of a type, all empty, and
 * pins those the collector must see; the caller takes the pins off with its
 * own vm_pin_leave before api_room_give.
 *
 * Returns 0, or ENOMEM.
 */
static int
api_room_take(
	struct vm_heap *heap,
	struct api_room *room,
	const struct wasm_function_type *type)
{
	uint32_t count;
	uint32_t index;

	/* The longer of the two lists. */
	count = type->parameters;
	if (type->results > count)
		count = type->results;

	/* Short lists stay on the C stack. */
	room->block = NULL;
	room->numbers = room->inline_numbers;
	room->references = room->inline_references;
	room->values = room->inline_values;
	if (count > API_INLINE_VALUES) {
		room->block = malloc((size_t)count * 3U * sizeof(uint64_t));
		if (room->block == NULL)
			return ENOMEM;
		room->numbers = room->block;
		room->references = (vm_value *)(room->numbers + count);
		room->values = room->references + count;
	} else {
		count = API_INLINE_VALUES;
	}

	/* Every place has a value before the collector looks at it. */
	for (index = 0U; index < count; index++) {
		room->numbers[index] = 0U;
		room->references[index] = VM_VALUE_NULL;
		room->values[index] = VM_VALUE_NULL;
	}
	vm_pin_local_values(heap, room->references, count);
	vm_pin_local_values(heap, room->values, count);

	/* Succeeded: the places are there. */
	return 0;
}

/* Frees what api_room_take allocated; the pins are off already. */
static void
api_room_give(
	struct api_room *room)
{
	/* NULL for places on the C stack. */
	free(room->block);
}
