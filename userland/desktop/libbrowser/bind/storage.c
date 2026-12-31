/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Web Storage for scripts (ws074-p080): the Storage interface and the
 * window's sessionStorage and localStorage.
 *
 * Each window has one Storage object per area, made when a script first
 * asks for it; its methods ask the host, which keeps the items of the
 * document's origin (page/storage.c).  The items are also read, listed,
 * set and deleted as named properties of the object (localStorage.name),
 * except where an ordinary property of the object or of its prototype
 * chain has the name: that one stays an ordinary property.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int storage_refuse(struct vm_realm *realm, struct bind_window *window, const char *name);
static int storage_object(struct bind_window *window, int area, vm_value *result);
static int storage_area_of(struct vm_realm *realm, vm_value this_value, int *area);
static int storage_where(struct vm_realm *realm, struct bind_window *window, const struct bind_origin **origin, int *usable);
static int storage_units(struct vm_realm *realm, vm_value value, struct wb_units *units);
static int storage_needs(struct vm_realm *realm, const char *method, unsigned wanted, unsigned count);
static int storage_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int storage_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int storage_item_read(struct vm_realm *realm, int area, const struct vm_string *name, vm_value *result);
static int storage_item_drop(struct vm_realm *realm, int area, const struct vm_string *name);
static int storage_get_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int storage_set_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int storage_remove_item(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int storage_clear(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct bind_window *storage_owner(const struct vm_object *object);
static struct bind_window *storage_window(const struct vm_object *object);
static int storage_named(struct vm_object *object, vm_value key);
static int storage_key_units(vm_value key, struct wb_units *units);
static int storage_key_string(struct vm_heap *heap, vm_value key, struct vm_string **name);
static int storage_tell(struct bind_window *window, int area, struct vm_string *name, vm_value old_value, vm_value new_value);
static int storage_native_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int storage_native_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int storage_native_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int storage_native_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int storage_native_prevent_extensions(struct vm_object *object, int *allowed);

/*
 * The policy of a Storage object's names: each item of the area is a named
 * property, unless an ordinary property of the object or of its prototype
 * chain hides it.  The table is constant for the life of the program.
 */
static const struct vm_native_operations storage_native = {
	storage_native_get_own,
	storage_native_own_keys,
	storage_native_define,
	storage_native_delete,
	storage_native_prevent_extensions, NULL, NULL
};

/*
 * The attributes of Storage.  The table is constant for the life of the
 * program.
 */
static const struct bind_attribute storage_attributes[] = {
	{ "length", storage_length, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of Storage.  The table is constant for the life of the
 * program.
 */
static const struct bind_operation storage_operations[] = {
	{ "key", 1, storage_key },
	{ "getItem", 1, storage_get_item },
	{ "setItem", 2, storage_set_item },
	{ "removeItem", 1, storage_remove_item },
	{ "clear", 0, storage_clear },
	{ NULL, 0, NULL }
};

/*
 * The Storage interface.
 */
const struct bind_interface bind_storage_interface = {
	"Storage", BIND_NO_PARENT, 0, NULL, storage_attributes, storage_operations, NULL
};

/*
 * Reports the window's localStorage (the same object each time).
 */
int
bind_local_storage(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's object for the area; a document of an opaque origin has no storage. */
	window = bind_window_of(realm);
	if (window->opaque)
		return storage_refuse(realm, window, "localStorage");
	if (window->detached) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	status = storage_object(window, BIND_STORAGE_LOCAL, result);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	return 0;
}

/*
 * Reports the window's sessionStorage (the same object each time).
 */
int
bind_session_storage(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The window's object for the area; a document of an opaque origin has no storage. */
	window = bind_window_of(realm);
	if (window->opaque)
		return storage_refuse(realm, window, "sessionStorage");
	if (window->detached) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	status = storage_object(window, BIND_STORAGE_SESSION, result);
	if (status != 0)
		return status;

	/* Succeeded: the object. */
	return 0;
}

/*
 * Throws the SecurityError a window of an opaque origin gets for asking for its storage, which it has none of.  name
 * is the attribute ("localStorage" or "sessionStorage").  The reason is chosen as for the document's cookie: its
 * sandbox, its data: URL, or another opaque origin.
 */
static int
storage_refuse(
	struct vm_realm *realm,
	struct bind_window *window,
	const char *name)
{
	struct wb_buffer url;
	const char *reason;
	char message[256];
	int status;

	/* Why it has none. */
	reason = "Access is denied for this document.";
	if ((window->sandbox & BIND_SANDBOX_ORIGIN) != 0) {
		reason = "This document is sandboxed without 'allow-same-origin'.";
	} else if (window->document != NULL) {
		wb_buffer_init(&url);
		status = bind_document_url(window->document, 0, &url);
		if (status == 0 && strncmp(wb_buffer_string(&url), "data:", 5U) == 0)
			reason = "A document loaded from a 'data:' URL has no storage.";
		wb_buffer_release(&url);
		if (status != 0)
			return status;
	}

	/* Succeeded: the error is thrown. */
	snprintf(message, sizeof(message), "Failed to read the '%s' property from 'Window': %s", name, reason);
	return bind_throw_dom(realm, "SecurityError", message);
}

/* Finds the window's Storage object of an area, made the first time. */
static int
storage_object(
	struct bind_window *window,
	int area,
	vm_value *result)
{
	struct vm_object **slot;
	struct vm_object *object;

	/* The window's place for the area's object. */
	slot = &window->session_storage;
	if (area == BIND_STORAGE_LOCAL)
		slot = &window->local_storage;

	/* One made before. */
	if (*slot != NULL) {
		*result = vm_value_cell(*slot);
		return 0;
	}

	/* A new one that knows its area and its window's realm; the window keeps it. */
	object = vm_object_create(window->realm->heap, window->prototypes[BIND_STORAGE]);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(window->realm);
	vm_heap_barrier(window->realm->heap, &object->cell, window->realm);
	object->reserved = (uint32_t)area;
	object->native_operations = &storage_native;
	*slot = object;

	/* Succeeded: the object. */
	*result = vm_value_cell(object);
	return 0;
}

/* Finds the area of the Storage object a method's this value is, throwing a TypeError otherwise. */
static int
storage_area_of(
	struct vm_realm *realm,
	vm_value this_value,
	int *area)
{
	struct bind_window *window;
	struct vm_object *object;
	int is_object;
	int status;

	/* An object. */
	window = bind_window_of(realm);
	is_object = vm_value_is_object(this_value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One of the window's two. */
	object = vm_object_of(this_value);
	if (!vm_same_object_at(object, window->local_storage) && !vm_same_object_at(object, window->session_storage)) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: its area. */
	*area = (int)object->reserved;
	return 0;
}

/*
 * Finds the origin whose areas the window's storage is; *usable is 0 when the host keeps none (it has no storage).  A
 * window that left its frame, or whose origin is opaque, has no area: a SecurityError is thrown.
 */
static int
storage_where(
	struct vm_realm *realm,
	struct bind_window *window,
	const struct bind_origin **origin,
	int *usable)
{
	/* A host without storage keeps none. */
	*usable = 0;
	*origin = NULL;
	if (window->host.storage == NULL)
		return 0;

	/* The origin of the window's document. */
	if (window->detached || bind_window_origin(window)->kind == BIND_ORIGIN_OPAQUE)
		return bind_throw_dom(realm, "SecurityError", "Access is denied for this document.");
	*origin = bind_window_origin(window);
	*usable = 1;
	return 0;
}

/* Reads a value as a string's UTF-16 units. */
static int
storage_units(
	struct vm_realm *realm,
	vm_value value,
	struct wb_units *units)
{
	struct vm_string *string;
	int status;

	/* The string. */
	status = bind_to_string(realm, value, &string);
	if (status != 0)
		return status;

	/* Succeeded: its units. */
	status = vm_string_append_units(string, units);
	if (status != 0)
		return status;
	return 0;
}

/* Reports how many items the area has (length). */
static int
storage_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	size_t items;
	int usable;
	int area;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The area. */
	window = bind_window_of(realm);
	status = storage_area_of(realm, this_value, &area);
	if (status != 0)
		return status;

	/* The host's count; a host without storage has none. */
	items = 0;
	status = storage_where(realm, window, &origin, &usable);
	if (status == 0 && usable)
		status = window->host.storage->length(window->host.context, origin, area, &items);
	if (status != 0)
		return status;

	/* Succeeded: the count. */
	*result = vm_value_number((double)items);
	return 0;
}

/* Throws the TypeError of a method called with fewer arguments than it needs. */
static int
storage_needs(
	struct vm_realm *realm,
	const char *method,
	unsigned wanted,
	unsigned count)
{
	char message[128];

	/* Enough of them. */
	if (count >= wanted)
		return 0;

	/* The method and the two numbers. */
	snprintf(message, sizeof(message), "Failed to execute '%s' on 'Storage': %u argument%s required, but only %u present.", method, wanted, wanted == 1U ? "" : "s", count);
	return vm_throw_type_error(realm, message);
}

/* Reports the key at a place of the area, or null past its end (key). */
static int
storage_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	struct wb_units key;
	uint32_t index;
	int usable;
	int found;
	int area;
	int status;

	/* The area and the place. */
	window = bind_window_of(realm);
	status = storage_area_of(realm, this_value, &area);
	if (status != 0)
		return status;
	status = storage_needs(realm, "key", 1U, count);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, js_argument(args, count, 0), &index);
	if (status != 0)
		return status;

	/* The host's key; a host without storage has none. */
	found = 0;
	wb_units_init(&key);
	status = storage_where(realm, window, &origin, &usable);
	if (status == 0 && usable)
		status = window->host.storage->key(window->host.context, origin, area, index, &key, &found);
	if (status != 0) {
		wb_units_release(&key);
		return status;
	}

	/* No key there. */
	if (!found) {
		wb_units_release(&key);
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the key as a string. */
	status = bind_units(realm, key.data, key.length, result);
	wb_units_release(&key);
	if (status != 0)
		return status;
	return 0;
}

/* Reports the value of a key, or null when the area does not have it (getItem). */
static int
storage_get_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *name;
	int area;
	int status;

	/* The area and the key. */
	status = storage_area_of(realm, this_value, &area);
	if (status != 0)
		return status;
	status = storage_needs(realm, "getItem", 1U, count);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;

	/* Succeeded: the value, or the failure to read it. */
	return storage_item_read(realm, area, name, result);
}

/* Reads the value of an area's item, or null when there is none.  The name is not read after the first allocation. */
static int
storage_item_read(
	struct vm_realm *realm,
	int area,
	const struct vm_string *name,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	struct wb_units key;
	struct wb_units value;
	int usable;
	int found;
	int status;

	/* The key's units. */
	window = bind_window_of(realm);
	wb_units_init(&key);
	status = vm_string_append_units(name, &key);
	if (status != 0) {
		wb_units_release(&key);
		return status;
	}

	/* The host's value; a host without storage has none. */
	found = 0;
	wb_units_init(&value);
	status = storage_where(realm, window, &origin, &usable);
	if (status == 0 && usable)
		status = window->host.storage->get(window->host.context, origin, area, key.data, key.length, &value, &found);
	wb_units_release(&key);
	if (status != 0) {
		wb_units_release(&value);
		return status;
	}

	/* No such key. */
	if (!found) {
		wb_units_release(&value);
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* Succeeded: the value as a string. */
	status = bind_units(realm, value.data, value.length, result);
	wb_units_release(&value);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Sets a key's value (setItem); an item past the origin's quota throws a
 * QuotaExceededError.
 */
static int
storage_set_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	struct wb_units key;
	struct wb_units value;
	int usable;
	int area;
	int status;

	/* The area, the key and the value. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = storage_area_of(realm, this_value, &area);
	if (status != 0)
		return status;
	status = storage_needs(realm, "setItem", 2U, count);
	if (status != 0)
		return status;
	wb_units_init(&key);
	wb_units_init(&value);
	status = storage_units(realm, js_argument(args, count, 0), &key);
	if (status == 0)
		status = storage_units(realm, js_argument(args, count, 1), &value);
	if (status != 0) {
		wb_units_release(&key);
		wb_units_release(&value);
		return status;
	}

	/* The host keeps it; a host without storage drops it. */
	status = storage_where(realm, window, &origin, &usable);
	if (status == 0 && usable)
		status = window->host.storage->set(window->host.context, origin, area, key.data, key.length, value.data, value.length);
	wb_units_release(&key);
	wb_units_release(&value);

	/* An item past the quota. */
	if (status == ENOSPC) {
		status = bind_throw_dom(realm, "QuotaExceededError", "The value was not stored: with it the storage would go over its quota.");
		return status;
	}

	/* Any other failure. */
	if (status != 0)
		return status;

	/* Succeeded: the item is set. */
	return 0;
}

/* Removes a key and its value (removeItem). */
static int
storage_remove_item(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *name;
	int area;
	int status;

	/* The area and the key. */
	*result = VM_VALUE_UNDEFINED;
	status = storage_area_of(realm, this_value, &area);
	if (status != 0)
		return status;
	status = storage_needs(realm, "removeItem", 1U, count);
	if (status != 0)
		return status;
	status = bind_to_string(realm, js_argument(args, count, 0), &name);
	if (status != 0)
		return status;

	/* Succeeded: the item is gone, or the failure to remove it. */
	return storage_item_drop(realm, area, name);
}

/* Removes an area's item, if there is one of the name. */
static int
storage_item_drop(
	struct vm_realm *realm,
	int area,
	const struct vm_string *name)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	struct wb_units key;
	int usable;
	int status;

	/* The key's units. */
	window = bind_window_of(realm);
	wb_units_init(&key);
	status = vm_string_append_units(name, &key);
	if (status != 0) {
		wb_units_release(&key);
		return status;
	}

	/* The host forgets it. */
	status = storage_where(realm, window, &origin, &usable);
	if (status == 0 && usable)
		status = window->host.storage->remove(window->host.context, origin, area, key.data, key.length);
	wb_units_release(&key);
	if (status != 0)
		return status;

	/* Succeeded: the item is gone. */
	return 0;
}

/* Removes every item of the area (clear). */
static int
storage_clear(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	int usable;
	int area;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The area. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = storage_area_of(realm, this_value, &area);
	if (status != 0)
		return status;

	/* The host empties it. */
	status = storage_where(realm, window, &origin, &usable);
	if (status == 0 && usable)
		status = window->host.storage->clear(window->host.context, origin, area);
	if (status != 0)
		return status;

	/* Succeeded: the area is empty. */
	return 0;
}

/* Finds the window a Storage object was made for, or NULL once that window is gone. */
static struct bind_window *
storage_owner(
	const struct vm_object *object)
{
	const struct vm_realm *realm;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_const_object_now(object);

	/* The object keeps its window's realm, which keeps the window while it lives. */
	realm = (const struct vm_realm *)vm_value_as_cell(object->internal);
	return realm->host;
}

/*
 * Finds the window whose items a Storage object's named properties show, or
 * NULL when it shows none: the window is gone, left its frame or has an
 * opaque origin, or the host keeps no storage.
 */
static struct bind_window *
storage_window(
	const struct vm_object *object)
{
	struct bind_window *window;

	/* A window that is gone has no items. */
	window = storage_owner(object);
	if (window == NULL || window->detached || window->host.storage == NULL)
		return NULL;

	/* Nor has one of an opaque origin. */
	if (bind_window_origin(window)->kind == BIND_ORIGIN_OPAQUE)
		return NULL;

	/* Succeeded: the window. */
	return window;
}

/*
 * Tells whether a key is a named property of a Storage object: 1 for a
 * string or index key no ordinary property hides, 0 otherwise (a symbol
 * among them), or a negative errno.
 */
static int
storage_named(
	struct vm_object *object,
	vm_value key)
{
	const struct vm_realm *realm;
	uint32_t index;
	int is_index;
	int is_string;

	/* Only strings and indices name items. */
	is_index = vm_value_is_array_index(key, &index);
	is_string = vm_value_is_string(key);
	if (!is_index && !is_string)
		return 0;

	/* Succeeded: whether nothing ordinary hides the name.  The object keeps its realm. */
	realm = (const struct vm_realm *)vm_value_as_cell(vm_object_now(object)->internal);
	return bind_legacy_name_visible(realm->heap, object, key);
}

/* Appends the UTF-16 units of a string or index key (an index is its decimal digits). */
static int
storage_key_units(
	vm_value key,
	struct wb_units *units)
{
	const struct vm_string *string;
	char text[11];
	uint32_t number;
	uint16_t unit;
	size_t index;
	int status;

	/* A string key's own units. */
	if (!vm_value_is_array_index(key, &number)) {
		string = (const struct vm_string *)vm_value_as_cell(key);
		status = vm_string_append_units(string, units);
		if (status != 0)
			return status;
		return 0;
	}

	/* An index key's digits. */
	snprintf(text, sizeof(text), "%u", (unsigned)number);
	for (index = 0; text[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		status = wb_units_append(units, &unit, 1);
		if (status != 0)
			return status;
	}

	/* Succeeded: the digits are appended. */
	return 0;
}

/* Makes the string of a string or index key. */
static int
storage_key_string(
	struct vm_heap *heap,
	vm_value key,
	struct vm_string **name)
{
	struct wb_units units;
	int status;

	/* The key's units as a string. */
	wb_units_init(&units);
	status = storage_key_units(key, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	*name = vm_string_fixed_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the string. */
	return 0;
}

/*
 * Tells the other windows of a change made through a named property: the
 * window's storage event hook is called with the area, the name and the old
 * and new values.  Nothing is told when the value did not change.
 */
static int
storage_tell(
	struct bind_window *window,
	int area,
	struct vm_string *name,
	vm_value old_value,
	vm_value new_value)
{
	vm_value args[4];
	vm_value ignored;
	int same;
	size_t mark;
	size_t slot;
	int status;

	/* The same value is no change, and a window without the hook tells none. */
	same = vm_same_value(old_value, new_value);
	if (same || window->storage_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 4U; slot++)
		args[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, args, 4U);
	vm_pin_local(window->realm->heap, &ignored);

	/* The hook, with no URL: that tells it the change was this window's. */
	args[0] = vm_value_boolean(area == BIND_STORAGE_LOCAL);
	args[1] = vm_value_cell(name);
	args[2] = old_value;
	args[3] = new_value;
	status = vm_call(window->realm, vm_value_cell(window->storage_hook), VM_VALUE_UNDEFINED, args, 4U, &ignored);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the change is told. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Supplies an item's value as the named property of its key. */
static int
storage_native_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct bind_window *window;
	struct wb_units name;
	struct wb_units value;
	int named;
	int found;
	vm_value object_value;
	size_t mark;
	int status;

	/* A key an ordinary property hides, or no storage, falls through to the ordinary storage. */
	window = storage_window(object);
	if (window == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(window->realm->heap, &object_value);

	named = storage_named(vm_object_of(object_value), key);
	if (named <= 0)
		return vm_pin_return(window->realm->heap, mark, named);

	/* The area's value for the key. */
	found = 0;
	wb_units_init(&name);
	wb_units_init(&value);
	status = storage_key_units(key, &name);
	if (status == 0)
		status = window->host.storage->get(window->host.context, bind_window_origin(window), (int)vm_object_now(vm_object_of(object_value))->reserved, name.data, name.length, &value, &found);
	if (status == 0 && found)
		status = bind_units(window->realm, value.data, value.length, &property->temporary);
	wb_units_release(&name);
	wb_units_release(&value);
	if (status != 0) {
		named = -status;
		return vm_pin_return(window->realm->heap, mark, named);
	}
	if (!found)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* Succeeded: its value, as a writable entry. */
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	return vm_pin_return(window->realm->heap, mark, 1);
}

/* Lists the keys of the area's items that no ordinary property hides. */
static int
storage_native_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	struct wb_units units;
	struct vm_string *name;
	struct vm_cell *root;
	vm_value key;
	size_t items;
	size_t index;
	int found;
	int named;
	vm_value object_value;
	size_t mark;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* No names without storage. */
	window = storage_window(object);
	if (window == NULL)
		return 0;
	origin = bind_window_origin(window);

	/* How many items there are. */
	items = 0;
	status = window->host.storage->length(window->host.context, origin, (int)vm_object_now(object)->reserved, &items);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);

	/* Each item's key. */
	for (index = 0; index < items; index++) {
		found = 0;
		wb_units_init(&units);
		status = window->host.storage->key(window->host.context, origin, (int)vm_object_now(vm_object_of(object_value))->reserved, index, &units, &found);
		if (status != 0 || !found) {
			wb_units_release(&units);
			if (status != 0)
				return vm_pin_return(heap, mark, status);
			continue;
		}

		/* The key is made while the name is kept alive. */
		name = vm_string_from_units(heap, units.data, units.length);
		wb_units_release(&units);
		if (name == NULL)
			return vm_pin_return(heap, mark, ENOMEM);
		root = &name->cell;
		status = vm_heap_add_root(heap, &root);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
		status = vm_key_from_string(heap, name, &key);
		vm_heap_remove_root(heap, &root);
		if (status != 0)
			return vm_pin_return(heap, mark, status);

		/* A name an ordinary property has is not listed as an item. */
		named = storage_named(vm_object_of(object_value), key);
		if (named < 0) {
			status = -named;
			return vm_pin_return(heap, mark, status);
		}
		if (!named)
			continue;
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: the ordinary keys are appended by the VM afterward. */
	return vm_pin_return(heap, mark, 0);
}

/* Sets the item a key names to a value's string (the named setter); other keys are ordinary. */
static int
storage_native_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct bind_window *window;
	const struct bind_origin *origin;
	struct vm_heap *heap;
	struct vm_string *name;
	struct wb_units name_units;
	struct wb_units text_units;
	struct wb_units old_units;
	struct vm_cell *roots[2];
	vm_value given;
	vm_value text;
	vm_value old_value;
	size_t mark;
	unsigned registered;
	int is_cell;
	int usable;
	int found;
	int named;
	vm_value object_value;
	size_t height;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* A hidden name, a symbol, or a window that is gone, is ordinary. */
	*handled = 0;
	*done = 0;
	window = storage_owner(object);
	if (window == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(window->realm->heap, &object_value);
	vm_pin_local(window->realm->heap, &old_value);

	named = storage_named(vm_object_of(object_value), key);
	if (named < 0) {
		status = -named;
		return vm_pin_return(window->realm->heap, height, status);
	}
	if (!named)
		return vm_pin_return(window->realm->heap, height, 0);
	*handled = 1;

	/* An accessor cannot be an item: the definition is refused (Object.defineProperty then throws). */
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
		return vm_pin_return(window->realm->heap, height, 0);

	/* The heap-level assignment has no realm to throw in: it is refused where the area is not there. */
	if (realm == NULL && storage_window(vm_object_of(object_value)) == NULL)
		return vm_pin_return(window->realm->heap, height, 0);

	/* The name and the values' strings stay rooted until the change is told. */
	heap = window->realm->heap;
	status = storage_key_string(heap, key, &name);
	if (status != 0)
		return vm_pin_return(window->realm->heap, height, status);
	wb_units_init(&name_units);
	wb_units_init(&text_units);
	wb_units_init(&old_units);
	roots[0] = &name->cell;
	roots[1] = NULL;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &text);
	for (registered = 0; registered < 2U; registered++) {
		status = vm_heap_add_root(heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
	}

	/* The value's string; without a realm only a string converts. */
	given = VM_VALUE_UNDEFINED;
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		given = descriptor->value;
	if (realm != NULL) {
		status = bind_value_to_string(realm, given, &text);
		if (status != 0)
			goto cleanup;
	} else if (vm_value_is_string(given)) {
		text = given;
	} else {
		goto cleanup;
	}

	/* The area, after the conversion (which may have removed the frame); its errors are the caller's. */
	usable = 0;
	origin = NULL;
	if (realm != NULL)
		status = storage_where(realm, window, &origin, &usable);
	else
		status = storage_where(window->realm, window, &origin, &usable);
	if (status != 0)
		goto cleanup;

	/* A host without storage drops the item. */
	if (!usable) {
		*done = 1;
		goto cleanup;
	}

	/* The units the area keeps. */
	status = storage_key_units(key, &name_units);
	if (status == 0)
		status = vm_text_append_units(vm_text_of(text), &text_units);
	if (status != 0)
		goto cleanup;

	/* The item's old value, or null for a new one. */
	found = 0;
	old_value = VM_VALUE_NULL;
	status = window->host.storage->get(window->host.context, origin, (int)vm_object_now(vm_object_of(object_value))->reserved, name_units.data, name_units.length, &old_units, &found);
	if (status == 0 && found)
		status = bind_units(window->realm, old_units.data, old_units.length, &old_value);
	if (status != 0)
		goto cleanup;
	is_cell = vm_value_is_cell(old_value);
	if (is_cell)
		roots[1] = vm_value_as_cell(old_value);

	/* The host keeps the new value; one past the quota throws. */
	status = window->host.storage->set(window->host.context, origin, (int)vm_object_now(vm_object_of(object_value))->reserved, name_units.data, name_units.length, text_units.data, text_units.length);
	if (status == ENOSPC) {
		status = 0;
		if (realm != NULL)
			status = bind_throw_dom(realm, "QuotaExceededError", "The value was not stored: with it the storage would go over its quota.");
		goto cleanup;
	}
	if (status != 0)
		goto cleanup;
	*done = 1;

	/* The other windows hear of it; the heap-level assignment may run no script. */
	if (realm != NULL)
		status = storage_tell(window, (int)vm_object_now(vm_object_of(object_value))->reserved, name, old_value, text);

cleanup:
	/* The value's string and the roots, which go in the opposite order, then the units. */
	vm_pin_leave(heap, mark);
	while (registered > 0U) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	wb_units_release(&name_units);
	wb_units_release(&text_units);
	wb_units_release(&old_units);
	if (status != 0)
		return vm_pin_return(window->realm->heap, height, status);

	/* Succeeded: done says whether the item was set. */
	return vm_pin_return(window->realm->heap, height, 0);
}

/* Removes the item a key names (the named deleter); a key without an item is ordinary. */
static int
storage_native_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	struct bind_window *window;
	struct vm_string *name;
	struct vm_cell *roots[2];
	vm_value old_value;
	int is_cell;
	int area;
	int named;
	vm_value object_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &key);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);
	vm_pin_local(heap, &old_value);

	/* A hidden name, a symbol, or no storage, is ordinary. */
	*handled = 0;
	*deleted = 1;
	window = storage_window(vm_object_of(object_value));
	if (window == NULL)
		return vm_pin_return(heap, mark, 0);
	named = storage_named(vm_object_of(object_value), key);
	if (named < 0) {
		status = -named;
		return vm_pin_return(heap, mark, status);
	}
	if (!named)
		return vm_pin_return(heap, mark, 0);

	/* The name and the old value stay rooted until the change is told. */
	status = storage_key_string(heap, key, &name);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	roots[0] = &name->cell;
	roots[1] = NULL;
	status = vm_heap_add_root(heap, &roots[0]);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	status = vm_heap_add_root(heap, &roots[1]);
	if (status != 0) {
		vm_heap_remove_root(heap, &roots[0]);
		return vm_pin_return(heap, mark, status);
	}

	/* A name with no item is ordinary. */
	area = (int)vm_object_now(vm_object_of(object_value))->reserved;
	old_value = VM_VALUE_NULL;
	status = storage_item_read(window->realm, area, name, &old_value);
	if (status == 0 && old_value != VM_VALUE_NULL) {
		is_cell = vm_value_is_cell(old_value);
		if (is_cell)
			roots[1] = vm_value_as_cell(old_value);

		/* The item goes, and the other windows hear of it. */
		*handled = 1;
		status = storage_item_drop(window->realm, area, name);
		if (status == 0)
			status = storage_tell(window, area, name, old_value, VM_VALUE_NULL);
	}
	vm_heap_remove_root(heap, &roots[1]);
	vm_heap_remove_root(heap, &roots[0]);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the item is gone, or the ordinary property is left to be deleted. */
	return vm_pin_return(heap, mark, 0);
}

/* Refuses to seal a Storage object, whose names follow its items. */
static int
storage_native_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refused before any state changes. */
	*allowed = 0;
	return 0;
}
