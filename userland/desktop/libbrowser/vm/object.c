/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Objects: properties found through shapes,
 * elements kept densely, prototypes, arrays and their length, and the
 * order of an object's own keys.
 *
 * A property key is a value: an atom (a string key), a symbol, or an int32
 * index (the keys of array indices below 2^31; larger indices are atoms
 * for now).  An index property with the default attributes lives in the
 * elements, unless the elements would be too sparse; every other property
 * lives in a slot the shape names.  An array's length is its first named
 * property, kept equal to the length field and reaching past every index,
 * whether its key is an int32 or an atom.
 *
 * The functions that only need data properties are here; calling an
 * accessor's getter or setter needs the interpreter, so a
 * get reports an accessor's cell and a set refuses to write through one.
 *
 * Objects made the same way share a shape.  A large ordinary object whose
 * properties change in place takes a layout of its own instead
 * (object_takes_own), which changes where it is (vm/shape.c), so that the
 * change takes no longer for an object of many properties.
 *
 * What may collect here is making an object, replacing one by a larger one
 * (object_grow_slots, object_grow_elements, vm_object_replace), a native object's own
 * operations and the maker of a lazy value.  The common ways through the
 * functions meet none of these and pin nothing: they read the slots they were
 * given, or pin on the way that may collect.
 *
 * Making a cell that never moves (a shape, a symbol, an atom) moves no cell
 * that C code holds by its address.  That is the heap's to keep, whichever way
 * it does (it starts no collection there, or leaves what the C stack holds
 * where it is), and the functions here rely on it that hold an object or a
 * value over the making of a shape, a symbol or a key with no pin:
 * vm_symbol_create, object_reshape, object_make_own, object_mark_deleted,
 * vm_object_order_keys, vm_object_map_attributes, vm_object_add_lazy_accessors
 * (before its pin) and those that call object_reshape.
 */

#define VM_SLOT_API 1

#include "vm/internal.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The fewest slots or elements an object's arrays are made for. */
#define OBJECT_ARRAY_MIN	4U

/* The slots and the elements an object begins with room for (object_first_room). */
struct object_room {
	uint32_t slots;
	uint32_t elements;
};

/* How far past the elements in use a new index may go and still be kept densely (object_index_is_near). */
#define OBJECT_SPARSE_GAP	1024U

/* The largest index kept as an int32 key. */
#define OBJECT_INDEX_MAX	0x7FFFFFFFU

/* The fewest slots an object's shape lays out before a delete marks the key instead of making the path again. */
#define OBJECT_DELETE_MARK_MIN	32U

/*
 * The fewest slots an ordinary object's shape lays out for a change of its
 * properties to give it a layout of its own: more than OBJECT_DELETE_MARK_MIN,
 * and enough that a library's prototypes, of a few tens, go on sharing theirs.
 */
#define OBJECT_OWN_MIN		64U

/* What a test that replaces every object leaves in the old one's fields. */
#define OBJECT_STALE_FILL	0x5A5A5A5AU

static int object_key_is_private(vm_value key);
#if VM_HEAP_NEW
static void object_visit_range(struct vm_visitor *visitor, struct vm_cell *cell, size_t from, size_t to);
#endif
static void object_proxy_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void object_symbol_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void object_accessor_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int object_global_taken(struct vm_realm *realm, struct vm_object **result);
static void object_make_stale(struct vm_heap *heap, struct vm_object *old, struct vm_object *newer);

/* The cell type of plain objects: they hold their shape, prototype, slots and elements. */
const struct vm_cell_type vm_object_type = {
#if VM_HEAP_NEW
	"object", vm_object_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT, object_visit_range, NULL, NULL
#else
	"object", vm_object_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT
#endif
};

/* The cell type of arrays: plain objects whose length follows their elements. */
const struct vm_cell_type vm_array_type = {
#if VM_HEAP_NEW
	"array", vm_object_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT, object_visit_range, NULL, NULL
#else
	"array", vm_object_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT
#endif
};

/* The cell type of symbols: they hold their description. */
const struct vm_cell_type vm_symbol_type = {
	"symbol", object_symbol_trace, NULL, VM_CELL_PRETENURE
};

/* The cell type of accessor pairs: they hold their getter and setter. */
const struct vm_cell_type vm_accessor_type = {
	"accessor", object_accessor_trace, NULL, 0
};

/* Proxy payloads share ordinary object storage and retain two additional managed edges. */
static const struct vm_cell_type object_proxy_type = {
	"proxy", object_proxy_trace, NULL, VM_CELL_SIZED | VM_CELL_OBJECT
};

static struct object_room object_first_room(uint32_t kind, uint32_t slots, uint32_t elements);
static int object_new(struct vm_heap *heap, struct vm_object *prototype, uint32_t kind, uint32_t elements, vm_value *result);
static size_t object_bytes(uint32_t slot_base, uint32_t slots, uint32_t elements);
static uint32_t object_slot_capacity(const struct vm_object *object);
static uint32_t object_more_room(uint32_t held, uint32_t wanted);
static int object_index_is_near(const struct vm_object *object, uint32_t index);
static int object_grow_slots(struct vm_heap *heap, const vm_value *owner, uint32_t count);
static int object_grow_elements(struct vm_heap *heap, const vm_value *owner, uint32_t index);
static int object_reshape(struct vm_heap *heap, struct vm_object *object, vm_value skip, vm_value change, uint32_t attributes);
static int object_mark_deleted(struct vm_heap *heap, struct vm_object *object, vm_value key, uint32_t slot);
static int object_pack_slots(struct vm_heap *heap, struct vm_object *object);
static int object_takes_own(const struct vm_object *object);
static int object_make_own(struct vm_heap *heap, struct vm_object *object, vm_value skip, vm_value change, uint32_t attributes);
static void object_take_layout(struct vm_heap *heap, struct vm_object *object, struct vm_shape *shape, const vm_value *values, uint32_t count);
static int object_make_found(struct vm_object *object, vm_key key, struct vm_property *property);
static struct vm_object *object_chain_at(const vm_value *object, uint32_t depth);
static int object_lazy_settle(struct vm_object *object, vm_key key, struct vm_property *property);
static int object_lazy_layout_make(struct vm_heap *heap, struct vm_shape *from, uint32_t first, uint32_t count, vm_lazy_key name, void *context, uint32_t attributes,
    struct vm_lazy_layout **result);
static int object_is_length(struct vm_object *object, vm_value key);
static void object_sync_length(struct vm_heap *heap, struct vm_object *object);
static int object_array_shrink_keys(struct vm_object *array, uint32_t length, struct wb_vector *keys);
static int object_named_scan(const struct vm_object *object, int *has_index, int *length_writable);
static int object_array_key_compare(const void *left, const void *right);

/* Visits the values a C array keeps (struct vm_value_list, a tracer's context). */
void
vm_value_list_trace(
	struct vm_heap *heap,
	void *context)
{
	const struct vm_value_list *list;
	size_t index;

	/* Each value filled in so far. */
	list = context;
	for (index = 0; index < list->count; index++)
		vm_heap_visit_value(heap, (vm_value *)(uintptr_t)&list->values[index]);
}

/*
 * Tells whether a value is an object that behaves as undefined under typeof,
 * ToBoolean and == (a plain object carrying the HTMLDDA flag).
 */
int
vm_value_is_htmldda(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only a cell can be one. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* Only a plain object carries the flag (a Proxy or a function never does). */
	cell = vm_value_as_cell(value);
	if (cell->type != &vm_object_type)
		return 0;
	return (vm_object_now((struct vm_object *)cell)->flags & VM_OBJECT_HTMLDDA) != 0;
}

/*
 * Tells whether a value is an object (a plain object, an array or a
 * function), as opposed to a primitive.
 */
int
vm_value_is_object(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Numbers and constants are primitives. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* The cell types that are objects. */
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_object_type)
		return 1;
	if (cell->type == &vm_array_type)
		return 1;
	if (cell->type == &vm_function_type)
		return 1;
	if (cell->type == &vm_promise_type)
		return 1;
	if (cell->type == &object_proxy_type)
		return 1;

	/* Strings and symbols are primitives. */
	return 0;
}

/*
 * Tells whether a value is a string.
 */
int
vm_value_is_string(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only cells are strings. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* A string cell. */
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_string_type)
		return 1;

	/* Another cell. */
	return 0;
}

/*
 * Tells whether a key is an array index (an int32 key that is not
 * negative) and reports the index.  An index of 2^31 or more is an atom
 * key, which only vm_key_array_index recognizes.
 */
int
vm_value_is_array_index(
	vm_value key,
	uint32_t *index)
{
	int32_t number;
	int is_int32;

	/* Only int32 keys are indices. */
	is_int32 = vm_value_is_int32(key);
	if (!is_int32)
		return 0;

	/* A negative int32 is no index. */
	number = vm_value_as_int32(key);
	if (number < 0)
		return 0;

	/* Reports the index. */
	*index = (uint32_t)number;
	return 1;
}

/*
 * Makes the property key of a string: an int32 when the string is an array
 * index in canonical form ("0", "17", never "017") below 2^31, its atom
 * otherwise.  No cell that moves is made.
 */
int
vm_key_from_text(
	struct vm_heap *heap,
	const struct vm_text *text,
	vm_value *key)
{
	struct vm_string *atom;
	uint64_t number;
	size_t length;
	size_t index;
	uint16_t unit;
	uint16_t first;
	int canonical;

	/* Digits only, without a leading zero (but "0" itself), below 2^31. */
	canonical = 0;
	length = vm_text_length(text);
	if (length != 0 && length <= 10U)
		canonical = 1;
	number = 0;
	for (index = 0; canonical && index < length; index++) {
		unit = vm_text_at(text, index);
		if (unit < '0' || unit > '9')
			canonical = 0;
		number = number * 10U + (uint64_t)(unit - '0');
	}

	/* A leading zero makes a string that is not the index's canonical form. */
	first = 0;
	if (length != 0)
		first = vm_text_at(text, 0);
	if (canonical && length > 1U && first == '0')
		canonical = 0;

	/* An index past int32 stays a string. */
	if (canonical && number > OBJECT_INDEX_MAX)
		canonical = 0;

	/* An index is its int32. */
	if (canonical) {
		*key = vm_value_int32((int32_t)number);
		return 0;
	}

	/* Any other string is its atom. */
	atom = vm_atom_from_text(heap, text);
	if (atom == NULL)
		return ENOMEM;

	/* Succeeded: the key is the atom. */
	*key = vm_value_cell(atom);
	return 0;
}

/*
 * Makes the property key of a name given by its units, which no collection
 * moves, as vm_key_from_text does of a string.  A name that is an atom
 * already makes no cell, which is what a compiler wants for the names it sees
 * again and again.
 */
int
vm_key_from_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	vm_value *key)
{
	const struct vm_string *string;
	struct vm_string *atom;
	vm_value made;
	size_t mark;
	int error;

	/* A name that starts with a digit may be an index, which the string's own rule tells. */
	if (length != 0 && units[0] >= '0' && units[0] <= '9') {
		mark = vm_pin_enter(heap);
		vm_pin_local(heap, &made);
		error = vm_string_new_units(heap, units, length, &made);
		if (error == 0) {
			string = (const struct vm_string *)(const void *)vm_value_as_cell(made);
			error = vm_key_from_text(heap, vm_text_of_string(string), key);
		}
		vm_pin_leave(heap, mark);
		return error;
	}

	/* Any other name is its atom. */
	atom = vm_atom_from_units(heap, units, length);
	if (atom == NULL)
		return ENOMEM;

	/* Succeeded: the key is the atom. */
	*key = vm_value_cell(atom);
	return 0;
}

/*
 * Makes the property key of an ASCII name that is not an index (the
 * engine's own names); VM_VALUE_EMPTY when out of memory.
 */
vm_value
vm_key_from_ascii(
	struct vm_heap *heap,
	const char *ascii)
{
	struct vm_string *atom;

	/* The name's atom. */
	atom = vm_atom_from_ascii(heap, ascii);
	if (atom == NULL)
		return VM_VALUE_EMPTY;

	/* Reports its value. */
	return vm_value_cell(atom);
}

/*
 * Makes an empty object with a prototype (NULL for none).
 */
int
vm_object_new(
	struct vm_heap *heap,
	struct vm_object *prototype,
	vm_value *result)
{
	int error;

	/* Nothing is known of what it will hold. */
	error = object_new(heap, prototype, VM_KIND_OBJECT, 0U, result);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the object. */
	return 0;
}

/*
 * Makes an arguments object with a prototype and room for the values it is
 * about to be given, which are holes until then.
 */
int
vm_object_new_arguments(
	struct vm_heap *heap,
	struct vm_object *prototype,
	uint32_t count,
	vm_value *result)
{
	int error;

	/* It is given its values one by one, without being replaced for them. */
	error = object_new(heap, prototype, VM_KIND_ARGUMENTS, count, result);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the object. */
	return 0;
}

