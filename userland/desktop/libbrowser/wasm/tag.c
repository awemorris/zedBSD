/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tags of WebAssembly and the exceptions of them (wasm/store.h).
 *
 * A tag is a body shared as a table or a global is: what tells exceptions
 * apart is which body it is, not its type.  An exception is what an object
 * shows: a body the object owns, which refers to its tag and keeps behind
 * itself the numbers and then the references the exception carries, all in
 * one allocation.
 */

#include "vm/internal.h"
#include "wasm/reader.h"
#include "wasm/store.h"

#include <errno.h>

#if VM_HEAP_NEW

/* The numbers begin behind the body of an exception, on a boundary of 8 bytes. */
_Static_assert(sizeof(struct wasm_exception) % 8U == 0U, "the numbers of an exception begin on a boundary of 8 bytes");

static void exception_visit(struct vm_visitor *visitor, struct vm_cell *cell);

/* The class of a tag's body: it refers to nothing. */
static const struct vm_native_class tag_class = {
	{ "wasm-tag", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* The class of an exception's body, which its object owns: it traces its tag and its references. */
static const struct vm_native_class exception_class = {
	{ "wasm-exception", exception_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	VM_NATIVE_OWNED
};

/*
 * Makes a tag of the function type of the process's number, whose parameters
 * an exception of it carries; a tag of a script's (WebAssembly.JSTag) carries
 * one reference and nothing else.
 *
 * The value of its cell is stored in result, which the caller has pinned.
 * Returns 0, EINVAL for a number of no type, for a type with results and for
 * a script's tag of another type than that, or ENOMEM.  It never collects.
 */
int
wasm_tag_new(
	struct vm_heap *heap,
	uint32_t type_number,
	int script,
	vm_value *result)
{
	struct wasm_function_type type;
	struct wasm_tag_body *tag;
	struct vm_native *native;
	uint32_t numbers;
	uint32_t references;
	uint32_t index;
	uint8_t parameter;
	int is_reference;
	int status;

	/* Nothing is made yet. */
	*result = VM_VALUE_UNDEFINED;

	/* The type of the number, which gives nothing back. */
	status = wasm_type_of(type_number, &type);
	if (status != 0)
		return status;
	if (type.results != 0U)
		return EINVAL;

	/* How many of the parameters are numbers (a vector is two) and how many are references. */
	numbers = 0U;
	references = 0U;
	for (index = 0U; index < type.parameters; index++) {
		parameter = type.types[index];
		is_reference = wasm_type_is_reference(parameter);
		if (is_reference != 0)
			references++;
		else if (parameter == WASM_TYPE_V128)
			numbers += 2U;
		else
			numbers++;
	}

	/* A script's tag carries the value thrown, and only it. */
	if (script != 0 && (numbers != 0U || references != 1U))
		return EINVAL;

	/* The body. */
	native = vm_native_new(heap, &tag_class, sizeof(*tag));
	if (native == NULL)
		return ENOMEM;

	/* What it says of the exceptions. */
	tag = (struct wasm_tag_body *)(void *)native;
	tag->type_number = type_number;
	tag->numbers = numbers;
	tag->references = references;
	tag->script = 0U;
	if (script != 0)
		tag->script = 1U;

	/* Succeeded: the value of the body. */
	*result = vm_value_cell(native);
	return 0;
}

/* Reports the body of the tag a value is, or NULL. */
struct wasm_tag_body *
wasm_tag_of(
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
	if (cell->type != &tag_class.cell)
		return NULL;

	/* It is the body. */
	return (struct wasm_tag_body *)(void *)cell;
}

/* Reports the body of the tag an object a script sees shows, or NULL. */
struct wasm_tag_body *
wasm_tag_of_object(
	vm_value value)
{
	struct vm_native *native;

	/* The body of the object, when it is of the class. */
	native = vm_native_of(value, &tag_class);
	if (native == NULL)
		return NULL;

	/* It is the body. */
	return (struct wasm_tag_body *)(void *)native;
}

/*
 * Makes the object of an exception of a tag, with its numbers zero and its
 * references null, for the caller to write before anything else allocates.
 *
 * tag and prototype are slots the collector knows; result, a slot the caller
 * has pinned, gets the object.  Returns 0, EINVAL for a value that is no tag,
 * or ENOMEM.  It may collect.
 */
int
wasm_exception_new(
	struct vm_realm *realm,
	const vm_value *tag,
	const vm_value *prototype,
	vm_value *result)
{
	struct vm_heap *heap;
	const struct wasm_tag_body *body;
	struct wasm_exception *exception;
	struct vm_native *native;
	vm_value *references;
	vm_value made;
	uint32_t index;
	size_t mark;
	size_t size;
	int status;

	/* Nothing is made yet. */
	*result = VM_VALUE_UNDEFINED;

	/* The tag, a fixed cell whose counts say the size. */
	body = wasm_tag_of(*tag);
	if (body == NULL)
		return EINVAL;

	/* Keeps the object in a slot until the body is tied to it. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);

	/* Makes the place of the body before the object. */
	status = vm_native_room(heap);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The object, and then its body, with nothing between them and the tie. */
	status = vm_object_new(heap, vm_object_of(*prototype), &made);
	if (status != 0) {
		vm_native_room_end(heap);
		return vm_pin_return(heap, mark, status);
	}

	size = sizeof(*exception) + (size_t)body->numbers * sizeof(uint64_t) + (size_t)body->references * sizeof(vm_value);
	native = vm_native_new(heap, &exception_class, size);
	if (native == NULL) {
		vm_native_room_end(heap);
		return vm_pin_return(heap, mark, ENOMEM);
	}

	/* The counts come before anything visits; the numbers are zero already. */
	exception = (struct wasm_exception *)(void *)native;
	exception->numbers = body->numbers;
	exception->references = body->references;
	vm_native_tie(heap, native, &vm_object_of(made)->cell);

	/* The tag, and references of null. */
	vm_native_write(heap, native, &exception->tag, *tag);
	references = wasm_exception_references(exception);
	for (index = 0U; index < exception->references; index++)
		vm_native_write(heap, native, &references[index], VM_VALUE_NULL);
	*result = made;

	/* Succeeded: the object shows the body. */
	return vm_pin_return(heap, mark, 0);
}

/* Reports the body of an exception's object, or NULL for any other value. */
struct wasm_exception *
wasm_exception_of_object(
	vm_value value)
{
	struct vm_native *native;

	/* The body of the object, when it is of the class. */
	native = vm_native_of(value, &exception_class);
	if (native == NULL)
		return NULL;

	/* It is the body. */
	return (struct wasm_exception *)(void *)native;
}

/* Reports where an exception's numbers are: behind its body. */
uint64_t *
wasm_exception_numbers(
	struct wasm_exception *exception)
{
	return (uint64_t *)(void *)(exception + 1);
}

/* Reports where an exception's references are: behind its numbers. */
vm_value *
wasm_exception_references(
	struct wasm_exception *exception)
{
	uint64_t *numbers;

	/* Past the numbers. */
	numbers = wasm_exception_numbers(exception);

	/* The references. */
	return (vm_value *)(void *)(numbers + exception->numbers);
}

/* Visits the tag of an exception and the references it carries. */
static void
exception_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_exception *exception;
	vm_value *references;

	/* A body that is all zero has an empty tag and no references. */
	exception = (struct wasm_exception *)(void *)cell;
	vm_visit_value(visitor, &exception->tag);
	references = wasm_exception_references(exception);
	vm_visit_values(visitor, references, exception->references);
}

#endif
