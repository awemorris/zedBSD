/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables and the globals of WebAssembly, bodies that instances share.
 *
 * A table's items are references in memory outside the heap, which its body's
 * visit hands to the collector; every write tells the collector of it.  The
 * collector is told of the items' memory too, so that it brings a collection
 * nearer.  A
 * global is 64 bits of a number or one reference; the place of its bits never
 * moves, so that an instance keeps the address.
 */

#include "wasm/reader.h"
#include "wasm/store.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void table_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void table_finalize(struct vm_heap *heap, struct vm_native *native);
static size_t table_external(const struct vm_native *native);
static void table_tell(struct vm_heap *heap, struct wasm_table *table);
static void variable_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static int table_holds(const struct wasm_table *table, uint32_t index, uint32_t count);
static int table_make_room(struct vm_heap *heap, struct wasm_table *table, uint32_t count);
static void table_put(struct vm_heap *heap, struct wasm_table *table, uint32_t index, uint32_t count, vm_value value);

/* A table's body: the items are visited, and go with it. */
static const struct vm_native_class table_class = {
	{ "wasm-table", table_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	table_finalize,
	table_external,
	0U
};

/* A global's body: its reference is visited. */
static const struct vm_native_class variable_class = {
	{ "wasm-global", variable_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/*
 * Makes a table of a reference type with limits.minimum items, each first, that
 * may grow to limits.maximum (WASM_NONE for no maximum).
 *
 * first is a value the caller has in a slot (a null, or a reference).  Gives
 * back the body's value in result and returns 0, EINVAL (a type that is not a
 * reference's, or a maximum below the minimum) or ENOMEM (also for more than
 * WASM_MAX_TABLE_ITEMS items); on a failure result is undefined.
 */
int
wasm_table_new(
	struct vm_heap *heap,
	uint8_t type,
	struct wasm_limits limits,
	vm_value first,
	vm_value *result)
{
	struct wasm_table *table;
	struct vm_native *native;
	vm_value *items;
	uint32_t index;
	int is_reference;

	/* Nothing is made yet. */
	*result = VM_VALUE_UNDEFINED;

	/* A table holds references of one of the types. */
	is_reference = wasm_type_is_reference(type);
	if (is_reference == 0)
		return EINVAL;
	if (limits.minimum > WASM_MAX_TABLE_ITEMS)
		return ENOMEM;
	if (limits.maximum != WASM_NONE && limits.maximum < limits.minimum)
		return EINVAL;

	/* The items, outside the heap. */
	items = NULL;
	if (limits.minimum != 0U) {
		items = malloc((size_t)limits.minimum * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
	}
	for (index = 0; index < limits.minimum; index++)
		items[index] = first;

	/* The body; nothing collects while the items are its alone. */
	native = vm_native_new(heap, &table_class, sizeof(*table));
	if (native == NULL) {
		free(items);
		return ENOMEM;
	}

	/* What the loop reads, and the shape of the table. */
	table = (struct wasm_table *)(void *)native;
	table->raw.items = items;
	table->raw.count = limits.minimum;
	table->type = type;
	table->maximum = limits.maximum;
	table->room = limits.minimum;
	if (limits.minimum != 0U)
		vm_write_range(heap, native, items, limits.minimum);
	table_tell(heap, table);

	/* Succeeded: the value of the body. */
	*result = vm_value_cell(native);
	return 0;
}

/* Reads an item: 0, or ERANGE for an index past the end. */
int
wasm_table_get(
	const struct wasm_table *table,
	uint32_t index,
	vm_value *value)
{
	/* The index is within the items. */
	if (index >= table->raw.count)
		return ERANGE;

	/* Succeeded: the item. */
	*value = table->raw.items[index];
	return 0;
}

/* Writes an item: 0, or ERANGE for an index past the end, which writes nothing. */
int
wasm_table_set(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t index,
	vm_value value)
{
	/* The index is within the items. */
	if (index >= table->raw.count)
		return ERANGE;

	/* The store is told to the collector. */
	vm_native_write(heap, &table->raw.native, &table->raw.items[index], value);

	/* Succeeded. */
	return 0;
}

/*
 * Grows a table by count items, each value.
 *
 * Returns the number of items it had before, or -1 when it cannot have so
 * many (its maximum, or WASM_MAX_TABLE_ITEMS) or there is no memory; then
 * nothing changes.
 */
int64_t
wasm_table_grow(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t count,
	vm_value value)
{
	uint32_t before;
	uint64_t wanted;
	int error;

	/* Growing by nothing only reports the count. */
	before = table->raw.count;
	if (count == 0U)
		return (int64_t)before;

	/* The sum is taken in 64 bits, for the count may be any. */
	wanted = (uint64_t)before + (uint64_t)count;
	if (wanted > WASM_MAX_TABLE_ITEMS)
		return -1;
	if (table->maximum != WASM_NONE && wanted > table->maximum)
		return -1;

	/* The items may need more memory. */
	if (wanted > table->room) {
		error = table_make_room(heap, table, (uint32_t)wanted);
		if (error != 0)
			return -1;
	}

	/* The new items, then the count that shows them to the loop and the collector. */
	table->raw.count = (uint32_t)wanted;
	table_put(heap, table, before, count, value);

	/* Succeeded: the count before. */
	return (int64_t)before;
}

/* Writes value in count items from index on: 0, or ERANGE, which writes nothing. */
int
wasm_table_fill(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t index,
	uint32_t count,
	vm_value value)
{
	int holds;

	/* The whole run is within the items. */
	holds = table_holds(table, index, count);
	if (!holds)
		return ERANGE;

	/* The run. */
	table_put(heap, table, index, count, value);

	/* Succeeded. */
	return 0;
}

/*
 * Copies count items of from, from from_index on, over those of to from
 * to_index on, as if the source were read first (the two may be one table).
 *
 * Returns 0, or ERANGE for a run past the end of either, which writes nothing.
 */
int
wasm_table_copy(
	struct vm_heap *heap,
	struct wasm_table *to,
	uint32_t to_index,
	const struct wasm_table *from,
	uint32_t from_index,
	uint32_t count)
{
	int holds;

	/* Both runs are within their tables. */
	holds = table_holds(to, to_index, count);
	if (!holds)
		return ERANGE;
	holds = table_holds(from, from_index, count);
	if (!holds)
		return ERANGE;

	/* Nothing to copy, and no items perhaps. */
	if (count == 0U)
		return 0;

	/* The runs may overlap; nothing collects while they move. */
	memmove(&to->raw.items[to_index], &from->raw.items[from_index], (size_t)count * sizeof(*to->raw.items));
	vm_write_range(heap, &to->raw.native, &to->raw.items[to_index], count);

	/* Succeeded. */
	return 0;
}

/*
 * Copies count values, which the caller has in slots the collector knows, over
 * the items of to from to_index on: the writing of a segment of elements.
 *
 * Returns 0, or ERANGE for a run past the end, which writes nothing.
 */
int
wasm_table_init(
	struct vm_heap *heap,
	struct wasm_table *to,
	uint32_t to_index,
	const vm_value *values,
	uint32_t count)
{
	int holds;

	/* The run is within the table. */
	holds = table_holds(to, to_index, count);
	if (!holds)
		return ERANGE;

	/* Nothing to copy, and no values perhaps. */
	if (count == 0U)
		return 0;

	/* The values, told to the collector. */
	memcpy(&to->raw.items[to_index], values, (size_t)count * sizeof(*values));
	vm_write_range(heap, &to->raw.native, &to->raw.items[to_index], count);

	/* Succeeded. */
	return 0;
}

/*
 * Makes a global of a type, which the scripts and the code may change when
 * changes is set, with its first number bits or its first reference.
 *
 * reference is a value the caller has in a slot.  Gives back the body's value
 * in result and returns 0, EINVAL (a type that is none) or ENOMEM; on a
 * failure result is undefined.
 */
int
wasm_variable_new(
	struct vm_heap *heap,
	uint8_t type,
	uint8_t changes,
	uint64_t bits,
	vm_value reference,
	vm_value *result)
{
	struct wasm_variable *variable;
	struct vm_native *native;

	/* Nothing is made yet. */
	*result = VM_VALUE_UNDEFINED;

	/* The types of values. */
	switch (type) {
	case WASM_TYPE_I32:
	case WASM_TYPE_I64:
	case WASM_TYPE_F32:
	case WASM_TYPE_F64:
	case WASM_TYPE_FUNCREF:
	case WASM_TYPE_EXTERNREF:
	case WASM_TYPE_EXNREF:
		break;
	default:
		return EINVAL;
	}

	/* The body. */
	native = vm_native_new(heap, &variable_class, sizeof(*variable));
	if (native == NULL)
		return ENOMEM;

	/* What it holds; the reference is told to the collector. */
	variable = (struct wasm_variable *)(void *)native;
	variable->bits = bits;
	variable->type = type;
	variable->changes = changes;
	vm_native_write(heap, native, &variable->reference, reference);

	/* Succeeded: the value of the body. */
	*result = vm_value_cell(native);
	return 0;
}

/* Reports the body of the table an object a script sees shows, or NULL. */
struct wasm_table *
wasm_table_of_object(
	vm_value value)
{
	struct vm_native *native;

	/* The body of the object, when it is of the class. */
	native = vm_native_of(value, &table_class);
	if (native == NULL)
		return NULL;

	/* It is the body. */
	return (struct wasm_table *)(void *)native;
}

/* Reports the table body a value is, or NULL. */
struct wasm_table *
wasm_table_of(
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
	if (cell->type != &table_class.cell)
		return NULL;

	/* It is the body. */
	return (struct wasm_table *)(void *)cell;
}

/* Reports the body of the global an object a script sees shows, or NULL. */
struct wasm_variable *
wasm_variable_of_object(
	vm_value value)
{
	struct vm_native *native;

	/* The body of the object, when it is of the class. */
	native = vm_native_of(value, &variable_class);
	if (native == NULL)
		return NULL;

	/* It is the body. */
	return (struct wasm_variable *)(void *)native;
}

/* Reports the global body a value is, or NULL. */
struct wasm_variable *
wasm_variable_of(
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
	if (cell->type != &variable_class.cell)
		return NULL;

	/* It is the body. */
	return (struct wasm_variable *)(void *)cell;
}

/* Visits the items of a table, up to its count. */
static void
table_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_table *table;

	/* A body that is all zero has none. */
	table = (struct wasm_table *)(void *)cell;
	if (table->raw.count != 0U)
		vm_visit_values(visitor, table->raw.items, table->raw.count);
}

/* Frees the items of a dead table, and takes back what the collector was told. */
static void
table_finalize(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct wasm_table *table;

	/* A body that is all zero was told of nothing and has no items. */
	table = (struct wasm_table *)(void *)native;
	if (table->told != 0U)
		vm_heap_external(heap, -(ptrdiff_t)table->told);
	free(table->raw.items);
}

/* Reports the bytes outside the heap that a table's body keeps. */
static size_t
table_external(
	const struct vm_native *native)
{
	const struct wasm_table *table;

	/* Those it told of. */
	table = (const struct wasm_table *)(const void *)native;
	return table->told;
}

/*
 * Tells the collector of the memory the items now take, which only grows while
 * the table lives.  The most items take far less than the heap's signed count
 * can hold, on any machine.
 */
static void
table_tell(
	struct vm_heap *heap,
	struct wasm_table *table)
{
	size_t bytes;

	/* The bytes the items may use, and nothing when it is what was told. */
	bytes = (size_t)table->room * sizeof(*table->raw.items);
	if (bytes <= table->told)
		return;

	/* The body keeps them until it dies. */
	vm_heap_external(heap, (ptrdiff_t)(bytes - table->told));
	table->told = bytes;
}

/* Visits the reference of a global. */
static void
variable_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_variable *variable;

	/* A global of numbers has an empty one, which is passed over. */
	variable = (struct wasm_variable *)(void *)cell;
	vm_visit_value(visitor, &variable->reference);
}

/* Tells whether the count items from index on are all in a table. */
static int
table_holds(
	const struct wasm_table *table,
	uint32_t index,
	uint32_t count)
{
	/* The sum is taken in 64 bits, so that it cannot wrap. */
	if ((uint64_t)index + (uint64_t)count > (uint64_t)table->raw.count)
		return 0;

	/* They are. */
	return 1;
}

/*
 * Has a table's items hold count, growing by halves of what there is at least
 * and never past the maximum; 0, or ENOMEM with the items as they were.
 */
static int
table_make_room(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t count)
{
	vm_value *items;
	uint64_t room;
	uint64_t most;

	/* Twice the room, but not less than what is asked for. */
	room = (uint64_t)table->room * 2U;
	if (room < count)
		room = count;

	/* No room past what the table may ever hold. */
	most = WASM_MAX_TABLE_ITEMS;
	if (table->maximum != WASM_NONE && table->maximum < most)
		most = table->maximum;
	if (room > most)
		room = most;

	/* The larger memory; the old one stays when there is none. */
	items = realloc(table->raw.items, (size_t)room * sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	table->raw.items = items;
	table->room = (uint32_t)room;
	table_tell(heap, table);

	/* Succeeded. */
	return 0;
}

/* Writes value in a run of items that are within the table, and tells the collector. */
static void
table_put(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t index,
	uint32_t count,
	vm_value value)
{
	uint32_t at;

	/* Nothing, and perhaps no items. */
	if (count == 0U)
		return;

	/* The items, then the collector. */
	for (at = index; at < index + count; at++)
		table->raw.items[at] = value;
	vm_write_range(heap, &table->raw.native, &table->raw.items[index], count);
}