/* Makes an empty object of a kind with a prototype (NULL for none), which is about to be given some elements. */
static int
object_new(
	struct vm_heap *heap,
	struct vm_object *prototype,
	uint32_t kind,
	uint32_t elements,
	vm_value *result)
{
	struct vm_object *object;
	vm_value parent;
	size_t mark;
	int error;

	/* The prototype is read after the allocation, which may collect. */
	mark = vm_pin_enter(heap);
	parent = vm_value_cell(prototype);
	vm_pin_argument(heap, &parent);

	/* The cell. */
	object = vm_object_alloc(heap, &vm_object_type, VM_SLOT_BASE(struct vm_object), kind, 0U, elements);
	if (object == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* Its empty shape and its prototype, which collects nothing. */
	error = vm_object_init(heap, object, VM_SLOT_BASE(struct vm_object), (struct vm_object *)(void *)vm_value_as_cell(parent));
	if (error != 0)
		goto cleanup;

	/* Only a whole object is given to the caller. */
	*result = vm_value_cell(object);

cleanup:
	/* The prototype is the object's now, or the caller's alone again. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the object. */
	return 0;
}

/*
 * Makes a realm's global object: an empty object with a prototype, made among
 * the old cells and large enough to become a Proxy in place
 * (vm_realm_give_over).
 */
int
vm_object_new_window(
	struct vm_heap *heap,
	struct vm_object *prototype,
	vm_value *result)
{
	struct vm_object *object;
	vm_value parent;
	size_t mark;
	int error;

	/* The prototype is read after the allocation, which may collect. */
	mark = vm_pin_enter(heap);
	parent = vm_value_cell(prototype);
	vm_pin_argument(heap, &parent);

	/* The cell, old as the structures that keep a global by address require; with its first slots it is no smaller than a Proxy's. */
	vm_heap_pretenure_begin(heap);
	object = vm_object_alloc(heap, &vm_object_type, VM_SLOT_BASE(struct vm_object), VM_KIND_OBJECT, 0U, 0U);
	vm_heap_pretenure_end(heap);
	if (object == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	assert(object->elements_at >= VM_SLOT_BASE(struct vm_proxy));

	/* Its empty shape and its prototype, which collects nothing. */
	error = vm_object_init(heap, object, VM_SLOT_BASE(struct vm_object), (struct vm_object *)(void *)vm_value_as_cell(parent));
	if (error != 0)
		goto cleanup;

	/* Only a whole object is given to the caller. */
	*result = vm_value_cell(object);

cleanup:
	/* The prototype is the object's now, or the caller's alone again. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the global object. */
	return 0;
}

/*
 * Makes an empty array with a prototype.
 */
int
vm_array_new(
	struct vm_heap *heap,
	struct vm_object *prototype,
	vm_value *result)
{
	struct vm_object *array;
	vm_value parent;
	vm_value made;
	vm_value length;
	vm_key key;
	size_t mark;
	int error;

	/* The prototype is read after the allocation, and the array after its first property is added. */
	mark = vm_pin_enter(heap);
	parent = vm_value_cell(prototype);
	vm_pin_argument(heap, &parent);
	vm_pin_local(heap, &made);

	/* The cell. */
	array = vm_object_alloc(heap, &vm_array_type, VM_SLOT_BASE(struct vm_object), VM_KIND_ARRAY, 0U, 0U);
	if (array == NULL) {
		error = ENOMEM;
		goto cleanup;
	}
	made = vm_value_cell(array);

	/* Its empty shape and its prototype. */
	error = vm_object_init(heap, array, VM_SLOT_BASE(struct vm_object), (struct vm_object *)(void *)vm_value_as_cell(parent));
	if (error != 0)
		goto cleanup;
	array->flags |= VM_OBJECT_ARRAY;

	/* Stores the zero length. */
	key = vm_common_key(heap, VM_COMMON_KEY_LENGTH);
	length = vm_value_int32(0);
	error = vm_object_add_named(heap, &made, key, &length, VM_PROPERTY_WRITABLE);
	if (error != 0)
		goto cleanup;

	/* Only a whole array is given to the caller. */
	*result = made;

cleanup:
	/* An array that is not whole is nobody's. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the array. */
	return 0;
}

/*
 * Makes a Proxy of a target with a handler; either that is no object is a
 * TypeError.  Whether it can be called and constructed with is settled here,
 * by the target.
 */
int
vm_proxy_new(
	struct vm_realm *realm,
	vm_value target,
	vm_value handler,
	vm_value *result)
{
	struct vm_proxy *proxy;
	size_t mark;
	int is_object;
	int callable;
	int constructor;
	int status;

	/* The target and the handler are read after the allocation, which may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);

	/* Both Proxy protocol participants must be objects. */
	is_object = vm_value_is_object(target);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Proxy target must be an object");
		goto cleanup;
	}

	/* Validate the handler independently before allocating the record. */
	is_object = vm_value_is_object(handler);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Proxy handler must be an object");
		goto cleanup;
	}

	/* What the target can do stays the Proxy's, even once it is revoked. */
	callable = vm_value_is_callable(target);
	constructor = vm_value_is_constructor(target);

	/* The cell. */
	proxy = (struct vm_proxy *)(void *)vm_object_alloc(realm->heap, &object_proxy_type, VM_SLOT_BASE(struct vm_proxy), VM_KIND_PROXY, 0U, 0U);
	if (proxy == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Its own fields, and those of an object with no prototype. */
	proxy->target = target;
	proxy->handler = handler;
	proxy->callable = callable;
	proxy->constructor = constructor;
	proxy->object.internal = VM_VALUE_UNDEFINED;
	status = vm_object_init(realm->heap, &proxy->object, VM_SLOT_BASE(struct vm_proxy), NULL);
	if (status != 0)
		goto cleanup;

	/* Only a whole Proxy is given to the caller. */
	*result = vm_value_cell(proxy);

cleanup:
	/* The Proxy holds the target and the handler now. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller has the Proxy. */
	return 0;
}

/*
 * Gives a realm a new global object and turns the old one into a Proxy, in
 * the same cell, so that what holds the old one goes on holding the Proxy.
 * The new cell takes what the old global held and becomes realm->global; the
 * old one takes the fields of proxy (made by vm_proxy_new) and keeps its
 * identity, by which maps find it.  realm->shown stays the old cell.  The
 * caller keeps the realm.  Reports 0, EINVAL when the cells cannot trade
 * places, or ENOMEM; a failure changes nothing.
 */
int
vm_realm_give_over(
	struct vm_realm *realm,
	vm_value proxy)
{
	struct vm_heap *heap;
	struct vm_cell *cell;
	struct vm_object *global;
	struct vm_object *taken;
	struct vm_proxy *turned;
	struct vm_proxy *from;
	size_t mark;
	int is_object;
	int error;

	/* The Proxy is a young cell, which the allocation below may move. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &proxy);
	error = EINVAL;

	/* A Proxy is wanted. */
	is_object = vm_value_is_object(proxy);
	if (!is_object)
		goto cleanup;
	cell = &vm_object_of(proxy)->cell;
	if (cell->type != &object_proxy_type)
		goto cleanup;

	/* Only a plain global that is still the shown one can become it. */
	realm->global = vm_object_now(realm->global);
	realm->shown = vm_object_now(realm->shown);
	if (realm->global->cell.type != &vm_object_type || realm->shown != realm->global)
		goto cleanup;

	/* A cell may change its type only when the collector sweeps both alike. */
	if (object_proxy_type.finalize != vm_object_type.finalize || object_proxy_type.flags != vm_object_type.flags)
		goto cleanup;

	/* The new global, which takes what the old one holds before the Proxy's fields are written where it was. */
	error = object_global_taken(realm, &taken);
	if (error != 0)
		goto cleanup;
	vm_no_gc_begin(heap);

	/* The cells are read only now, after the last collection. */
	global = realm->global;
	turned = (struct vm_proxy *)global;
	from = (struct vm_proxy *)(void *)vm_object_of(proxy);

	/* The old cell takes every field of a new Proxy but its identity, keeping nothing of the old global; the rest of the cell is not used. */
	turned->object.shape = from->object.shape;
	turned->object.link.prototype = VM_VALUE_NULL;
	turned->object.elements_at = VM_SLOT_BASE(struct vm_proxy);
	turned->object.length = 0;
	turned->object.element_capacity = 0;
	turned->object.kind = VM_KIND_PROXY;
	turned->object.reserved = 0;
	turned->object.internal = VM_VALUE_UNDEFINED;
	turned->object.native_operations = NULL;
	turned->object.flags = 0;
	turned->target = from->target;
	turned->handler = from->handler;
	turned->callable = from->callable;
	turned->constructor = from->constructor;

	/* The type last, once every field reads as a Proxy's. */
	turned->object.cell.type = &object_proxy_type;
	realm->global = taken;

	/*
	 * The old cell's new references are recorded.  The new global, made just
	 * now, needs none for its first stores (its card is dirty from its making,
	 * and nothing is collected until they are done), and the realm's fields
	 * take none (realm.c).
	 */
	vm_heap_barrier(heap, &turned->object.cell, turned->object.shape);
	vm_heap_barrier_value(heap, &turned->object.cell, turned->target);
	vm_heap_barrier_value(heap, &turned->object.cell, turned->handler);
	vm_no_gc_end(heap);
	error = 0;

cleanup:
	/* The old cell holds the target and the handler now, or nothing changed. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: realm->global is the new cell, realm->shown the Proxy. */
	return 0;
}

/*
 * Hands the window a realm shows on to another realm's global: what holds the
 * old cell from now on holds window.  The new cell takes what the old global
 * held and becomes realm->global, and realm->shown is window; the old cell is
 * stale, standing for window.  The caller keeps window.  Reports 0, EINVAL
 * when the realm's window is not the one it shows or either is not a plain
 * object, or ENOMEM; a failure changes nothing.
 */
int
vm_realm_hand_on(
	struct vm_realm *realm,
	struct vm_object *window)
{
	struct vm_heap *heap;
	struct vm_object *old;
	struct vm_object *taken;
	vm_value given;
	size_t mark;
	int error;

	/* The window given is read again after the allocation below. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	given = vm_value_cell(window);
	vm_pin_argument(heap, &given);
	error = EINVAL;

	/* Only a plain global that is still the shown one is handed on, to another plain object. */
	realm->global = vm_object_now(realm->global);
	realm->shown = vm_object_now(realm->shown);
	window = vm_object_of(given);
	if (realm->shown != realm->global || realm->global == window)
		goto cleanup;
	if (realm->global->cell.type != &vm_object_type || window->cell.type != &vm_object_type)
		goto cleanup;

	/* The new global, which takes what the old one holds. */
	error = object_global_taken(realm, &taken);
	if (error != 0)
		goto cleanup;
	vm_no_gc_begin(heap);

	/* The cells are read only now, after the last collection. */
	old = realm->global;
	window = vm_object_of(given);

	/* The old global stands for the window, and the realm goes on with what it held. */
	realm->global = taken;
	realm->shown = window;
	error = vm_object_stand_for(heap, old, window);
	assert(error == 0);
	vm_no_gc_end(heap);

cleanup:
	/* The window given is held by what holds it now, or nothing changed. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the realm's old window is the one given. */
	return 0;
}

/*
 * Makes a plain object or a Proxy stale, so that what refers to it from now on
 * refers to window; the old object's own properties and, of a Proxy, its target
 * and handler are gone.  It makes no cell and does not collect.  0 (also when
 * they are one object already), or EINVAL when old is neither.
 */
int
vm_object_stand_for(
	struct vm_heap *heap,
	struct vm_object *old,
	struct vm_object *window)
{
	/* The objects in use, for the caller may have ones that were replaced. */
	old = vm_object_now(old);
	window = vm_object_now(window);
	if (old == window)
		return 0;

	/* Only an object whose own state no script keeps apart from the cell can be given up. */
	if (old->cell.type != &vm_object_type && old->cell.type != &object_proxy_type)
		return EINVAL;

	/* The old cell stands for the window; the reference is recorded, and the running script takes the window where it has the old value. */
	object_make_stale(heap, old, window);
	vm_heap_barrier_value(heap, &old->cell, old->link.newer);
	if (!vm_heap_grows_always(heap))
		vm_interpreter_follow(heap, vm_value_cell(old), vm_value_cell(window));

	/* Succeeded: old stands for window. */
	return 0;
}

/*
 * Revokes a private managed Proxy and releases both protocol ownership edges.
 */
int
vm_proxy_revoke(
	struct vm_realm *realm,
	vm_value value)
{
	struct vm_object *object;
	struct vm_proxy *proxy;
	int is_object;
	int status;

	/* Script values cannot forge a native Proxy record through their prototype. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Proxy revocation requires a native Proxy");
		return status;
	}

	/* Inspect the native kind only after establishing object identity. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PROXY) {
		status = vm_throw_type_error(realm, "Proxy revocation requires a native Proxy");
		return status;
	}

	/* Clearing both slots is idempotent and prevents later Get operations from entering the handler. */
	proxy = (struct vm_proxy *)object;
	proxy->target = VM_VALUE_NULL;
	proxy->handler = VM_VALUE_NULL;

	/* Succeeded: no future read can use the retired protocol participants. */
	return 0;
}

/*
 * Gives a new object (vm_object_alloc) its layout, which names no property
 * yet, and its prototype (NULL for none).  slot_base is the VM_SLOT_BASE of
 * the structure the cell was made for.
 */
int
vm_object_init(
	struct vm_heap *heap,
	struct vm_object *object,
	uint32_t slot_base,
	struct vm_object *prototype)
{
	/* The empty shape of the objects whose slots begin there. */
	object->shape = vm_shape_root(heap, slot_base);

	/* The prototype in use, if any; the new object needs no barrier. */
	object->link.prototype = VM_VALUE_NULL;
	if (prototype != NULL)
		object->link.prototype = vm_value_cell(vm_object_now(prototype));
	object->native_operations = NULL;

	/* Succeeded: the object is ready for properties. */
	return 0;
}

/*
 * Allocates an object's cell with room for the properties and the elements
 * its maker is about to give it, each 0 when it does not know of any, or with
 * the room its kind begins with: the structure, whose slots begin at
 * slot_base, the slots and the elements, all of them empty.  The
 * kind and the places are set; the layout and the prototype are for
 * vm_object_init.  NULL when there is no memory.
 */
struct vm_object *
vm_object_alloc(
	struct vm_heap *heap,
	const struct vm_cell_type *type,
	uint32_t slot_base,
	uint32_t kind,
	uint32_t slots,
	uint32_t elements)
{
	struct object_room room;
	struct vm_object *object;

	/* The cell comes zeroed, which is empty for every slot and element. */
	room = object_first_room(kind, slots, elements);
	object = vm_heap_alloc(heap, type, object_bytes(slot_base, room.slots, room.elements));
	if (object == NULL)
		return NULL;

	/* Where the elements begin, and so where the slots end. */
	object->elements_at = slot_base + room.slots * (uint32_t)sizeof(vm_value);
	object->element_capacity = room.elements;
	object->kind = (uint16_t)kind;
	return object;
}

/*
 * Decides how many slots and elements an object of a kind begins with, whose
 * maker is about to give it some (0 when it does not know of any).  It
 * is the only place that does: an object that needs more later is replaced
 * by a larger one (object_more_room).
 */
static struct object_room
object_first_room(
	uint32_t kind,
	uint32_t slots,
	uint32_t elements)
{
	struct object_room room;

	/* Most objects get a few named properties, and no elements but those its maker knows of. */
	room.slots = OBJECT_ARRAY_MIN;
	room.elements = elements;

	/* An array has one named property, its length, and at least one element's room, by which its fast paths know that it is not stale. */
	if (kind == VM_KIND_ARRAY) {
		room.slots = 1U;
		if (elements < OBJECT_ARRAY_MIN)
			room.elements = OBJECT_ARRAY_MIN;
	}

	/* Scripts seldom give a promise or a Proxy a property of its own. */
	if (kind == VM_KIND_PROMISE || kind == VM_KIND_PROXY)
		room.slots = 0U;

	/* What its maker knows says more than its kind. */
	if (slots != 0U)
		room.slots = slots;
	return room;
}

/* Decides how many slots, or elements, an object with room for some gets when it needs room for more: twice as many, so that its replacements are few. */
static uint32_t
object_more_room(
	uint32_t held,
	uint32_t wanted)
{
	uint32_t room;

	/* Twice the room, at least a few and at least what is needed. */
	room = OBJECT_ARRAY_MIN;
	if (held > UINT32_MAX / 2U) {
		room = UINT32_MAX;
	} else if (held * 2U > room) {
		room = held * 2U;
	}
	if (room < wanted)
		room = wanted;
	return room;
}

/*
 * Tells whether an index is kept in an object's elements: it has a place
 * there, or is a little past those in use.  The room counts no more than
 * those in use do, for it grows to twice what was needed: with indices that
 * double, as the bits of an enumeration's flags do, each would be near the
 * room that the one before it had made.
 */
static int
object_index_is_near(
	const struct vm_object *object,
	uint32_t index)
{
	uint32_t used;

	/* It has a place. */
	if (index < object->element_capacity)
		return 1;

	/* An array's length may be far past its elements. */
	used = object->length;
	if (used > object->element_capacity)
		used = object->element_capacity;

	/* It has none; one is made for it when it is near. */
	if ((uint64_t)index <= (uint64_t)used + OBJECT_SPARSE_GAP)
		return 1;
	return 0;
}

/* Reports the size of an object's cell. */
static size_t
object_bytes(
	uint32_t slot_base,
	uint32_t slots,
	uint32_t elements)
{
	/* The structure, the slots and the elements follow one another. */
	return slot_base + ((size_t)slots + elements) * sizeof(vm_value);
}

/* Reports how many slots an object has room for. */
static uint32_t
object_slot_capacity(
	const struct vm_object *object)
{
	/* They end where the elements begin. */
	return (object->elements_at - vm_shape_slot_base(object->shape)) / (uint32_t)sizeof(vm_value);
}

/*
 * Replaces the object of a slot the collector knows by one with room for
 * more slots or elements (never fewer than it has of either), and writes the
 * new one's value into the slot.  The old cell is stale from then on: what
 * else refers to it finds the new object by it (vm_object_of).  The slot has
 * the same object as before, so its owner may have given it to be read only.
 *
 * 0, or ENOMEM with the object as it was.  It may collect.
 */
int
vm_object_replace(
	struct vm_heap *heap,
	const vm_value *slot,
	uint32_t slots,
	uint32_t elements)
{
	struct vm_object *old;
	struct vm_object *made;
	struct vm_object *passed;
	const struct vm_cell_type *type;
	vm_value next;
	uint64_t room;
	uint32_t slot_base;
	int young;
#if VM_HEAP_NEW
	struct vm_native *native;
	int owned_native;
	int error;
#endif

	/* The places in a cell are 32-bit numbers, and its size is one the machine can say. */
	old = vm_object_of(*slot);
	type = old->cell.type;
	slot_base = vm_shape_slot_base(old->shape);
	assert(slots >= object_slot_capacity(old) && elements >= old->element_capacity);
	if (slots > (UINT32_MAX - slot_base) / (uint32_t)sizeof(vm_value))
		return ENOMEM;
	room = slot_base + ((uint64_t)slots + elements) * sizeof(vm_value);
	if (room > SIZE_MAX / 2U)
		return ENOMEM;

#if VM_HEAP_NEW
	/* Reserves a slot in the young owned-body list before allocating when an owned body will be re-tied. */
	owned_native = 0;
	if ((old->cell.gc & VM_GC_NATIVE) != 0U) {
		native = ((struct vm_object_head *)(void *)old)->body.native;
		if (vm_cell_is_owned(&native->cell)) {
			error = vm_native_room(heap);
			if (error != 0)
				return ENOMEM;
			owned_native = 1;
		}
	}
#endif

	/* The new cell, zeroed, which is empty for every slot and element; an old object's is old, for C code may keep the object by its address. */
	young = vm_heap_is_young(heap, old);
	if (!young)
		vm_heap_pretenure_begin(heap);
	made = vm_heap_alloc(heap, type, (size_t)room);
	if (!young)
		vm_heap_pretenure_end(heap);
	if (made == NULL) {
#if VM_HEAP_NEW
		if (owned_native)
			vm_native_room_end(heap);
#endif
		return ENOMEM;
	}

	/* The object may have moved, or have been made old, as the cell was made. */
	old = vm_object_of(*slot);

	/* Everything but the header and where the elements begin: the structure, whatever type it is of, the slots and the elements. */
	memcpy((unsigned char *)made + sizeof(struct vm_cell), (const unsigned char *)old + sizeof(struct vm_cell), old->elements_at - sizeof(struct vm_cell));
	made->elements_at = slot_base + slots * (uint32_t)sizeof(vm_value);
	made->element_capacity = elements;
	memcpy(vm_object_elements(made), vm_object_elements(old), (size_t)old->element_capacity * sizeof(vm_value));

#if VM_HEAP_NEW
	/* Re-ties any native body to the replacement before the old cell becomes stale. */
	if ((old->cell.gc & VM_GC_NATIVE) != 0U) {
		native = ((struct vm_object_head *)(void *)old)->body.native;
		vm_native_tie(heap, native, &made->cell);
	}
#endif

	/* The old cell stands for the new one; no shape or element of it is found any more. */
	object_make_stale(heap, old, made);

	/* Either may be old and refer to a young cell now. */
	vm_heap_barrier_owner(heap, &made->cell);
	vm_heap_barrier_value(heap, &old->cell, old->link.newer);

	/* The ones that led from the slot's value to the old cell lead to the new one, so that a reference that is kept long stays one step from it. */
	passed = (struct vm_object *)(void *)vm_value_as_cell(*slot);
	while (passed != old) {
		next = passed->link.newer;
		vm_write(heap, passed, &passed->link.newer, vm_value_cell(made));
		passed = (struct vm_object *)(void *)vm_value_as_cell(next);
	}

	/* What the running script has at hand has it too (the test of replacing objects leaves it the old values). */
	if (!vm_heap_grows_always(heap))
		vm_interpreter_follow(heap, vm_value_cell(old), vm_value_cell(made));

	/* Succeeded: the slot has the object in use. */
	*(vm_value *)(uintptr_t)slot = vm_value_cell(made);
	return 0;
}

/*
 * Makes a symbol with a description (a string value or undefined).
 */
struct vm_symbol *
vm_symbol_create(
	struct vm_heap *heap,
	vm_value description)
{
	struct vm_symbol *symbol;

	/* The cell; the description, which nothing pins, relies on the making of a cell that never moves to move nothing. */
	symbol = vm_heap_alloc(heap, &vm_symbol_type, sizeof(*symbol));
	if (symbol == NULL)
		return NULL;

	/* Its description, which it keeps. */
	symbol->description = description;
	symbol->private_name = 0;

	/* Succeeded: the symbol. */
	return symbol;
}

/*
 * Makes the pair of a getter and a setter an accessor property holds (each a
 * function or undefined).
 */
int
vm_accessor_new(
	struct vm_heap *heap,
	vm_value getter,
	vm_value setter,
	vm_value *result)
{
	struct vm_accessor *accessor;
	size_t mark;
	int error;

	/* The two functions are read after the allocation, which may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &getter);
	vm_pin_argument(heap, &setter);

	/* The cell. */
	error = 0;
	accessor = vm_heap_alloc(heap, &vm_accessor_type, sizeof(*accessor));
	if (accessor == NULL) {
		error = ENOMEM;
		goto cleanup;
	}

	/* The pair, with the two functions where they are now. */
	accessor->getter = getter;
	accessor->setter = setter;
	*result = vm_value_cell(accessor);

cleanup:
	/* The pair holds the two functions now: nothing reads them after this. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the pair. */
	return 0;
}

/*
 * Finds an own native or stored property, preserving fallible lookup outcomes.
 */
int
vm_property_find_own(
	const vm_value *object,
	vm_key key,
	struct vm_property *property)
{
	struct vm_object *owner;
	int found;

	/* Native policy may expose a virtual value without creating a stored property. */
	owner = vm_object_of(*object);
	if (owner->native_operations != NULL && owner->native_operations->get_own != NULL) {
		found = owner->native_operations->get_own(owner, key, property);

		/* It may have made objects, whether it found the property or not. */
		owner = vm_object_of(*object);
		if (found < 0)
			return found;
		if (found > 0) {
			property->holder = owner;
			return 1;
		}
	}

	/* Missing virtual properties continue into the ordinary own storage. */
	found = vm_object_get_own_ordinary(owner, key, property);
	if (found == 0)
		return 0;

	/* A value made later is made now, before anyone reads it. */
	if (vm_value_is_lazy(*property->value)) {
		found = object_make_found(owner, key, property);
		return found;
	}

	/* Succeeded: the own property is available. */
	return 1;
}

/*
 * Finds an own native or stored property's attributes, as vm_property_find_own
 * finds the property, without making a value made later (a global object's
 * data or another object's accessor): 1 with the attributes, 0 when there is
 * none, or a negative errno.
 */
int
vm_property_own_attributes(
	const vm_value *object,
	vm_key key,
	uint32_t *attributes)
{
	struct vm_object *owner;
	struct vm_property property;
	uint32_t index;
	uint32_t slot;
	int found;

	/* Native policy answers first, as for the property itself. */
	*attributes = 0;
	owner = vm_object_of(*object);
	if (owner->native_operations != NULL && owner->native_operations->get_own != NULL) {
		found = owner->native_operations->get_own(owner, key, &property);
		if (found < 0)
			return found;
		if (found > 0) {
			*attributes = property.attributes;
			return 1;
		}

		/* It may have made objects before it found nothing. */
		owner = vm_object_of(*object);
	}

	/* An index with a value in the elements (as vm_object_get_own_ordinary finds it). */
	if (vm_value_is_array_index(key, &index) && index < owner->element_capacity && vm_object_elements(owner)[index] != VM_VALUE_EMPTY) {
		*attributes = VM_PROPERTY_DEFAULT;
		return 1;
	}

	/* Otherwise the shape's attributes, the slot's value untouched. */
	if (!vm_shape_find(owner->shape, key, &slot, attributes)) {
		*attributes = 0;
		return 0;
	}
	return 1;
}

/*
 * Has the value made of a stored property that was found with one made later:
 * 1 with the property of the object as it is then, or a failure (a negative
 * errno; a maker's throw or termination goes up as it is).
 */
static int
object_make_found(
	struct vm_object *object,
	vm_key key,
	struct vm_property *property)
{
	int error;

	/* The maker's value takes its place in the object. */
	error = object_lazy_settle(object, key, property);
	if (error == VM_THROWN || error == VM_TERMINATED)
		return error;
	if (error != 0)
		return -error;

	/* Succeeded: the property holds its value. */
	return 1;
}

/*
 * Makes the value of a property that holds a lazy value (the realm the
 * object's internal value names makes it: a global object's data, or an
 * accessor added by vm_object_add_lazy_accessors) and stores it in the slot,
 * which the property, with its object, then points to again.  The maker may
 * allocate, collect and run the built-ins written in the language (never a
 * page's script), so the object and its slots are read again afterwards.
 * The outermost value made gets the stack room kept back from scripts
 * (vm_realm_headroom), so that a script that used up the stack still reads
 * the name as it would have.  The maker may read the global object's other
 * lazy values; a read of one that is being made already (the maker reading
 * its own name, directly or through another) fails with ELOOP instead of
 * recurring without a bound.  An accessor whose maker gives no accessor
 * cell, or whose realm has no maker, is made with no getter and no setter;
 * such a data property reads as undefined.  0,
 * or with the slot as it was an error number, VM_THROWN (the maker threw,
 * the exception is the realm's) or VM_TERMINATED.
 */
static int
object_lazy_settle(
	struct vm_object *object,
	vm_key key,
	struct vm_property *property)
{
	const struct vm_lazy_frame *making;
	struct vm_lazy_frame frame;
	struct vm_realm *realm;
	struct vm_shape *shape;
	uint32_t number;
	uint32_t slot;
	uint32_t attributes;
	vm_value owner;
	vm_value value;
	size_t mark;
	int is_accessor;
	int is_global;
	int is_made;
	int is_cell;
	int error;

	/* The realm the object names makes the value; only a global object's data may be made later. */
	if (!vm_value_is_cell(object->internal))
		return EINVAL;
	realm = (struct vm_realm *)vm_value_as_cell(object->internal);
	is_accessor = (property->attributes & VM_PROPERTY_ACCESSOR) != 0U;
	owner = vm_value_cell(object);
	is_global = vm_same_object(vm_value_cell(realm->global), owner);
	if (!is_accessor && !is_global)
		return EINVAL;
	number = vm_value_lazy_number(*property->value);

	/* A value read again while it is being made is a loop. */
	for (making = realm->lazy_making; making != NULL; making = making->outer) {
		if (making->number == number)
			return ELOOP;
	}

	/* The object is read again after the maker, whose value is held until the object has it. */
	shape = object->shape;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &owner);
	vm_pin_local(realm->heap, &value);

	/* The maker runs with the value noted as being made. */
	error = 0;
	if (realm->lazy_make != NULL) {
		frame.outer = realm->lazy_making;
		frame.number = number;
		if (frame.outer == NULL)
			vm_realm_headroom(realm, 1);
		realm->lazy_making = &frame;
		error = realm->lazy_make(realm, number, &value);
		realm->lazy_making = frame.outer;
		if (frame.outer == NULL)
			vm_realm_headroom(realm, 0);
		if (error != 0)
			goto cleanup;
	}

	/* An accessor's place holds an accessor, even when the realm has no maker or the maker gave none. */
	if (is_accessor) {
		is_made = 0;
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			is_made = vm_value_as_cell(value)->type == &vm_accessor_type;
		if (!is_made) {
			error = vm_accessor_new(realm->heap, VM_VALUE_UNDEFINED, VM_VALUE_UNDEFINED, &value);
			if (error != 0)
				goto cleanup;
		}
	}

	/* The maker adds no property, so the slot is where it was; a value a nested read stored first stays. */
	object = vm_object_of(owner);
	if (object->shape != shape || !vm_shape_find(object->shape, key, &slot, &attributes)) {
		error = EINVAL;
		goto cleanup;
	}
	if (vm_value_is_lazy(vm_object_slots(object)[slot]))
		vm_write(realm->heap, object, &vm_object_slots(object)[slot], value);

	/* The property is where the object is now. */
	property->holder = object;
	property->value = &vm_object_slots(object)[slot];

cleanup:
	/* The object holds the value now. */
	vm_pin_leave(realm->heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the property holds its value. */
	return 0;
}

/*
 * Finds an object's own property of a key; zero when it has none.
 */
int
vm_object_get_own_ordinary(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	uint32_t index;
	uint32_t slot;
	uint32_t attributes;
	int is_index;
	int found;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* An index with a value in the elements. */
	is_index = vm_value_is_array_index(key, &index);
	if (is_index &&
	    index < object->element_capacity &&
	    vm_object_elements(object)[index] != VM_VALUE_EMPTY) {
		property->holder = object;
		property->value = &vm_object_elements(object)[index];
		property->attributes = VM_PROPERTY_DEFAULT;
		return 1;
	}

	/* Otherwise a slot the shape names. */
	found = vm_shape_find(object->shape, key, &slot, &attributes);
	if (!found)
		return 0;

	/* The property in its slot. */
	property->holder = object;
	property->value = &vm_object_slots(object)[slot];
	property->attributes = attributes;
	return 1;
}

/*
 * Reports whether a property lookup of a key stops at this object even when it has no such own
 * property: a typed array answers every canonical numeric key itself and never consults its prototype.
 * Returns zero or a positive errno.
 */
int
vm_object_lookup_ends(
	const struct vm_object *object,
	vm_value key,
	int *ends)
{
	double number;
	int canonical;
	int status;

	/* Only integer-indexed exotic objects end the lookup. */
	*ends = 0;
	if (object->kind != VM_KIND_TYPED_ARRAY)
		return 0;

	/* A canonical numeric key that is no valid index reads as absent. */
	status = vm_canonical_numeric_index(key, &number, &canonical);
	if (status != 0)
		return status;
	*ends = canonical;

	/* Succeeded: the caller stops walking the prototype chain when ends is set. */
	return 0;
}

/*
 * Finds a property of a key on an object or its prototypes; zero when
 * none has it.
 */
int
vm_property_find(
	const vm_value *object,
	vm_key key,
	struct vm_property *property)
{
	struct vm_object *holder;
	uint32_t depth;
	int found;
	int ends;
	int status;

	/* Each object of the chain, from the object itself. */
	holder = vm_object_of(*object);
	for (depth = 0; holder != NULL; depth++) {
		/* Native policy may expose a virtual value without creating a stored property. */
		if (holder->native_operations != NULL && holder->native_operations->get_own != NULL) {
			found = holder->native_operations->get_own(holder, key, property);
			if (found < 0)
				return found;

			/* It may have made objects, but changes no prototype: the chain from the object's slot is as it was, and one that is shorter now ends the walk. */
			holder = object_chain_at(object, depth);
			if (holder == NULL)
				return -EINVAL;
			if (found > 0) {
				property->holder = holder;
				return 1;
			}
		}

		/* Missing virtual properties continue into the ordinary own storage. */
		found = vm_object_get_own_ordinary(holder, key, property);
		if (found != 0) {
			/* A value made later is made now, before anyone reads it. */
			if (vm_value_is_lazy(*property->value))
				found = object_make_found(holder, key, property);
			return found;
		}

		/* A typed array answers canonical numeric keys itself. */
		status = vm_object_lookup_ends(holder, key, &ends);
		if (status != 0)
			return -status;
		if (ends)
			return 0;

		/* Its prototype next. */
		holder = vm_object_prototype(holder);
	}

	/* No object of the chain has the key. */
	return 0;
}

/*
 * Finds the object that is depth prototypes up from an object; NULL when the
 * chain is shorter than that.  It walks from the object again, O(depth): the
 * lookup asks for it once for each native object of the chain, so a chain of
 * many native objects would cost the square of its length.  The chains there
 * are have a few objects, one or two of them native.
 */
static struct vm_object *
object_chain_at(
	const vm_value *object,
	uint32_t depth)
{
	struct vm_object *holder;

	/* One prototype for each step, as far as there is one. */
	holder = vm_object_of(*object);
	while (depth != 0U && holder != NULL) {
		holder = vm_object_prototype(holder);
		depth--;
	}

	/* Reports the object there, or that there is none. */
	return holder;
}

/*
 * Puts a stored ordinary property with a value and attributes on an object.
 * Native script policy is dispatched before this storage primitive; an accessor
 * property stores its vm_accessor cell.
 */
int
vm_property_put_own(
	struct vm_heap *heap,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	uint32_t attributes)
{
	struct vm_object *owner;
	uint32_t index;
	uint32_t position;
	uint32_t slot;
	uint32_t old_attributes;
	vm_key name_key;
	double number;
	uint32_t length;
	int is_index;
	int is_position;
	int existing;
	int is_length;
	int is_number;
	int dense;
	int named;
	int error;

	/* A function's name defined again is no longer the default one its code gave it. */
	owner = vm_object_of(*object);
	if ((owner->flags & VM_OBJECT_DEFAULT_NAME) != 0U) {
		name_key = vm_common_key(heap, VM_COMMON_KEY_NAME);
		if (key == name_key)
			owner->flags &= ~VM_OBJECT_DEFAULT_NAME;
	}

	/* Script access has already normalized length; the C boundary accepts any valid uint32 number. */
	is_length = object_is_length(owner, key);
	if (is_length) {
		/* Requires a numeric value rather than silently applying user coercion in the VM heap layer. */
		is_number = vm_value_is_number(*value);
		if (!is_number)
			return EINVAL;

		/* Positive range checks reject NaN as well as infinities before the C unsigned cast. */
		number = vm_value_as_number(*value);
		if (!(number >= 0.0 && number <= 4294967295.0))
			return EINVAL;

		/* Only exact integer metadata is a valid array length. */
		length = (uint32_t)number;
		if ((double)length != number)
			return EINVAL;

		/* Locates the existing length slot before updating its value and descriptor attributes. */
		named = vm_shape_find(owner->shape, key, &slot, &old_attributes);
		if (!named)
			return EINVAL;

		/* Updates metadata and deletes existing supported indices after a contraction. */
		error = vm_array_set_length(heap, owner, length);
		if (error != 0)
			return error;
		owner = vm_object_of(*object);

		/* Descriptor writability must survive even when length is outside signed int32. */
		if (old_attributes != attributes) {
			error = object_reshape(heap, owner, VM_VALUE_EMPTY, key, attributes);
			if (error != 0)
				return error;
		}

		/* Succeeded: the array's length value and requested attributes agree. */
		return 0;
	}

	/* Dense storage follows actual capacity, never a possibly huge logical length. */
	is_index = vm_value_is_array_index(key, &index);
	named = vm_shape_find(owner->shape, key, &slot, &old_attributes);
	dense = 0;
	if (is_index &&
	    !named &&
	    attributes == VM_PROPERTY_DEFAULT)
		dense = object_index_is_near(owner, index);
	if (dense) {
		/* A new property of an object that takes none is refused. */
		if ((owner->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U &&
		    (index >= owner->element_capacity || vm_object_elements(owner)[index] == VM_VALUE_EMPTY))
			return EPERM;

		/* Room for the index, which may collect. */
		error = object_grow_elements(heap, object, index);
		if (error != 0)
			return error;
		owner = vm_object_of(*object);

		/* Stores the value; the length reaches past the index. */
		vm_write(heap, owner, &vm_object_elements(owner)[index], *value);
		if (index >= owner->length)
			owner->length = index + 1U;
		object_sync_length(heap, owner);
		return 0;
	}

	/* An index in the elements that takes other attributes leaves them for a slot (an element that exists is not a new property). */
	existing = 0;
	if (is_index && index < owner->element_capacity) {
		existing = vm_object_elements(owner)[index] != VM_VALUE_EMPTY;
		vm_object_elements(owner)[index] = VM_VALUE_EMPTY;
	}

	/* A property the shape has keeps its value's place, with new attributes when they differ. */
	if (named) {
		if (old_attributes != attributes) {
			error = object_reshape(heap, owner, VM_VALUE_EMPTY, key, attributes);
			if (error != 0)
				return error;

			/* Making the path again drops dead slots, which can move this one. */
			named = vm_shape_find(owner->shape, key, &slot, &old_attributes);
			assert(named);
		}

		/* The value in its slot. */
		vm_write(heap, owner, &vm_object_slots(owner)[slot], *value);
		return 0;
	}

	/* A new property of an object that takes none is refused (Object.freeze changes the attributes of what is there); a private name is no property and still goes on. */
	if ((owner->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U && !existing && !object_key_is_private(key))
		return EPERM;

	/* A new named property. */
	error = vm_object_add_named(heap, object, key, value, attributes);
	if (error != 0)
		return error;
	owner = vm_object_of(*object);

	/*
	 * An array's length reaches past an index kept in a slot.  A plain
	 * object's sparse numeric slot must not move its dense-elements watermark.
	 */
	is_position = vm_key_array_index(key, &position);
	if (is_position &&
	    (owner->flags & VM_OBJECT_ARRAY) != 0U &&
	    position >= owner->length) {
		owner->length = position + 1U;
		object_sync_length(heap, owner);
	}

	/* Succeeded: the property is defined. */
	return 0;
}

/*
 * Reads a property through the prototype chain: a data property's value,
 * an accessor's vm_accessor cell (its getter is called by the caller), or
 * undefined when no object has it.
 */
int
vm_property_read(
	const vm_value *object,
	vm_key key,
	vm_value *value)
{
	struct vm_property property;
	int found;

	/* The property, wherever on the chain. */
	found = vm_property_find(object, key, &property);
	if (found < 0)
		return vm_lookup_status(found);
	if (!found) {
		*value = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* Succeeded: its value. */
	*value = *property.value;
	return 0;
}

/*
 * Writes a property as assignment does (the ordinary [[Set]] for data
 * properties): an own writable property takes the value, and otherwise a
 * new own property is made unless a non-writable property or an accessor
 * on the chain forbids it.  *done says whether the value was written.
 */
int
vm_object_set(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_key key,
	vm_value value,
	int *done)
{
	struct vm_property property;
	struct vm_descriptor descriptor;
	vm_value owner;
	uint32_t attributes;
	size_t mark;
	int found;
	int is_own;
	int error;
	int handled;

	/* Nothing is written until the rules allow it. */
	*done = 0;
	object = vm_object_now(object);

	/* The object and the value are read after calls that may collect. */
	mark = vm_pin_enter(heap);
	owner = vm_value_cell(object);
	vm_pin_argument(heap, &owner);
	vm_pin_argument(heap, &value);

	/* A native object's own definition comes first. */
	error = 0;
	if (object->native_operations != NULL && object->native_operations->define != NULL) {
		/* Native assignment may reject unsupported virtual keys before ordinary storage is created. */
		memset(&descriptor, 0, sizeof(descriptor));
		vm_pin_descriptor(heap, &descriptor);
		descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
		descriptor.value = value;
		descriptor.attributes = VM_PROPERTY_DEFAULT;
		handled = 0;
		error = object->native_operations->define(NULL, object, key, &descriptor, &handled, done);
		if (error != 0 || handled)
			goto cleanup;
	}

	/* Stored and virtual descriptors still apply ordinary readonly and accessor restrictions. */
	found = vm_property_find(&owner, key, &property);
	if (found < 0) {
		error = vm_lookup_status(found);
		goto cleanup;
	}

	/* An accessor's setter is called by the caller; a non-writable property refuses. */
	if (found && (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		goto cleanup;
	if (found && (property.attributes & VM_PROPERTY_WRITABLE) == 0U)
		goto cleanup;

	/* An own data property takes the value in place (an array's length by its rules). */
	is_own = 0;
	if (found)
		is_own = vm_same_object(vm_value_cell(property.holder), owner);
	if (is_own) {
		attributes = property.attributes;
	} else {
		/* Otherwise a new own property; an object that takes none refuses. */
		object = vm_object_of(owner);
		if ((object->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
			goto cleanup;
		attributes = VM_PROPERTY_DEFAULT;
	}
	error = vm_property_put_own(heap, &owner, key, &value, attributes);
	if (error != 0)
		goto cleanup;

	/* The value is written. */
	*done = 1;

cleanup:
	/* The object holds the value now, or refused it. */
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: *done says whether the value is written. */
	return 0;
}

/*
 * Deletes an own property; *deleted is 0 when it is not configurable (the
 * object keeps it) and 1 otherwise (including when there was none).
 */
int
vm_object_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_key key,
	int *deleted)
{
	vm_value owner;
	uint32_t index;
	uint32_t slot;
	uint32_t attributes;
	uint32_t slot_count;
	uint32_t kept_count;
	size_t mark;
	int is_index;
	int named;
	int error;
	int handled;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* Native deletion policy may refuse a live virtual property or handle its removal. */
	if (object->native_operations != NULL && object->native_operations->delete != NULL) {
		mark = vm_pin_enter(heap);
		owner = vm_value_cell(object);
		vm_pin_argument(heap, &owner);
		handled = 0;
		error = object->native_operations->delete(heap, object, key, &handled, deleted);

		/* It may have made objects before it left the key to the ordinary storage. */
		object = vm_object_of(owner);
		vm_pin_leave(heap, mark);
		if (error != 0)
			return error;
		if (handled)
			return 0;
	}

	/* A missing property is deleted already. */
	*deleted = 1;
	is_index = vm_value_is_array_index(key, &index);
	if (is_index &&
	    index < object->element_capacity &&
	    vm_object_elements(object)[index] != VM_VALUE_EMPTY) {
		/* An element becomes a hole (an array keeps its length). */
		vm_object_elements(object)[index] = VM_VALUE_EMPTY;
		return 0;
	}

	/* A named property. */
	named = vm_shape_find(object->shape, key, &slot, &attributes);
	if (!named)
		return 0;

	/* One that is not configurable stays. */
	if ((attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		*deleted = 0;
		return 0;
	}

	/*
	 * Making the path again takes time and shapes for every key after this
	 * one, so an object of many slots marks the key gone, until more than half
	 * of the path would be dead.
	 */
	slot_count = vm_shape_slot_count(object->shape);
	kept_count = vm_shape_count(object->shape) - 1U;
	if (slot_count >= OBJECT_DELETE_MARK_MIN && kept_count * 2U > slot_count + 1U) {
		error = object_mark_deleted(heap, object, key, slot);
	} else {
		error = object_reshape(heap, object, key, VM_VALUE_EMPTY, 0U);
	}
	if (error != 0)
		return error;

	/* Succeeded: the property is gone. */
	return 0;
}

/*
 * Sets an array's length: a shorter length deletes the index properties
 * from the new length on.
 */
int
vm_array_set_length(
	struct vm_heap *heap,
	struct vm_object *array,
	uint32_t length)
{
	struct wb_vector keys;
	vm_value owner;
	vm_key key;
	uint32_t index;
	size_t item;
	size_t kept;
	size_t mark;
	int is_index;
	int deleted;
	int error;

	/* The array in use, for the caller may have one that was replaced. */
	array = vm_object_now(array);

	/* Growth changes no element descriptor and never scans a possibly huge sparse logical length. */
	if (length >= array->length) {
		array->length = length;
		object_sync_length(heap, array);
		return 0;
	}

	/* The array and every copied key are read after native enumeration and deletion callbacks. */
	mark = vm_pin_enter(heap);
	owner = vm_value_cell(array);
	vm_pin_argument(heap, &owner);
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(heap, &keys);

	/* Only indices from the new length up to the old one, and index keys kept in slots, can need deletion; a native key policy still lists everything. */
	if (array->native_operations != NULL && array->native_operations->own_keys != NULL)
		error = vm_object_own_keys(heap, array, &keys);
	else
		error = object_array_shrink_keys(array, length, &keys);
	if (error != 0)
		goto cleanup;
	kept = 0;
	for (item = 0; item < keys.count; item++) {
		key = ((vm_value *)keys.items)[item];
		is_index = vm_key_array_index(key, &index);
		if (is_index && index >= length) {
			((vm_value *)keys.items)[kept] = key;
			kept++;
		}
	}

	/* Numeric ordering includes atom-backed indices above signed int32 and native-policy prefixes. */
	keys.count = kept;
	if (keys.count > 1U)
		qsort(keys.items, keys.count, sizeof(vm_value), object_array_key_compare);
	array = vm_object_of(owner);
	array->length = length;
	object_sync_length(heap, array);

	/* Delete higher indices first so the first refusal preserves every lower descriptor and earlier higher deletion. */
	item = keys.count;
	while (item != 0U) {
		item--;
		key = ((vm_value *)keys.items)[item];
		error = vm_object_delete(heap, vm_object_of(owner), key, &deleted);
		if (error != 0)
			goto cleanup;
		if (!deleted) {
			/* The failed index (its key read again after the deletion) bounds the actual length after the already completed higher deletions. */
			key = ((vm_value *)keys.items)[item];
			is_index = vm_key_array_index(key, &index);
			array = vm_object_of(owner);
			array->length = index + 1U;
			object_sync_length(heap, array);
			error = EPERM;
			goto cleanup;
		}
	}

	/* Every present property at or above the requested bound was deleted. */
	error = 0;

cleanup:
	/* Snapshot ownership ends on complete shrink, partial refusal and native allocation errors alike. */
	wb_vector_release(&keys);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: metadata and the remaining own elements agree with the requested length. */
	return 0;
}

/*
 * Adds the own index keys of an array that deleting from a shorter length can
 * affect: the present elements from the new length up to the current length,
 * and every index key kept in a slot.  The caller drops the slot keys that lie
 * below the new length.
 */
static int
object_array_shrink_keys(
	struct vm_object *array,
	uint32_t length,
	struct wb_vector *keys)
{
	vm_value *named_keys;
	uint32_t *slots;
	uint32_t *attributes;
	uint32_t count;
	uint32_t index;
	uint32_t value;
	uint32_t end;
	vm_value key;
	int is_index;
	int error;

	/* Elements are only present below the array's length, which stays unchanged until the caller publishes the new one. */
	end = array->length;
	if (end > array->element_capacity)
		end = array->element_capacity;
	for (index = length; index < end; index++) {
		if (vm_object_elements(array)[index] == VM_VALUE_EMPTY)
			continue;
		key = vm_value_int32((int32_t)index);
		error = wb_vector_push(keys, &key);
		if (error != 0)
			return error;
	}

	/* An array's only named property is normally its length. */
	count = vm_shape_count(array->shape);
	if (count <= 1U)
		return 0;
	named_keys = calloc((size_t)count + 1U, sizeof(*named_keys));
	if (named_keys == NULL)
		return ENOMEM;
	slots = calloc((size_t)count + 1U, sizeof(*slots));
	if (slots == NULL) {
		free(named_keys);
		return ENOMEM;
	}
	attributes = calloc((size_t)count + 1U, sizeof(*attributes));
	if (attributes == NULL) {
		free(named_keys);
		free(slots);
		return ENOMEM;
	}
	vm_shape_keys(array->shape, named_keys, slots, attributes);

	/* Index keys stored in slots, whether int32 or atom-backed. */
	error = 0;
	for (index = 0; error == 0 && index < count; index++) {
		is_index = vm_key_array_index(named_keys[index], &value);
		if (is_index)
			error = wb_vector_push(keys, &named_keys[index]);
	}
	free(named_keys);
	free(slots);
	free(attributes);
	return error;
}

/*
 * Reports whether an object's shape holds an index key, and whether it holds
 * a writable length.
 */
static int
object_named_scan(
	const struct vm_object *object,
	int *has_index,
	int *length_writable)
{
	vm_value *named_keys;
	uint32_t *slots;
	uint32_t *attributes;
	uint32_t count;
	uint32_t index;
	uint32_t value;
	int is_index;
	int is_length;

	/* Nothing named: nothing found. */
	*has_index = 0;
	*length_writable = 0;
	count = vm_shape_count(object->shape);
	if (count == 0U)
		return 0;
	named_keys = calloc((size_t)count + 1U, sizeof(*named_keys));
	if (named_keys == NULL)
		return ENOMEM;
	slots = calloc((size_t)count + 1U, sizeof(*slots));
	if (slots == NULL) {
		free(named_keys);
		return ENOMEM;
	}
	attributes = calloc((size_t)count + 1U, sizeof(*attributes));
	if (attributes == NULL) {
		free(named_keys);
		free(slots);
		return ENOMEM;
	}
	vm_shape_keys(object->shape, named_keys, slots, attributes);

	/* Index keys, and the length's writability. */
	for (index = 0; index < count; index++) {
		is_index = vm_key_array_index(named_keys[index], &value);
		if (is_index) {
			*has_index = 1;
			continue;
		}
		is_length = object_is_length((struct vm_object *)object, named_keys[index]);
		if (is_length && (attributes[index] & VM_PROPERTY_WRITABLE) != 0U)
			*length_writable = 1;
	}
	free(named_keys);
	free(slots);
	free(attributes);
	return 0;
}

/*
 * Moves count elements of a dense ordinary array from source to target in
 * one step when every generic HasProperty/Get/Set the move would make is a
 * plain own data access that runs no script and cannot fail.  *moved is 0,
 * and nothing changes, when that cannot be shown.
 */
int
vm_array_move_dense(
	struct vm_heap *heap,
	struct vm_object *array,
	uint32_t source,
	uint32_t target,
	uint32_t count,
	int *moved)
{
	const struct vm_object *prototype;
	vm_value owner;
	uint64_t top;
	uint32_t index;
	uint32_t limit;
	uint32_t first;
	size_t mark;
	int has_index;
	int length_writable;
	int near;
	int error;

	/* Nothing to move, or no move to make. */
	*moved = 0;
	array = vm_object_now(array);
	if (count == 0U || source == target)
		return 0;

	/* An ordinary array whose source range is inside its elements. */
	if (array->kind != VM_KIND_ARRAY || (array->flags & VM_OBJECT_ARRAY) == 0U)
		return 0;
	if (array->native_operations != NULL)
		return 0;
	if ((uint64_t)source + count > array->length || (uint64_t)source + count > array->element_capacity)
		return 0;

	/* Closing a gap: every element touched is present, so each access is own data. */
	if (target < source) {
		for (index = target; index < source + count; index++) {
			if (vm_object_elements(array)[index] == VM_VALUE_EMPTY)
				return 0;
		}
		memmove(&vm_object_elements(array)[target], &vm_object_elements(array)[source], (size_t)count * sizeof(vm_value));
		vm_write_range(heap, array, &vm_object_elements(array)[target], count);
		*moved = 1;
		return 0;
	}

	/* Opening a gap: the range must still end at the length the caller read, since script may have grown it. */
	if ((uint64_t)source + count != array->length)
		return 0;

	/* The elements moved are present. */
	for (index = source; index < source + count; index++) {
		if (vm_object_elements(array)[index] == VM_VALUE_EMPTY)
			return 0;
	}

	/* Indices past the current length become new own properties. */
	top = (uint64_t)target + count;
	if (top > array->length) {
		if ((array->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
			return 0;
		error = object_named_scan(array, &has_index, &length_writable);
		if (error != 0 || has_index || !length_writable)
			return 0;

		/* The first definition must land in dense storage, as the generic move would place it. */
		if (top > 0xFFFFFFFEU)
			return 0;
		near = object_index_is_near(array, (uint32_t)(top - 1U));
		if (!near)
			return 0;

		/* No prototype may supply the new indices, whether by a setter, a read-only value or a trap. */
		first = array->length;
		for (prototype = vm_object_prototype(array); prototype != NULL; prototype = vm_object_prototype(prototype)) {
			if (prototype->kind != VM_KIND_OBJECT && prototype->kind != VM_KIND_ARRAY)
				return 0;
			if (prototype->native_operations != NULL)
				return 0;
			error = object_named_scan(prototype, &has_index, &length_writable);
			if (error != 0 || has_index)
				return 0;
			limit = prototype->element_capacity;
			if ((uint64_t)limit > top)
				limit = (uint32_t)top;
			for (index = first; index < limit; index++) {
				if (vm_object_elements(prototype)[index] != VM_VALUE_EMPTY)
					return 0;
			}
		}

		/* Room for the last of them, which may collect. */
		mark = vm_pin_enter(heap);
		owner = vm_value_cell(array);
		vm_pin_argument(heap, &owner);
		error = object_grow_elements(heap, &owner, (uint32_t)(top - 1U));
		array = vm_object_of(owner);
		vm_pin_leave(heap, mark);
		if (error != 0)
			return error;
	}
	memmove(&vm_object_elements(array)[target], &vm_object_elements(array)[source], (size_t)count * sizeof(vm_value));
	vm_write_range(heap, array, &vm_object_elements(array)[target], count);
	if (top > array->length) {
		array->length = (uint32_t)top;
		object_sync_length(NULL, array);
	}
	*moved = 1;
	return 0;
}

/*
 * Lists an object's own keys in the order of ES2015's OrdinaryOwnPropertyKeys:
 * the indices ascending, then the strings and then the symbols in the order
 * they were added.
 */
int
vm_object_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct vm_cell *cell;
	vm_value owner;
	vm_value *named_keys;
	uint32_t *slots;
	uint32_t *attributes;
	uint32_t count;
	uint32_t index;
	uint32_t first;
	size_t beginning;
	size_t native_end;
	size_t native_kept;
	size_t read;
	size_t write;
	size_t prior;
	size_t mark;
	int duplicate;
	vm_value key;
	uint32_t position;
	uint32_t slotted;
	int pass;
	int is_index;
	int is_symbol;
	int error;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* Native keys form a policy-ordered prefix before ordinary own storage keys. */
	beginning = keys->count;
	if (object->native_operations != NULL && object->native_operations->own_keys != NULL) {
		mark = vm_pin_enter(heap);
		owner = vm_value_cell(object);
		vm_pin_argument(heap, &owner);
		error = object->native_operations->own_keys(heap, object, keys);

		/* It may have made objects to find the keys. */
		object = vm_object_of(owner);
		vm_pin_leave(heap, mark);
		if (error != 0)
			return error;
	}
	native_end = keys->count;

	/* The shape's keys in the order they were added. */
	count = vm_shape_count(object->shape);
	named_keys = calloc((size_t)count + 1U, sizeof(*named_keys));
	if (named_keys == NULL)
		return ENOMEM;

	/* Slot metadata is allocated independently so a failure releases only completed owners. */
	slots = calloc((size_t)count + 1U, sizeof(*slots));
	if (slots == NULL) {
		free(named_keys);
		return ENOMEM;
	}

	/* Attribute metadata completes the temporary shape enumeration before it is read. */
	attributes = calloc((size_t)count + 1U, sizeof(*attributes));
	if (attributes == NULL) {
		free(named_keys);
		free(slots);
		return ENOMEM;
	}

	/* Fills them from the shape. */
	vm_shape_keys(object->shape, named_keys, slots, attributes);

	/* The indices: the elements' first. */
	error = 0;
	first = (uint32_t)keys->count;
	for (index = 0; error == 0 && index < object->element_capacity; index++) {
		if (vm_object_elements(object)[index] == VM_VALUE_EMPTY)
			continue;

		/* The element's index as its key. */
		key = vm_value_int32((int32_t)index);
		error = wb_vector_push(keys, &key);
	}

	/* Then the ones kept in slots, whether int32 or atom-backed. */
	slotted = 0;
	for (index = 0; error == 0 && index < count; index++) {
		is_index = vm_key_array_index(named_keys[index], &position);
		if (!is_index)
			continue;
		error = wb_vector_push(keys, &named_keys[index]);
		slotted++;
	}

	/* All the indices sorted together, numerically; the elements alone are already in order. */
	if (error == 0 && slotted != 0 && keys->count - first > 1U)
		qsort((vm_value *)keys->items + first, keys->count - first, sizeof(vm_value), object_array_key_compare);

	/* Then the strings, then the symbols, each in the order added. */
	for (pass = 0; error == 0 && pass < 2; pass++) {
		for (index = 0; error == 0 && index < count; index++) {
			/* The indices are listed already. */
			is_index = vm_key_array_index(named_keys[index], &position);
			if (is_index)
				continue;

			/* Strings in the first pass, symbols in the second; a private name never. */
			cell = vm_value_as_cell(named_keys[index]);
			is_symbol = 0;
			if (cell->type == &vm_symbol_type)
				is_symbol = 1;
			if (is_symbol != pass)
				continue;
			if (is_symbol && ((struct vm_symbol *)cell)->private_name)
				continue;
			error = wb_vector_push(keys, &named_keys[index]);
		}
	}

	/* The shape's lists are no longer needed. */
	free(named_keys);
	free(slots);
	free(attributes);
	if (error != 0)
		return error;

	/* Ordinary objects, and native ones that added no key, keep their existing enumeration cost and ordering. */
	if (native_end > beginning) {
		/* Native names may repeat among themselves; retain the first occurrence of each. */
		native_kept = beginning;
		for (read = beginning; read < native_end; read++) {
			key = ((vm_value *)keys->items)[read];
			duplicate = 0;
			for (prior = beginning; prior < native_kept; prior++) {
				if (((vm_value *)keys->items)[prior] == key) {
					duplicate = 1;
					break;
				}
			}
			if (!duplicate) {
				((vm_value *)keys->items)[native_kept] = key;
				native_kept++;
			}
		}

		/* Stored keys are unique among themselves, so each is compared with the native prefix only. */
		write = native_kept;
		for (read = native_end; read < keys->count; read++) {
			key = ((vm_value *)keys->items)[read];
			duplicate = 0;
			for (prior = beginning; prior < native_kept; prior++) {
				if (((vm_value *)keys->items)[prior] == key) {
					duplicate = 1;
					break;
				}
			}
			if (!duplicate) {
				((vm_value *)keys->items)[write] = key;
				write++;
			}
		}

		/* The caller sees the compacted sequence, leaving any earlier append prefix intact. */
		keys->count = write;
	}

	/* Succeeded: the keys are listed. */
	return 0;
}

/*
 * Prevents extensions only when native policy permits the state transition.
 */
int
vm_object_prevent_extensions(
	struct vm_object *object,
	int *done)
{
	int allowed;
	int error;

	/* Refusal leaves flags and every descriptor unchanged. */
	*done = 0;
	object = vm_object_now(object);
	allowed = 1;
	if (object->native_operations != NULL && object->native_operations->prevent_extensions != NULL) {
		error = object->native_operations->prevent_extensions(object, &allowed);
		if (error != 0)
			return error;
		if (!allowed)
			return 0;
	}

	/* Ordinary objects retain their established nonextensible flag semantics. */
	object->flags |= VM_OBJECT_NOT_EXTENSIBLE;
	*done = 1;

	/* Succeeded: this object refuses every subsequent new own property. */
	return 0;
}

/*
 * Marks what an object refers to: its shape, its prototype, the values of its
 * slots and elements, and its internal value; of a stale object, the one that
 * took its place.
 */
void
vm_object_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_object *object;
	uint32_t count;
	uint32_t capacity;

	/* A stale object keeps the object in use alive, which has all it had. */
	object = (struct vm_object *)cell;
	if ((cell->gc & VM_GC_STALE) != 0U) {
		vm_visit_value(visitor, &object->link.newer);
		return;
	}

	/* An object without a shape is still being made, and has nothing. */
	if (object->shape == NULL)
		return;

	/* The layout (a shape is never moved) and the prototype. */
	vm_visit_fixed(visitor, (struct vm_cell *)object->shape);
	vm_visit_value(visitor, &object->link.prototype);

	/* The slots in use: every one the shape lays out, which dead ones can be among. */
	count = vm_shape_slot_count(object->shape);
	capacity = object_slot_capacity(object);
	if (count > capacity)
		count = capacity;
	vm_visit_values(visitor, vm_object_slots(object), count);

	/* The elements. */
	vm_visit_values(visitor, vm_object_elements(object), object->element_capacity);

	/* The value a wrapper holds, when the field is not a tied native body pointer. */
#if VM_HEAP_NEW
	if ((cell->gc & VM_GC_NATIVE) == 0U)
		vm_visit_value(visitor, &object->internal);
#else
	vm_visit_value(visitor, &object->internal);
#endif
}

#if VM_HEAP_NEW
/* Visits the slots of a large plain object or array whose byte offsets fall in [from, to). */
static void
object_visit_range(
	struct vm_visitor *visitor,
	struct vm_cell *cell,
	size_t from,
	size_t to)
{
	struct vm_object *object;
	size_t slot_base;
	size_t slots_end;
	size_t elem_start;
	size_t elem_end;
	size_t begin;
	size_t finish;
	uint32_t count;
	uint32_t capacity;

	/* An object without a shape is still being initialized. */
	object = (struct vm_object *)cell;
	if (object->shape == NULL)
		return;

	/* The prototype and non-native internal slots live in the object header. */
	if (offsetof(struct vm_object, link.prototype) >= from && offsetof(struct vm_object, link.prototype) < to)
		vm_visit_value(visitor, &object->link.prototype);
	if (offsetof(struct vm_object, internal) >= from && offsetof(struct vm_object, internal) < to && (cell->gc & VM_GC_NATIVE) == 0U)
		vm_visit_value(visitor, &object->internal);

	/* Named property slots intersecting [from, to). */
	slot_base = vm_shape_slot_base(object->shape);
	count = vm_shape_slot_count(object->shape);
	capacity = object_slot_capacity(object);
	if (count > capacity)
		count = capacity;
	slots_end = slot_base + (size_t)count * sizeof(vm_value);
	begin = slot_base > from ? slot_base : from;
	finish = slots_end < to ? slots_end : to;
	if (begin < finish)
		vm_visit_values(visitor, (vm_value *)(void *)((unsigned char *)object + begin), (finish - begin) / sizeof(vm_value));

	/* Indexed element slots intersecting [from, to). */
	elem_start = object->elements_at;
	elem_end = elem_start + (size_t)object->element_capacity * sizeof(vm_value);
	begin = elem_start > from ? elem_start : from;
	finish = elem_end < to ? elem_end : to;
	if (begin < finish)
		vm_visit_values(visitor, (vm_value *)(void *)((unsigned char *)object + begin), (finish - begin) / sizeof(vm_value));
}
#endif

/*
 * Reports an object's identity: a number that is not 0 and stays the
 * same while the object lives, wherever the collector moves it.  The first
 * call gives the object the heap's next number; numbers repeat after 2^32 - 1
 * objects, which only makes two of them hash alike.
 */
uint32_t
vm_object_identity(
	struct vm_heap *heap,
	struct vm_object *object)
{
	/* One given before. */
	object = vm_object_now(object);
	if (object->identity != 0U)
		return object->identity;

	/* The heap's next number, skipping 0 (which says none was given). */
	heap->next_identity++;
	if (heap->next_identity == 0U)
		heap->next_identity = 1U;
	object->identity = heap->next_identity;

	/* Reports the identity, which the object keeps. */
	return object->identity;
}

/*
 * Gives an object that has no identity yet the one of another, which it is to
 * stand in for (vm_object_stand_for): what was hashed by the old object is
 * found by the new one.  Two objects may have one identity for a while, which
 * only makes two of them hash alike.
 */
void
vm_object_adopt_identity(
	struct vm_heap *heap,
	struct vm_object *made,
	struct vm_object *old)
{
	uint32_t identity;

	/* Only an object nothing has hashed yet can take another's number. */
	made = vm_object_now(made);
	assert(made->identity == 0U);

	/* The old object's number, given to it now when it had none. */
	identity = vm_object_identity(heap, old);
	made->identity = identity;
}

/*
 * Finds the slot of a number, as vm_shape_keys gives the numbers, for a caller
 * that lists an object's own properties itself.
 */
vm_value *
vm_object_slot(
	struct vm_object *object,
	uint32_t slot)
{
	/* The object in use has it. */
	return &vm_object_slots(vm_object_now(object))[slot];
}

/* Marks a symbol's description. */
static void
object_symbol_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	/* The description, a string or undefined. */
	vm_visit_value(visitor, &((struct vm_symbol *)cell)->description);
}

/* Marks an accessor pair's getter and setter. */
static void
object_accessor_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_accessor *accessor;

	/* The two functions, where set. */
	accessor = (struct vm_accessor *)cell;
	vm_visit_value(visitor, &accessor->getter);
	vm_visit_value(visitor, &accessor->setter);
}

/*
 * Makes room for a number of slots in the object of a slot the collector
 * knows, keeping the values in them.  It may collect, and may replace the
 * object: the caller takes the object out of its slot again.
 */
static int
object_grow_slots(
	struct vm_heap *heap,
	const vm_value *owner,
	uint32_t count)
{
	struct vm_object *object;
	uint32_t capacity;
	int error;

	/* Room enough already; the test of replacing makes another object of the same room even so. */
	object = vm_object_of(*owner);
	capacity = object_slot_capacity(object);
	if (count <= capacity && !vm_heap_grows_always(heap))
		return 0;
	if (count > capacity)
		capacity = object_more_room(capacity, count);

	/* The object is replaced here, which is an allocation. */
	VM_HEAP_GROW_POINT(heap, 1, 0U);
	object = vm_object_of(*owner);

	/* A larger object takes its place. */
	error = vm_object_replace(heap, owner, capacity, object->element_capacity);
	if (error != 0)
		return error;

	/* Succeeded: the slots fit. */
	return 0;
}

/*
 * Adds a property for which the caller has the shape that names it (an
 * object's shape with one more key) and where its slot is, the one after
 * the slots before it.  The room comes first, so a failure changes nothing.
 */
int
vm_object_add_shaped(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_shape *shape,
	struct vm_slot_at at,
	vm_value value)
{
	vm_value owner;
	vm_value stored;
	size_t mark;
	int has_room;
	int error;

	/*
	 * Room for the slot, which may collect; the usual slot is there already,
	 * and nothing is pinned for it.  The two variables whose addresses are
	 * taken are used inside this branch only, so that the object and the value
	 * need no memory on the usual way: they go in before the call and come out
	 * after it, before the pins are taken off.
	 */
	object = vm_object_now(object);
	has_room = vm_object_has_slot_at(object, at);
	if (!has_room || vm_heap_grows_always(heap)) {
		mark = vm_pin_enter(heap);
		owner = vm_value_cell(object);
		vm_pin_argument(heap, &owner);
		stored = value;
		vm_pin_argument(heap, &stored);
		error = object_grow_slots(heap, &owner, vm_slot_number(shape, at) + 1U);
		object = vm_object_of(owner);
		value = stored;
		vm_pin_leave(heap, mark);
		if (error != 0)
			return error;
	}

	/* The value, then the shape that names it (a shape is never young: no barrier for it). */
	vm_write(heap, object, vm_object_slot_at(object, at), value);
	object->shape = shape;

	/* Succeeded: the property is there. */
	return 0;
}

/*
 * Adds a property by the shape that names it when the slot for it is there
 * already: 1, or 0 with the object as it was.  It never collects.
 */
int
vm_object_add_in_room(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_shape *shape,
	struct vm_slot_at at,
	vm_value value)
{
	int has_room;

	/* The slots have no room, or the object is stale, which has no shape an object could have: the caller adds the property another way. */
	has_room = vm_object_has_slot_at(object, at);
	if (!has_room || vm_heap_grows_always(heap))
		return 0;

	/* The value, then the shape that names it (a shape is never young: no barrier for it). */
	vm_write(heap, object, vm_object_slot_at(object, at), value);
	object->shape = shape;

	/* Succeeded: the property is there. */
	return 1;
}

/*
 * Adds a new named property: its slot and the shape one property longer.
 *
 * The caller makes sure the object has no property of the key and takes a new
 * one.  The object and the value are in slots the collector knows, for it may
 * collect.  A failure leaves the object's shape and values as they were.
 */
int
vm_object_add_named(
	struct vm_heap *heap,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	uint32_t attributes)
{
	struct vm_object *owner;
	struct vm_shape *shape;
	uint32_t slot;
	int error;

	/* Room for the slot, whose number is the count of slots before it. */
	owner = vm_object_of(*object);
	slot = vm_shape_slot_count(owner->shape);
	error = object_grow_slots(heap, object, slot + 1U);
	if (error != 0)
		return error;

	/* The shape with the property; nothing collects between making it and the store of it. */
	owner = vm_object_of(*object);
	shape = vm_shape_add(heap, owner->shape, key, attributes);
	if (shape == NULL)
		return ENOMEM;

	/* The value, then the shape that names it (the value may be newer than the object, which the allocation may have kept; a shape is never young). */
	owner = vm_object_of(*object);
	vm_write(heap, owner, &vm_object_slots(owner)[slot], *value);
	owner->shape = shape;

	/* Succeeded: the property is there. */
	return 0;
}

/*
 * Makes room in the elements for an index, the new ones holes, in the object
 * of a slot the collector knows.  It may collect, and may replace the object:
 * the caller takes the object out of its slot again.
 */
static int
object_grow_elements(
	struct vm_heap *heap,
	const vm_value *owner,
	uint32_t index)
{
	struct vm_object *object;
	uint32_t capacity;
	int error;

	/* Room enough already; the test of replacing makes another object of the same room even so. */
	object = vm_object_of(*owner);
	capacity = object->element_capacity;
	if (index < capacity && !vm_heap_grows_always(heap))
		return 0;
	if (index >= capacity)
		capacity = object_more_room(capacity, index + 1U);

	/* The object is replaced here, which is an allocation. */
	VM_HEAP_GROW_POINT(heap, 1, 0U);
	object = vm_object_of(*owner);

	/* A larger object takes its place. */
	error = vm_object_replace(heap, owner, object_slot_capacity(object), capacity);
	if (error != 0)
		return error;

	/* Succeeded: the index fits. */
	return 0;
}

/*
 * Makes an object's shape again from the root: without the key skip, and
 * with the key change given new attributes (VM_VALUE_EMPTY for neither),
 * moving the values to their new slots.  An own layout takes new attributes
 * where it is, and a large ordinary object takes a layout of its own rather
 * than a path from the root.
 */
static int
object_reshape(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value skip,
	vm_value change,
	uint32_t attributes)
{
	struct vm_shape *shape;
	vm_value *keys;
	vm_value *slots;
	uint32_t *old_slots;
	uint32_t *old_attributes;
	uint32_t count;
	uint32_t kept;
	uint32_t index;
	uint32_t wanted;
	int is_own;
	int takes_own;
	int error;

	/* A layout of one object alone takes new attributes where it is: no value moves. */
	is_own = vm_shape_is_own(object->shape);
	if (is_own && skip == VM_VALUE_EMPTY && change != VM_VALUE_EMPTY) {
		shape = vm_shape_set_attributes(heap, object->shape, change, attributes);
		if (shape == NULL)
			return ENOMEM;
		object->shape = shape;
		return 0;
	}

	/* A large ordinary object whose property changes takes a layout of its own (the packing before freezing and ordering changes none, and goes on to a path from the root). */
	takes_own = object_takes_own(object);
	if (takes_own && (skip != VM_VALUE_EMPTY || change != VM_VALUE_EMPTY)) {
		error = object_make_own(heap, object, skip, change, attributes);
		if (error != 0)
			return error;
		return 0;
	}

	/* The old layout, and the values in the order they were added. */
	count = vm_shape_count(object->shape);
	keys = calloc(count + 1U, sizeof(*keys));
	old_slots = calloc(count + 1U, sizeof(*old_slots));
	old_attributes = calloc(count + 1U, sizeof(*old_attributes));
	slots = calloc(count + 1U, sizeof(*slots));
	if (keys == NULL ||
	    old_slots == NULL ||
	    old_attributes == NULL ||
	    slots == NULL) {
		free(keys);
		free(old_slots);
		free(old_attributes);
		free(slots);
		return ENOMEM;
	}

	/* Fills them from the shape. */
	vm_shape_keys(object->shape, keys, old_slots, old_attributes);

	/* The new path from the root, each value moving to its new slot (the object, which nothing pins, relies on the making of a shape, which never moves, to move nothing). */
	error = 0;
	shape = vm_shape_root_of(heap, object->shape);
	kept = 0;
	for (index = 0; error == 0 && index < count; index++) {
		/* The key deleted is left out. */
		if (keys[index] == skip)
			continue;

		/* The key changed takes its new attributes. */
		wanted = old_attributes[index];
		if (keys[index] == change)
			wanted = attributes;
		shape = vm_shape_add(heap, shape, keys[index], wanted);
		if (shape == NULL) {
			error = ENOMEM;
			break;
		}

		/* The value keeps its place in the order: its old slot is noted, and it is read once the path is made. */
		old_slots[kept] = old_slots[index];
		kept++;
	}
	if (error == 0) {
		for (index = 0; index < kept; index++)
			slots[index] = vm_object_slots(object)[old_slots[index]];
	}

	/* The lists of the old layout are no longer needed. */
	free(keys);
	free(old_slots);
	free(old_attributes);
	if (error != 0) {
		free(slots);
		return error;
	}

	/* The values in their new places, of which there are no more than before, and the shape that names them. */
	object_take_layout(heap, object, shape, slots, kept);
	free(slots);

	/* Succeeded: the object has its new layout. */
	return 0;
}

/* Writes an object's values at their new slots, count of them, empties the rest and takes the shape that names them. */
static void
object_take_layout(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_shape *shape,
	const vm_value *values,
	uint32_t count)
{
	uint32_t capacity;
	uint32_t index;

	/* The values, then no value in the slots past them. */
	memcpy(vm_object_slots(object), values, (size_t)count * sizeof(*values));
	capacity = object_slot_capacity(object);
	for (index = count; index < capacity; index++)
		vm_object_slots(object)[index] = VM_VALUE_EMPTY;

	/* The shape that names them. */
	object->shape = shape;

	/* The values were copied in bulk: the owner is remembered if it is old and may refer to a young cell. */
	vm_write_range(heap, object, vm_object_slots(object), count);
}

/*
 * Reports whether an object is to keep a layout of its own when its
 * properties change in place: an ordinary object of at least OBJECT_OWN_MIN
 * slots, with no native view of its properties and no value made later.
 */
static int
object_takes_own(
	const struct vm_object *object)
{
#if VM_HEAP_NEW
	uint32_t slot_count;

	/* An array, a function, a Proxy and the like share their layouts. */
	if (object->cell.type != &vm_object_type || object->kind != VM_KIND_OBJECT)
		return 0;

	/* So do an object that answers for its properties itself and one with values made later. */
	if (object->native_operations != NULL || (object->flags & VM_OBJECT_LAZY_SLOTS) != 0U)
		return 0;

	/* A few slots are cheap to make again, and shared. */
	slot_count = vm_shape_slot_count(object->shape);
	if (slot_count < OBJECT_OWN_MIN)
		return 0;

	/* Succeeded: the object takes a layout of its own. */
	return 1;
#else
	/* The older heap's inline caches forget no dead shape, which an own layout, on no transition, would be: none is made there. */
	UNUSED_PARAMETER(object);
	return 0;
#endif
}

/*
 * Gives an object a layout of its own, without the key skip and with the key
 * change given new attributes (VM_VALUE_EMPTY for neither), moving the values
 * together.  ENOMEM leaves the object as it was.
 */
static int
object_make_own(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value skip,
	vm_value change,
	uint32_t attributes)
{
	struct vm_shape *shape;
	vm_value *keys;
	vm_value *slots;
	uint32_t *old_slots;
	uint32_t *old_attributes;
	uint32_t count;
	uint32_t kept;
	uint32_t index;

	/* The old layout, and the values in the order they were added. */
	count = vm_shape_count(object->shape);
	keys = calloc(count + 1U, sizeof(*keys));
	old_slots = calloc(count + 1U, sizeof(*old_slots));
	old_attributes = calloc(count + 1U, sizeof(*old_attributes));
	slots = calloc(count + 1U, sizeof(*slots));
	if (keys == NULL ||
	    old_slots == NULL ||
	    old_attributes == NULL ||
	    slots == NULL) {
		free(keys);
		free(old_slots);
		free(old_attributes);
		free(slots);
		return ENOMEM;
	}

	/* Fills them from the shape. */
	vm_shape_keys(object->shape, keys, old_slots, old_attributes);

	/* The keys that stay, packed in their order, with the attributes each is to have. */
	kept = 0;
	for (index = 0; index < count; index++) {
		/* The key deleted is left out. */
		if (keys[index] == skip)
			continue;

		/* The key keeps its old slot's number, from which its value is read. */
		keys[kept] = keys[index];
		old_slots[kept] = old_slots[index];
		old_attributes[kept] = old_attributes[index];
		if (keys[kept] == change)
			old_attributes[kept] = attributes;
		kept++;
	}

	/* The layout (nothing collects while it is made: the object and its shape, which keeps the keys, stay as they are). */
	shape = vm_shape_own_make(heap, object->shape, keys, old_attributes, kept);
	if (shape != NULL) {
		for (index = 0; index < kept; index++)
			slots[index] = vm_object_slots(object)[old_slots[index]];
	}

	/* The lists of the old layout are no longer needed. */
	free(keys);
	free(old_slots);
	free(old_attributes);
	if (shape == NULL) {
		free(slots);
		return ENOMEM;
	}

	/* The values in their new places, of which there are no more than before, and the shape that names them. */
	object_take_layout(heap, object, shape, slots, kept);
	free(slots);

	/* Succeeded: the object has a layout of its own. */
	return 0;
}

/* Deletes a named property by taking a shape that says its key is gone, leaving the other values where they are. */
static int
object_mark_deleted(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	uint32_t slot)
{
	struct vm_shape *shape;

	/* The shape without the key; without memory the object stays as it was (the object, which nothing pins, relies on the making of a shape, which never moves, to move nothing). */
	shape = vm_shape_delete(heap, object->shape, key);
	if (shape == NULL)
		return ENOMEM;

	/* The value goes with the shape that names it, with nothing made in between (no cell is stored: no barrier). */
	vm_object_slots(object)[slot] = VM_VALUE_UNDEFINED;
	object->shape = shape;

	/* Succeeded: the property is gone. */
	return 0;
}

/* Makes an object's path again when it has dead slots, so that each property's slot is its place in the order. */
static int
object_pack_slots(
	struct vm_heap *heap,
	struct vm_object *object)
{
	uint32_t slot_count;
	uint32_t count;
	int error;

	/* A path without a dead step is packed already. */
	slot_count = vm_shape_slot_count(object->shape);
	count = vm_shape_count(object->shape);
	if (slot_count == count)
		return 0;

	/* The same properties on a new path, their values moved down. */
	error = object_reshape(heap, object, VM_VALUE_EMPTY, VM_VALUE_EMPTY, 0U);
	if (error != 0)
		return error;

	/* Succeeded: no slot is dead. */
	return 0;
}

/*
 * Puts an object's named properties in an order: the keys given first, in
 * their order, then the rest as they were.  A key given that the object does
 * not have is added with the value and attributes given for it (fill is
 * VM_VALUE_EMPTY for a key that is only to be moved when it is there); a key
 * given twice is placed once, where it first comes.  The object's elements
 * are not touched.  The new path from the root shape is the same for every
 * object ordered the same way, so the objects share it.
 *
 * A fill value must be no cell (a lazy value, or empty): it is stored with
 * no write barrier, from a list the collector does not know; a cell is refused
 * with EINVAL.  Only named keys of an object that is no array: an array index
 * (which belongs in the elements) or an array (whose first slot is its length)
 * is refused with EINVAL too.  The values change their places only once all is
 * made, so ENOMEM leaves the object as it was.  O(N) in the object's
 * properties and the keys given.
 */
int
vm_object_order_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	const vm_value *keys,
	const vm_value *fill,
	const uint32_t *attributes,
	uint32_t count)
{
	struct vm_shape *shape;
	vm_value owner;
	vm_value *old_keys;
	uint32_t *old_slots;
	uint32_t *old_attributes;
	uint32_t *sources;
	uint8_t *placed;
	uint32_t *fills;
	vm_value *slots;
	uint32_t old_count;
	uint32_t capacity;
	uint32_t kept;
	uint32_t index;
	uint32_t slot;
	uint32_t found_attributes;
	size_t mark;
	int is_index;
	int is_cell;
	int error;

	/*
	 * Named keys only, of an object whose slots hold only named properties.
	 * What fills one is no cell, so that the caller's array, which is no slot,
	 * reads the same after a collection.
	 */
	object = vm_object_now(object);
	if ((object->flags & VM_OBJECT_ARRAY) != 0U || object->kind == VM_KIND_ARRAY)
		return EINVAL;
	for (index = 0; index < count; index++) {
		is_index = vm_key_array_index(keys[index], &slot);
		if (is_index)
			return EINVAL;
		is_cell = vm_value_is_cell(fill[index]);
		if (is_cell)
			return EINVAL;
	}

	/* The slots are used as places in the order below, so none may be dead. */
	error = object_pack_slots(heap, object);
	if (error != 0)
		return error;

	/* The old layout, and room for the new one. */
	old_count = vm_shape_count(object->shape);
	if (count > UINT32_MAX - old_count - 1U)
		return ENOMEM;
	capacity = old_count + count + 1U;
	old_keys = calloc(old_count + 1U, sizeof(*old_keys));
	old_slots = calloc(old_count + 1U, sizeof(*old_slots));
	old_attributes = calloc(old_count + 1U, sizeof(*old_attributes));
	placed = calloc(old_count + 1U, sizeof(*placed));
	sources = calloc(capacity, sizeof(*sources));
	fills = calloc(capacity, sizeof(*fills));
	slots = NULL;
	error = 0;
	if (old_keys == NULL || old_slots == NULL || old_attributes == NULL || placed == NULL || sources == NULL || fills == NULL) {
		error = ENOMEM;
		goto out;
	}
	vm_shape_keys(object->shape, old_keys, old_slots, old_attributes);

	/* The keys given, each where it is or new; a value is noted by its old slot, or as UINT32_MAX, which is no slot's number, and its place in the fill.  The object, which nothing pins, relies on the making of a shape, which never moves, to move nothing. */
	shape = vm_shape_root_of(heap, object->shape);
	kept = 0;
	for (index = 0; error == 0 && index < count; index++) {
		if (vm_shape_find(object->shape, keys[index], &slot, &found_attributes)) {
			/* With no dead slot, a key's slot is its place in the order vm_shape_keys gives. */
			if (slot >= old_count || placed[slot])
				continue;
			placed[slot] = 1;
			shape = vm_shape_add(heap, shape, keys[index], found_attributes);
			sources[kept] = slot;
		} else {
			/* A key not there, or given before: once at most. */
			if (fill[index] == VM_VALUE_EMPTY || vm_shape_find(shape, keys[index], &slot, &found_attributes))
				continue;
			shape = vm_shape_add(heap, shape, keys[index], attributes[index]);
			sources[kept] = UINT32_MAX;
			fills[kept] = index;
		}
		if (shape == NULL) {
			error = ENOMEM;
			break;
		}
		kept++;
	}

	/* The rest, in the order they were added. */
	for (index = 0; error == 0 && index < old_count; index++) {
		if (placed[index])
			continue;
		shape = vm_shape_add(heap, shape, old_keys[index], old_attributes[index]);
		if (shape == NULL) {
			error = ENOMEM;
			break;
		}
		sources[kept] = old_slots[index];
		kept++;
	}

	/* The room for them, which may collect when the slots become more. */
	if (error == 0) {
		mark = vm_pin_enter(heap);
		owner = vm_value_cell(object);
		vm_pin_argument(heap, &owner);
		error = object_grow_slots(heap, &owner, kept);
		object = vm_object_of(owner);
		vm_pin_leave(heap, mark);
	}

	/* The new order is put together beside the object, whose slots it is made of. */
	if (error == 0) {
		slots = calloc(kept + 1U, sizeof(*slots));
		if (slots == NULL)
			error = ENOMEM;
	}

	/* The values, read once nothing more is made (a collection may have moved them). */
	if (error == 0) {
		for (index = 0; index < kept; index++)
			slots[index] = sources[index] == UINT32_MAX ? fill[fills[index]] : vm_object_slots(object)[sources[index]];
		memcpy(vm_object_slots(object), slots, (size_t)kept * sizeof(*slots));
		object->shape = shape;

		/* The values were copied in bulk: the owner is remembered if it is old and may refer to a young cell. */
		vm_write_range(heap, object, vm_object_slots(object), kept);
	}

out:
	free(old_keys);
	free(old_slots);
	free(old_attributes);
	free(placed);
	free(sources);
	free(fills);
	free(slots);
	return error;
}

/*
 * Changes the attributes of an object's named properties in one step (the
 * path from the root shape is made once, not once for each property).  The
 * caller holds the object.
 */
int
vm_object_map_attributes(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_attribute_map map,
	void *context)
{
	struct vm_shape *shape;
	vm_value *keys;
	uint32_t *slots;
	uint32_t *attributes;
	uint32_t count;
	uint32_t wanted;
	uint32_t index;
	int changed;
	int error;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The values stay where they are below, so no slot may be dead. */
	error = object_pack_slots(heap, object);
	if (error != 0)
		return error;

	/* An object with no named property has nothing to change. */
	count = vm_shape_count(object->shape);
	if (count == 0U)
		return 0;

	/* The layout: keys, slots and attributes in the order the properties were added. */
	keys = calloc(count, sizeof(*keys));
	slots = calloc(count, sizeof(*slots));
	attributes = calloc(count, sizeof(*attributes));
	if (keys == NULL ||
	    slots == NULL ||
	    attributes == NULL) {
		free(keys);
		free(slots);
		free(attributes);
		return ENOMEM;
	}

	/* Fills them from the shape. */
	vm_shape_keys(object->shape, keys, slots, attributes);

	/* Asks for each property's new attributes, keeping them in place of the old ones. */
	changed = 0;
	for (index = 0; index < count; index++) {
		/* The values are not moved, so a property's slot must be its place in the order. */
		assert(slots[index] == index);
		wanted = map(context, keys[index], attributes[index]);
		assert(((wanted ^ attributes[index]) & VM_PROPERTY_ACCESSOR) == 0U);
		if (wanted != attributes[index])
			changed = 1;
		attributes[index] = wanted;
	}

	/* An object whose attributes all stay keeps its shape. */
	error = 0;
	shape = object->shape;
	if (changed) {
		/* The new path from the root (nothing holds it yet, and making a shape frees none). */
		shape = vm_shape_root_of(heap, shape);
		for (index = 0; error == 0 && index < count; index++) {
			shape = vm_shape_add(heap, shape, keys[index], attributes[index]);
			if (shape == NULL)
				error = ENOMEM;
		}
	}

	/* The lists of the old layout are no longer needed. */
	free(keys);
	free(slots);
	free(attributes);
	if (error != 0)
		return error;

	/* Succeeded: the object has its new attributes (a shape is never young: no barrier for it). */
	object->shape = shape;
	return 0;
}

/*
 * Adds a table's accessors to an object, each a value made later.  The shape
 * and the values that one table added to an object of one shape takes are
 * made once and kept by the heap (vm_heap_destroy frees them).
 */
int
vm_object_add_lazy_accessors(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_realm *realm,
	uint32_t first,
	uint32_t count,
	vm_lazy_key name,
	void *context,
	uint32_t attributes)
{
	struct vm_lazy_layout *layout;
	struct vm_shape *from;
	vm_value owner;
	uint32_t base;
	size_t mark;
	int error;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* An ordinary object, whose internal value is free to name the realm, or names it already (a table added before). */
	assert(object->kind == VM_KIND_OBJECT);
	assert(object->native_operations == NULL);
	assert(object->internal == VM_VALUE_EMPTY || object->internal == vm_value_cell(realm));
	assert((attributes & VM_PROPERTY_ACCESSOR) != 0U);

	/* The layout made before for the table and the object's shape, or a new one. */
	from = object->shape;
	for (layout = heap->lazy_layouts; layout != NULL; layout = layout->next) {
		if (layout->first == first && layout->from == from)
			break;
	}
	assert(layout == NULL || (layout->indices == count && layout->attributes == attributes));
	if (layout == NULL) {
		error = object_lazy_layout_make(heap, from, first, count, name, context, attributes, &layout);
		if (error != 0)
			return error;
	}

	/* The slots' room first, which may collect, so that nothing fails once the object changes. */
	base = vm_shape_slot_count(from);
	mark = vm_pin_enter(heap);
	owner = vm_value_cell(object);
	vm_pin_argument(heap, &owner);
	error = object_grow_slots(heap, &owner, base + layout->count);
	object = vm_object_of(owner);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* The values (no cells, so no barrier), then the shape that names them. */
	if (layout->count != 0U)
		memcpy(&vm_object_slots(object)[base], layout->values, layout->count * sizeof(layout->values[0]));
	object->shape = layout->to;

	/* The realm that makes them. */
	vm_write(heap, object, &object->internal, vm_value_cell(realm));

	/* Succeeded: the accessors are there. */
	return 0;
}

/* Makes the layout a table of lazy accessors takes on a shape, and keeps it. */
static int
object_lazy_layout_make(
	struct vm_heap *heap,
	struct vm_shape *from,
	uint32_t first,
	uint32_t count,
	vm_lazy_key name,
	void *context,
	uint32_t attributes,
	struct vm_lazy_layout **result)
{
	struct vm_lazy_layout *layout;
	struct vm_shape *shape;
	vm_value key;
	uint32_t base;
	uint32_t index;
	uint32_t slot;
	uint32_t found_attributes;
	int is_index;
	int error;

	/* The shape the layout starts from is kept for every object of it, so it is no object's alone. */
	assert(!vm_shape_is_own(from));

	/* Every number fits a lazy value, and every value fits the layout. */
	if (count > VM_VALUE_LAZY_MAX - first)
		return EINVAL;
	layout = calloc(1U, sizeof(*layout) + (size_t)count * sizeof(layout->values[0]));
	if (layout == NULL)
		return ENOMEM;

	/* The keys in the table's order (the shapes need no root yet: making a key or a shape frees none). */
	base = vm_shape_slot_count(from);
	shape = from;
	error = 0;
	for (index = 0; index < count; index++) {
		key = VM_VALUE_EMPTY;
		error = name(heap, context, index, &key);
		if (error != 0)
			break;
		if (key == VM_VALUE_EMPTY)
			continue;
		is_index = vm_key_array_index(key, &slot);
		if (is_index) {
			error = EINVAL;
			break;
		}

		/* A key the object had is an error; one the table named before keeps its place. */
		if (vm_shape_find(shape, key, &slot, &found_attributes)) {
			if (slot < base) {
				error = EINVAL;
				break;
			}
			layout->values[slot - base] = vm_value_lazy(first + index);
			continue;
		}
		shape = vm_shape_add(heap, shape, key, attributes);
		if (shape == NULL) {
			error = ENOMEM;
			break;
		}
		layout->values[layout->count] = vm_value_lazy(first + index);
		layout->count++;
	}
	if (error != 0) {
		free(layout);
		return error;
	}

	/* Kept for the next object of the shape (another realm's). */
	layout->first = first;
	layout->indices = count;
	layout->attributes = attributes;
	layout->from = from;
	layout->to = shape;
	layout->next = heap->lazy_layouts;
	heap->lazy_layouts = layout;
	*result = layout;

	/* Succeeded: the layout is made. */
	return 0;
}

/* Tells whether a key is an array's length. */
static int
object_is_length(
	struct vm_object *object,
	vm_value key)
{
	struct vm_cell *cell;
	int is_cell;
	int matches;

	/* Only arrays have the special length. */
	if ((object->flags & VM_OBJECT_ARRAY) == 0U)
		return 0;

	/* A key that is not a string is not "length". */
	is_cell = vm_value_is_cell(key);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(key);
	if (cell->type != &vm_string_type)
		return 0;

	/* Compare the existing key without allocating a new atom or hiding allocation failure. */
	matches = vm_string_equal_ascii((struct vm_string *)cell, "length");
	if (!matches)
		return 0;

	/* The key is the array's length. */
	return 1;
}

/* Copies an array's length field into its length property (slot 0). */
static void
object_sync_length(
	struct vm_heap *heap,
	struct vm_object *object)
{
	UNUSED_PARAMETER(heap);

	/* Only arrays have the property. */
	if ((object->flags & VM_OBJECT_ARRAY) == 0U)
		return;

	/* The length as a number (an int32 while it fits). */
	vm_object_slots(object)[0] = vm_value_number((double)object->length);
}

/* Marks ordinary object storage and the two Proxy protocol ownership edges. */
static void
object_proxy_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct vm_proxy *proxy;

	/* The object's shape, prototype, slots and elements; a stale one has only the Proxy that took its place. */
	vm_object_trace(visitor, cell);
	if ((cell->gc & VM_GC_STALE) != 0U)
		return;

	/* Revocation clears both protocol fields, allowing their former graphs to be reclaimed. */
	proxy = (struct vm_proxy *)cell;
	vm_visit_value(visitor, &proxy->target);
	vm_visit_value(visitor, &proxy->handler);
}

/* Orders actual array-index keys numerically without signed-int32 truncation or coercion. */
static int
object_array_key_compare(
	const void *left,
	const void *right)
{
	uint32_t first;
	uint32_t second;
	int is_index;

	/* Enumeration filtering guarantees both keys are indices; normalization is pure and cannot run script. */
	is_index = vm_key_array_index(*(const vm_value *)left, &first);
	if (!is_index)
		return 0;
	is_index = vm_key_array_index(*(const vm_value *)right, &second);
	if (!is_index)
		return 0;

	/* Smaller numeric indices sort first, including the atom-backed upper half of uint32. */
	if (first < second)
		return -1;
	if (first > second)
		return 1;

	/* Succeeded: equal numeric indices compare equally. */
	return 0;
}

/*
 * Recognizes actual uint32 array-index spellings without widening the ordinary storage key representation:
 * an int32 key that is not negative, or an atom spelling an index of 2^31 or more.  This is the test of an
 * array index that tracks a length; vm_value_is_array_index only names the keys the elements are indexed by.
 */
int
vm_key_array_index(
	vm_value key,
	uint32_t *index)
{
	struct vm_string *string;
	uint64_t number;
	uint32_t position;
	uint16_t unit;
	int is_index;
	int is_string;

	/* Existing small numeric keys already carry their exact nonnegative index. */
	is_index = vm_value_is_array_index(key, index);
	if (is_index)
		return 1;
	is_string = vm_value_is_string(key);
	if (!is_string)
		return 0;

	/* Canonical decimal array indices have at most ten digits and no redundant leading zero. */
	string = (struct vm_string *)vm_value_as_cell(key);
	if (string->length == 0U || string->length > 10U)
		return 0;
	unit = vm_string_at(string, 0);
	if (unit == '0' && string->length != 1U)
		return 0;

	/* Exact integer accumulation excludes nondecimal syntax and the reserved uint32 maximum. */
	number = 0;
	for (position = 0; position < string->length; position++) {
		unit = vm_string_at(string, position);
		if (unit < '0' || unit > '9')
			return 0;
		number = number * 10U + (uint64_t)(unit - '0');
	}

	/* The string 4294967295 is an ordinary property name rather than an array index. */
	if (number >= (uint64_t)4294967295U)
		return 0;
	*index = (uint32_t)number;

	/* Succeeded: the existing atom names one exact array index, including indices above signed int32. */
	return 1;
}

/* Tells whether a key is a class's private name (a symbol so marked). */
static int
object_key_is_private(
	vm_value key)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only a symbol cell can be one. */
	is_cell = vm_value_is_cell(key);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(key);
	if (cell->type != &vm_symbol_type)
		return 0;

	/* Its mark. */
	if (((struct vm_symbol *)cell)->private_name)
		return 1;
	return 0;
}

/*
 * Makes a new cell, old as a global is, that holds what a realm's global holds,
 * its slots and elements too, with the room it has and no identity (which stays
 * with the cell scripts hold).  0, or ENOMEM with nothing changed.  It may
 * collect, and nothing does from its return until the caller lets it.
 */
static int
object_global_taken(
	struct vm_realm *realm,
	struct vm_object **result)
{
	struct vm_heap *heap;
	struct vm_object *global;
	struct vm_object *taken;

	/* The cell, made among the old ones with the room the old global has. */
	heap = realm->heap;
	global = realm->global;
	vm_heap_pretenure_begin(heap);
	taken = vm_heap_alloc(heap, &vm_object_type, object_bytes(VM_SLOT_BASE(struct vm_object), object_slot_capacity(global), global->element_capacity));
	vm_heap_pretenure_end(heap);
	if (taken == NULL)
		return ENOMEM;

	/* The global is read only now, after the last collection. */
	global = realm->global;
	memcpy((unsigned char *)taken + sizeof(struct vm_cell), (const unsigned char *)global + sizeof(struct vm_cell),
	    global->elements_at - sizeof(struct vm_cell) + (size_t)global->element_capacity * sizeof(vm_value));
	taken->identity = 0;

	/* Succeeded: the caller has the new global. */
	*result = taken;
	return 0;
}

/*
 * Makes an object stale: newer is the object in use from now on, and the old
 * cell has room for no slot or element and no shape any object has.  It does
 * not collect and cannot fail; the caller records the reference (the write
 * barrier) and has the running script take newer where it has old.
 */
static void
object_make_stale(
	struct vm_heap *heap,
	struct vm_object *old,
	struct vm_object *newer)
{
	UNUSED_PARAMETER(heap);

#if VM_GC_TEST_STACK
	/* The old slots and elements are none of the object's any more, which a test that replaces every object shows to who still uses them. */
	if (vm_heap_grows_always(heap))
		vm_heap_fill_stale(heap, &old->cell, vm_object_slots(old), (size_t)object_slot_capacity(old) + old->element_capacity);
#endif

	/* The old cell stands for the new one; no shape, native body, or element of it is found any more. */
	old->shape = &vm_shape_stale;
	old->element_capacity = 0U;
	old->link.newer = vm_value_cell(newer);
#if VM_HEAP_NEW
	old->cell.gc &= ~VM_GC_NATIVE;
#endif
	old->cell.gc |= VM_GC_STALE;

#if VM_GC_TEST_STACK
	/* Nor are the fields. */
	if (vm_heap_grows_always(heap)) {
		old->internal = VM_VALUE_EMPTY;
		old->length = OBJECT_STALE_FILL;
		old->flags = (uint16_t)OBJECT_STALE_FILL;
		old->identity = OBJECT_STALE_FILL;
		old->reserved = OBJECT_STALE_FILL;
		old->native_operations = NULL;
		if (old->cell.type == &vm_function_type) {
			((struct vm_function *)old)->data = VM_VALUE_EMPTY;
			((struct vm_function *)old)->source = VM_VALUE_EMPTY;
			((struct vm_function *)old)->bound_target = VM_VALUE_EMPTY;
		} else if (old->cell.type == &object_proxy_type) {
			((struct vm_proxy *)old)->target = VM_VALUE_EMPTY;
			((struct vm_proxy *)old)->handler = VM_VALUE_EMPTY;
		}
	}
#endif
}
