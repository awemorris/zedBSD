/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Exception (wasm/api.h): the constructor, is, getArg and stack.
 *
 * The object of an exception has behind it the body wasm/tag.c makes: its
 * tag, its numbers and its references.  The constructor reads every value
 * before it makes that body, since reading and converting them run scripts.
 * JSTag's exceptions are what scripts throw, so no script makes one.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/store.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>

/* What heads the messages of the constructor and of each member. */
static const char made_who[] = "WebAssembly.Exception()";
static const char is_who[] = "WebAssembly.Exception.is()";
static const char arg_who[] = "WebAssembly.Exception.getArg()";
static const char stack_who[] = "WebAssembly.Exception.stack()";

/* The greatest index getArg takes, that of an unsigned long. */
#define API_INDEX_MOST	4294967295.0

static int exception_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_is(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_get_arg(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_stack_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int exception_receiver(struct vm_realm *realm, const char *who, vm_value this_value, struct wasm_exception **exception);
static int exception_tag_argument(struct vm_realm *realm, const char *who, const char *text, const vm_value *args, unsigned count,
    struct wasm_tag_body **tag);
static int exception_values_new(struct vm_realm *realm, uint32_t count, vm_value *result);
static void exception_values_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void exception_values_finalize(struct vm_heap *heap, struct vm_native *native);
static int exception_read(struct vm_realm *realm, const vm_value *values, const struct wasm_function_type *type,
    const vm_value *held, uint64_t *numbers);
static int exception_options(struct vm_realm *realm, const vm_value *args, unsigned count, int *traced);
static int exception_make(struct vm_realm *realm, const vm_value *tag, const vm_value *prototype, const struct wasm_function_type *type,
    const vm_value *held, const uint64_t *numbers, vm_value *result);
static int exception_trace(struct vm_realm *realm, const vm_value *object);
static int exception_is_reference(uint8_t type);
static int exception_refused(struct vm_realm *realm, const char *who, int kind, const char *text);

/* The class of the body that keeps the references read: it visits them and frees their array. */
static const struct vm_native_class values_class = {
	{ "wasm-exception-values", exception_values_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	exception_values_finalize,
	NULL,
	0U
};

/*
 * Puts Exception, with its prototype's getArg, is and stack, on the namespace
 * object, a slot the collector knows.  The prototype is the intrinsic made
 * before.  Returns 0, or an errno value.
 */
int
wasm_api_install_exception(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	struct vm_object *intrinsic;
	vm_value prototype;
	size_t mark;
	int status;

	/* The prototype of the objects of exceptions is made already. */
	intrinsic = realm->intrinsics[VM_INTRINSIC_WASM_EXCEPTION_PROTOTYPE];
	if (intrinsic == NULL)
		return EINVAL;

	/* Keeps in a slot the prototype while the calls may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);
	prototype = vm_value_cell(intrinsic);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Exception", 2, exception_call, exception_construct,
	    vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* getArg and is, in the order scripts list them. */
	status = wasm_api_add_function(realm, &prototype, "getArg", 2, exception_get_arg);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_add_function(realm, &prototype, "is", 1, exception_is);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* stack, which scripts read and cannot write. */
	status = js_builtin_accessor_flags(realm, vm_object_of(prototype), "stack", exception_stack_get, NULL,
	    VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Exception. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* WebAssembly.Exception() without new, which is a TypeError. */
static int
exception_call(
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
	status = exception_refused(realm, made_who, VM_ERROR_TYPE, "WebAssembly.Exception must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Exception(tag, values, options): an exception of the tag that carries the values. */
static int
exception_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_function_type type;
	struct wasm_tag_body *tag;
	struct vm_object *prototype;
	uint64_t *numbers;
	vm_value new_target;
	vm_value tag_value;
	vm_value prototype_value;
	vm_value values;
	vm_value held;
	vm_value made;
	uint32_t length;
	size_t mark;
	int is_object;
	int traced;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &tag_value);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &values);
	vm_pin_local(realm->heap, &held);
	vm_pin_local(realm->heap, &made);
	new_target = realm->new_target;

	/* The tag, any but JSTag, whose body a slot keeps. */
	status = exception_tag_argument(realm, made_who, "Argument 0 must be a WebAssembly tag", args, count, &tag);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (tag->script) {
		status = exception_refused(realm, made_who, VM_ERROR_TYPE, "Argument 0 cannot be WebAssembly.JSTag");
		return vm_pin_return(realm->heap, mark, status);
	}
	tag_value = vm_value_cell(tag);

	/* The prototype of the class constructed, which reading may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_EXCEPTION_PROTOTYPE], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype_value = vm_value_cell(prototype);

	/* The values, as many as the tag's parameters. */
	if (count > 1U)
		values = args[1];
	is_object = vm_value_is_object(values);
	if (!is_object) {
		status = exception_refused(realm, made_who, VM_ERROR_TYPE, "Exception values must be an iterable object");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = wasm_api_array_length(realm, made_who, "Exception values argument has no length", &values, &length);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_type_of(tag->type_number, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (length != type.parameters) {
		status = exception_refused(realm, made_who, VM_ERROR_TYPE, "Number of exception values does not match signature length");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Where the values read are kept until the exception is made. */
	status = exception_values_new(realm, type.parameters, &held);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	numbers = NULL;
	if (type.parameters != 0U) {
		numbers = calloc(type.parameters, sizeof(*numbers));
		if (numbers == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
	}

	/* Each value, then the options, then the exception; the numbers are freed however this ends. */
	traced = 0;
	status = exception_read(realm, &values, &type, &held, numbers);
	if (status == 0)
		status = exception_options(realm, args, count, &traced);
	if (status == 0)
		status = exception_make(realm, &tag_value, &prototype_value, &type, &held, numbers, &made);
	free(numbers);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The stack of where it was made, when the options ask. */
	if (traced) {
		status = exception_trace(realm, &made);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	*result = made;

	/* Succeeded: the result is the Exception. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* exception.is(tag): whether the exception is of the tag. */
static int
exception_is(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_exception *exception;
	struct wasm_tag_body *tag;
	struct wasm_tag_body *own;
	int status;

	/* The receiver, then the tag. */
	status = exception_receiver(realm, is_who, this_value, &exception);
	if (status != 0)
		return status;
	status = exception_tag_argument(realm, is_who, "Argument 0 must be a WebAssembly.Tag", args, count, &tag);
	if (status != 0)
		return status;

	/* One body is one tag. */
	own = wasm_tag_of(exception->tag);
	*result = VM_VALUE_FALSE;
	if (own == tag)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is made. */
	return 0;
}

/* exception.getArg(tag, index): the value of the index the exception carries, when it is of the tag. */
static int
exception_get_arg(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_function_type type;
	struct wasm_exception *exception;
	struct wasm_tag_body *tag;
	struct wasm_tag_body *own;
	const vm_value *argument;
	vm_value self;
	vm_value reference;
	vm_value made;
	uint64_t bits;
	double number;
	uint32_t index;
	uint32_t before;
	uint32_t numbers;
	uint32_t references;
	uint8_t wanted;
	size_t mark;
	int finite;
	int is_reference;
	int status;

	/* The receiver, then the tag. */
	status = exception_receiver(realm, arg_who, this_value, &exception);
	if (status != 0)
		return status;
	status = exception_tag_argument(realm, arg_who, "Argument 0 must be a WebAssembly.Tag", args, count, &tag);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &self);
	vm_pin_local(realm->heap, &reference);
	vm_pin_local(realm->heap, &made);
	self = this_value;

	/* The index, whose conversion may run a script. */
	argument = &vm_undefined_slot;
	if (count > 1U)
		argument = &args[1];
	status = vm_to_number(realm, *argument, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	finite = isfinite(number);
	if (!finite) {
		status = exception_refused(realm, arg_who, VM_ERROR_TYPE, "Index must be convertible to a valid number");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (number < 0.0) {
		status = exception_refused(realm, arg_who, VM_ERROR_TYPE, "Index must be non-negative");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (number > API_INDEX_MOST) {
		status = exception_refused(realm, arg_who, VM_ERROR_TYPE, "Index must be in the unsigned long range");
		return vm_pin_return(realm->heap, mark, status);
	}
	index = (uint32_t)number;

	/* The exception again, since the script may have collected. */
	exception = wasm_exception_of_object(self);
	own = wasm_tag_of(exception->tag);
	if (own != tag) {
		status = exception_refused(realm, arg_who, VM_ERROR_TYPE, "First argument does not match the exception tag");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = wasm_type_of(tag->type_number, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (index >= type.parameters) {
		status = exception_refused(realm, arg_who, VM_ERROR_RANGE, "Index out of range");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A vector and an exception reference have no value of a script's. */
	wanted = type.types[index];
	if (wanted == WASM_TYPE_V128 || wanted == WASM_TYPE_EXNREF) {
		status = vm_throw_type_error(realm, "type incompatibility when transforming from/to JS");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The value's place, after those of the parameters before it of its kind. */
	numbers = 0U;
	references = 0U;
	for (before = 0U; before < index; before++) {
		is_reference = exception_is_reference(type.types[before]);
		if (is_reference)
			references++;
		else if (type.types[before] == WASM_TYPE_V128)
			numbers += 2U;
		else
			numbers++;
	}

	/* The bits or the reference, as the type says. */
	bits = 0U;
	is_reference = exception_is_reference(wanted);
	if (is_reference)
		reference = wasm_exception_references(exception)[references];
	else
		bits = wasm_exception_numbers(exception)[numbers];
	status = wasm_api_to_js(realm, wanted, bits, reference, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = made;

	/* Succeeded: the value is read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* exception.stack: undefined, but for an exception that has its own. */
static int
exception_stack_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_exception *exception;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an exception has the getter's answer. */
	status = exception_receiver(realm, stack_who, this_value, &exception);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: there is no stack. */
	return 0;
}

/* The body of the exception a member is called on, or a TypeError of who. */
static int
exception_receiver(
	struct vm_realm *realm,
	const char *who,
	vm_value this_value,
	struct wasm_exception **exception)
{
	int status;

	/* The body of the object. */
	*exception = wasm_exception_of_object(this_value);
	if (*exception == NULL) {
		status = exception_refused(realm, who, VM_ERROR_TYPE, "Receiver is not a WebAssembly.Exception");
		return status;
	}

	/* Succeeded: the receiver is an exception. */
	return 0;
}

/* The body of the tag the first argument shows, or a TypeError of who with a text. */
static int
exception_tag_argument(
	struct vm_realm *realm,
	const char *who,
	const char *text,
	const vm_value *args,
	unsigned count,
	struct wasm_tag_body **tag)
{
	int status;

	/* The body of the argument's object. */
	*tag = NULL;
	if (count > 0U)
		*tag = wasm_tag_of_object(args[0]);
	if (*tag == NULL) {
		status = exception_refused(realm, who, VM_ERROR_TYPE, text);
		return status;
	}

	/* Succeeded: the argument is a tag. */
	return 0;
}

/* Makes the body that keeps count references read, empty, into result, a pinned slot. */
static int
exception_values_new(
	struct vm_realm *realm,
	uint32_t count,
	vm_value *result)
{
	struct wasm_api_imports *body;
	struct vm_native *native;

	/* The body, which the caller's slot keeps. */
	native = vm_native_new(realm->heap, &values_class, sizeof(*body));
	if (native == NULL)
		return ENOMEM;
	*result = vm_value_cell(native);
	body = (struct wasm_api_imports *)(void *)native;

	/* One place for each value, all empty until read. */
	body->values = calloc((size_t)count + 1U, sizeof(*body->values));
	if (body->values == NULL)
		return ENOMEM;
	body->count = count;

	/* Succeeded: the places are made. */
	return 0;
}

/* Visits the references read. */
static void
exception_values_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_api_imports *body;

	/* The count is set with the array. */
	body = (struct wasm_api_imports *)(void *)cell;
	vm_visit_values(visitor, body->values, body->count);
}

/* Frees the array of the references read. */
static void
exception_values_finalize(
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

/*
 * Reads and converts each value of an array-like object, in order: a
 * reference goes to the body held, a number to numbers, each at its
 * parameter's place.  Returns 0, VM_THROWN or an errno value.
 */
static int
exception_read(
	struct vm_realm *realm,
	const vm_value *values,
	const struct wasm_function_type *type,
	const vm_value *held,
	uint64_t *numbers)
{
	struct wasm_api_imports *body;
	const char *reason;
	vm_value item;
	vm_value reference;
	uint64_t number;
	uint32_t index;
	uint8_t wanted;
	size_t mark;
	int is_reference;
	int status;

	/* Keeps in slots each value while it is converted. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &reference);
	body = (struct wasm_api_imports *)(void *)vm_value_as_cell(*held);

	/* In order, each read and then converted as its type says. */
	for (index = 0U; index < type->parameters; index++) {
		status = vm_get(realm, *values, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		wanted = type->types[index];
		number = 0U;
		if (wanted == WASM_TYPE_V128) {
			status = exception_refused(realm, made_who, VM_ERROR_TYPE, "Invalid type v128");
		} else if (wanted == WASM_TYPE_EXNREF) {
			reason = "invalid type (ref exn)";
			if (item == VM_VALUE_NULL)
				reason = "invalid type (ref null exn)";
			status = exception_refused(realm, made_who, VM_ERROR_TYPE, reason);
		} else if (wanted == WASM_TYPE_FUNCREF) {
			status = wasm_api_reference(realm, made_who, "", "", wanted, item, &reference);
		} else {
			status = wasm_api_from_js(realm, wanted, item, &number, &reference);
		}
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Where the value is kept. */
		is_reference = exception_is_reference(wanted);
		if (is_reference)
			vm_native_write(realm->heap, &body->native, &body->values[index], reference);
		else
			numbers[index] = number;
	}

	/* Succeeded: the values are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads the options, the third argument: whether a stack is asked for. */
static int
exception_options(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int *traced)
{
	vm_value value;
	vm_key key;
	size_t mark;
	int is_object;
	int status;

	/* Without options there is no stack. */
	*traced = 0;
	if (count < 3U || args[2] == VM_VALUE_UNDEFINED || args[2] == VM_VALUE_NULL)
		return 0;

	/* Any others are an object. */
	is_object = vm_value_is_object(args[2]);
	if (!is_object) {
		status = exception_refused(realm, made_who, VM_ERROR_TYPE, "Argument 2 is not an object");
		return status;
	}

	/* Keeps in a slot the member while it is read. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	key = vm_key_from_ascii(realm->heap, "traceStack");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, args[2], key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*traced = vm_to_boolean(value);

	/* Succeeded: the options are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes the exception of a tag and prototype, both slots, with the values read, into result, a pinned slot. */
static int
exception_make(
	struct vm_realm *realm,
	const vm_value *tag,
	const vm_value *prototype,
	const struct wasm_function_type *type,
	const vm_value *held,
	const uint64_t *numbers,
	vm_value *result)
{
	const struct wasm_api_imports *body;
	struct wasm_exception *exception;
	uint64_t *carried;
	vm_value *references;
	uint32_t index;
	uint32_t number_place;
	uint32_t reference_place;
	int is_reference;
	int status;

	/* The object and its body. */
	status = wasm_exception_new(realm, tag, prototype, result);
	if (status != 0)
		return status;

	/* The values, written before anything else allocates. */
	body = (const struct wasm_api_imports *)(const void *)vm_value_as_cell(*held);
	exception = wasm_exception_of_object(*result);
	carried = wasm_exception_numbers(exception);
	references = wasm_exception_references(exception);
	number_place = 0U;
	reference_place = 0U;
	for (index = 0U; index < type->parameters; index++) {
		is_reference = exception_is_reference(type->types[index]);
		if (is_reference) {
			vm_native_write(realm->heap, &exception->native, &references[reference_place], body->values[index]);
			reference_place++;
		} else {
			carried[number_place] = numbers[index];
			number_place++;
		}
	}

	/* Succeeded: the exception carries the values. */
	return 0;
}

/* Gives an exception, a slot, its own stack property, the text of the call stack here. */
static int
exception_trace(
	struct vm_realm *realm,
	const vm_value *object)
{
	vm_value error;
	vm_value text;
	vm_key key;
	size_t mark;
	int status;

	/* Keeps in slots the error the stack is read of and its text. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &error);
	vm_pin_local(realm->heap, &text);

	/* The text an error made here would tell. */
	status = vm_error_create(realm, VM_ERROR_PLAIN, "", &error);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	key = vm_key_from_ascii(realm->heap, "stack");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, error, key, &text);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Writable and configurable, not enumerable, as a captured stack is. */
	status = vm_property_put_own(realm->heap, object, key, &text, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the exception tells where it was made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Whether a parameter of a type is kept as a reference. */
static int
exception_is_reference(
	uint8_t type)
{
	return type == WASM_TYPE_FUNCREF || type == WASM_TYPE_EXTERNREF || type == WASM_TYPE_EXNREF;
}

/* Throws the error of a kind with a member's heading and a text; VM_THROWN or an errno value. */
static int
exception_refused(
	struct vm_realm *realm,
	const char *who,
	int kind,
	const char *text)
{
	int status;

	/* The error. */
	status = wasm_api_throw(realm, kind, who, text);

	/* Reports the throw. */
	return status;
}
