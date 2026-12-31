/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Table (wasm/api.h): the constructor, length, get, set and grow,
 * and the reading of a value of a script's as a reference.
 *
 * The body of a table (wasm/table.c) holds its items.  The loop of a module
 * reads the body at each instruction, so a growth or a write from a script is
 * seen at once, even during a call.  A table of funcref holds functions of
 * WebAssembly's inside and nulls, never a function a script sees.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/store.h"
#include "base/base.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The room of the text of an error with numbers in it, or with words around the reason a value is refused. */
#define API_TABLE_TEXT_ROOM		256U

/* The bytes of an address type's name that an error quotes. */
#define API_TABLE_ADDRESS_QUOTED	32U

/* The largest maximum a script may declare, which is no limit on the growth: WASM_MAX_TABLE_ITEMS bounds that. */
#define API_TABLE_MOST_MAXIMUM		4294967295U

/* What heads the messages of the constructor and of each member. */
static const char table_who[] = "WebAssembly.Table()";
static const char table_length_who[] = "WebAssembly.Table.length()";
static const char table_get_who[] = "WebAssembly.Table.get()";
static const char table_set_who[] = "WebAssembly.Table.set()";
static const char table_grow_who[] = "WebAssembly.Table.grow()";

/* Why a value is no item of a table of funcref. */
static const char table_function_reason[] = "function-typed object must be null (if nullable) or a Wasm function object";

static int table_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int table_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int table_length_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int table_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int table_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int table_grow(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int table_receiver(struct vm_realm *realm, const char *who, vm_value this_value, struct wasm_table **table);
static int table_element(struct vm_realm *realm, const vm_value *descriptor, uint8_t *type);
static int table_address(struct vm_realm *realm, const vm_value *descriptor);
static int table_address_refused(struct vm_realm *realm, vm_value name);
static vm_value table_default(uint8_t type);
static int table_create(struct vm_realm *realm, uint8_t type, struct wasm_limits limits, const vm_value *first, vm_value *body);
static int table_member(struct vm_realm *realm, const vm_value *descriptor, const char *name, vm_value *value);
static int table_past_end(struct vm_realm *realm, const char *who, const struct wasm_table *table, uint32_t index);

/*
 * Puts Table, with its prototype's length, grow, set and get, on the
 * namespace object, a slot the collector knows.  The prototype is the
 * intrinsic made before, so the objects instances export are of this class.
 * Returns 0, or an errno value.
 */
int
wasm_api_install_table(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	struct vm_object *intrinsic;
	vm_value prototype;
	size_t mark;
	int status;

	/* The prototype of the objects of tables' bodies is made already. */
	intrinsic = realm->intrinsics[VM_INTRINSIC_WASM_TABLE_PROTOTYPE];
	if (intrinsic == NULL)
		return EINVAL;

	/* Keeps in a slot the prototype while the calls may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);
	prototype = vm_value_cell(intrinsic);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Table", 1, table_call, table_construct,
	    vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* length, an accessor scripts enumerate. */
	status = js_builtin_accessor_flags(realm, vm_object_of(prototype), "length", table_length_get, NULL,
	    VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* grow, set and get, in the order scripts see. */
	status = wasm_api_add_function(realm, &prototype, "grow", 1, table_grow);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_add_function(realm, &prototype, "set", 1, table_set);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_add_function(realm, &prototype, "get", 1, table_get);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Table. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads a value of a script's as a reference of a type, funcref, externref or
 * exnref.
 *
 * *reference, which the caller keeps in a slot, is the function of
 * WebAssembly's inside for a function a script saw of one, a null, or the
 * value itself.  A value a funcref does not take, and any value for an
 * exnref, throws a TypeError of who, with before and after around the reason.
 * No script runs.
 *
 * Returns 0, VM_THROWN, or an errno value.
 */
int
wasm_api_reference(
	struct vm_realm *realm,
	const char *who,
	const char *before,
	const char *after,
	uint8_t type,
	vm_value value,
	vm_value *reference)
{
	char text[API_TABLE_TEXT_ROOM];
	const char *refusal;
	vm_value inside;
	int status;

	/* An exception's reference takes no value a script gives, not even null. */
	if (type == WASM_TYPE_EXNREF) {
		refusal = wasm_api_exception_refusal(value);
		snprintf(text, sizeof(text), "%s%s%s", before, refusal, after);
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, text);
		return status;
	}

	/* Any value is an externref, and a null is a funcref too. */
	if (type != WASM_TYPE_FUNCREF || value == VM_VALUE_NULL) {
		*reference = value;
		return 0;
	}

	/* Only a function of WebAssembly's that a script saw is another. */
	inside = wasm_api_function_inside(value);
	if (inside == VM_VALUE_EMPTY) {
		snprintf(text, sizeof(text), "%s%s%s", before, table_function_reason, after);
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, text);
		return status;
	}
	*reference = inside;

	/* Succeeded: the function inside. */
	return 0;
}

/* WebAssembly.Table() without new, which is a TypeError. */
static int
table_call(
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
	status = wasm_api_throw(realm, VM_ERROR_TYPE, table_who, "WebAssembly.Table must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Table(descriptor, init): a table of the descriptor's size, each item init, and the object that shows it. */
static int
table_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_limits limits;
	struct vm_object *prototype;
	struct wasm_table *table;
	const vm_value *descriptor;
	vm_value new_target;
	vm_value prototype_value;
	vm_value first;
	vm_value body;
	vm_value made;
	uint8_t type;
	size_t mark;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &first);
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &made);
	new_target = realm->new_target;

	/* The descriptor is an object or a function. */
	descriptor = &vm_undefined_slot;
	if (count > 0U)
		descriptor = &args[0];
	is_object = vm_value_is_object(*descriptor);
	if (!is_object) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, table_who, "Argument 0 must be a table descriptor");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Its members, read in the order scripts see: element (whose reading gives the type), address, initial, maximum. */
	type = 0U;
	status = table_element(realm, descriptor, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = table_address(realm, descriptor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_limits(realm, table_who, descriptor, WASM_MAX_TABLE_ITEMS, API_TABLE_MOST_MAXIMUM, &limits);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The prototype of the class constructed, which reading may run a script, before init is looked at. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_TABLE_PROTOTYPE], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype_value = vm_value_cell(prototype);

	/* What every item starts as: the type's default unless a value is given. */
	first = table_default(type);
	if (count > 1U && args[1] != VM_VALUE_UNDEFINED) {
		status = wasm_api_reference(realm, table_who,
		    "Argument 2 must be undefined or a value of type compatible with the type of the new table: ", ".", type, args[1], &first);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The body of the table, then the object that shows it. */
	status = table_create(realm, type, limits, &first, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_object_new(realm->heap, vm_object_of(prototype_value), &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	table = wasm_table_of(body);
	vm_native_tie(realm->heap, &table->raw.native, &vm_object_of(made)->cell);
	*result = made;

	/* Succeeded: the result is the Table. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* get Table.prototype.length: the number of items. */
static int
table_length_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_table *table;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a Table has one. */
	status = table_receiver(realm, table_length_who, this_value, &table);
	if (status != 0)
		return status;
	*result = vm_value_int32((int32_t)table->raw.count);

	/* Succeeded: the length. */
	return 0;
}

/* Table.prototype.get(index): the item as scripts see it. */
static int
table_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_table *table;
	uint32_t index;
	size_t mark;
	int status;

	/* Only a Table has items, before its argument is touched. */
	status = table_receiver(realm, table_get_who, this_value, &table);
	if (status != 0)
		return status;

	/* Keeps the object while the conversion may run a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	status = wasm_api_count(realm, table_get_who, "Argument 0", js_argument(args, count, 0), &index);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The bound is read now: the conversion may have grown the table. */
	table = wasm_table_of_object(this_value);
	if (index >= table->raw.count) {
		status = table_past_end(realm, table_get_who, table, index);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* An exception's reference is no value of a script's. */
	if (table->type == WASM_TYPE_EXNREF) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, table_get_who, "invalid type exnref");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The item as scripts see it; a function is made the first time. */
	status = wasm_api_to_js(realm, table->type, 0U, table->raw.items[index], result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the item. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Table.prototype.set(index, value): writes an item, the type's default without a value. */
static int
table_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_table *table;
	vm_value item;
	uint32_t index;
	size_t mark;
	int status;

	/* Only a Table has items, before its argument is touched. */
	status = table_receiver(realm, table_set_who, this_value, &table);
	if (status != 0)
		return status;

	/* Keeps in slots the object and the value while the conversion may run a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &item);
	status = wasm_api_count(realm, table_set_who, "Argument 0", js_argument(args, count, 0), &index);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The bound is read now, before the value is looked at. */
	table = wasm_table_of_object(this_value);
	if (index >= table->raw.count) {
		status = table_past_end(realm, table_set_who, table, index);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The value, read from its slot after the conversion. */
	item = table_default(table->type);
	if (count > 1U) {
		status = wasm_api_reference(realm, table_set_who, "Argument 1 is invalid for table: ", "", table->type, args[1], &item);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The write, which the check above keeps within the items. */
	table = wasm_table_of_object(this_value);
	(void)wasm_table_set(realm->heap, table, index, item);
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the item is written. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Table.prototype.grow(delta, value): grows by delta items, each value, and answers the number of items before. */
static int
table_grow(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_table *table;
	char text[API_TABLE_TEXT_ROOM];
	vm_value item;
	uint32_t delta;
	int64_t before;
	size_t mark;
	int status;

	/* Only a Table grows, before its argument is touched. */
	status = table_receiver(realm, table_grow_who, this_value, &table);
	if (status != 0)
		return status;

	/* Keeps in slots the object and the value while the conversion may run a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &item);
	status = wasm_api_count(realm, table_grow_who, "Argument 0", js_argument(args, count, 0), &delta);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The value of the new items, read from its slot after the conversion. */
	table = wasm_table_of_object(this_value);
	item = table_default(table->type);
	if (count > 1U) {
		status = wasm_api_reference(realm, table_grow_who, "Argument 1 is invalid: ", "", table->type, args[1], &item);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Grows; a refusal changes nothing. */
	table = wasm_table_of_object(this_value);
	before = wasm_table_grow(realm->heap, table, delta, item);
	if (before < 0) {
		snprintf(text, sizeof(text), "failed to grow table by %u", (unsigned)delta);
		status = wasm_api_throw(realm, VM_ERROR_RANGE, table_grow_who, text);
		return vm_pin_return(realm->heap, mark, status);
	}
	*result = vm_value_int32((int32_t)before);

	/* Succeeded: the items before. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the body of the table this_value shows into table, or throws the TypeError of who for another value. */
static int
table_receiver(
	struct vm_realm *realm,
	const char *who,
	vm_value this_value,
	struct wasm_table **table)
{
	int status;

	/* Only the object of a table is one. */
	*table = wasm_table_of_object(this_value);
	if (*table == NULL) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, "Receiver is not a WebAssembly.Table");
		return status;
	}

	/* Succeeded: the body. */
	return 0;
}

/* Reads element of a descriptor, a slot, into type: anyfunc or externref, and nothing else. */
static int
table_element(
	struct vm_realm *realm,
	const vm_value *descriptor,
	uint8_t *type)
{
	const struct vm_string *string;
	vm_value value;
	vm_value name;
	size_t mark;
	int is_anyfunc;
	int is_externref;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &name);

	/* The member, and its name as a string, which an undefined one has too. */
	status = table_member(realm, descriptor, "element", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The type of the name. */
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);
	is_anyfunc = vm_string_equal_ascii(string, "anyfunc");
	is_externref = vm_string_equal_ascii(string, "externref");
	if (is_anyfunc) {
		*type = WASM_TYPE_FUNCREF;
	} else if (is_externref) {
		*type = WASM_TYPE_EXTERNREF;
	} else {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, table_who, "Descriptor property 'element' must be a WebAssembly reference type");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the type. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads address of a descriptor: undefined or "i32", for a table of 64-bit addresses is not supported. */
static int
table_address(
	struct vm_realm *realm,
	const vm_value *descriptor)
{
	const struct vm_string *string;
	vm_value value;
	vm_value name;
	size_t mark;
	int is_i32;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &name);

	/* The member, which may be left out. */
	status = table_member(realm, descriptor, "address", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its name as a string, which must be i32. */
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);
	is_i32 = vm_string_equal_ascii(string, "i32");
	if (!is_i32) {
		status = table_address_refused(realm, name);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the address type is the one there is. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Throws the TypeError of an address type that is not supported, quoting the start of its name; VM_THROWN or an errno value. */
static int
table_address_refused(
	struct vm_realm *realm,
	vm_value name)
{
	const struct vm_string *string;
	struct wb_buffer bytes;
	char quoted[API_TABLE_ADDRESS_QUOTED + 1U];
	char text[API_TABLE_TEXT_ROOM];
	size_t length;
	size_t index;
	int status;

	/* The bytes of the name. */
	wb_buffer_init(&bytes);
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);
	status = vm_string_to_utf8(string, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* Its first bytes, each that is not ASCII shown as a question mark so that no character is cut. */
	length = bytes.length;
	if (length > API_TABLE_ADDRESS_QUOTED)
		length = API_TABLE_ADDRESS_QUOTED;
	for (index = 0U; index < length; index++) {
		quoted[index] = (char)bytes.data[index];
		if (bytes.data[index] >= 0x80U)
			quoted[index] = '?';
	}
	quoted[length] = '\0';
	wb_buffer_release(&bytes);

	/* The error. */
	snprintf(text, sizeof(text), "Unknown address type '%s'; pass 'i32'", quoted);
	status = wasm_api_throw(realm, VM_ERROR_TYPE, table_who, text);

	/* Reports the throw. */
	return status;
}

/* Reports the item a table of a type has where no value is given: undefined for externref, else a null reference. */
static vm_value
table_default(
	uint8_t type)
{
	/* A function's or an exception's reference is null. */
	if (type != WASM_TYPE_EXTERNREF)
		return VM_VALUE_NULL;

	/* Any value's is undefined. */
	return VM_VALUE_UNDEFINED;
}

/*
 * Makes the body of a table into body, a pinned slot, with each item *first, a
 * slot the collector knows; collects once and tries again when there is no
 * room for it.  0, VM_THROWN with a RangeError, or an errno value.
 */
static int
table_create(
	struct vm_realm *realm,
	uint8_t type,
	struct wasm_limits limits,
	const vm_value *first,
	vm_value *body)
{
	int status;

	/* The body, and its items, which dead bodies may give back. */
	status = wasm_table_new(realm->heap, type, limits, *first, body);
	if (status == ENOMEM) {
		vm_heap_collect(realm->heap);
		status = wasm_table_new(realm->heap, type, limits, *first, body);
	}
	if (status == ENOMEM) {
		status = wasm_api_throw(realm, VM_ERROR_RANGE, table_who, "could not allocate table");
		return status;
	}
	if (status != 0)
		return status;

	/* Succeeded: the body is made. */
	return 0;
}

/* Reads a member of a descriptor, a slot, into value, a pinned slot. */
static int
table_member(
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

/* Throws the RangeError of an index past the end of a table. */
static int
table_past_end(
	struct vm_realm *realm,
	const char *who,
	const struct wasm_table *table,
	uint32_t index)
{
	char text[API_TABLE_TEXT_ROOM];
	const char *kind;
	int status;

	/* The kind of the table's items. */
	kind = "externref";
	if (table->type == WASM_TYPE_FUNCREF)
		kind = "funcref";
	if (table->type == WASM_TYPE_EXNREF)
		kind = "exnref";

	/* The index, and the size it is past. */
	snprintf(text, sizeof(text), "invalid address %u in %s table of size %u", (unsigned)index, kind, (unsigned)table->raw.count);
	status = wasm_api_throw(realm, VM_ERROR_RANGE, who, text);

	/* Reports the throw. */
	return status;
}
