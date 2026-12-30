/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Properties of any value as the language reaches them: getting, setting
 * (with strict mode's errors), deleting, the in and instanceof operators,
 * an object literal's definitions, the global variables of scripts, and
 * the enumeration of for-in.
 *
 * The primitives other than strings get their prototypes (Number.prototype
 * and the rest) with the built-ins; until then their
 * properties read undefined.
 *
 * A function here that takes a const vm_value * reads a slot of its caller's
 * that the collector knows, and one that takes a vm_value or an object keeps
 * it in a slot of its own (vm_pin_) as long as it reads it after a call that
 * may collect.  A descriptor's three values are in slots of the caller's.
 * The cached reads and writes of the instructions call nothing that may
 * collect before they leave for a general one, which has the slots
 * (access_get_general and the two like it), so that they need none.
 *
 * An assignment of a named property to a plain object looks in the shapes of
 * the object and its prototypes once, and then writes its own property, adds
 * the property, or goes on the general way from the first object that may
 * have the key.  Nothing is remembered between assignments, and what the look
 * found is used before anything collects.
 */

#define VM_SLOT_API 1

#include "vm/bytecode.h"
#include "vm/internal.h"
#include "base/stats.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Native fallback chains and script getters share a finite property-operation budget per realm. */
#define ACCESS_RECURSION_MAX 256U

/* The depth of a property read's entry for an own property of a global object, whose native view or values made later keep it off the plain chains. */
#define ACCESS_GET_DEPTH_GLOBAL_OWN	(VM_INLINE_CACHE_DEPTH_MAX + 1U)

/* What such an entry's reserved says the property is: a data property, or an accessor. */
#define ACCESS_GET_GLOBAL_DATA		0U
#define ACCESS_GET_GLOBAL_ACCESSOR	1U

/* What an assignment of a named property needs, as the shapes of a chain of plain objects say: its own slot written, a property added, or the general way. */
enum access_set_way {
	ACCESS_SET_WRITE,
	ACCESS_SET_ADD,
	ACCESS_SET_REST
};

/* The four distinct key lists preserve evaluation order before any Proxy own-key invariant is checked. */
enum access_own_key_list {
	ACCESS_OWN_TRAP_KEYS,
	ACCESS_OWN_TARGET_KEYS,
	ACCESS_OWN_FIXED_KEYS,
	ACCESS_OWN_CONFIGURABLE_KEYS,
	ACCESS_OWN_LIST_COUNT
};

/*
 * One heap-allocated array of property keys owned by a for-in iterator.
 *
 * Key values follow the header directly so that key lists move with the
 * collector and require no native finalization.
 */
struct access_key_list {
	struct vm_cell cell;
	uint32_t count;
	uint32_t capacity;
};

/*
 * One for-in iterator owns the current prototype level, its unprocessed own
 * keys, and the names already seen.  Both key lists are moving heap cells, so
 * the iterator needs no finalizer.
 */
struct access_for_in {
	struct vm_cell cell;
	vm_value object;
	vm_value keys;
	vm_value visited;
	size_t index;
	int loaded;
};

/* Reports the trailing key slots of a key-list cell. */
static __inline vm_value *
access_key_list_items(
	struct access_key_list *list)
{
	/* Key values start immediately after the list header. */
	return (vm_value *)(void *)(list + 1);
}

/* Reports the key list of a value that is one. */
static __inline struct access_key_list *
access_key_list_cast(
	vm_value value)
{
	/* The cell is the list's first member. */
	return (struct access_key_list *)(void *)vm_value_as_cell(value);
}

/* Reports the for-in state of a value that is one. */
static __inline struct access_for_in *
access_for_in_cast(
	vm_value value)
{
	/* The cell is the state's first member. */
	return (struct access_for_in *)(void *)vm_value_as_cell(value);
}

static void access_key_list_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void access_for_in_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int access_string_property(struct vm_realm *realm, vm_value string, vm_key key, vm_value *result, int *found);
static int access_refuse(struct vm_realm *realm, int strict, const char *message);
static int access_refuse_write(struct vm_realm *realm, int strict, const vm_value *base, vm_key key);
static struct vm_object *access_primitive_prototype(struct vm_realm *realm, vm_value value);
static PORTABLE_NOINLINE struct vm_object *access_string_holder(struct vm_realm *realm, vm_value base, vm_key key);
static vm_value access_data_property(struct vm_object *object, vm_key key);
static int access_key_name(struct vm_realm *realm, vm_value key, struct wb_buffer *name, int *named);
static int access_error_name(struct vm_realm *realm, struct vm_object *error_object, struct wb_buffer *name);
static int access_constructor_name(struct vm_realm *realm, struct vm_function *constructor, struct wb_buffer *name, int *named);
static int access_function_text(struct vm_realm *realm, struct vm_function *function, struct wb_buffer *name);
static int access_append_units(const struct vm_string *string, uint32_t first, uint32_t end, struct wb_buffer *name);
static int access_set_primitive(struct vm_realm *realm, const vm_value *base, vm_key key, const vm_value *value, int strict);
static int access_wrap_string(struct vm_realm *realm, const vm_value *wrapper, vm_value string);
static int access_define_length(struct vm_realm *realm, const vm_value *array, const struct vm_descriptor *descriptor, int *done);
static void access_get_length_attributes(struct vm_object *array, vm_key length_key, uint32_t *attributes);

/* The cell type of for-in key lists: they hold trailing property-key values. */
static const struct vm_cell_type access_key_list_type = {
	"for-in keys", access_key_list_trace, NULL, VM_CELL_SIZED
};

/* The cell type of for-in states: they hold their object and key lists. */
static const struct vm_cell_type access_for_in_type = {
	"for-in", access_for_in_trace, NULL, 0
};

static struct access_key_list *access_key_list_alloc(struct vm_heap *heap, uint32_t capacity);
static int access_key_list_contains(struct access_key_list *list, vm_key key);
static int access_for_in_append_visited(struct vm_heap *heap, const vm_value *iterator, vm_key key);
static int access_key_listed(const struct wb_vector *keys, size_t count, vm_key key);
static int access_is_symbol(vm_value value);
static int access_instanceof(struct vm_realm *realm, const vm_value *value, const vm_value *constructor, vm_value *result);
static int access_property_key_list(struct vm_realm *realm, const vm_value *source, struct wb_vector *keys);
static int access_proxy_own_keys(struct vm_realm *realm, struct vm_proxy *proxy, struct wb_vector *keys);
static int access_set_prototype(struct vm_heap *heap, struct vm_object *object, struct vm_object *prototype);
static int access_proxy_get_prototype(struct vm_realm *realm, struct vm_proxy *proxy, vm_value *prototype);
static int access_proxy_set_prototype(struct vm_realm *realm, struct vm_proxy *proxy, vm_value prototype, int *done);
static int access_proxy_delete(struct vm_realm *realm, struct vm_proxy *proxy, vm_key key, int *deleted);
static int access_extensibility(struct vm_realm *realm, struct vm_object *object, int prevent, int *result);
static int access_proxy_extensibility(struct vm_realm *realm, struct vm_proxy *proxy, int prevent, int *result);
static int access_set_typed(struct vm_realm *realm, const vm_value *object, vm_key key, const vm_value *value, const vm_value *receiver, int *done);
static int access_define_typed(struct vm_realm *realm, const vm_value *object, vm_key key, const struct vm_descriptor *descriptor, int *handled, int *done);
static void access_descriptor_of(const struct vm_property *property, struct vm_descriptor *descriptor);
static int access_set_own_property(struct vm_realm *realm, const vm_value *object, vm_key key, struct vm_descriptor *descriptor, int *found);
static int access_set_receiver(struct vm_realm *realm, const vm_value *object, vm_key key, const vm_value *value, const vm_value *receiver, int *done);
static int access_set_exotic(const struct vm_object *object);
static int access_set_starts_plain(const struct vm_realm *realm, const struct vm_object *object, vm_key key);
static PORTABLE_NOINLINE enum access_set_way access_set_look(struct vm_object *object, vm_key key, uint32_t *slot, struct vm_shape **after, struct vm_object **rest);
static PORTABLE_NOINLINE int access_set_add(struct vm_realm *realm, vm_value object, vm_key key, vm_value value);
static int access_set_rest(struct vm_realm *realm, struct vm_object *rest, vm_key key, const vm_value *value, const vm_value *receiver, int *done);
static int access_proxy_set(struct vm_realm *realm, struct vm_proxy *proxy, vm_key key, const vm_value *value, const vm_value *receiver, int *done);
static int access_proxy_define(struct vm_realm *realm, struct vm_proxy *proxy, vm_key key, const struct vm_descriptor *descriptor, int *done);
static int access_proxy_get_own(struct vm_realm *realm, struct vm_proxy *proxy, vm_key key, struct vm_descriptor *descriptor, int *found);
static int access_descriptor_compatible(int extensible, int found, const struct vm_descriptor *current, const struct vm_descriptor *descriptor);
static int access_descriptor_allowed(const struct vm_object *object, int found, const struct vm_descriptor *current, const struct vm_descriptor *descriptor);
static int access_descriptor_field(struct vm_realm *realm, const vm_value *object, unsigned which, uint32_t flag, struct vm_descriptor *descriptor, vm_value *value);
static int access_descriptor_put(struct vm_realm *realm, const vm_value *object, unsigned which, const vm_value *value);
static int access_get_receiver(struct vm_realm *realm, const vm_value *base, vm_key key, const vm_value *receiver, vm_value *result, int engine);
static int access_property_get_as(struct vm_realm *realm, const vm_value *base, vm_key key, const vm_value *receiver, vm_value *result, int engine);
static int access_get_global(struct vm_realm *realm, vm_key key, int for_typeof, vm_value *result, int engine);
static int access_get_plain(vm_value base, vm_key key, vm_value *result);
static PORTABLE_NOINLINE int access_get_general(struct vm_realm *realm, vm_value base, vm_key key, vm_value *result);
static PORTABLE_NOINLINE int access_set_general(struct vm_realm *realm, vm_value base, vm_key key, vm_value value, int strict);
static PORTABLE_NOINLINE int access_define_general(struct vm_realm *realm, vm_value object, vm_key key, vm_value value);
static int access_has_property(struct vm_realm *realm, struct vm_object *object, vm_key key, int *found);
static int access_proxy_has(struct vm_realm *realm, struct vm_proxy *proxy, vm_key key, int *found);
static int access_proxy_get(struct vm_realm *realm, struct vm_proxy *proxy, vm_key key, const vm_value *receiver, vm_value *result);

/*
 * Appends actual own property keys through realm-aware Proxy handling with complete native ownership.
 */
int
vm_own_property_keys(
	struct vm_realm *realm,
	struct vm_object *object,
	struct wb_vector *keys)
{
	size_t beginning;
	size_t mark;
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The caller's prefix and what is appended to it survive every trap and native callback. */
	beginning = keys->count;
	mark = vm_pin_enter(realm->heap);
	vm_pin_wb_vector(realm->heap, keys);

	/* Bound fallback recursion before any target operation. */
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		goto cleanup;
	}

	/* Ordinary objects preserve their existing native policy and key order. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY)
		status = access_proxy_own_keys(realm, (struct vm_proxy *)object, keys);
	else
		status = vm_object_own_keys(realm->heap, object, keys);

	/* Retire the native depth and discard only this operation's partial append on failure. */
	realm->property_depth--;
	if (status != 0)
		keys->count = beginning;

cleanup:
	/* The list is the caller's alone again. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: only the completed operation's keys were appended to the preserved prefix. */
	return 0;
}

/*
 * Gets an object's actual prototype through ordinary storage or native Proxy internal methods.
 */
int
vm_get_prototype(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value *prototype)
{
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* A native operation nested too deep is an error of the script's. */
	*prototype = VM_VALUE_NULL;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* Ordinary prototype storage never invokes a native property callback or user script. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_get_prototype(realm, (struct vm_proxy *)object, prototype);
	} else {
		status = 0;
		if (object->link.prototype != VM_VALUE_NULL)
			*prototype = vm_value_newest(object->link.prototype);
	}

	/* Retire the native recursion depth on every completion path. */
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: the returned object or null belongs to the completed prototype operation. */
	return 0;
}

/*
 * Sets an object's actual prototype while preserving original input ownership and Boolean refusal.
 */
int
vm_set_prototype(
	struct vm_realm *realm,
	struct vm_object *object,
	struct vm_object *prototype,
	int *done)
{
	vm_value requested;
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* A native operation nested too deep is an error of the script's. */
	*done = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* Proxy handling is realm-aware, while ordinary prototype policy remains a pure storage operation. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY) {
		requested = VM_VALUE_NULL;
		if (prototype != NULL)
			requested = vm_value_cell(prototype);
		status = access_proxy_set_prototype(realm, (struct vm_proxy *)object, requested, done);
	} else {
		status = 0;
		*done = access_set_prototype(realm->heap, object, prototype);
	}

	/* An abrupt trap cannot leak native recursion depth. */
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: done reports actual acceptance without applying a caller's throwing policy. */
	return 0;
}

/*
 * Reports actual extensibility through ordinary policy or native Proxy internal methods.
 */
int
vm_is_extensible(
	struct vm_realm *realm,
	struct vm_object *object,
	int *extensible)
{
	int status;

	/* The object is not read after what may collect, so it needs no slot; the shared function counts the depth of native operations. */
	status = access_extensibility(realm, object, 0, extensible);
	if (status != 0)
		return status;

	/* Succeeded: the completed operation supplied the target's actual extensibility. */
	return 0;
}

/*
 * Prevents extensions through realm-aware Proxy handling and the existing pure native policy.
 */
int
vm_prevent_extensions(
	struct vm_realm *realm,
	struct vm_object *object,
	int *done)
{
	int status;

	/* Refusal and abrupt completion remain separate from the operation's Boolean success. */
	status = access_extensibility(realm, object, 1, done);
	if (status != 0)
		return status;

	/* Succeeded: done reports whether the target accepted preventing extensions. */
	return 0;
}

/*
 * Determines array identity through immutable Proxy targets without invoking any script operation.
 */
int
vm_is_array(
	struct vm_realm *realm,
	vm_value value,
	int *is_array)
{
	struct vm_object *object;
	struct vm_proxy *proxy;
	int is_object;
	int status;

	/* Primitives never coerce, and ordinary array identity requires no allocation. */
	*is_array = 0;
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;

	/* Targets are existing objects fixed at allocation, so the chain cannot form a cycle. */
	object = vm_object_of(value);
	while (object->kind == VM_KIND_PROXY) {
		proxy = (struct vm_proxy *)object;
		if (proxy->target == VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "Cannot determine array identity of a revoked Proxy");
			return status;
		}

		/* Neither handler properties nor prototype access participates in IsArray. */
		object = vm_object_of(proxy->target);
	}

	/* Only a successfully reached target contributes its immutable array identity. */
	if ((object->flags & VM_OBJECT_ARRAY) != 0U)
		*is_array = 1;

	/* Succeeded: the target's identity is the value's. */
	return 0;
}

/*
 * Reads a property of any value: an object's through its chain (calling an
 * accessor's getter), a string's length and characters; reading from
 * undefined or null throws.
 */
int
vm_property_get(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	vm_value *result)
{
	int status;

	/* Ordinary property access uses its base as the initial receiver. */
	status = vm_property_get_as(realm, base, key, base, result);
	if (status != 0)
		return status;

	/* Succeeded: the ordinary receiver convention is preserved. */
	return 0;
}

/*
 * Reads a property while retaining the receiver through prototypes and Proxy fallback.
 * The result may be the slot of the base or of the receiver, so nothing is
 * written there before both have been read for the last time.
 */
int
vm_property_get_as(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *receiver,
	vm_value *result)
{
	return access_property_get_as(realm, base, key, receiver, result, 0);
}

/* Reads a property while counting native recursion depth; engine is nonzero only for bytecode/JIT reads holding no unpinned cells. */
static int
access_property_get_as(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *receiver,
	vm_value *result,
	int engine)
{
	int is_object;
	int status;

	/* Count native property recursion independently of interpreter call frames. */
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		*result = VM_VALUE_UNDEFINED;
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* A data property of plain objects calls no script and allocates nothing. */
	is_object = vm_value_is_object(*base);
	if (is_object && access_get_plain(*base, key, result))
		return 0;

	/* This native frame owns one property-operation depth until it returns. */
	realm->property_depth++;
	status = access_get_receiver(realm, base, key, receiver, result, engine);
	realm->property_depth--;
	if (status != 0) {
		/* A failed read has no value. */
		*result = VM_VALUE_UNDEFINED;
		return status;
	}

	/* Succeeded: the result belongs to the completed property access. */
	return 0;
}

/*
 * Tells whether a global name, or the name of a property read from a global
 * object, can be cached: a string that is not empty and not an array index
 * (an index may be in the elements, which no shape names).
 */
static int
access_global_key(
	vm_key key)
{
	const struct vm_string *name;
	uint32_t index;

	if (!vm_value_is_string(key))
		return 0;
	name = (const struct vm_string *)vm_value_as_cell(key);
	if (name->length == 0U)
		return 0;
	if (vm_value_is_array_index(key, &index))
		return 0;
	return 1;
}

/*
 * Gives what a getter of a fixed value (VM_FUNCTION_FIXED_VALUE) gives
 * with receiver as this, without calling it.  Returns 1 with the value, or
 * 0 when the getter is not one or receiver is not its realm's global object
 * (then it must be called).
 */
static int
access_fixed_getter(
	vm_value getter,
	vm_value receiver,
	vm_value *result)
{
	const struct vm_function *function;

	if (!vm_value_is_object(getter))
		return 0;
	function = vm_function_of(getter);
	if (function->object.kind != VM_KIND_FUNCTION || (function->object.reserved & VM_FUNCTION_FIXED_VALUE) == 0U)
		return 0;

	/* The mark is a promise of a native function's: a bytecode function never keeps it. */
	if (function->code != NULL || function->native == NULL)
		return 0;
	if (function->realm == NULL || !vm_same_object(receiver, vm_value_cell(function->realm->global)))
		return 0;
	*result = function->data;
	return 1;
}

/*
 * Reads a property along a chain of plain objects and remembers where the
 * value was found in an instruction's cache.
 *
 * Returns 1 with the value (undefined when no object has the key), or 0
 * when the general path must read: a Proxy, a native view or an accessor is
 * on the chain.  Nothing here allocates a cell or calls script.
 */
static int
access_get_fill(
	struct vm_inline_cache *cache,
	uint32_t offset,
	struct vm_object *object,
	vm_key key,
	vm_value *result)
{
	struct vm_object *chain[VM_INLINE_CACHE_DEPTH_MAX + 1U];
	struct vm_object *holder;
	uint32_t attributes;
	uint32_t index;
	uint32_t slot;
	uint32_t level;
	int found;

	/* An index may be in the elements, which no shape names. */
	if (vm_value_is_array_index(key, &index))
		return access_get_plain(vm_value_cell(object), key, result);

	/* Each object of the chain, from the receiver; the first that has the key holds it. */
	holder = object;
	level = 0;
	found = 0;
	while (holder != NULL) {
		/* A Proxy or a native view answers for itself. */
		if (!vm_cache_plain(holder))
			return 0;
		if (level <= VM_INLINE_CACHE_DEPTH_MAX)
			chain[level] = holder;
		found = vm_shape_find(holder->shape, key, &slot, &attributes);
		if (found)
			break;
		holder = vm_object_prototype(holder);
		level++;
	}

	/* Nothing has the key. */
	if (!found) {
		*result = VM_VALUE_UNDEFINED;
		return 1;
	}

	/* An accessor calls its getter, which the general path guards. */
	if ((attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return 0;
	*result = vm_object_slots(holder)[slot];

	/* A property beyond the cache's reach is read without being remembered. */
	if (cache == NULL || level > VM_INLINE_CACHE_DEPTH_MAX)
		return 1;
	cache->tag = offset + 1U;
	cache->at = vm_slot_at_number(holder->shape, slot);
	cache->depth = level;
	cache->shapes[0] = object->shape;
	for (index = 1; index <= level; index++) {
		cache->objects[index - 1U] = chain[index];
		cache->shapes[index] = chain[index]->shape;
	}
	return 1;
}

/* Reports an intrinsic object of a realm, NULL before it is made; the realm has the object in use from now on. */
static PORTABLE_ALWAYS_INLINE struct vm_object *
access_intrinsic(
	struct vm_realm *realm,
	unsigned index)
{
	struct vm_object *object;

	/* One that a page extended may have been replaced. */
	object = realm->intrinsics[index];
	if (object != NULL && vm_value_is_stale(vm_value_cell(object))) {
		object = vm_object_now(object);
		realm->intrinsics[index] = object;
	}

	/* Succeeded: the object in use, or none. */
	return object;
}

/*
 * Finds the object a cached read of a string's property starts from:
 * String.prototype for a key that is neither the string's length nor an
 * index (a string has no other property of its own), or NULL for any other
 * value or key and at the native depth limit.
 */
static PORTABLE_NOINLINE struct vm_object *
access_string_holder(
	struct vm_realm *realm,
	vm_value base,
	vm_key key)
{
	uint32_t index;

	/* Only a string below the depth limit, and a key it does not have itself. */
	if (!vm_value_is_string(base) || realm->property_depth >= ACCESS_RECURSION_MAX)
		return NULL;
	if (key == vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH) || vm_value_is_array_index(key, &index))
		return NULL;

	/* Its prototype (NULL before the built-ins are made). */
	return access_intrinsic(realm, VM_INTRINSIC_STRING_PROTOTYPE);
}

/*
 * Reads the own property of a global object that a property read's entry
 * (ACCESS_GET_DEPTH_GLOBAL_OWN) names, for an object of the entry's shape
 * whose stored properties are what a read finds (vm_cache_global_plain):
 * returns 1 with a data property's value, or with what a getter of a fixed
 * value gives receiver; 0 when the general read must read (a value made
 * later, or a getter that must be called).  Nothing here allocates a cell
 * or calls script.
 */
static int
access_get_global_own(
	const struct vm_inline_cache *cache,
	const struct vm_object *object,
	vm_value receiver,
	vm_value *result)
{
	const struct vm_accessor *accessor;
	vm_value value;

	/* A data property, unless its value is made later (only the general read makes it). */
	value = *vm_cache_slot(object, cache);
	if (cache->reserved == ACCESS_GET_GLOBAL_DATA) {
		if (vm_value_is_lazy(value))
			return 0;
		*result = value;
		return 1;
	}

	/* An accessor whose getter gives its data to this receiver without a call. */
	accessor = (const struct vm_accessor *)vm_value_as_cell(value);
	return access_fixed_getter(accessor->getter, receiver, result);
}

/*
 * Remembers an own property of a global object for a property read, which
 * the plain chains (access_get_fill) leave out: a data property whose value
 * is made, or an accessor.  Returns 1 with the value when it could be read
 * here (see access_get_global_own), or 0 when the general read must read,
 * whether or not the entry was made.
 */
static int
access_get_global_fill(
	struct vm_inline_cache *cache,
	uint32_t offset,
	const struct vm_object *object,
	vm_value receiver,
	vm_key key,
	vm_value *result)
{
	uint32_t attributes;
	uint32_t slot;

	/* Only an object that the plain chains leave out, whose stored property is what a read of a string name finds. */
	if (cache == NULL || vm_cache_plain(object) || !vm_cache_global_plain(object) || !access_global_key(key))
		return 0;

	/* Its own property: a value made later is made by the general read, after which the next read remembers it. */
	if (!vm_shape_find(object->shape, key, &slot, &attributes))
		return 0;
	if ((attributes & VM_PROPERTY_ACCESSOR) == 0U && vm_value_is_lazy(vm_object_slots(object)[slot]))
		return 0;
	cache->tag = offset + 1U;
	cache->at = vm_slot_at_number(object->shape, slot);
	cache->depth = ACCESS_GET_DEPTH_GLOBAL_OWN;
	cache->reserved = ACCESS_GET_GLOBAL_DATA;
	if ((attributes & VM_PROPERTY_ACCESSOR) != 0U)
		cache->reserved = ACCESS_GET_GLOBAL_ACCESSOR;
	cache->shapes[0] = object->shape;

	/* The value, as the next read of an object of this shape gives it. */
	return access_get_global_own(cache, object, receiver, result);
}

/* Reads a property for an instruction whose entry does not have it, with the base in a slot. */
static PORTABLE_NOINLINE int
access_get_general(
	struct vm_realm *realm,
	vm_value base,
	vm_key key,
	vm_value *result)
{
	size_t mark;
	int status;

	/* A getter or a trap may run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	status = access_property_get_as(realm, &base, key, &base, result, 1);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the property's value, or undefined. */
	return 0;
}

/* Assigns a property for an instruction that has no use for an entry, with the base and the value in slots. */
static PORTABLE_NOINLINE int
access_set_general(
	struct vm_realm *realm,
	vm_value base,
	vm_key key,
	vm_value value,
	int strict)
{
	size_t mark;
	int status;

	/* A setter or a trap may run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	vm_pin_argument(realm->heap, &value);
	status = vm_property_set(realm, &base, key, &value, strict);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the value is put (or refused in silence in sloppy code). */
	return 0;
}

/* Defines a property for an instruction that has no use for an entry, with the object and the value in slots. */
static PORTABLE_NOINLINE int
access_define_general(
	struct vm_realm *realm,
	vm_value object,
	vm_key key,
	vm_value value)
{
	size_t mark;
	int status;

	/* A Proxy's trap may run. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &object);
	vm_pin_argument(realm->heap, &value);
	status = vm_property_define_data(realm, &object, key, &value);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the property is defined. */
	return 0;
}

/*
 * Gets a property for the get_prop instruction at a word offset of a code
 * unit: the data property an earlier read found, when the receiver and the
 * prototypes it was found through still have the shapes it was found with
 * (for a string's key that is not its own, String.prototype stands for the
 * receiver), or the own data property or getter of a fixed value an earlier
 * read found on a global object of the receiver's shape; otherwise the
 * general read.  The receiver is in a register, which gets the object in use
 * when it has one that was replaced.
 */
int
vm_get_cached(
	struct vm_realm *realm,
	struct vm_code *code,
	uint32_t offset,
	const vm_value *place,
	vm_key key,
	vm_value *result)
{
	struct vm_inline_cache *cache;
	struct vm_object *object;
	struct vm_object *holder;
	vm_value base;
	uint32_t level;
	int status;

	/*
	 * Only objects have shapes, and a string's key read along
	 * String.prototype's chain.  A read the entry answers recurses
	 * nowhere, so only a miss looks at the native depth limit.
	 */
	base = *place;
	if (!vm_value_is_object(base)) {
		object = access_string_holder(realm, base, key);
		if (object == NULL) {
			status = access_get_general(realm, base, key, result);
			return status;
		}
	} else {
		object = (struct vm_object *)vm_value_as_cell(base);
	}
	cache = vm_code_cache(code, offset);

again:
	/* The receiver of the shape the entry was made for. */
	if (cache != NULL && cache->tag == offset + 1U && object->shape == cache->shapes[0]) {
		if (cache->depth <= VM_INLINE_CACHE_DEPTH_MAX && vm_cache_plain(object)) {
			/* Each prototype up to the one with the property is the cached one, of the cached shape. */
			holder = object;
			for (level = 0; level < cache->depth; level++) {
				holder = vm_object_prototype(holder);
				if (holder != cache->objects[level] || holder->shape != cache->shapes[level + 1U] || !vm_cache_plain(holder))
					goto miss;
			}

			/* The value in its slot. */
			*result = *vm_cache_slot(holder, cache);
			return 0;
		}

		/* A global object's own property; what this cannot read (a value made later, a getter to call) the general read reads. */
		if (cache->depth == ACCESS_GET_DEPTH_GLOBAL_OWN && vm_cache_global_plain(object)) {
			if (access_get_global_own(cache, object, base, result))
				return 0;
			status = access_get_general(realm, base, key, result);
			return status;
		}
	}

miss:
	/* An entry is never made for a stale object's shape: the entry is asked once more, for the object in use, which the base's slot has from now on. */
	if (vm_value_is_stale(vm_value_cell(object))) {
		vm_heap_followed(realm->heap);
		object = vm_object_now(object);
		if (vm_value_is_object(base))
			base = vm_value_cell(vm_object_fix(place));
		goto again;
	}

	/* A property read at the native depth limit takes the general path to report it. */
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = access_get_general(realm, base, key, result);
		return status;
	}

	/* A plain chain is read, and remembered, with no slot pinned. */
	if (access_get_fill(cache, offset, object, key, result))
		return 0;

	/* A global object's own property is remembered, and read when it needs no call. */
	if (access_get_global_fill(cache, offset, object, base, key, result))
		return 0;

	/* A Proxy, a native view or an accessor is on the chain. */
	status = access_get_general(realm, base, key, result);
	return status;
}

/*
 * Puts a property for the put_prop instruction at a word offset of a code
 * unit: an existing writable data property of the receiver takes the value
 * when the receiver still has the shape an earlier write found it with;
 * otherwise the general assignment.
 */
int
vm_set_cached(
	struct vm_realm *realm,
	struct vm_code *code,
	uint32_t offset,
	const vm_value *place,
	vm_key key,
	vm_value value,
	int strict)
{
	struct vm_inline_cache *cache;
	struct vm_object *object;
	vm_value base;
	vm_value kept;
	vm_value assigned;
	uint32_t attributes;
	uint32_t index;
	uint32_t slot;
	size_t mark;
	int status;

	/* Only objects have shapes. */
	base = *place;
	if (!vm_value_is_object(base)) {
		status = access_set_general(realm, base, key, value, strict);
		return status;
	}
	object = (struct vm_object *)vm_value_as_cell(base);
	cache = vm_code_cache(code, offset);

again:
	/*
	 * The receiver of the shape the entry was made for.  An array's
	 * length and a typed array's elements have rules of their own.
	 */
	if (cache != NULL && cache->tag == offset + 1U && object->shape == cache->shapes[0] &&
	    vm_cache_plain(object) && object->kind != VM_KIND_TYPED_ARRAY && (object->flags & VM_OBJECT_ARRAY) == 0U) {
		*vm_cache_slot(object, cache) = value;
		vm_heap_barrier_value(realm->heap, &object->cell, value);
		return 0;
	}

	/* An entry is never made for a stale object's shape: the entry is asked once more, for the object in use, which the base's slot has from now on. */
	if (vm_value_is_stale(vm_value_cell(object))) {
		vm_heap_followed(realm->heap);
		object = vm_object_fix(place);
		base = *place;
		goto again;
	}

	/* A write at the native depth limit takes the general path to report it (a hit above recurses nowhere). */
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = access_set_general(realm, base, key, value, strict);
		return status;
	}

	/* The general assignment, which may run a setter or add the property. */
	mark = vm_pin_enter(realm->heap);
	kept = base;
	assigned = value;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_argument(realm->heap, &assigned);
	status = vm_property_set(realm, &kept, key, &assigned, strict);
	object = vm_object_of(kept);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Remembers an own writable data property of an ordinary object (what is there after the write, whichever way it came). */
	if (cache == NULL || !vm_cache_plain(object) || object->kind == VM_KIND_TYPED_ARRAY ||
	    (object->flags & VM_OBJECT_ARRAY) != 0U || vm_value_is_array_index(key, &index))
		return 0;
	if (!vm_shape_find(object->shape, key, &slot, &attributes))
		return 0;
	if ((attributes & (VM_PROPERTY_ACCESSOR | VM_PROPERTY_WRITABLE)) != VM_PROPERTY_WRITABLE)
		return 0;
	cache->tag = offset + 1U;
	cache->at = vm_slot_at_number(object->shape, slot);
	cache->depth = 0;
	cache->shapes[0] = object->shape;

	/* Succeeded: the next write of an object of this shape stores into the slot. */
	return 0;
}

/* How many times a global variable instruction may find nothing to cache before it stops trying. */
#define ACCESS_GLOBAL_GIVE_UP	16U

/* How many times an instruction that has stopped trying reads the general way before it tries once more. */
#define ACCESS_GLOBAL_RETRY	256U

/* The depth of an entry that holds only the count of failures: no read or write hits it. */
#define ACCESS_GLOBAL_DEPTH_NONE	2U

/* The depth of an entry for a read of an own accessor of the global object: its getter is called with the global object. */
#define ACCESS_GLOBAL_DEPTH_ACCESSOR	3U

/*
 * Tells whether an instruction has stopped trying to cache its name, and
 * counts the read or write that it leaves to the general path.  Only the
 * entry made for the instruction itself says so: an entry of another
 * instruction that shares it has counted that instruction's failures.  After
 * ACCESS_GLOBAL_RETRY such reads it tries again.
 */
static int
access_global_given_up(
	struct vm_inline_cache *cache,
	uint32_t offset)
{
	if (cache->tag != offset + 1U || cache->reserved < ACCESS_GLOBAL_GIVE_UP ||
	    cache->reserved >= ACCESS_GLOBAL_GIVE_UP + ACCESS_GLOBAL_RETRY)
		return 0;
	cache->reserved++;
	return 1;
}

/*
 * Remembers where a global name is: a lexical binding (depth one), an own
 * data property of the global object (depth zero) or, for a read, an own
 * accessor of it (ACCESS_GLOBAL_DEPTH_ACCESSOR), whichever the realm has
 * now, when the entry can say it.  A binding or property that a
 * write could not take (a const, a read-only property) is remembered only
 * when for_write is zero.  Returns the slot's address, or NULL when nothing
 * was remembered, after counting the failure in the entry.
 */
static vm_value *
access_global_fill(
	struct vm_realm *realm,
	struct vm_inline_cache *cache,
	uint32_t offset,
	vm_key key,
	int for_write)
{
	struct vm_object *lexicals;
	struct vm_object *global;
	uint32_t attributes;
	uint32_t slot;

	/* The realm's two objects, either of which a larger one may have replaced: the realm has the one in use from now on. */
	realm->lexicals = vm_object_now(realm->lexicals);
	realm->global = vm_object_now(realm->global);
	lexicals = realm->lexicals;
	global = realm->global;
	if (!access_global_key(key))
		return NULL;

	/* A lexical binding: a declaration not yet run (empty) is for the general path to report. */
	if (vm_shape_find(lexicals->shape, key, &slot, &attributes)) {
		if (vm_object_slots(lexicals)[slot] == VM_VALUE_EMPTY)
			return NULL;
		if (for_write && (attributes & VM_PROPERTY_WRITABLE) == 0U)
			goto none;
		cache->tag = offset + 1U;
		cache->at = vm_slot_at_number(lexicals->shape, slot);
		cache->depth = 1U;
		cache->shapes[0] = lexicals->shape;
		cache->reserved = 0;
		return &vm_object_slots(lexicals)[slot];
	}

	/* An own data property of a global object that stores its properties. */
	if (vm_cache_global_plain(global) && vm_shape_find(global->shape, key, &slot, &attributes) &&
	    (attributes & VM_PROPERTY_ACCESSOR) == 0U && (!for_write || (attributes & VM_PROPERTY_WRITABLE) != 0U)) {
		/* A value made later is made by the general read (a write may replace it); the next read remembers the slot. */
		if (!for_write && vm_value_is_lazy(vm_object_slots(global)[slot]))
			return NULL;
		cache->tag = offset + 1U;
		cache->at = vm_slot_at_number(global->shape, slot);
		cache->depth = 0;
		cache->shapes[0] = lexicals->shape;
		cache->shapes[1] = global->shape;
		cache->reserved = 0;
		return &vm_object_slots(global)[slot];
	}

	/* An own accessor of the global object, for a read: the instruction calls its getter. */
	if (!for_write && vm_cache_global_plain(global) && vm_shape_find(global->shape, key, &slot, &attributes) &&
	    (attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		cache->tag = offset + 1U;
		cache->at = vm_slot_at_number(global->shape, slot);
		cache->depth = ACCESS_GLOBAL_DEPTH_ACCESSOR;
		cache->shapes[0] = lexicals->shape;
		cache->shapes[1] = global->shape;
		cache->reserved = 0;
		return &vm_object_slots(global)[slot];
	}

none:
	/* A name the prototypes have or none, a read-only one when writing: the entry takes the count. */
	if (cache->tag != offset + 1U) {
		cache->tag = offset + 1U;
		cache->reserved = 1U;
	} else if (cache->reserved < ACCESS_GLOBAL_GIVE_UP) {
		cache->reserved++;
	} else {
		cache->reserved = ACCESS_GLOBAL_GIVE_UP;
	}
	cache->depth = ACCESS_GLOBAL_DEPTH_NONE;
	cache->shapes[0] = NULL;
	return NULL;
}

/* Calls the getter of an accessor of the global object with the global object as this (undefined when it has none). */
static int
access_global_getter(
	struct vm_realm *realm,
	vm_value accessor_value,
	vm_value *result)
{
	vm_value getter;
	vm_value receiver;
	size_t mark;
	int status;

	/* No getter reads undefined, and one of a fixed value is not called. */
	getter = vm_accessor_of(accessor_value)->getter;
	if (getter == VM_VALUE_UNDEFINED) {
		*result = VM_VALUE_UNDEFINED;
		return 0;
	}
	if (access_fixed_getter(getter, vm_value_cell(realm->global), result))
		return 0;

	/* The call takes both from slots. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &getter);
	receiver = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &receiver);
	status = vm_function_call_engine(realm, &getter, &receiver, NULL, 0, result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: what the getter returned. */
	return 0;
}

/*
 * Reads a global variable for a get_global or get_global_typeof
 * instruction at a word offset of a code unit: the binding or property an
 * earlier read found, when the lexicals and the global object still have the
 * shapes it was found with; otherwise the general read, which remembers a
 * binding or an own data or accessor property that it finds (an accessor's
 * getter is called with the global object as this).
 */
int
vm_get_global_cached(
	struct vm_realm *realm,
	struct vm_code *code,
	uint32_t offset,
	vm_key key,
	int for_typeof,
	vm_value *result)
{
	struct vm_inline_cache *cache;
	struct vm_object *lexicals;
	struct vm_object *global;
	struct vm_heap *heap;
	vm_value *place;
	vm_value value;
	int status;

	/* A unit without a table reads the general way. */
	cache = vm_code_cache(code, offset);
	if (cache == NULL) {
		status = access_get_global(realm, key, for_typeof, result, 1);
		return status;
	}
	heap = realm->heap;
	lexicals = realm->lexicals;
	global = realm->global;

	/* The entry made for this instruction, while the lexicals have not changed. */
	if (cache->tag == offset + 1U && lexicals->shape == cache->shapes[0]) {
		if (cache->depth == 1U) {
			/* A binding not yet declared is the general path's error. */
			value = *vm_cache_slot(lexicals, cache);
			if (value != VM_VALUE_EMPTY) {
				heap->ic_global_counts[0]++;
				*result = value;
				return 0;
			}
		} else if (cache->depth == 0U && global->shape == cache->shapes[1] && vm_cache_global_plain(global) &&
		    !vm_value_is_lazy(*vm_cache_slot(global, cache))) {
			/*
			 * The entry is the code's, which every realm of the heap may run, and
			 * another realm's global object of the same shape may still hold a
			 * value made later in the slot: then the general read makes it.
			 */
			heap->ic_global_counts[0]++;
			*result = *vm_cache_slot(global, cache);
			return 0;
		} else if (cache->depth == ACCESS_GLOBAL_DEPTH_ACCESSOR && global->shape == cache->shapes[1] && vm_cache_global_plain(global)) {
			heap->ic_global_counts[0]++;
			status = access_global_getter(realm, *vm_cache_slot(global, cache), result);
			return status;
		}
	}

	/* An instruction that has found nothing to remember again and again stops looking. */
	if (access_global_given_up(cache, offset)) {
		heap->ic_global_counts[2]++;
		status = access_get_global(realm, key, for_typeof, result, 1);
		return status;
	}
	heap->ic_global_counts[1]++;

	/* What is there now is read, and remembered when it can be. */
	place = access_global_fill(realm, cache, offset, key, 0);
	if (place != NULL && cache->depth == ACCESS_GLOBAL_DEPTH_ACCESSOR) {
		status = access_global_getter(realm, *place, result);
		return status;
	}
	if (place != NULL) {
		*result = *place;
		return 0;
	}

	/* A name the cache cannot hold: the general read. */
	status = access_get_global(realm, key, for_typeof, result, 1);
	return status;
}

/*
 * Assigns a global variable for a put_global instruction at a word offset
 * of a code unit: a writable binding or own data property an earlier write
 * found takes the value when the shapes are still those; otherwise the
 * general assignment, after which what the name is now is remembered when it
 * can be.
 */
int
vm_put_global_cached(
	struct vm_realm *realm,
	struct vm_code *code,
	uint32_t offset,
	vm_key key,
	vm_value value,
	int strict)
{
	struct vm_inline_cache *cache;
	struct vm_object *lexicals;
	struct vm_object *global;
	struct vm_heap *heap;
	int status;

	/* A unit without a table assigns the general way. */
	cache = vm_code_cache(code, offset);
	if (cache == NULL) {
		status = vm_put_global(realm, key, value, strict);
		return status;
	}
	heap = realm->heap;
	lexicals = realm->lexicals;
	global = realm->global;

	/* The entry made for this instruction, while the lexicals have not changed. */
	if (cache->tag == offset + 1U && lexicals->shape == cache->shapes[0]) {
		if (cache->depth == 1U) {
			/* A binding not yet declared is the general path's error. */
			if (*vm_cache_slot(lexicals, cache) != VM_VALUE_EMPTY) {
				heap->ic_global_counts[0]++;
				*vm_cache_slot(lexicals, cache) = value;
				vm_heap_barrier_value(heap, &lexicals->cell, value);
				return 0;
			}
		} else if (cache->depth == 0U && global->shape == cache->shapes[1] && vm_cache_global_plain(global)) {
			heap->ic_global_counts[0]++;
			*vm_cache_slot(global, cache) = value;
			vm_heap_barrier_value(heap, &global->cell, value);
			return 0;
		}
	}

	/* An instruction that has found nothing to remember again and again stops looking. */
	if (access_global_given_up(cache, offset)) {
		heap->ic_global_counts[2]++;
		status = vm_put_global(realm, key, value, strict);
		return status;
	}
	heap->ic_global_counts[1]++;

	/* The general assignment, which may make the variable or throw. */
	status = vm_put_global(realm, key, value, strict);
	if (status != 0)
		return status;

	/* What the name is after the write (whichever way it came). */
	access_global_fill(realm, cache, offset, key, 1);
	return 0;
}

/*
 * Adds what the global variable caches of a heap counted to the process's
 * counters, so that the instructions themselves add to nothing shared.
 */
void
vm_global_ic_flush(
	struct vm_heap *heap)
{
	if (heap->ic_global_counts[0] != 0U)
		wb_stats_add(WB_STAT_JS_IC_GLOBAL_HIT_COUNT, (int64_t)heap->ic_global_counts[0]);
	if (heap->ic_global_counts[1] != 0U)
		wb_stats_add(WB_STAT_JS_IC_GLOBAL_MISS_COUNT, (int64_t)heap->ic_global_counts[1]);
	if (heap->ic_global_counts[2] != 0U)
		wb_stats_add(WB_STAT_JS_IC_GLOBAL_GIVEUP_COUNT, (int64_t)heap->ic_global_counts[2]);
	heap->ic_global_counts[0] = 0;
	heap->ic_global_counts[1] = 0;
	heap->ic_global_counts[2] = 0;
}

/*
 * Reads a method of a value (GetMethod): undefined for undefined or null,
 * a TypeError for anything else that cannot be called.
 */
int
vm_method_get(
	struct vm_realm *realm,
	const vm_value *value,
	vm_key key,
	vm_value *method)
{
	int callable;
	int status;

	/* The property. */
	status = vm_property_get(realm, value, key, method);
	if (status != 0)
		return status;

	/* Undefined and null say there is no method. */
	if (*method == VM_VALUE_UNDEFINED || *method == VM_VALUE_NULL) {
		*method = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* Anything else must be callable. */
	callable = vm_value_is_callable(*method);
	if (!callable) {
		*method = VM_VALUE_UNDEFINED;
		status = vm_throw_type_error(realm, "method is not a function");
		return status;
	}

	/* Succeeded: the method. */
	return 0;
}

/*
 * Writes a property of any value as sloppy code does (a refused assignment
 * is ignored).
 */
int
vm_property_put(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *value)
{
	int status;

	/* The assignment without strict mode's errors. */
	status = vm_property_set(realm, base, key, value, 0);
	if (status != 0)
		return status;

	/* Succeeded: the value is put (or refused in silence). */
	return 0;
}

/*
 * Writes a property of any value by assignment: an object's through an
 * accessor's setter or into a data property; undefined and null throw.  A
 * refused assignment (a read-only property, an accessor without a setter,
 * an object that takes no new property, a primitive) is ignored, or a
 * TypeError in strict code.
 */
int
vm_property_set(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *value,
	int strict)
{
	struct vm_object *object;
	struct vm_object *rest;
	struct vm_shape *after;
	enum access_set_way way;
	uint32_t slot;
	int is_object;
	int plain;
	int added;
	int done;
	int status;

	/* undefined and null have no properties. */
	if (*base == VM_VALUE_UNDEFINED || *base == VM_VALUE_NULL) {
		status = vm_throw_nullish_access(realm, *base, key, 1);
		return status;
	}

	/* A primitive takes no property, but its prototype's setter is called with it. */
	is_object = vm_value_is_object(*base);
	if (!is_object) {
		status = access_set_primitive(realm, base, key, value, strict);
		return status;
	}

	/* A named property of plain objects is looked for once, in the shapes; nothing collects before what was found is used. */
	way = ACCESS_SET_REST;
	object = vm_object_of(*base);
	rest = object;
	plain = access_set_starts_plain(realm, object, key);
	if (plain)
		way = access_set_look(object, key, &slot, &after, &rest);

	/* Its own writable data property takes the value. */
	if (way == ACCESS_SET_WRITE) {
		vm_write(realm->heap, object, &vm_object_slots(object)[slot], *value);
		return 0;
	}

	/* A new property goes in by the shape that has it when there is one with room for its slot, and by its name otherwise. */
	if (way == ACCESS_SET_ADD) {
		added = 0;
		if (after != NULL)
			added = vm_object_add_in_room(realm->heap, object, after, vm_slot_at_number(after, slot), *value);
		if (added)
			return 0;

		/* What the look found is not read after this, which may collect. */
		status = access_set_add(realm, *base, key, *value);
		if (status != 0)
			return status;
		return 0;
	}

	/* Every other assignment is the object's actual receiver-aware operation, from the first object of the chain that may have the key. */
	if (rest == object) {
		status = vm_property_set_as(realm, base, key, value, base, &done);
	} else {
		status = access_set_rest(realm, rest, key, value, base, &done);
	}
	if (status != 0)
		return status;

	/* A refusal is an error in strict code only. */
	if (!done) {
		if (vm_object_of(*base)->kind == VM_KIND_PROXY)
			status = access_refuse(realm, strict, "Proxy set trap returned false");
		else
			status = access_refuse_write(realm, strict, base, key);
		if (status != 0)
			return status;
	}

	/* Succeeded: the actual operation accepted the write, or sloppy code ignored its refusal. */
	return 0;
}

/*
 * Writes an object's property while preserving the original receiver and Boolean refusal.
 * Ordinary, array, Proxy and fixed-buffer TypedArray dispatch share one operation depth.
 */
int
vm_property_set_as(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	const vm_value *receiver,
	int *done)
{
	struct vm_object *holder;
	int status;

	/* A native operation nested too deep is an error of the script's. */
	*done = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* One native operation depth covers both Proxy and ordinary dispatch. */
	realm->property_depth++;
	holder = vm_object_of(*object);
	if (!access_set_exotic(holder)) {
		status = access_set_receiver(realm, object, key, value, receiver, done);
	} else if (holder->kind == VM_KIND_PROXY) {
		status = access_proxy_set(realm, (struct vm_proxy *)holder, key, value, receiver, done);
	} else {
		status = access_set_typed(realm, object, key, value, receiver, done);
	}

	/* Neither a thrown trap nor a refused ordinary definition may leak depth. */
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: done says whether the receiver accepted the property assignment. */
	return 0;
}

/*
 * Deletes an own property through realm-aware Proxy handling or the existing pure native policy.
 */
int
vm_delete_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	int *deleted)
{
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* A native operation nested too deep is an error of the script's. */
	*deleted = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* The ordinary path retains its exact native policy and deletion semantics. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY)
		status = access_proxy_delete(realm, (struct vm_proxy *)object, key, deleted);
	else
		status = vm_object_delete(realm->heap, object, key, deleted);
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: refusal remains a Boolean for the caller's strict-mode policy to interpret. */
	return 0;
}

/*
 * Deletes a property of any value (the delete operator) and stores whether
 * it is gone; a property that stays is a TypeError in strict code.
 */
int
vm_delete(
	struct vm_realm *realm,
	vm_value base,
	vm_key key,
	int strict,
	vm_value *result)
{
	int is_string;
	int is_object;
	int found;
	int deleted;
	int status;

	/* undefined and null have no properties. */
	*result = VM_VALUE_TRUE;
	if (base == VM_VALUE_UNDEFINED || base == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot convert undefined or null to object");
		return status;
	}

	/* A string's length and characters stay; any other property of a primitive is not there. */
	is_object = vm_value_is_object(base);
	if (!is_object) {
		is_string = vm_value_is_string(base);
		found = 0;
		if (is_string) {
			status = access_string_property(realm, base, key, result, &found);
			if (status != 0)
				return status;
		}

		/* A string keeps its own properties. */
		if (found) {
			*result = VM_VALUE_FALSE;
			status = access_refuse(realm, strict, "Cannot delete property of a string");
			return status;
		}

		/* Any other property of a primitive is not there. */
		return 0;
	}

	/* An object's own property, unless it is not configurable. */
	status = vm_delete_property(realm, vm_object_of(base), key, &deleted);
	if (status != 0)
		return status;
	if (!deleted) {
		*result = VM_VALUE_FALSE;
		status = access_refuse(realm, strict, "Cannot delete property");
		return status;
	}

	/* Succeeded: the property is gone. */
	return 0;
}

/*
 * Tells whether an object has a property on its chain (the in operator);
 * the right side must be an object.
 */
int
vm_in(
	struct vm_realm *realm,
	vm_value key,
	vm_value object,
	vm_value *result)
{
	vm_key property_key;
	size_t mark;
	int is_object;
	int found;
	int status;

	/* The right operand must be an object before the left operand is converted. */
	*result = VM_VALUE_FALSE;
	is_object = vm_value_is_object(object);
	if (!is_object) {
		status = vm_throw_type_error(realm, "The right side of 'in' has to be an object, and it is a primitive value");
		return status;
	}

	/* The object is read again after the key's conversion, which can run script and give a symbol that nothing else has. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &object);
	vm_pin_local(realm->heap, &property_key);
	status = vm_to_key(realm, key, &property_key);
	if (status != 0)
		goto cleanup;
	status = vm_has_property(realm, vm_object_of(object), property_key, &found);
	if (status != 0)
		goto cleanup;
	*result = vm_value_boolean(found);

cleanup:
	/* The object and the key are the caller's alone again. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the actual object's HasProperty result supplies the language Boolean. */
	return 0;
}

/*
 * Searches an object's property chain through realm-aware HasProperty operations.
 * Script-free heap property hooks retain their existing contract.
 */
int
vm_has_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	int *found)
{
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* Bound native fallback recursion independently from interpreter call frames. */
	*found = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* This HasProperty frame owns one recursion count until its normal or abrupt return. */
	realm->property_depth++;
	status = access_has_property(realm, object, key, found);
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: found reports actual property presence. */
	return 0;
}

/*
 * Tells whether a value is an instance of a constructor (the instanceof
 * operator): whether the constructor's prototype is on the value's chain.
 */
int
vm_instanceof(
	struct vm_realm *realm,
	vm_value value,
	vm_value constructor,
	vm_value *result)
{
	size_t mark;
	int status;

	/* Both operands are read again after the lookup of a custom method. */
	*result = VM_VALUE_FALSE;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_argument(realm->heap, &constructor);

	/* Every constructor getter and custom hasInstance callback runs in there. */
	status = access_instanceof(realm, &value, &constructor, result);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller receives the complete instance classification. */
	return 0;
}

/*
 * Tells whether a value is an instance of a constructor by its prototype
 * chain (OrdinaryHasInstance, Function.prototype[Symbol.hasInstance]): a
 * value that cannot be called has no instances.
 */
int
vm_ordinary_has_instance(
	struct vm_realm *realm,
	vm_value constructor,
	vm_value value,
	vm_value *result)
{
	struct vm_function *function;
	vm_key key;
	vm_value prototype;
	size_t mark;
	int callable;
	int is_object;
	int same;
	int status;

	/* A non-callable has no instances; bound callables can delegate even for primitive values. */
	*result = VM_VALUE_FALSE;
	callable = vm_value_is_callable(constructor);
	if (!callable)
		return 0;

	/* The operands and the constructor's prototype are read again after the calls below; the value walks the chain. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &constructor);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &prototype);

	/* A chain of bound callables recurses natively: a native nested too deep for the C stack is a stack overflow for the script. */
	status = vm_stack_check(realm);
	if (status != 0)
		goto cleanup;

	/* BoundTargetFunction delegation precedes the primitive-value refusal and may use a custom hasInstance. */
	if (vm_value_as_cell(constructor)->type == &vm_function_type) {
		function = vm_function_of(constructor);
		if (function->bound_target != VM_VALUE_UNDEFINED) {
			status = vm_instanceof(realm, value, function->bound_target, result);
			goto cleanup;
		}
	}

	/* Only a non-bound callable with an object operand needs a prototype-chain walk. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		goto cleanup;

	/* The constructor's prototype is retrieved before any value-side prototype method is called. */
	key = vm_key_from_ascii(realm->heap, "prototype");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* A getter may give it, and it must be an object. */
	status = vm_property_get(realm, &constructor, key, &prototype);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(prototype);
	if (!is_object) {
		status = vm_throw_type_error(realm, "instanceof cannot test against this function, as its prototype is not an object");
		goto cleanup;
	}

	/* Each object of the value's chain, up to the prototype or to null, which is a successful false result. */
	while (value != VM_VALUE_NULL) {
		status = vm_get_prototype(realm, vm_object_of(value), &value);
		if (status != 0)
			goto cleanup;
		same = vm_same_object(value, prototype);
		if (same) {
			*result = VM_VALUE_TRUE;
			break;
		}
	}

cleanup:
	/* The operands are the caller's alone again. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the actual internal prototype methods supplied the instance result. */
	return 0;
}

/*
 * Defines a data property of an object literal or a class field
 * (CreateDataPropertyOrThrow: a setter on the chain is not called, and a
 * refusal is a TypeError).
 */
int
vm_property_define_data(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const vm_value *value)
{
	struct vm_descriptor descriptor;
	struct vm_property property;
	struct vm_object *target;
	size_t mark;
	int found;
	int done;
	int status;

	/* An extensible ordinary object without native policy takes the property at once unless it has a fixed one of the key (an object literal always does). */
	target = vm_object_of(*object);
	if (target->kind == VM_KIND_OBJECT &&
	    target->native_operations == NULL &&
	    (target->flags & (VM_OBJECT_NOT_EXTENSIBLE | VM_OBJECT_ARRAY)) == 0U) {
		found = vm_object_get_own_ordinary(target, key, &property);
		if (!found || (property.attributes & VM_PROPERTY_CONFIGURABLE) != 0U) {
			status = vm_property_put_own(realm->heap, object, key, value, VM_PROPERTY_DEFAULT);
			return status;
		}
	}

	/* Any other object (a class field's) takes it as the language defines one (CreateDataPropertyOrThrow). */
	descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
	descriptor.attributes = VM_PROPERTY_DEFAULT;
	descriptor.value = *value;
	descriptor.getter = VM_VALUE_UNDEFINED;
	descriptor.setter = VM_VALUE_UNDEFINED;
	mark = vm_pin_enter(realm->heap);
	vm_pin_descriptor(realm->heap, &descriptor);
	status = vm_property_define(realm, object, key, &descriptor, &done);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;
	if (!done) {
		status = vm_throw_define_refused(realm, vm_object_of(*object), key);
		return status;
	}

	/* Succeeded: the property is defined. */
	return 0;
}

/*
 * Tells whether an object takes a new data property the way an object
 * literal's does: an extensible ordinary object that is not an array and
 * has no native view (the objects vm_property_define_data defines on at once).
 */
static int
access_define_plain(
	const struct vm_object *object)
{
	/* The kind, the view and the flags are not part of the shape, so they are checked on every use. */
	if (object->kind != VM_KIND_OBJECT || object->native_operations != NULL)
		return 0;
	if ((object->flags & (VM_OBJECT_NOT_EXTENSIBLE | VM_OBJECT_ARRAY)) != 0U)
		return 0;
	return 1;
}

/*
 * Defines a data property for the define_prop instruction at a word offset
 * of a code unit (an object literal's property, or a class field's on its
 * this): when the object has the shape an earlier definition found, the
 * property is added at once, by storing the value and the shape that has
 * the key; otherwise the general definition, whose result is remembered.
 *
 * The receiver of a class field is any object (an array, a Proxy, an
 * arguments object, a native view), so every use checks that it is a plain
 * extensible object.  A key that is not a string, or that names an array
 * element, is never remembered.
 */
int
vm_define_data_cached(
	struct vm_realm *realm,
	struct vm_code *code,
	uint32_t offset,
	vm_value object,
	vm_key key,
	vm_value value)
{
	struct vm_inline_cache *cache;
	struct vm_object *target;
	struct vm_shape *before;
	struct vm_shape *after;
	vm_value kept;
	vm_value assigned;
	uint32_t attributes;
	uint32_t index;
	uint32_t slot;
	size_t mark;
	int status;

	/* Only a plain object can take the property by an entry. */
	target = vm_object_of(object);
	cache = vm_code_cache(code, offset);
	if (cache == NULL || !access_define_plain(target))
		goto general;

	/* An object of the shape the entry was made for (which has no such key): the shape that has it, with the value in the next slot.  No room for the slot is the error of the definition, as the general one would have it.  The key is the instruction's constant, checked when the entry was made. */
	if (cache->tag == offset + 1U && target->shape == cache->shapes[0]) {
		status = vm_object_add_shaped(realm->heap, target, cache->shapes[1], cache->at, value);
		return status;
	}

	/* Only a key that names no array element is remembered. */
	if (!vm_value_is_string(key) || vm_value_is_array_index(key, &index))
		goto general;

	/* The general definition, which may allocate the shape (an object that has the key already lays out no further slot, so it is not remembered below). */
	before = target->shape;
	mark = vm_pin_enter(realm->heap);
	kept = object;
	assigned = value;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_argument(realm->heap, &assigned);
	status = vm_property_define_data(realm, &kept, key, &assigned);
	target = vm_object_of(kept);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Remembers a definition that only added the key as a data property with every attribute (what is there after it, whichever way it came). */
	after = target->shape;
	slot = vm_shape_slot_count(before);
	if (after == before || vm_shape_slot_count(after) != slot + 1U)
		return 0;
	if (!vm_shape_find(after, key, &index, &attributes) || index != slot || attributes != VM_PROPERTY_DEFAULT)
		return 0;
	cache->tag = offset + 1U;
	cache->at = vm_slot_at_number(after, slot);
	cache->depth = 0;
	cache->reserved = 0;
	cache->shapes[0] = before;
	cache->shapes[1] = after;

	/* Succeeded: the next object of this shape takes the property by its slot. */
	return 0;

general:
	status = access_define_general(realm, object, key, value);
	return status;
}

/*
 * Defines the getter (or, with setter, the setter) of an object literal's
 * accessor property, keeping the other half when the property is an
 * accessor already.
 */
int
vm_define_accessor(
	struct vm_realm *realm,
	vm_value object,
	vm_key key,
	vm_value function,
	int setter)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	vm_value getter_function;
	vm_value setter_function;
	vm_value pair;
	size_t mark;
	int found;
	int status;

	/* The object, the function and the new pair are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &object);
	vm_pin_argument(realm->heap, &function);
	vm_pin_local(realm->heap, &pair);

	/* The other half, from an own accessor already there. */
	found = vm_property_find_own(&object, key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		goto cleanup;
	}

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	getter_function = VM_VALUE_UNDEFINED;
	setter_function = VM_VALUE_UNDEFINED;
	if (found && (property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		accessor = vm_accessor_of(*property.value);
		getter_function = accessor->getter;
		setter_function = accessor->setter;
	}

	/* This half. */
	if (setter) {
		setter_function = function;
	} else {
		getter_function = function;
	}

	/* The pair, as an enumerable and configurable accessor property. */
	status = vm_accessor_new(realm->heap, getter_function, setter_function, &pair);
	if (status != 0)
		goto cleanup;
	status = vm_property_put_own(realm->heap, &object, key, &pair,
				     VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);

cleanup:
	/* The literal owns the pair now. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the accessor is defined. */
	return 0;
}

/*
 * Reads a global variable; a missing one is a ReferenceError, or
 * undefined for typeof.
 */
int
vm_get_global(
	struct vm_realm *realm,
	vm_key key,
	int for_typeof,
	vm_value *result)
{
	return access_get_global(realm, key, for_typeof, result, 0);
}

/* Reads a global name; engine is nonzero only for bytecode/JIT reads holding no unpinned cells. */
static int
access_get_global(
	struct vm_realm *realm,
	vm_key key,
	int for_typeof,
	vm_value *result,
	int engine)
{
	struct vm_property property;
	vm_value global;
	size_t mark;
	int found;
	int status;

	/* A script's top-level let or const comes first; before its declaration runs it cannot be read (not even by typeof). */
	*result = VM_VALUE_UNDEFINED;
	found = vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (found && *property.value == VM_VALUE_EMPTY) {
		status = vm_throw_uninitialized(realm, key);
		return status;
	}

	/* An initialized one is read from the record. */
	if (found) {
		*result = *property.value;
		return 0;
	}

	/* A name the global object does not have. */
	mark = vm_pin_enter(realm->heap);
	global = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &global);
	found = vm_property_find(&global, key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		goto cleanup;
	}

	/* A missing descriptor follows the absence path after errors have been excluded. */
	if (!found) {
		status = 0;
		if (!for_typeof)
			status = vm_throw_not_defined(realm, key);
		goto cleanup;
	}

	/* The property's value (through a getter). */
	status = access_property_get_as(realm, &global, key, &global, result, engine);

cleanup:
	/* The realm alone holds its global object again. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the variable's value. */
	return 0;
}

/*
 * Assigns a global variable: sloppy code makes a missing one; strict code
 * may not (a ReferenceError).
 */
int
vm_put_global(
	struct vm_realm *realm,
	vm_key key,
	vm_value value,
	int strict)
{
	struct vm_property property;
	vm_value global;
	size_t mark;
	int found;
	int status;

	/* A script's top-level let or const: not before its declaration runs, and never a const. */
	found = vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (found && *property.value == VM_VALUE_EMPTY) {
		status = vm_throw_uninitialized(realm, key);
		return status;
	}

	/* A const keeps its value. */
	if (found && (property.attributes & VM_PROPERTY_WRITABLE) == 0U) {
		status = vm_throw_type_error(realm, "Assignment to constant variable.");
		return status;
	}

	/* A let takes the new one. */
	if (found) {
		vm_write(realm->heap, property.holder, property.value, value);
		return 0;
	}

	/* The value and the global object are read after the lookup below. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	global = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &global);

	/* Strict code assigns only a variable that exists. */
	if (strict) {
		found = vm_property_find(&global, key, &property);
		if (found < 0) {
			status = vm_lookup_status(found);
			goto cleanup;
		}

		/* A missing descriptor follows the absence path after errors have been excluded. */
		if (!found) {
			status = vm_throw_not_defined(realm, key);
			goto cleanup;
		}
	}

	/* The assignment to the global object. */
	status = vm_property_set(realm, &global, key, &value, strict);

cleanup:
	/* The global object holds the value now, or refused it. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the variable has the value. */
	return 0;
}

/*
 * Declares a var of a script: a global property that cannot be deleted,
 * undefined unless the global object has the name already.
 */
int
vm_define_global_var(
	struct vm_realm *realm,
	vm_key key)
{
	vm_value global;
	uint32_t attributes;
	size_t mark;
	int found;
	int status;

	/* A name the global object has keeps its value (one made later is not made: only whether it is there counts). */
	mark = vm_pin_enter(realm->heap);
	global = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &global);
	found = vm_property_own_attributes(&global, key, &attributes);
	status = 0;
	if (found < 0)
		status = vm_lookup_status(found);

	/* A new variable: writable and enumerable, not configurable. */
	if (found == 0) {
		status = vm_property_put_own(realm->heap, &global, key, &vm_undefined_slot,
					     VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE);
		if (status == EPERM)
			status = vm_throw_type_error(realm, "Cannot declare a global variable");
	}

	/* The realm alone holds its global object again. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the variable exists. */
	return 0;
}

/*
 * Declares a function of a script: the global property takes the
 * function; a property there already must be configurable, or a writable
 * and enumerable data property.
 */
int
vm_define_global_function(
	struct vm_realm *realm,
	vm_key key,
	vm_value function)
{
	vm_value global;
	uint32_t attributes;
	uint32_t present;
	size_t mark;
	int found;
	int replaceable;
	int status;

	/* The function and the global object are read after the lookup below. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &function);
	global = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &global);

	/* A property there already decides whether the declaration may replace it (by its attributes: one made later is not made). */
	attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE;
	found = vm_property_own_attributes(&global, key, &present);
	if (found < 0) {
		status = vm_lookup_status(found);
		goto cleanup;
	}

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found && (present & VM_PROPERTY_CONFIGURABLE) == 0U) {
		replaceable = 0;
		if ((present & VM_PROPERTY_ACCESSOR) == 0U &&
		    (present & VM_PROPERTY_WRITABLE) != 0U &&
		    (present & VM_PROPERTY_ENUMERABLE) != 0U)
			replaceable = 1;
		if (!replaceable) {
			status = vm_throw_type_error(realm, "Cannot redefine a global function");
			goto cleanup;
		}

		/* A variable of the script takes the function as its value. */
		attributes = present;
	}

	/* The property. */
	status = vm_property_put_own(realm->heap, &global, key, &function, attributes);
	if (status == EPERM)
		status = vm_throw_type_error(realm, "Cannot declare a global function");

cleanup:
	/* The global object holds the function now, or refused it. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the function is declared. */
	return 0;
}

/*
 * Deletes a global variable (delete of a bare name in sloppy code) and
 * stores whether it is gone.
 */
int
vm_delete_global(
	struct vm_realm *realm,
	vm_key key,
	vm_value *result)
{
	struct vm_property property;
	int found;
	int status;

	/* A script's top-level let or const cannot be deleted. */
	found = vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (found) {
		*result = VM_VALUE_FALSE;
		return 0;
	}

	/* The global object's property (a var of a script is not configurable and stays). */
	status = vm_delete(realm, vm_value_cell(realm->global), key, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: whether it is gone. */
	return 0;
}

/*
 * Declares a script's top-level let or const in the realm's record of
 * them, holding the empty value until its declaration runs.  A name the
 * record has already (from this or an earlier script) is a SyntaxError.
 * mode is one of vm_global_declaration: a check declares nothing.
 */
int
vm_define_global_lexical(
	struct vm_realm *realm,
	vm_key key,
	uint32_t mode)
{
	struct vm_property property;
	vm_value global;
	vm_value lexicals;
	vm_value uninitialized;
	uint32_t attributes;
	uint32_t present;
	size_t mark;
	int found;
	int is_function;
	int status;

	/* A name declared already (a script's functions are among the names checked as its vars). */
	is_function = mode == VM_GLOBAL_CHECK_FUNCTION || mode == VM_GLOBAL_CHECK_EVAL_FUNCTION;
	found = !is_function && vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (found) {
		status = vm_throw_redeclared(realm, key, VM_ERROR_SYNTAX);
		return status;
	}

	/* A var may share its name with any property. */
	if (mode == VM_GLOBAL_CHECK_VAR)
		return 0;

	/* So is a property of the global object that cannot be redefined (undefined, a window's top, an earlier script's var). */
	global = vm_value_cell(realm->global);
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &global);
	found = vm_property_own_attributes(&global, key, &present);
	vm_pin_leave(realm->heap, mark);
	if (found < 0) {
		status = vm_lookup_status(found);
		return status;
	}
	if (found && (present & VM_PROPERTY_CONFIGURABLE) == 0U) {
		/* A function takes the place of a variable all the same. */
		attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE;
		if (is_function && (present & (VM_PROPERTY_ACCESSOR | attributes)) == attributes)
			return 0;
		status = vm_throw_redeclared(realm, key, mode == VM_GLOBAL_CHECK_EVAL_FUNCTION ? VM_ERROR_TYPE : VM_ERROR_SYNTAX);
		return status;
	}

	/* A name that is only checked may be declared. */
	if (mode != VM_GLOBAL_DECLARE_LET && mode != VM_GLOBAL_DECLARE_CONST)
		return 0;

	/* A const is a property that cannot be written; a let one that can. */
	attributes = VM_PROPERTY_ENUMERABLE;
	if (mode == VM_GLOBAL_DECLARE_LET)
		attributes |= VM_PROPERTY_WRITABLE;
	uninitialized = VM_VALUE_EMPTY;
	mark = vm_pin_enter(realm->heap);
	lexicals = vm_value_cell(realm->lexicals);
	vm_pin_argument(realm->heap, &lexicals);
	status = vm_property_put_own(realm->heap, &lexicals, key, &uninitialized, attributes);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the name is declared, not yet initialized. */
	return 0;
}

/*
 * Runs the declaration of a script's top-level let or const: the binding
 * takes its first value (a const too).
 */
int
vm_init_global_lexical(
	struct vm_realm *realm,
	vm_key key,
	vm_value value)
{
	struct vm_property property;
	int found;

	/* The record has the name, which the script's prologue declared. */
	found = vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (!found)
		return EINVAL;

	/* Succeeded: the binding has its value. */
	vm_write(realm->heap, property.holder, property.value, value);
	return 0;
}

/*
 * Converts a value to an object (ToObject): an object is itself; a
 * boolean, a number, a string or a symbol gets a wrapper object from its
 * prototype; undefined and null throw.
 */
int
vm_to_object(
	struct vm_realm *realm,
	vm_value value,
	vm_value *object)
{
	struct vm_object *wrapper;
	struct vm_object *prototype;
	vm_value made;
	size_t mark;
	int is_object;
	int is_string;
	int is_boolean;
	int is_number;
	int status;

	/* An object is itself. */
	is_object = vm_value_is_object(value);
	if (is_object) {
		*object = value;
		return 0;
	}

	/* undefined and null have no object. */
	if (value == VM_VALUE_UNDEFINED || value == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot convert undefined or null to object");
		return status;
	}

	/* The value and its wrapper are read after what is made below. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &made);

	/* The wrapper, from the primitive's prototype (Object.prototype before the built-ins). */
	prototype = access_primitive_prototype(realm, value);
	if (prototype == NULL)
		prototype = realm->object_prototype;
	status = vm_object_new(realm->heap, prototype, &made);
	if (status != 0)
		goto cleanup;
	wrapper = vm_object_of(made);
	vm_write(realm->heap, wrapper, &wrapper->internal, value);

	/* Its kind by the primitive's type; a string's characters and length are its own properties. */
	is_string = vm_value_is_string(value);
	is_boolean = vm_value_is_boolean(value);
	is_number = vm_value_is_number(value);
	if (is_boolean) {
		wrapper->kind = VM_KIND_BOOLEAN;
	} else if (is_number) {
		wrapper->kind = VM_KIND_NUMBER;
	} else if (is_string) {
		wrapper->kind = VM_KIND_STRING;
		status = access_wrap_string(realm, &made, value);
		if (status != 0)
			goto cleanup;
	} else if (vm_value_as_bigint(value) != NULL) {
		wrapper->kind = VM_KIND_BIGINT;
	} else {
		wrapper->kind = VM_KIND_SYMBOL;
	}

	/* Only a whole wrapper is given to the caller. */
	*object = made;

cleanup:
	/* The wrapper is the caller's now. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the wrapper. */
	return 0;
}

/* Makes the descriptor of a found property; a native view's named mark is not part of it. */
static void
access_descriptor_of(
	const struct vm_property *property,
	struct vm_descriptor *descriptor)
{
	struct vm_accessor *accessor;

	/* An accessor's getter and setter, or a data property's value and writability. */
	descriptor->attributes = property->attributes & (VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	descriptor->has = VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
	if ((property->attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		accessor = vm_accessor_of(*property->value);
		descriptor->getter = accessor->getter;
		descriptor->setter = accessor->setter;
		descriptor->has |= VM_HAS_GET | VM_HAS_SET;
		descriptor->attributes &= ~VM_PROPERTY_WRITABLE;
	} else {
		descriptor->value = *property->value;
		descriptor->has |= VM_HAS_VALUE | VM_HAS_WRITABLE;
	}
}

/*
 * Reads an object's own property as a descriptor; reports whether it has
 * one, or a failure as vm_property_find_own does.
 */
int
vm_property_own_descriptor(
	const vm_value *object,
	vm_key key,
	struct vm_descriptor *descriptor)
{
	struct vm_property property;
	int found;

	/* The own property. */
	memset(descriptor, 0, sizeof(*descriptor));
	found = vm_property_find_own(object, key, &property);
	if (found < 0)
		return found;

	/* A missing descriptor follows the absence path after errors have been excluded. */
	if (!found)
		return 0;

	/* An accessor's getter and setter, or a data property's value and writability. */
	access_descriptor_of(&property, descriptor);

	/* It has the property. */
	return 1;
}

/*
 * Reads an own property through the realm-aware language operation.
 * Script-free ordinary hooks remain separate from native Proxy traps.
 */
int
vm_get_own_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	struct vm_descriptor *descriptor,
	int *found)
{
	vm_value owner;
	size_t mark;
	int present;
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* No descriptor is published before a successful complete internal operation. */
	*found = 0;
	memset(descriptor, 0, sizeof(*descriptor));
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* Proxy lookup can run script; ordinary descriptors keep the original heap-only protocol. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_get_own(realm, (struct vm_proxy *)object, key, descriptor, found);
	} else {
		mark = vm_pin_enter(realm->heap);
		owner = vm_value_cell(object);
		vm_pin_argument(realm->heap, &owner);
		present = vm_property_own_descriptor(&owner, key, descriptor);
		vm_pin_leave(realm->heap, mark);
		status = 0;
		if (present < 0) {
			status = vm_lookup_status(present);
		} else {
			*found = present;
		}
	}

	/* Balance native depth on normal and abrupt returns. */
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: the descriptor and its independent presence result belong to the caller. */
	return 0;
}

/*
 * Reads only an own property's attributes (VM_PROPERTY_*, with
 * VM_PROPERTY_ACCESSOR for an accessor) through the same operation as
 * vm_get_own_property, for a caller that looks at no value: a value made
 * later (a global object's data or another object's accessor) is not made.
 * A Proxy's trap gives a whole
 * descriptor, of which the attributes are kept.
 */
int
vm_get_own_attributes(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	uint32_t *attributes,
	int *found)
{
	struct vm_descriptor descriptor;
	vm_value owner;
	size_t mark;
	int present;
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* A Proxy's trap is the full operation. */
	*found = 0;
	*attributes = 0;
	if (object->kind == VM_KIND_PROXY) {
		memset(&descriptor, 0, sizeof(descriptor));
		mark = vm_pin_enter(realm->heap);
		vm_pin_descriptor(realm->heap, &descriptor);
		status = vm_get_own_property(realm, object, key, &descriptor, found);
		vm_pin_leave(realm->heap, mark);
		if (status != 0)
			return status;
		if (*found) {
			*attributes = descriptor.attributes & (VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
			if ((descriptor.has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
				*attributes |= VM_PROPERTY_ACCESSOR;
		}
		return 0;
	}
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* The object stays in a slot while a native hook allocates, as for the descriptor. */
	realm->property_depth++;
	mark = vm_pin_enter(realm->heap);
	owner = vm_value_cell(object);
	vm_pin_argument(realm->heap, &owner);
	present = vm_property_own_attributes(&owner, key, attributes);
	vm_pin_leave(realm->heap, mark);
	realm->property_depth--;
	if (present < 0)
		return -present;

	/* Succeeded: the attributes of the property there is, if any. */
	*found = present;
	return 0;
}

/*
 * Defines an object's own property from a descriptor as the language
 * validates it (ValidateAndApplyPropertyDescriptor, and an array's length
 * and indices); done says whether it was allowed.  The descriptor is the
 * caller's variable, with its three values pinned.
 */
int
vm_property_define(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_object *target;
	int status;
	int handled;

	/* Realm-aware Proxy definition owns its traps and leaves heap-only native policy unchanged. */
	target = vm_object_of(*object);
	if (target->kind == VM_KIND_PROXY) {
		status = access_proxy_define(realm, (struct vm_proxy *)target, key, descriptor, done);
		if (status != 0)
			return status;
		return 0;
	}

	/* TypedArray value conversion belongs to this realm layer before pure native policy. */
	if (target->kind == VM_KIND_TYPED_ARRAY) {
		status = access_define_typed(realm, object, key, descriptor, &handled, done);
		if (status != 0)
			return status;
		if (handled)
			return 0;
	}

	/* Native policy may reject or handle a descriptor before ordinary validation. */
	*done = 0;
	target = vm_object_of(*object);
	if (target->native_operations != NULL && target->native_operations->define != NULL) {
		handled = 0;
		status = target->native_operations->define(realm, target, key, descriptor, &handled, done);
		if (status != 0)
			return status;
		if (handled)
			return 0;
	}

	/* The ordinary definition. */
	status = vm_define_ordinary_property(realm, vm_object_of(*object), key, descriptor, done);
	if (status != 0)
		return status;

	/* Succeeded: done says whether it was allowed. */
	return 0;
}

/* ValidateAndApplyPropertyDescriptor on an object, without its exotic or native policy. */
int
vm_define_ordinary_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_descriptor current;
	vm_key length_key;
	vm_value owner;
	vm_value getter;
	vm_value setter;
	vm_value value;
	uint32_t attributes;
	uint32_t index;
	size_t mark;
	int found;
	int allowed;
	int is_index;
	int is_accessor;
	int is_array;
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The object, what it has and what it gets are read after calls that may collect. */
	*done = 0;
	memset(&current, 0, sizeof(current));
	mark = vm_pin_enter(realm->heap);
	owner = vm_value_cell(object);
	vm_pin_argument(realm->heap, &owner);
	vm_pin_descriptor(realm->heap, &current);
	vm_pin_local(realm->heap, &value);

	/* The property there now. */
	status = 0;
	found = vm_property_own_descriptor(&owner, key, &current);
	if (found < 0) {
		status = vm_lookup_status(found);
		goto cleanup;
	}
	object = vm_object_of(owner);

	/* Array descriptor handling resolves the separate length metadata key. */
	length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);

	/* An array's length has rules of its own (the look at what is there may have made a value, and so another object). */
	object = vm_object_of(owner);
	is_array = 0;
	if ((object->flags & VM_OBJECT_ARRAY) != 0U)
		is_array = 1;
	if (is_array && key == length_key) {
		status = access_define_length(realm, &owner, descriptor, done);
		goto cleanup;
	}

	/* An array takes no index past a length that cannot change. */
	is_index = vm_key_array_index(key, &index);
	if (is_array &&
	    is_index &&
	    !found &&
	    index >= object->length) {
		access_get_length_attributes(object, length_key, &attributes);
		if ((attributes & VM_PROPERTY_WRITABLE) == 0U)
			goto cleanup;
	}

	/* Whether the change is allowed from what is there. */
	allowed = access_descriptor_allowed(object, found, &current, descriptor);
	if (!allowed)
		goto cleanup;

	/* The kind after the change: the descriptor's, or (for a generic one) what is there. */
	is_accessor = 0;
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
		is_accessor = 1;
	if ((descriptor->has & (VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_GET | VM_HAS_SET)) == 0U &&
	    found &&
	    (current.has & VM_HAS_GET) != 0U)
		is_accessor = 1;

	/* The enumerability and configurability: given, or kept, or false. */
	attributes = 0;
	if (found)
		attributes = current.attributes & (VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U)
		attributes = (attributes & ~VM_PROPERTY_ENUMERABLE) | (descriptor->attributes & VM_PROPERTY_ENUMERABLE);
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U)
		attributes = (attributes & ~VM_PROPERTY_CONFIGURABLE) | (descriptor->attributes & VM_PROPERTY_CONFIGURABLE);

	/* An accessor: the getter and setter given, or those it had. */
	if (is_accessor) {
		getter = VM_VALUE_UNDEFINED;
		setter = VM_VALUE_UNDEFINED;
		if (found && (current.has & VM_HAS_GET) != 0U) {
			getter = current.getter;
			setter = current.setter;
		}

		/* The ones given. */
		if ((descriptor->has & VM_HAS_GET) != 0U)
			getter = descriptor->getter;
		if ((descriptor->has & VM_HAS_SET) != 0U)
			setter = descriptor->setter;
		status = vm_accessor_new(realm->heap, getter, setter, &value);
		if (status != 0)
			goto cleanup;
		status = vm_property_put_own(realm->heap, &owner, key, &value, attributes | VM_PROPERTY_ACCESSOR);
		if (status != 0)
			goto cleanup;
		*done = 1;
		goto cleanup;
	}

	/* A data property: the value and writability given, or those it had. */
	if (found && (current.has & VM_HAS_VALUE) != 0U) {
		value = current.value;
		attributes |= current.attributes & VM_PROPERTY_WRITABLE;
	}

	/* The ones given. */
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		value = descriptor->value;
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U)
		attributes = (attributes & ~VM_PROPERTY_WRITABLE) | (descriptor->attributes & VM_PROPERTY_WRITABLE);

	/* A function's default name given no value and its own attributes stays the default one (V8 keeps its accessor). */
	object = vm_object_of(owner);
	if ((object->flags & VM_OBJECT_DEFAULT_NAME) != 0U && found && (current.has & VM_HAS_VALUE) != 0U &&
	    (descriptor->has & VM_HAS_VALUE) == 0U && attributes == current.attributes &&
	    key == vm_common_key(realm->heap, VM_COMMON_KEY_NAME)) {
		*done = 1;
		goto cleanup;
	}
	status = vm_property_put_own(realm->heap, &owner, key, &value, attributes);
	if (status != 0)
		goto cleanup;
	*done = 1;

cleanup:
	/* The object holds what it was given. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done says whether the property is defined. */
	return 0;
}

/*
 * Tells whether two values are the same value (SameValue: NaN is itself,
 * +0 and -0 differ).
 */
int
vm_same_value(
	vm_value left,
	vm_value right)
{
	double left_number;
	double right_number;
	int left_is_number;
	int right_is_number;
	int left_negative;
	int right_negative;
	int equal;

	/* Numbers: NaN equals NaN, and the signs of zeros count. */
	left_is_number = vm_value_is_number(left);
	right_is_number = vm_value_is_number(right);
	if (left_is_number && right_is_number) {
		left_number = vm_value_as_number(left);
		right_number = vm_value_as_number(right);
		if (left_number != left_number && right_number != right_number)
			return 1;
		if (left_number == 0.0 && right_number == 0.0) {
			left_negative = signbit(left_number) != 0;
			right_negative = signbit(right_number) != 0;
			if (left_negative == right_negative)
				return 1;
			return 0;
		}

		/* Other numbers by value. */
		if (left_number == right_number)
			return 1;
		return 0;
	}

	/* Anything else as ===. */
	equal = vm_strict_equals(left, right);
	if (equal)
		return 1;

	/* Different values. */
	return 0;
}

/*
 * Starts a lazy for-in loop over the boxed value and its prototype chain.
 * Undefined and null produce an empty iterator.  Each next call checks
 * actual descriptors before yielding an enumerable string name once.
 */
int
vm_for_in_start(
	struct vm_realm *realm,
	vm_value value,
	vm_value *iterator)
{
	struct access_for_in *state;
	vm_value object;
	size_t mark;
	int status;

	/* The object is read after the iterator's allocation. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* Nullish loop heads are empty; every other primitive includes its boxed prototype chain. */
	object = VM_VALUE_NULL;
	if (value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
		status = vm_to_object(realm, value, &object);
		if (status != 0)
			goto cleanup;
	}

	/* Publish only a fully initialized private cell; property methods run when next first visits a level. */
	state = vm_heap_alloc(realm->heap, &access_for_in_type, sizeof(*state));
	if (state == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Both key-list slots start empty until the first next call visits a level. */
	state->object = object;
	state->keys = VM_VALUE_EMPTY;
	state->visited = VM_VALUE_EMPTY;
	state->index = 0;
	state->loaded = 0;
	*iterator = vm_value_cell(state);
	status = 0;

cleanup:
	/* The iterator holds the object now. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller owns a lazy for-in iterator. */
	return 0;
}

/*
 * Moves a for-in loop to its next key (as a string), skipping the keys
 * deleted since it started; done when there is none left.
 */
int
vm_for_in_next(
	struct vm_realm *realm,
	vm_value iterator,
	vm_value *key,
	int *done)
{
	struct access_for_in *state;
	struct access_key_list *keys_list;
	struct access_key_list *visited_list;
	struct wb_vector names;
	vm_value *items;
	vm_value candidate;
	vm_key canonical;
	vm_value prototype;
	uint32_t attributes;
	uint32_t count;
	size_t mark;
	int is_cell;
	int is_symbol;
	int listed;
	int found;
	int status;

	/* Only the private iterator kind belongs in the bytecode's iterator register. */
	*done = 1;
	*key = VM_VALUE_UNDEFINED;
	is_cell = vm_value_is_cell(iterator);
	if (!is_cell || vm_value_as_cell(iterator)->type != &access_for_in_type)
		return EINVAL;

	/* The iterator, canonical key, prototype, and temporary names vector stay pinned across calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &iterator);
	vm_pin_local(realm->heap, &canonical);
	vm_pin_local(realm->heap, &prototype);
	wb_vector_init(&names, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &names);

	/* Finish one own-key list before obtaining the next actual prototype. */
	state = access_for_in_cast(iterator);
	while (state->object != VM_VALUE_NULL) {
		/* Collect a fresh prototype level's own keys once and move them into a heap key-list cell. */
		if (!state->loaded) {
			wb_vector_clear(&names);
			state->index = 0;
			status = vm_own_property_keys(realm, vm_object_of(state->object), &names);
			if (status != 0)
				goto cleanup;

			/* Copy non-empty own keys into a moving cell while names stays pinned across allocation. */
			if (names.count > 0) {
				/* Reject key counts that cannot fit in the cell's 32-bit length field. */
				if (names.count > (size_t)UINT32_MAX) {
					status = ENOMEM;
					goto cleanup;
				}

				/* Allocate the key-list cell while names keeps all pending key values rooted. */
				count = (uint32_t)names.count;
				keys_list = access_key_list_alloc(realm->heap, count);
				if (keys_list == NULL) {
					status = ENOMEM;
					goto cleanup;
				}

				/* Populate the new cell, notify the write barrier, clear names, and publish it on state. */
				items = access_key_list_items(keys_list);
				memcpy(items, names.items, (size_t)count * sizeof(vm_value));
				keys_list->count = count;
				vm_write_range(realm->heap, keys_list, items, keys_list->count);
				wb_vector_clear(&names);
				state = access_for_in_cast(iterator);
				vm_write(realm->heap, state, &state->keys, vm_value_cell(keys_list));
			} else {
				state = access_for_in_cast(iterator);
				vm_write(realm->heap, state, &state->keys, VM_VALUE_EMPTY);
			}

			/* Subsequent next calls resume this snapshot rather than invoking OwnPropertyKeys again. */
			state->loaded = 1;
		}

		/* A processed present name shadows prototypes even when its descriptor is not enumerable. */
		while (state->keys != VM_VALUE_EMPTY) {
			/* Stop scanning this level once every snapshotted key has been consumed. */
			keys_list = access_key_list_cast(state->keys);
			if (state->index >= keys_list->count)
				break;

			/* Advance past the next candidate and skip symbol keys before key conversion. */
			candidate = access_key_list_items(keys_list)[state->index];
			state->index++;
			is_symbol = access_is_symbol(candidate);
			if (is_symbol)
				continue;

			/* Canonical property keys compare by value even when a trap returned a fresh non-atom string. */
			status = vm_to_key(realm, candidate, &canonical);
			if (status != 0)
				goto cleanup;

			/* Reload the iterator after key conversion and check whether an earlier level already saw this key. */
			state = access_for_in_cast(iterator);
			listed = 0;
			if (state->visited != VM_VALUE_EMPTY) {
				visited_list = access_key_list_cast(state->visited);
				listed = access_key_list_contains(visited_list, canonical);
			}

			/* Skip keys already recorded on a nearer prototype level. */
			if (listed)
				continue;

			/* Absence does not mark a name visited, so a prototype may still supply that name. */
			status = vm_get_own_attributes(realm, vm_object_of(state->object), canonical, &attributes, &found);
			if (status != 0)
				goto cleanup;

			/* Reload the iterator after descriptor lookup, which may invoke a Proxy trap. */
			state = access_for_in_cast(iterator);
			if (!found)
				continue;

			/* Record the present key in the visited list so prototypes cannot yield it later. */
			status = access_for_in_append_visited(realm->heap, &iterator, canonical);
			if (status != 0)
				goto cleanup;

			/* Reload the iterator after visited growth; non-enumerable keys shadow without yielding. */
			state = access_for_in_cast(iterator);
			if ((attributes & VM_PROPERTY_ENUMERABLE) == 0U)
				continue;

			/* The yielded name is a string, while its canonical key remains owned by the visited list. */
			status = vm_value_to_string(realm, canonical, key);
			if (status != 0)
				goto cleanup;

			/* Report the yielded key to the loop step. */
			*done = 0;
			goto cleanup;
		}

		/* The prototype is the level after this one. */
		status = vm_get_prototype(realm, vm_object_of(state->object), &prototype);
		if (status != 0)
			goto cleanup;

		/* Advance to the successor level and drop the completed key snapshot. */
		state = access_for_in_cast(iterator);
		vm_write(realm->heap, state, &state->object, prototype);
		vm_write(realm->heap, state, &state->keys, VM_VALUE_EMPTY);
		state->index = 0;
		state->loaded = 0;
	}

	/* Reaching null produces the done result without consulting another property method. */
	status = 0;

cleanup:
	/* Release the temporary vector only after unpinning it from the collector. */
	vm_pin_leave(realm->heap, mark);
	wb_vector_release(&names);
	if (status != 0)
		return status;

	/* Succeeded: key/done describe this one iterator step. */
	return 0;
}

/*
 * Converts a language object into a partial property descriptor in observable field order.
 * The descriptor is the caller's variable, whose three values are pinned (vm_pin_descriptor):
 * a field already read is there while later getters or traps run.
 */
int
vm_to_property_descriptor(
	struct vm_realm *realm,
	vm_value value,
	struct vm_descriptor *descriptor)
{
	vm_value field;
	size_t mark;
	int callable;
	int is_object;
	int truth;
	int status;

	/* Every output payload has a value before the first getter runs. */
	memset(descriptor, 0, sizeof(*descriptor));
	descriptor->value = VM_VALUE_UNDEFINED;
	descriptor->getter = VM_VALUE_UNDEFINED;
	descriptor->setter = VM_VALUE_UNDEFINED;

	/* Descriptor sources must be objects, including native Proxy values. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Property description must be an object");
		return status;
	}

	/* The source is read again for each field. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &field);

	/* Convert enumerable before observing any later descriptor field. */
	field = VM_VALUE_FALSE;
	status = access_descriptor_field(realm, &value, VM_COMMON_KEY_ENUMERABLE, VM_HAS_ENUMERABLE, descriptor, &field);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(field);
	if (truth)
		descriptor->attributes |= VM_PROPERTY_ENUMERABLE;

	/* Configurable follows enumerable and precedes the data value. */
	field = VM_VALUE_FALSE;
	status = access_descriptor_field(realm, &value, VM_COMMON_KEY_CONFIGURABLE, VM_HAS_CONFIGURABLE, descriptor, &field);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(field);
	if (truth)
		descriptor->attributes |= VM_PROPERTY_CONFIGURABLE;

	/* The caller's descriptor retains a fresh value through every later getter. */
	status = access_descriptor_field(realm, &value, VM_COMMON_KEY_VALUE, VM_HAS_VALUE, descriptor, &descriptor->value);
	if (status != 0)
		goto cleanup;

	/* Writable is converted before any accessor fields are inspected. */
	field = VM_VALUE_FALSE;
	status = access_descriptor_field(realm, &value, VM_COMMON_KEY_WRITABLE, VM_HAS_WRITABLE, descriptor, &field);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(field);
	if (truth)
		descriptor->attributes |= VM_PROPERTY_WRITABLE;

	/* A bad getter fails immediately, before HasProperty or Get can inspect the setter. */
	status = access_descriptor_field(realm, &value, VM_COMMON_KEY_GET, VM_HAS_GET, descriptor, &descriptor->getter);
	if (status != 0)
		goto cleanup;
	callable = vm_value_is_callable(descriptor->getter);
	if ((descriptor->has & VM_HAS_GET) != 0U &&
	    !callable &&
	    descriptor->getter != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Getter must be a function");
		goto cleanup;
	}

	/* Validate the setter immediately after its own read. */
	status = access_descriptor_field(realm, &value, VM_COMMON_KEY_SET, VM_HAS_SET, descriptor, &descriptor->setter);
	if (status != 0)
		goto cleanup;
	callable = vm_value_is_callable(descriptor->setter);
	if ((descriptor->has & VM_HAS_SET) != 0U &&
	    !callable &&
	    descriptor->setter != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Setter must be a function");
		goto cleanup;
	}

	/* A descriptor is an accessor or a data property, not both. */
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U && (descriptor->has & (VM_HAS_VALUE | VM_HAS_WRITABLE)) != 0U) {
		status = vm_throw_type_error(realm, "A property descriptor holds get and set or value and writable, not some of both");
		goto cleanup;
	}

cleanup:
	/* The caller takes the completed descriptor after its getter sequence. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the descriptor. */
	return 0;
}

/*
 * Makes an ordinary object containing exactly the present property-descriptor fields.
 * A missing descriptor is represented by undefined rather than an allocated object.
 * The descriptor is the caller's variable, whose three values are pinned (vm_pin_descriptor).
 */
int
vm_from_property_descriptor(
	struct vm_realm *realm,
	const struct vm_descriptor *descriptor,
	vm_value *result)
{
	vm_value made;
	vm_value flag;
	size_t mark;
	int truth;
	int status;

	/* Undefined has no fields to expose. */
	*result = VM_VALUE_UNDEFINED;
	if (descriptor == NULL)
		return 0;

	/* The operation's realm supplies the new object's ordinary prototype; the object is nobody else's until it is whole. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	status = vm_object_new(realm->heap, realm->object_prototype, &made);
	if (status != 0)
		goto cleanup;

	/* A present value retains its identity rather than being cloned. */
	if ((descriptor->has & VM_HAS_VALUE) != 0U) {
		status = access_descriptor_put(realm, &made, VM_COMMON_KEY_VALUE, &descriptor->value);
		if (status != 0)
			goto cleanup;
	}

	/* Writable is omitted unless the input descriptor actually supplied that field. */
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U) {
		truth = 0;
		if ((descriptor->attributes & VM_PROPERTY_WRITABLE) != 0U)
			truth = 1;
		flag = vm_value_boolean(truth);
		status = access_descriptor_put(realm, &made, VM_COMMON_KEY_WRITABLE, &flag);
		if (status != 0)
			goto cleanup;
	}

	/* Accessor slots remain ordinary data fields on the representation object. */
	if ((descriptor->has & VM_HAS_GET) != 0U) {
		status = access_descriptor_put(realm, &made, VM_COMMON_KEY_GET, &descriptor->getter);
		if (status != 0)
			goto cleanup;
	}

	/* Setter presence is independent of the getter field. */
	if ((descriptor->has & VM_HAS_SET) != 0U) {
		status = access_descriptor_put(realm, &made, VM_COMMON_KEY_SET, &descriptor->setter);
		if (status != 0)
			goto cleanup;
	}

	/* Enumerable presence is independent of its Boolean value. */
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U) {
		truth = 0;
		if ((descriptor->attributes & VM_PROPERTY_ENUMERABLE) != 0U)
			truth = 1;
		flag = vm_value_boolean(truth);
		status = access_descriptor_put(realm, &made, VM_COMMON_KEY_ENUMERABLE, &flag);
		if (status != 0)
			goto cleanup;
	}

	/* Configurable is likewise emitted only when present, in the standard final position. */
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U) {
		truth = 0;
		if ((descriptor->attributes & VM_PROPERTY_CONFIGURABLE) != 0U)
			truth = 1;
		flag = vm_value_boolean(truth);
		status = access_descriptor_put(realm, &made, VM_COMMON_KEY_CONFIGURABLE, &flag);
		if (status != 0)
			goto cleanup;
	}

	/* Publish the complete representation after all of its ordinary fields succeed. */
	*result = made;

cleanup:
	/* The representation is the caller's now. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the exact partial descriptor is represented by ordinary data properties. */
	return 0;
}

/*
 * Completes a valid partial descriptor with explicit defaults for its property kind.
 * The operation runs no script and performs no allocation.
 */
void
vm_complete_property_descriptor(
	struct vm_descriptor *descriptor)
{
	int accessor;

	/* Presence of either accessor slot chooses accessor completion; generic descriptors become data descriptors. */
	accessor = 0;
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
		accessor = 1;
	if (accessor) {
		/* Missing accessor slots become explicit undefined payloads. */
		if ((descriptor->has & VM_HAS_GET) == 0U) {
			descriptor->getter = VM_VALUE_UNDEFINED;
			descriptor->has |= VM_HAS_GET;
		}

		/* Completion makes an omitted setter an explicit undefined slot. */
		if ((descriptor->has & VM_HAS_SET) == 0U) {
			descriptor->setter = VM_VALUE_UNDEFINED;
			descriptor->has |= VM_HAS_SET;
		}
	} else {
		/* Data completion supplies an undefined value and a false writable flag when omitted. */
		if ((descriptor->has & VM_HAS_VALUE) == 0U) {
			descriptor->value = VM_VALUE_UNDEFINED;
			descriptor->has |= VM_HAS_VALUE;
		}

		/* A missing writable field becomes present with its false default. */
		if ((descriptor->has & VM_HAS_WRITABLE) == 0U) {
			descriptor->attributes &= ~VM_PROPERTY_WRITABLE;
			descriptor->has |= VM_HAS_WRITABLE;
		}
	}

	/* Omitted enumerable and configurable fields become present false attributes. */
	if ((descriptor->has & VM_HAS_ENUMERABLE) == 0U) {
		descriptor->attributes &= ~VM_PROPERTY_ENUMERABLE;
		descriptor->has |= VM_HAS_ENUMERABLE;
	}

	/* Configurable likewise becomes explicitly false when absent. */
	if ((descriptor->has & VM_HAS_CONFIGURABLE) == 0U) {
		descriptor->attributes &= ~VM_PROPERTY_CONFIGURABLE;
		descriptor->has |= VM_HAS_CONFIGURABLE;
	}

	/* Succeeded: the descriptor has every field required by its property kind. */
	return;
}

/* Marks every initialized key held by a for-in key-list cell. */
static void
access_key_list_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct access_key_list *list;

	/* Only populated slots hold live values; unused capacity stays empty. */
	list = (struct access_key_list *)cell;
	vm_visit_values(visitor, access_key_list_items(list), list->count);
}

/* Allocates an empty for-in key-list cell with room for capacity values. */
static struct access_key_list *
access_key_list_alloc(
	struct vm_heap *heap,
	uint32_t capacity)
{
	struct access_key_list *list;
	size_t max_capacity;
	size_t bytes;

	/* Reject a capacity whose complete byte size would overflow size_t. */
	max_capacity = (SIZE_MAX - sizeof(*list)) / sizeof(vm_value);
	if ((size_t)capacity > max_capacity)
		return NULL;

	/* Allocate the header together with its trailing value array. */
	bytes = sizeof(*list) + (size_t)capacity * sizeof(vm_value);
	list = vm_heap_alloc(heap, &access_key_list_type, bytes);
	if (list == NULL)
		return NULL;

	/* Record the capacity with no populated entries yet. */
	list->count = 0;
	list->capacity = capacity;

	/* Succeeded: the caller owns an empty key-list cell. */
	return list;
}

/* Tells whether a canonical key is already present in a key-list cell. */
static int
access_key_list_contains(
	struct access_key_list *list,
	vm_key key)
{
	vm_value *items;
	uint32_t index;

	/* Keys are indices, atoms, or symbols, which compare by value. */
	items = access_key_list_items(list);
	for (index = 0; index < list->count; index++) {
		if (items[index] == key)
			return 1;
	}

	/* The key was not found among the recorded entries. */
	return 0;
}

/* Appends a canonical key to a for-in iterator's visited key-list cell, growing it when full. */
static int
access_for_in_append_visited(
	struct vm_heap *heap,
	const vm_value *iterator,
	vm_key key)
{
	struct access_for_in *state;
	struct access_key_list *visited;
	struct access_key_list *grown;
	vm_value *items;
	vm_value *old_items;
	uint32_t capacity;
	uint32_t new_capacity;
	uint32_t count;

	/* Append directly in place when the current visited list still has free capacity. */
	state = access_for_in_cast(*iterator);
	capacity = 0;
	if (state->visited != VM_VALUE_EMPTY) {
		visited = access_key_list_cast(state->visited);
		capacity = visited->capacity;

		/* Store the new key without reallocating while unused slots remain. */
		if (visited->count < capacity) {
			items = access_key_list_items(visited);
			vm_write(heap, visited, &items[visited->count], key);
			visited->count++;

			/* Succeeded: the key fits in the existing visited list. */
			return 0;
		}
	}

	/* Double the visited capacity from an initial size of 8 while guarding against overflow. */
	if (capacity == 0U) {
		new_capacity = 8U;
	} else if (capacity > UINT32_MAX / 2U) {
		return ENOMEM;
	} else {
		new_capacity = capacity * 2U;
	}

	/* Allocate the larger list; both the iterator and its old visited list may move. */
	grown = access_key_list_alloc(heap, new_capacity);
	if (grown == NULL)
		return ENOMEM;

	/* Reload the iterator and copy any prior visited keys into the replacement cell. */
	items = access_key_list_items(grown);
	state = access_for_in_cast(*iterator);
	count = 0;
	if (state->visited != VM_VALUE_EMPTY) {
		visited = access_key_list_cast(state->visited);
		old_items = access_key_list_items(visited);
		count = visited->count;

		/* Copy existing visited entries into the prefix of the grown cell. */
		if (count > 0U)
			memcpy(items, old_items, (size_t)count * sizeof(vm_value));
	}

	/* Append the new key, notify the write barrier for all entries, and publish the list. */
	items[count] = key;
	grown->count = count + 1U;
	vm_write_range(heap, grown, items, grown->count);
	vm_write(heap, state, &state->visited, vm_value_cell(grown));

	/* Succeeded: the canonical key is recorded in the grown visited list. */
	return 0;
}

/* Marks what a for-in state holds: its object, remaining keys, and visited names. */
static void
access_for_in_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct access_for_in *state;

	/* Visit the current prototype level together with both moving key-list cells. */
	state = (struct access_for_in *)cell;
	vm_visit_value(visitor, &state->object);
	vm_visit_value(visitor, &state->keys);
	vm_visit_value(visitor, &state->visited);
}

/* Reads a string's own property: its length, or a character by index; found says whether it has the key, and only then is there a result. */
static int
access_string_property(
	struct vm_realm *realm,
	vm_value string,
	vm_key key,
	vm_value *result,
	int *found)
{
	const struct vm_text *text;
	vm_key length_key;
	uint32_t index;
	uint16_t unit;
	int is_index;
	int error;

	/* The length (the heap's common key). */
	*found = 0;
	text = vm_text_of(string);
	length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);
	if (key == length_key) {
		*result = vm_value_int32((int32_t)vm_text_length(text));
		*found = 1;
		return 0;
	}

	/* A character is a one-unit string. */
	is_index = vm_value_is_array_index(key, &index);
	if (is_index && index < vm_text_length(text)) {
		unit = vm_text_at(text, index);
		error = vm_string_new_unit(realm->heap, unit, result);
		if (error != 0)
			return error;
		*found = 1;
	}

	/* Succeeded: the property, or nothing. */
	return 0;
}

/* Refuses an assignment or a deletion: nothing in sloppy code, a TypeError in strict code. */
static int
access_refuse(
	struct vm_realm *realm,
	int strict,
	const char *message)
{
	int status;

	/* Sloppy code ignores it. */
	if (!strict)
		return 0;

	/* Strict code throws. */
	status = vm_throw_type_error(realm, message);
	return status;
}

/*
 * The refusal of an assignment to an object's property: a TypeError in strict
 * code, which says, as V8 does, when the property is an accessor without a
 * setter; nothing of the script's is run.
 */
static int
access_refuse_write(
	struct vm_realm *realm,
	int strict,
	const vm_value *base,
	vm_key key)
{
	const struct vm_accessor *accessor;
	struct vm_property property;
	struct vm_object *holder;
	struct wb_buffer text;
	vm_value owner;
	vm_value constructor;
	const struct vm_cell *cell;
	unsigned depth;
	size_t mark;
	int getter_only;
	int is_cell;
	int named;
	int found;
	int status;

	/* Sloppy code ignores it. */
	if (!strict)
		return 0;

	/* Keeps in a slot the object looked at, for a lookup may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &owner);

	/* The nearest object of the chain that has the key decides; a proxy's answer is not asked. */
	getter_only = 0;
	owner = vm_value_cell(vm_object_of(*base));
	for (depth = 0; depth < 64U; depth++) {
		if (vm_object_of(owner)->kind == VM_KIND_PROXY)
			break;
		found = vm_property_find_own(&owner, key, &property);
		if (found < 0)
			return vm_pin_return(realm->heap, mark, -found);
		if (found > 0) {
			if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
				accessor = (const struct vm_accessor *)vm_value_as_cell(*property.value);
				getter_only = accessor->setter == VM_VALUE_UNDEFINED;
			}
			break;
		}
		holder = vm_object_prototype(vm_object_of(owner));
		if (holder == NULL)
			break;
		owner = vm_value_cell(holder);
	}

	/* Any other refusal is of a property that takes no value. */
	if (!getter_only) {
		status = vm_throw_type_error(realm, "Cannot assign to read only property");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* "Cannot set property NAME of #<CONSTRUCTOR> which has only a getter". */
	wb_buffer_init(&text);
	named = 0;
	status = wb_buffer_append_string(&text, "Cannot set property ");
	if (status == 0)
		status = access_key_name(realm, key, &text, &named);
	if (status == 0)
		status = wb_buffer_append_string(&text, " of ");

	/* A function is named by its source; another object by its constructor, or as a plain object. */
	named = 0;
	holder = vm_object_of(*base);
	if (status == 0 && holder->cell.type == &vm_function_type) {
		status = access_key_name(realm, *base, &text, &named);
	} else if (status == 0) {
		constructor = access_data_property(holder, vm_common_key(realm->heap, VM_COMMON_KEY_CONSTRUCTOR));
		is_cell = vm_value_is_cell(constructor);
		if (is_cell) {
			cell = vm_value_as_cell(constructor);
			if (cell->type == &vm_function_type)
				status = access_constructor_name(realm, vm_function_of(constructor), &text, &named);
		}
	}
	if (status == 0 && !named)
		status = wb_buffer_append_string(&text, "#<Object>");
	if (status == 0)
		status = wb_buffer_append_string(&text, " which has only a getter");
	if (status == 0)
		status = vm_throw_type_error(realm, wb_buffer_string(&text));
	wb_buffer_release(&text);
	return vm_pin_return(realm->heap, mark, status);
}

/* Evaluates instanceof on two operands in slots. */
static int
access_instanceof(
	struct vm_realm *realm,
	const vm_value *value,
	const vm_value *constructor,
	vm_value *result)
{
	vm_value method;
	vm_value answer;
	vm_value builtin;
	size_t mark;
	int ordinary;
	int truth;
	int callable;
	int is_object;
	int status;

	/* The method and its answer come from the script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &answer);

	/* An object's Symbol.hasInstance answers for it, unless it is Function.prototype's own. */
	is_object = vm_value_is_object(*constructor);
	if (is_object) {
		status = vm_method_get(realm, constructor, vm_symbol_key(realm, VM_SYMBOL_HAS_INSTANCE), &method);
		if (status != 0)
			goto cleanup;
		ordinary = 0;
		if (realm->intrinsics[VM_INTRINSIC_HAS_INSTANCE] != NULL) {
			builtin = vm_value_cell(realm->intrinsics[VM_INTRINSIC_HAS_INSTANCE]);
			ordinary = vm_same_object(method, builtin);
		}

		/* A method of its own is called, its answer made a boolean. */
		if (method != VM_VALUE_UNDEFINED &&
		    !ordinary) {
			status = vm_function_call(realm, &method, constructor, value, 1, &answer);
			if (status != 0)
				goto cleanup;
			truth = vm_to_boolean(answer);
			*result = vm_value_boolean(truth);
			goto cleanup;
		}
	}

	/* Otherwise only a callable right side answers instanceof. */
	callable = vm_value_is_callable(*constructor);
	if (!callable) {
		status = vm_throw_type_error(realm, "The right side of 'instanceof' is not callable");
		goto cleanup;
	}

	/* The prototype chain answers. */
	status = vm_ordinary_has_instance(realm, *constructor, *value, result);

cleanup:
	/* Neither the method nor its answer is of use any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the answer is stored. */
	return 0;
}

/* Tells whether a key is among the first count keys of a list. */
static int
access_key_listed(
	const struct wb_vector *keys,
	size_t count,
	vm_key key)
{
	vm_value listed;
	size_t index;

	/* Keys are indices, atoms or symbols, which compare by value. */
	for (index = 0; index < count; index++) {
		listed = *(vm_value *)wb_vector_at(keys, index);
		if (listed == key)
			return 1;
	}

	/* Not listed. */
	return 0;
}

/* Tells whether a key is a symbol. */
static int
access_is_symbol(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* Only cells are symbols. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* A symbol cell. */
	cell = vm_value_as_cell(value);
	if (cell->type == &vm_symbol_type)
		return 1;

	/* Another cell. */
	return 0;
}

/* Finds the prototype a primitive's properties come from (NULL for undefined and null, and before the built-ins). */
static struct vm_object *
access_primitive_prototype(
	struct vm_realm *realm,
	vm_value value)
{
	int is_boolean;
	int is_number;
	int is_string;
	int is_symbol;

	/* A boolean. */
	is_boolean = vm_value_is_boolean(value);
	if (is_boolean)
		return access_intrinsic(realm, VM_INTRINSIC_BOOLEAN_PROTOTYPE);

	/* A number. */
	is_number = vm_value_is_number(value);
	if (is_number)
		return access_intrinsic(realm, VM_INTRINSIC_NUMBER_PROTOTYPE);

	/* A string. */
	is_string = vm_value_is_string(value);
	if (is_string)
		return access_intrinsic(realm, VM_INTRINSIC_STRING_PROTOTYPE);

	/* A BigInt. */
	if (vm_value_as_bigint(value) != NULL)
		return access_intrinsic(realm, VM_INTRINSIC_BIGINT_PROTOTYPE);

	/* A symbol. */
	is_symbol = access_is_symbol(value);
	if (is_symbol)
		return access_intrinsic(realm, VM_INTRINSIC_SYMBOL_PROTOTYPE);

	/* undefined, null. */
	return NULL;
}

/* Assigns a property of a primitive: a setter on its prototype's chain is called with it; anything else is refused. */
static int
access_set_primitive(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *value,
	int strict)
{
	struct vm_property property;
	vm_value prototype;
	vm_value callee;
	vm_value ignored;
	size_t mark;
	int found;
	int status;

	/* The prototype and its setter are the script's to change while the setter runs. */
	mark = vm_pin_enter(realm->heap);
	prototype = vm_value_cell(access_primitive_prototype(realm, *base));
	vm_pin_argument(realm->heap, &prototype);
	vm_pin_local(realm->heap, &callee);
	vm_pin_local(realm->heap, &ignored);

	/* A setter on the prototype's chain (a realm without built-ins has no prototype, where nothing is found). */
	found = vm_property_find(&prototype, key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		goto cleanup;
	}

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found && (property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		callee = vm_accessor_of(*property.value)->setter;
		if (callee != VM_VALUE_UNDEFINED) {
			status = vm_function_call(realm, &callee, base, value, 1, &ignored);
			goto cleanup;
		}
	}

	/* Anything else: the primitive takes no property. */
	status = access_refuse(realm, strict, "Cannot create property on primitive value");

cleanup:
	/* What the setter returned is of no use. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the setter ran, or sloppy code ignores the refusal. */
	return 0;
}

/* Gives a String wrapper its characters (enumerable, read-only) and its length (read-only). */
static int
access_wrap_string(
	struct vm_realm *realm,
	const vm_value *wrapper,
	vm_value string)
{
	vm_value character;
	vm_value length;
	vm_key key;
	uint32_t index;
	uint16_t unit;
	size_t mark;
	int status;

	/* The string is read again for each character. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &string);
	vm_pin_local(realm->heap, &character);

	/* Each character as an index property. */
	for (index = 0; index < vm_text_length(vm_text_of(string)); index++) {
		unit = vm_text_at(vm_text_of(string), index);
		status = vm_string_new_unit(realm->heap, unit, &character);
		if (status != 0)
			goto cleanup;
		status = vm_property_put_own(realm->heap, wrapper, vm_value_int32((int32_t)index), &character, VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			goto cleanup;
	}

	/* The length. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}
	length = vm_value_int32((int32_t)vm_text_length(vm_text_of(string)));
	status = vm_property_put_own(realm->heap, wrapper, key, &length, 0);

cleanup:
	/* The wrapper holds its characters now. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the wrapper has the string's properties. */
	return 0;
}

/* Tells whether a descriptor may be applied over what an object has (ValidateAndApplyPropertyDescriptor's refusals). */
static int
access_descriptor_allowed(
	const struct vm_object *object,
	int found,
	const struct vm_descriptor *current,
	const struct vm_descriptor *descriptor)
{
	int extensible;
	int allowed;

	/* Ordinary validation reads extensibility at the original immediate call site. */
	extensible = 1;
	if ((object->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
		extensible = 0;
	allowed = access_descriptor_compatible(extensible, found, current, descriptor);

	/* Succeeded: the pure compatibility rule supplies the unchanged ordinary decision. */
	return allowed;
}

/* Tests compatibility against a complete target descriptor and an explicit extensibility snapshot. */
static int
access_descriptor_compatible(
	int extensible,
	int found,
	const struct vm_descriptor *current,
	const struct vm_descriptor *descriptor)
{
	int is_accessor;
	int was_accessor;
	int generic;
	int same;

	/* A new property needs an object that takes new ones. */
	if (!found) {
		if (!extensible)
			return 0;
		return 1;
	}

	/* A configurable property may become anything. */
	if ((current->attributes & VM_PROPERTY_CONFIGURABLE) != 0U)
		return 1;

	/* A property that is not configurable stays so and keeps its enumerability. */
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U && (descriptor->attributes & VM_PROPERTY_CONFIGURABLE) != 0U)
		return 0;
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U &&
	    (descriptor->attributes & VM_PROPERTY_ENUMERABLE) != (current->attributes & VM_PROPERTY_ENUMERABLE))
		return 0;

	/* It keeps its kind. */
	is_accessor = 0;
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U)
		is_accessor = 1;
	generic = 0;
	if ((descriptor->has & (VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_GET | VM_HAS_SET)) == 0U)
		generic = 1;
	was_accessor = 0;
	if ((current->has & VM_HAS_GET) != 0U)
		was_accessor = 1;
	if (!generic && is_accessor != was_accessor)
		return 0;

	/* An accessor keeps its getter and setter. */
	if (was_accessor) {
		if ((descriptor->has & VM_HAS_GET) != 0U) {
			same = vm_same_value(descriptor->getter, current->getter);
			if (!same)
				return 0;
		}

		/* The setter too. */
		if ((descriptor->has & VM_HAS_SET) != 0U) {
			same = vm_same_value(descriptor->setter, current->setter);
			if (!same)
				return 0;
		}

		/* It keeps them. */
		return 1;
	}

	/* A read-only data property stays read-only with its value. */
	if ((current->attributes & VM_PROPERTY_WRITABLE) == 0U) {
		if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) != 0U)
			return 0;
		if ((descriptor->has & VM_HAS_VALUE) != 0U) {
			same = vm_same_value(descriptor->value, current->value);
			if (!same)
				return 0;
		}
	}

	/* Allowed. */
	return 1;
}

/* Defines an array's length (ArraySetLength): a valid length, the elements past it removed, and its writability. */
static int
access_define_length(
	struct vm_realm *realm,
	const vm_value *array,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_descriptor rest;
	struct vm_descriptor current;
	struct vm_object *target;
	vm_value stored;
	vm_key length_key;
	double number;
	uint32_t length;
	size_t mark;
	int refused;
	int found;
	int allowed;
	int status;

	/* The new length, when given: a whole number in uint32's range. */
	*done = 0;
	length = vm_object_of(*array)->length;
	if ((descriptor->has & VM_HAS_VALUE) != 0U) {
		status = vm_to_uint32(realm, descriptor->value, &length);
		if (status != 0)
			return status;
		status = vm_to_number(realm, descriptor->value, &number);
		if (status != 0)
			return status;
		if ((double)length != number) {
			status = vm_throw_range_error(realm, "Invalid array length");
			return status;
		}
	}

	/* Conversion may change the array or make its length read-only; inspect the actual post-conversion descriptor. */
	length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);
	memset(&current, 0, sizeof(current));
	mark = vm_pin_enter(realm->heap);
	vm_pin_descriptor(realm->heap, &current);
	found = vm_property_own_descriptor(array, length_key, &current);
	vm_pin_leave(realm->heap, mark);
	if (found < 0)
		return vm_lookup_status(found);
	if (!found)
		return EINVAL;

	/* What is asked for, the value as the number it is. */
	rest = *descriptor;
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		rest.value = vm_value_number((double)length);

	/* The change must be allowed as for any property, and a read-only length cannot change. */
	target = vm_object_of(*array);
	allowed = access_descriptor_allowed(target, 1, &current, &rest);
	if (!allowed)
		return 0;
	if ((current.attributes & VM_PROPERTY_WRITABLE) == 0U && length != target->length)
		return 0;

	/* A partial shrink preserves higher deletions and reports Boolean refusal after applying requested writability. */
	refused = 0;
	if (length != target->length) {
		status = vm_array_set_length(realm->heap, target, length);
		if (status == EPERM)
			refused = 1;
		else if (status != 0)
			return status;
	}

	/* A length made read-only stays so. */
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U) {
		length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);
		stored = vm_value_number((double)vm_object_of(*array)->length);
		status = vm_property_put_own(realm->heap, array, length_key, &stored, 0);
		if (status != 0)
			return status;
	}

	/* A fixed element prevented the complete shrink even though requested read-only metadata was applied. */
	if (refused)
		return 0;

	/* Succeeded: the length is defined. */
	*done = 1;
	return 0;
}

/* Reports the attributes of an array's length property. */
static void
access_get_length_attributes(
	struct vm_object *array,
	vm_key length_key,
	uint32_t *attributes)
{
	struct vm_property property;
	int found;

	/* The property (an array always has it). */
	*attributes = VM_PROPERTY_WRITABLE;
	found = vm_object_get_own_ordinary(array, length_key, &property);
	if (found)
		*attributes = property.attributes;
}

/*
 * Throws the TypeError of reading (write 0) or writing a property of
 * undefined or null, naming the key as V8 does when it can be named without
 * running anything: a primitive key as a string, a symbol as Symbol(its
 * description), a function as its source text, an error (or an object
 * whose toString is Error.prototype.toString) as Error.prototype.toString
 * joins its name and message, an object whose toString is
 * Object.prototype.toString as #<the name of its constructor>, and a proxy
 * as its target; any other object is not named.  Reading Symbol.iterator
 * is V8's error of a value that is not iterable.
 */
int
vm_throw_nullish_access(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	int write)
{
	struct wb_buffer text;
	const char *what;
	const char *verb;
	const char *gerund;
	vm_value iterator_key;
	int named;
	int status;

	/* What is accessed, and how. */
	what = "undefined";
	if (base == VM_VALUE_NULL)
		what = "null";
	verb = "read";
	gerund = "reading";
	if (write) {
		verb = "set";
		gerund = "setting";
	}

	/* Reading Symbol.iterator: V8's words of a value that is not iterable (its type and the value). */
	iterator_key = vm_symbol_key(realm, VM_SYMBOL_ITERATOR);
	if (!write && key == iterator_key) {
		what = "undefined";
		if (base == VM_VALUE_NULL)
			what = "object null";
		wb_buffer_init(&text);
		status = wb_buffer_printf(&text, "%s is not iterable (cannot read property Symbol(Symbol.iterator))", what);
		if (status == 0)
			status = vm_throw_type_error(realm, wb_buffer_string(&text));
		wb_buffer_release(&text);
		return status;
	}

	/* The words, with the key when it has a name. */
	wb_buffer_init(&text);
	named = 0;
	status = wb_buffer_printf(&text, "Cannot %s properties of %s (%s '", verb, what, gerund);
	if (status == 0)
		status = access_key_name(realm, key, &text, &named);
	if (status == 0 && named)
		status = wb_buffer_append_string(&text, "')");

	/* Without a name (or the memory for one), the words alone. */
	if (status != 0 || !named) {
		wb_buffer_clear(&text);
		status = wb_buffer_printf(&text, "Cannot %s properties of %s", verb, what);
		if (status != 0) {
			wb_buffer_release(&text);
			return status;
		}
	}
	status = vm_throw_type_error(realm, wb_buffer_string(&text));
	wb_buffer_release(&text);
	return status;
}

/*
 * Appends the name a key is shown with in the error of an access to
 * undefined or null (vm_throw_nullish_access), and sets *named, when it has
 * one; nothing is run.  Returns 0 or ENOMEM.
 */
static int
access_key_name(
	struct vm_realm *realm,
	vm_value key,
	struct wb_buffer *name,
	int *named)
{
	const struct vm_symbol *symbol;
	struct vm_object *object;
	struct vm_function *constructor;
	struct vm_cell *constructor_cell;
	const struct vm_cell *cell;
	vm_value to_string;
	vm_value error_to_string;
	vm_value value;
	unsigned depth;
	int error_like;
	int is_string;
	int is_int32;
	int is_cell;
	int is_object;
	int status;

	/* A string, and a number in a register. */
	*named = 0;
	is_string = vm_value_is_string(key);
	if (is_string) {
		status = vm_text_to_utf8(vm_text_of(key), name);
		*named = 1;
		return status;
	}
	is_int32 = vm_value_is_int32(key);
	if (is_int32) {
		status = wb_buffer_printf(name, "%d", (int)vm_value_as_int32(key));
		*named = 1;
		return status;
	}

	/* A symbol: Symbol(its description). */
	is_cell = vm_value_is_cell(key);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(key);
	if (cell->type == &vm_symbol_type) {
		symbol = (const struct vm_symbol *)cell;
		status = wb_buffer_append_string(name, "Symbol(");
		is_string = vm_value_is_string(symbol->description);
		if (status == 0 && is_string)
			status = vm_text_to_utf8(vm_text_of(symbol->description), name);
		if (status == 0)
			status = wb_buffer_append_string(name, ")");
		*named = 1;
		return status;
	}
	is_object = vm_value_is_object(key);
	if (!is_object)
		return 0;
	object = vm_object_of(key);

	/* A proxy is named as its target, through any proxies (a revoked one's target is null). */
	depth = 0;
	while (object->kind == VM_KIND_PROXY && depth < 64U) {
		value = ((const struct vm_proxy *)object)->target;
		is_object = vm_value_is_object(value);
		if (!is_object) {
			status = wb_buffer_append_string(name, "null");
			*named = 1;
			return status;
		}
		object = vm_object_of(value);
		depth++;
	}
	if (object->kind == VM_KIND_PROXY)
		return 0;

	/* A function: its source text, or the form of native code. */
	if (object->cell.type == &vm_function_type) {
		status = access_function_text(realm, (struct vm_function *)object, name);
		*named = 1;
		return status;
	}

	/* An error, or an object whose toString is Error.prototype.toString: the name and the message it has. */
	to_string = access_data_property(object, vm_common_key(realm->heap, VM_COMMON_KEY_TO_STRING));
	error_like = 0;
	if (object->kind == VM_KIND_ERROR) {
		error_like = 1;
	} else if (realm->intrinsics[VM_INTRINSIC_ERROR_TO_STRING] != NULL) {
		error_to_string = vm_value_cell(realm->intrinsics[VM_INTRINSIC_ERROR_TO_STRING]);
		error_like = vm_same_object(to_string, error_to_string);
	}
	if (error_like) {
		status = access_error_name(realm, object, name);
		*named = 1;
		return status;
	}

	/* Another object only when its toString is Object.prototype.toString. */
	if (realm->intrinsics[VM_INTRINSIC_OBJECT_TO_STRING] == NULL)
		return 0;
	if (!vm_same_object(to_string, vm_value_cell(realm->intrinsics[VM_INTRINSIC_OBJECT_TO_STRING])))
		return 0;

	/* Its constructor must be a function with a name: #<that name>. */
	value = access_data_property(object, vm_common_key(realm->heap, VM_COMMON_KEY_CONSTRUCTOR));
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;
	constructor_cell = vm_value_as_cell(value);
	if (constructor_cell->type != &vm_function_type)
		return 0;
	constructor = vm_function_of(value);
	status = access_constructor_name(realm, constructor, name, named);
	return status;
}

/*
 * Appends #<the name of a constructor> as V8 names it: the name its code
 * has (not its name property, nor a name inferred from an assignment), a
 * native function's name property, and "bound " for each bound function
 * before its target's; sets *named when there is a name.  Returns 0 or
 * ENOMEM.
 */
static int
access_constructor_name(
	struct vm_realm *realm,
	struct vm_function *constructor,
	struct wb_buffer *name,
	int *named)
{
	struct vm_function *target;
	struct vm_function *next;
	const struct vm_cell *cell;
	vm_value own;
	unsigned bound;
	unsigned index;
	int is_cell;
	int status;

	/* The bound functions, down to their target (a target that is no function has no name). */
	bound = 0;
	target = constructor;
	while (target != NULL && target->bound_target != VM_VALUE_UNDEFINED && bound < 64U) {
		next = NULL;
		is_cell = vm_value_is_cell(target->bound_target);
		if (is_cell) {
			cell = vm_value_as_cell(target->bound_target);
			if (cell->type == &vm_function_type)
				next = vm_function_of(target->bound_target);
		}
		target = next;
		bound++;
	}

	/* The target's name: its code's, or a native function's property. */
	own = VM_VALUE_EMPTY;
	if (target != NULL && target->bound_target == VM_VALUE_UNDEFINED) {
		if (target->code != NULL)
			own = vm_value_cell(target->code->name);
		else
			own = vm_function_debug_value(realm->heap, target);
	}
	if (bound == 0U && (own == VM_VALUE_EMPTY || vm_text_length(vm_text_of(own)) == 0U))
		return 0;

	/* #<, each bound, the name and >. */
	status = wb_buffer_append_string(name, "#<");
	for (index = 0; status == 0 && index < bound; index++)
		status = wb_buffer_append_string(name, "bound ");
	if (status == 0 && own != VM_VALUE_EMPTY)
		status = vm_text_to_utf8(vm_text_of(own), name);
	if (status == 0)
		status = wb_buffer_append_string(name, ">");
	*named = 1;
	return status;
}

/*
 * Appends an error's name and message as Error.prototype.toString joins
 * them, from the data properties it has or inherits (one that is no string
 * counts as empty; either alone when the other is empty), as V8 names an
 * error without running anything.  Returns 0 or ENOMEM.
 */
static int
access_error_name(
	struct vm_realm *realm,
	struct vm_object *error_object,
	struct wb_buffer *name)
{
	const struct vm_text *error_name;
	const struct vm_text *message;
	vm_value value;
	int is_string;
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	error_object = vm_object_now(error_object);

	/* The name, when it is a string. */
	error_name = NULL;
	value = access_data_property(error_object, vm_common_key(realm->heap, VM_COMMON_KEY_NAME));
	is_string = vm_value_is_string(value);
	if (is_string)
		error_name = vm_text_of(value);

	/* The message, when it is a string. */
	message = NULL;
	value = access_data_property(error_object, vm_key_from_ascii(realm->heap, "message"));
	is_string = vm_value_is_string(value);
	if (is_string)
		message = vm_text_of(value);

	/* Both with ": " between them, or the one that is not empty. */
	status = 0;
	if (error_name != NULL && vm_text_length(error_name) != 0U) {
		status = vm_text_to_utf8(error_name, name);
		if (status == 0 && message != NULL && vm_text_length(message) != 0U)
			status = wb_buffer_append_string(name, ": ");
	}
	if (status == 0 && message != NULL)
		status = vm_text_to_utf8(message, name);
	return status;
}

/*
 * Appends the text a function is shown with as a key (V8's: what
 * Function.prototype.toString gives, without running anything): a script
 * function's source text, its middle left out when it is longer than 128
 * units; a bound function's and a native function's form of native code.
 * Returns 0 or ENOMEM.
 */
static int
access_function_text(
	struct vm_realm *realm,
	struct vm_function *function,
	struct wb_buffer *name)
{
	const struct vm_code *code;
	vm_value value;
	uint32_t start;
	uint32_t end;
	int is_string;
	int status;

	/* A script function (a class too): its source text, the first 111 and the last 2 units of a long one. */
	code = function->code;
	if (code != NULL && code->source != NULL && code->source_end >= code->source_start) {
		start = code->source_start;
		end = code->source_end;
		if (end - start <= 128U) {
			status = access_append_units(code->source, start, end, name);
			return status;
		}
		status = access_append_units(code->source, start, start + 111U, name);
		if (status == 0)
			status = wb_buffer_append_string(name, "...<omitted>...");
		if (status == 0)
			status = access_append_units(code->source, end - 2U, end, name);
		return status;
	}

	/* A bound function. */
	if (function->bound_target != VM_VALUE_UNDEFINED) {
		status = wb_buffer_append_string(name, "function () { [native code] }");
		return status;
	}

	/* A native function, with the name it has when that is a string. */
	status = wb_buffer_append_string(name, "function ");
	value = access_data_property(&function->object, vm_common_key(realm->heap, VM_COMMON_KEY_NAME));
	is_string = vm_value_is_string(value);
	if (status == 0 && is_string)
		status = vm_text_to_utf8(vm_text_of(value), name);
	if (status == 0)
		status = wb_buffer_append_string(name, "() { [native code] }");
	return status;
}

/* Appends the units [first, end) of a string as UTF-8 (a surrogate pair cut in half is one replacement character). Returns 0 or ENOMEM. */
static int
access_append_units(
	const struct vm_string *string,
	uint32_t first,
	uint32_t end,
	struct wb_buffer *name)
{
	const unsigned char *narrow;
	uint32_t index;
	int status;

	/* A wide string's UTF-16. */
	if ((string->flags & VM_STRING_WIDE) != 0U) {
		status = wb_units_to_utf8(vm_string_units(string) + first, (size_t)(end - first), name);
		return status;
	}

	/* A narrow string's Latin-1, a character at a time. */
	narrow = vm_string_latin1(string);
	for (index = first; index < end; index++) {
		status = wb_buffer_append_utf8(name, narrow[index]);
		if (status != 0)
			return status;
	}
	return 0;
}

/*
 * Reads a data property an object has or inherits without running anything:
 * its value, or VM_VALUE_EMPTY when no object of the chain has the key, an
 * accessor has it, or a proxy is met first.
 */
static vm_value
access_data_property(
	struct vm_object *object,
	vm_key key)
{
	struct vm_property property;
	struct vm_object *holder;
	unsigned depth;
	int found;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The nearest object of the chain that has the key. */
	if (key == VM_VALUE_EMPTY)
		return VM_VALUE_EMPTY;
	holder = object;
	depth = 0;
	while (holder != NULL && depth < 64U) {
		if (holder->kind == VM_KIND_PROXY)
			return VM_VALUE_EMPTY;
		found = vm_object_get_own_ordinary(holder, key, &property);
		if (found > 0) {
			if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
				return VM_VALUE_EMPTY;
			return *property.value;
		}
		holder = vm_object_prototype(holder);
		depth++;
	}

	/* No object has it. */
	return VM_VALUE_EMPTY;
}

/*
 * Reads a property along a chain of plain objects (no Proxy and no native
 * view) whose property is a data property or absent.
 *
 * Returns 1 with the value (undefined when no object has the key), or 0
 * when the read needs the general path: a Proxy, a native view or an
 * accessor is on the chain.  Nothing here allocates a cell or calls script,
 * so a collection cannot happen and no input needs a slot.
 */
static int
access_get_plain(
	vm_value base,
	vm_key key,
	vm_value *result)
{
	struct vm_property property;
	struct vm_object *holder;
	int found;

	/* Each object of the chain, from the base. */
	holder = vm_object_of(base);
	while (holder != NULL) {
		/* A Proxy or a native view answers for itself; a global object's value made later is made by the general path. */
		if (holder->kind == VM_KIND_PROXY || holder->native_operations != NULL || (holder->flags & VM_OBJECT_LAZY_SLOTS) != 0U)
			return 0;

		/* The own property, or the prototype's. */
		found = vm_object_get_own_ordinary(holder, key, &property);
		if (!found) {
			holder = vm_object_prototype(holder);
			continue;
		}

		/* An accessor calls its getter, which the general path guards. */
		if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
			return 0;
		*result = *property.value;
		return 1;
	}

	/* No object of the chain has the key. */
	*result = VM_VALUE_UNDEFINED;
	return 1;
}

/* Looks up a value using the receiver established by the original access operation; every input is a slot, which the result may be too. */
static int
access_get_receiver(
	struct vm_realm *realm,
	const vm_value *base,
	vm_key key,
	const vm_value *receiver,
	vm_value *result,
	int engine)
{
	struct vm_property property;
	struct vm_object *holder;
	vm_value owner;
	vm_value callee;
	size_t mark;
	int is_object;
	int is_string;
	int found;
	int ends;
	int status;

	/* undefined and null have no properties. */
	if (*base == VM_VALUE_UNDEFINED || *base == VM_VALUE_NULL) {
		status = vm_throw_nullish_access(realm, *base, key, 0);
		return status;
	}

	/* A string's own length and characters. */
	is_string = vm_value_is_string(*base);
	if (is_string) {
		status = access_string_property(realm, *base, key, result, &found);
		if (status != 0)
			return status;
		if (found)
			return 0;
	}

	/* An object's chain, or a primitive's prototype's (the realm has none before its built-ins). */
	is_object = vm_value_is_object(*base);
	if (is_object) {
		owner = *base;
	} else {
		owner = vm_value_cell(access_primitive_prototype(realm, *base));
	}

	/* The object the lookup is at is read again after each step, and a getter outlives its property. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &owner);
	vm_pin_local(realm->heap, &callee);

	/* Walk ordinary descriptors until a realm-aware Proxy needs its actual Get operation. */
	status = 0;
	found = 0;
	while (owner != VM_VALUE_EMPTY) {
		holder = vm_object_of(owner);
		if (holder->kind == VM_KIND_PROXY) {
			/* A Proxy owns the rest of the property lookup. */
			status = access_proxy_get(realm, (struct vm_proxy *)holder, key, receiver, result);
			goto cleanup;
		}

		/* An ordinary or native own property; a value made later is made, which may run the built-ins written in the language (no page script) and collect. */
		found = vm_property_find_own(&owner, key, &property);
		if (found < 0) {
			status = vm_lookup_status(found);
			goto cleanup;
		}

		/* The nearest object of the chain that has the key answers. */
		if (found)
			break;

		/* A typed array answers canonical numeric keys itself: an invalid index is undefined, with no prototype lookup. */
		holder = vm_object_of(owner);
		status = vm_object_lookup_ends(holder, key, &ends);
		if (status != 0)
			goto cleanup;
		if (ends)
			break;
		owner = vm_value_cell(vm_object_prototype(holder));
	}

	/* A missing property reads undefined. */
	if (!found) {
		*result = VM_VALUE_UNDEFINED;
		goto cleanup;
	}

	/* A data property's value. */
	if ((property.attributes & VM_PROPERTY_ACCESSOR) == 0U) {
		*result = *property.value;
		goto cleanup;
	}

	/* An accessor's getter, called with the original receiver as this (no getter reads undefined). */
	callee = vm_accessor_of(*property.value)->getter;
	if (callee == VM_VALUE_UNDEFINED) {
		*result = VM_VALUE_UNDEFINED;
	} else if (!access_fixed_getter(callee, *receiver, result)) {
		if (engine)
			status = vm_function_call_engine(realm, &callee, receiver, NULL, 0, result);
		else
			status = vm_function_call(realm, &callee, receiver, NULL, 0, result);
	}

cleanup:
	/* The value read is in the caller's slot. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the property's value, or the getter's result. */
	return 0;
}

/* Executes Proxy [[Get]] while preserving original protocol values through trap-driven revocation and collection. */
static int
access_proxy_get(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_key key,
	const vm_value *receiver,
	vm_value *result)
{
	struct vm_descriptor descriptor;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value args[3];
	vm_value produced;
	vm_key method_key;
	unsigned index;
	size_t mark;
	int is_symbol;
	int found;
	int equal;
	int status;

	/* Snapshot target and handler before any script can revoke the Proxy. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&descriptor, 0, sizeof(descriptor));
	vm_pin_descriptor(realm->heap, &descriptor);
	for (index = 0; index < 3U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 3U);

	/* A revoked Proxy fails before consulting the handler. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot get a property of a revoked Proxy");
		goto cleanup;
	}

	/* GetMethod accepts null as absence and rejects other noncallable traps. */
	method_key = vm_key_from_ascii(realm->heap, "get");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Resolve the current get trap through ordinary method lookup. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_property_get_as(realm, &target, key, receiver, result);
		goto cleanup;
	}

	/* The trap sees an internal integer key as the string it is. */
	args[1] = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_value_to_string(realm, key, &args[1]);
		if (status != 0)
			goto cleanup;
	}

	/* A property trap receives the actual target, a string or symbol key, and the original receiver. */
	args[0] = target;
	args[2] = *receiver;
	status = vm_function_call(realm, &method, &handler, args, 3, &produced);
	if (status != 0)
		goto cleanup;

	/* Invariants use the original target even if the trap revoked its Proxy. */
	status = vm_get_own_property(realm, vm_object_of(target), key, &descriptor, &found);
	if (status != 0)
		goto cleanup;

	/* Nonconfigurable own descriptors constrain the value a trap may report. */
	if (found && (descriptor.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		if ((descriptor.has & VM_HAS_VALUE) != 0U && (descriptor.attributes & VM_PROPERTY_WRITABLE) == 0U) {
			equal = vm_same_value(produced, descriptor.value);
			if (!equal) {
				status = vm_throw_type_error(realm, "Proxy get trap changed a fixed data property");
				goto cleanup;
			}
		}

		/* A fixed accessor without a getter can expose only undefined. */
		if ((descriptor.has & VM_HAS_GET) != 0U &&
		    descriptor.getter == VM_VALUE_UNDEFINED &&
		    produced != VM_VALUE_UNDEFINED) {
			status = vm_throw_type_error(realm, "Proxy get trap supplied a value for a fixed getterless property");
			goto cleanup;
		}
	}

	/* Publish the trap result only after every fixed-property invariant succeeds. */
	*result = produced;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the original receiver's read produced the validated value. */
	return 0;
}

/* Walks ordinary own descriptors until a Proxy owns the rest of the HasProperty operation. */
static int
access_has_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_key key,
	int *found)
{
	struct vm_object *holder;
	vm_value owner;
	uint32_t attributes;
	size_t mark;
	int present;
	int ends;
	int status;

	/* The object the lookup is at is read again after each step. */
	*found = 0;
	mark = vm_pin_enter(realm->heap);
	owner = vm_value_cell(object);
	vm_pin_argument(realm->heap, &owner);

	/* Presence never invokes an ordinary accessor's getter. */
	status = 0;
	while (owner != VM_VALUE_EMPTY) {
		holder = vm_object_of(owner);
		if (holder->kind == VM_KIND_PROXY) {
			/* The Proxy supplies the remaining chain's answer. */
			status = access_proxy_has(realm, (struct vm_proxy *)holder, key, found);
			break;
		}

		/* Ordinary native hooks report presence without running script; a value made later is not made. */
		present = vm_property_own_attributes(&owner, key, &attributes);
		if (present < 0) {
			status = -present;
			break;
		}

		/* The nearest object of the chain that has the key answers. */
		if (present) {
			*found = 1;
			break;
		}

		/* A typed array answers canonical numeric keys itself: an invalid index is absent, with no prototype lookup. */
		holder = vm_object_of(owner);
		status = vm_object_lookup_ends(holder, key, &ends);
		if (status != 0 || ends)
			break;

		/* A missing own descriptor continues on the ordinary prototype chain. */
		owner = vm_value_cell(vm_object_prototype(holder));
	}

	/* The chain is the caller's alone again. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: found says whether an object on the chain supplies the property. */
	return 0;
}

/* Executes Proxy [[HasProperty]] without allowing traps to hide fixed or nonextensible own properties. */
static int
access_proxy_has(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_key key,
	int *found)
{
	struct vm_descriptor descriptor;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value args[2];
	vm_value produced;
	unsigned index;
	size_t mark;
	int is_symbol;
	int present;
	int extensible;
	int truth;
	int status;

	/* Revocation during method lookup cannot retire the operation's original protocol participants. */
	*found = 0;
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&descriptor, 0, sizeof(descriptor));
	vm_pin_descriptor(realm->heap, &descriptor);
	for (index = 0; index < 2U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 2U);

	/* A revoked Proxy must fail before any handler access. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot search a revoked Proxy");
		goto cleanup;
	}

	/* Fetch the current has trap using the ordinary GetMethod rules. */
	method_key = vm_key_from_ascii(realm->heap, "has");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Read the current has method before choosing trap or target fallback. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_has_property(realm, vm_object_of(target), key, found);
		goto cleanup;
	}

	/* The trap sees an internal integer key as the string it is. */
	args[1] = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_value_to_string(realm, key, &args[1]);
		if (status != 0)
			goto cleanup;
	}

	/* Has receives exactly the actual target and a string-or-symbol property key. */
	args[0] = target;
	status = vm_function_call(realm, &method, &handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (truth) {
		*found = 1;
		status = 0;
		goto cleanup;
	}

	/* A false result inspects the original target after the trap's changes. */
	status = vm_get_own_property(realm, vm_object_of(target), key, &descriptor, &present);
	if (status != 0)
		goto cleanup;

	/* Only an existing own property constrains a false has result. */
	if (present) {
		if ((descriptor.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
			status = vm_throw_type_error(realm, "Proxy has trap hid a fixed own property");
			goto cleanup;
		}

		/* A nonextensible target also keeps its configurable own properties visible. */
		status = vm_is_extensible(realm, vm_object_of(target), &extensible);
		if (status != 0)
			goto cleanup;
		if (!extensible) {
			status = vm_throw_type_error(realm, "Proxy has trap hid a nonextensible target's own property");
			goto cleanup;
		}
	}

	/* The missing or legally hidden property produces an ordinary false result. */
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the reported presence respects the target's actual invariants. */
	return 0;
}

/*
 * Reads one present descriptor field (which is its common key) through the
 * HasProperty and Get operations.  Data properties of plain objects are read
 * from the shapes of the chain, which calls no script and allocates nothing.
 */
static int
access_descriptor_field(
	struct vm_realm *realm,
	const vm_value *object,
	unsigned which,
	uint32_t flag,
	struct vm_descriptor *descriptor,
	vm_value *value)
{
	struct vm_object *holder;
	vm_key key;
	uint32_t slot;
	uint32_t attributes;
	int plain;
	int found;
	int status;

	/* The field's name, an atom made with the heap. */
	key = vm_common_key(realm->heap, which);

	/* Walks the chain while its objects store their own properties; the first object that does not, or an accessor, takes the general way below. */
	holder = vm_object_of(*object);
	while (holder != NULL) {
		/* A Proxy, a native view or a value made later answers for itself, and so does a typed array. */
		plain = vm_cache_plain(holder);
		if (!plain || holder->kind == VM_KIND_TYPED_ARRAY)
			break;

		/* The object's own property of the name, if it has one. */
		found = vm_shape_find(holder->shape, key, &slot, &attributes);
		if (found) {
			if ((attributes & VM_PROPERTY_ACCESSOR) != 0U)
				break;

			/* Succeeded: the descriptor has the data property's value. */
			*value = vm_object_slots(holder)[slot];
			descriptor->has |= flag;
			return 0;
		}

		/* The next object of the chain. */
		holder = vm_object_prototype(holder);
	}

	/* Succeeded: no object of the whole chain has the field. */
	if (holder == NULL)
		return 0;

	/* Whether it has the field. */
	status = vm_has_property(realm, vm_object_of(*object), key, &found);
	if (status != 0)
		return status;
	if (!found)
		return 0;

	/* The field's value. */
	key = vm_common_key(realm->heap, which);
	status = vm_property_get(realm, object, key, value);
	if (status != 0)
		return status;

	/* Succeeded: the descriptor has it. */
	descriptor->has |= flag;
	return 0;
}

/* Defines one ordinary data field of an object in a slot from a value in another. */
static int
access_descriptor_put(
	struct vm_realm *realm,
	const vm_value *object,
	unsigned which,
	const vm_value *value)
{
	vm_key key;
	int status;

	/* Representation field names are ordinary interned string keys, made with the heap. */
	key = vm_common_key(realm->heap, which);
	status = vm_property_put_own(realm->heap, object, key, value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the output field is writable, enumerable and configurable. */
	return 0;
}

/* Executes Proxy own-descriptor lookup with snapshots taken before descriptor conversion can mutate the target. */
static int
access_proxy_get_own(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_key key,
	struct vm_descriptor *descriptor,
	int *found)
{
	struct vm_descriptor current;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value produced;
	vm_value args[2];
	unsigned index;
	size_t mark;
	int is_object;
	int is_symbol;
	int present;
	int extensible;
	int allowed;
	int status;

	/* Preserve the original target and handler even if a getter or trap revokes the record. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&current, 0, sizeof(current));
	vm_pin_descriptor(realm->heap, &current);
	for (index = 0; index < 2U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 2U);

	/* A revoked record cannot consult any handler property. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot get a descriptor of a revoked Proxy");
		goto cleanup;
	}

	/* Resolve the dynamic descriptor trap through ordinary GetMethod semantics. */
	method_key = vm_key_from_ascii(realm->heap, "getOwnPropertyDescriptor");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* A missing or null method delegates to the original target's own operation. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_get_own_property(realm, vm_object_of(target), key, descriptor, found);
		goto cleanup;
	}

	/* Turn internal integer indices into script-visible strings. */
	args[1] = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_value_to_string(realm, key, &args[1]);
		if (status != 0)
			goto cleanup;
	}

	/* The trap receives only the original target and normalized property key with handler as this. */
	args[0] = target;
	status = vm_function_call(realm, &method, &handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(produced);
	if (!is_object && produced != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Proxy descriptor trap must return an object or undefined");
		goto cleanup;
	}

	/* Target observation precedes all getters on the returned descriptor object. */
	status = vm_get_own_property(realm, vm_object_of(target), key, &current, &present);
	if (status != 0)
		goto cleanup;

	/* Undefined output skips extent observation when the target property is absent or already fixed. */
	if (produced == VM_VALUE_UNDEFINED) {
		if (!present) {
			status = 0;
			goto cleanup;
		}

		/* A fixed own property cannot be hidden, regardless of the target's extensibility. */
		if ((current.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
			status = vm_throw_type_error(realm, "Proxy descriptor trap cannot hide this own property");
			goto cleanup;
		}

		/* Only a configurable present property requires actual target extensibility on the absence path. */
		status = vm_is_extensible(realm, vm_object_of(target), &extensible);
		if (status != 0)
			goto cleanup;
		if (!extensible) {
			status = vm_throw_type_error(realm, "Proxy descriptor trap cannot hide this own property");
			goto cleanup;
		}

		/* The observed configurable property may be hidden on an extensible target. */
		status = 0;
		goto cleanup;
	}

	/* Nonundefined output observes target extensibility before any returned descriptor getter executes. */
	status = vm_is_extensible(realm, vm_object_of(target), &extensible);
	if (status != 0)
		goto cleanup;

	/* The original trap output and every converted field survive descriptor getters independently. */
	status = vm_to_property_descriptor(realm, produced, descriptor);
	if (status != 0)
		goto cleanup;
	vm_complete_property_descriptor(descriptor);

	/* Compatibility uses the pre-conversion extensibility and target descriptor snapshots. */
	allowed = access_descriptor_compatible(extensible, present, &current, descriptor);
	if (!allowed) {
		status = vm_throw_type_error(realm, "Proxy descriptor trap returned an incompatible descriptor");
		goto cleanup;
	}

	/* Nonconfigurable claims must already be true of the target's observed own property. */
	if ((descriptor->attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		if (!present || (current.attributes & VM_PROPERTY_CONFIGURABLE) != 0U) {
			status = vm_throw_type_error(realm, "Proxy descriptor trap invented a nonconfigurable property");
			goto cleanup;
		}

		/* A still-writable fixed property cannot be reported as newly read-only. */
		if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U) {
			if ((current.attributes & VM_PROPERTY_WRITABLE) != 0U) {
				status = vm_throw_type_error(realm, "Proxy descriptor trap invented a fixed read-only property");
				goto cleanup;
			}
		}
	}

	/* Publish presence only after conversion, completion and every invariant have passed. */
	*found = 1;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: absence or the fully checked descriptor is available to the caller. */
	return 0;
}

/* Executes Proxy definition using the original partial descriptor even when the trap mutates its representation. */
static int
access_proxy_define(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_key key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_descriptor current;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value produced;
	vm_value args[3];
	unsigned index;
	size_t mark;
	int depth_owned;
	int is_symbol;
	int truth;
	int present;
	int extensible;
	int setting_fixed;
	int allowed;
	int status;

	/* Snapshot protocol participants and clear the Boolean output before any observable method read. */
	*done = 0;
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&current, 0, sizeof(current));
	vm_pin_descriptor(realm->heap, &current);
	for (index = 0; index < 3U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 3U);

	/* Bound native fallback recursion independently from interpreter call frames. */
	depth_owned = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		goto cleanup;
	}

	/* This frame owns one property depth until its normal or abrupt completion. */
	realm->property_depth++;
	depth_owned = 1;
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot define a property of a revoked Proxy");
		goto cleanup;
	}

	/* GetMethod observes the current define trap and treats null as absence. */
	method_key = vm_key_from_ascii(realm->heap, "defineProperty");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Missing traps delegate the unchanged partial descriptor to the original target. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_property_define(realm, &target, key, descriptor, done);
		goto cleanup;
	}

	/* Normalize internal indices without altering symbol identity. */
	args[1] = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_value_to_string(realm, key, &args[1]);
		if (status != 0)
			goto cleanup;
	}

	/* A trap sees exactly the present descriptor fields as ordinary writable data properties. */
	status = vm_from_property_descriptor(realm, descriptor, &args[2]);
	if (status != 0)
		goto cleanup;
	args[0] = target;
	status = vm_function_call(realm, &method, &handler, args, 3, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		status = 0;
		goto cleanup;
	}

	/* Successful traps are constrained by the original target's state after the trap has run. */
	status = vm_get_own_property(realm, vm_object_of(target), key, &current, &present);
	if (status != 0)
		goto cleanup;

	/* Extent traps may sever the target's last payload owner while compatibility still needs the original descriptor. */
	status = vm_is_extensible(realm, vm_object_of(target), &extensible);
	if (status != 0)
		goto cleanup;
	setting_fixed = 0;
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U && (descriptor->attributes & VM_PROPERTY_CONFIGURABLE) == 0U)
		setting_fixed = 1;
	if (!present) {
		if (!extensible || setting_fixed) {
			status = vm_throw_type_error(realm, "Proxy define trap cannot invent this property");
			goto cleanup;
		}
	} else {
		/* Existing properties use the original input fields rather than the trap's mutable object. */
		allowed = access_descriptor_compatible(extensible, present, &current, descriptor);
		if (!allowed) {
			status = vm_throw_type_error(realm, "Proxy define trap accepted an incompatible descriptor");
			goto cleanup;
		}

		/* An explicit fixed claim must already hold on the target after the trap. */
		if (setting_fixed && (current.attributes & VM_PROPERTY_CONFIGURABLE) != 0U) {
			status = vm_throw_type_error(realm, "Proxy define trap invented a nonconfigurable property");
			goto cleanup;
		}

		/* A nonconfigurable data property must already be read-only before a false writable claim succeeds. */
		if ((current.has & VM_HAS_VALUE) != 0U &&
		    (current.attributes & VM_PROPERTY_CONFIGURABLE) == 0U &&
		    (current.attributes & VM_PROPERTY_WRITABLE) != 0U) {
			if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U) {
				status = vm_throw_type_error(realm, "Proxy define trap invented a fixed read-only property");
				goto cleanup;
			}
		}
	}

	/* Report success only after every post-trap invariant agrees with the unchanged input descriptor. */
	*done = 1;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	if (depth_owned)
		realm->property_depth--;
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done distinguishes a valid truthy trap result from ordinary refusal. */
	return 0;
}

/*
 * Reads the own property an assignment sees: a native view's named
 * properties are left out, so the assignment goes on to the prototype.
 */
static int
access_set_own_property(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	struct vm_descriptor *descriptor,
	int *found)
{
	struct vm_property property;
	struct vm_object *holder;
	int present;
	int status;

	/* Objects without a native view, and Proxies, use the ordinary operation. */
	holder = vm_object_of(*object);
	if (holder->kind == VM_KIND_PROXY || holder->native_operations == NULL || holder->native_operations->get_own == NULL) {
		status = vm_get_own_property(realm, holder, key, descriptor, found);
		return status;
	}

	/* The hook is called once: a named property is no own property for the assignment. */
	present = holder->native_operations->get_own(holder, key, &property);
	if (present < 0)
		return -present;
	*found = 0;
	memset(descriptor, 0, sizeof(*descriptor));
	if (present != 0) {
		if ((property.attributes & VM_PROPERTY_NAMED) == 0U) {
			access_descriptor_of(&property, descriptor);
			*found = 1;
		}
		return 0;
	}

	/*
	 * The view has none; the object's own storage may.  A global object's
	 * value made later may be copied into the descriptor here: the
	 * assignment looks only at its attributes, and reads the receiver's own
	 * property again before it writes, so no script sees it.  An accessor's
	 * cell is read here, so the accessors of an object with a native view
	 * (a global object among them) are never made later.  The hook may have
	 * collected, so the object is taken out of its slot again.
	 */
	present = vm_object_get_own_ordinary(vm_object_of(*object), key, &property);
	if (present != 0) {
		access_descriptor_of(&property, descriptor);
		*found = 1;
	}
	return 0;
}

/* Proxy and TypedArray objects own their [[Set]]; every other object is walked as an ordinary holder. */
static int
access_set_exotic(const struct vm_object *object)
{
	return object->kind == VM_KIND_PROXY || object->kind == VM_KIND_TYPED_ARRAY;
}

/* Tells whether the shapes alone can say what an assignment does, as far as the object, the key and the depth tell. */
static int
access_set_starts_plain(
	const struct vm_realm *realm,
	const struct vm_object *object,
	vm_key key)
{
	int exotic;
	int index;

	/* An array, an object that takes no new property, a function with its default name and a global object have rules of their own. */
	if ((object->flags & (VM_OBJECT_ARRAY | VM_OBJECT_NOT_EXTENSIBLE | VM_OBJECT_DEFAULT_NAME | VM_OBJECT_LAZY_SLOTS)) != 0U)
		return 0;

	/* A native view answers before the stored properties do. */
	if (object->native_operations != NULL)
		return 0;

	/* A Proxy and a TypedArray have a [[Set]] of their own. */
	exotic = access_set_exotic(object);
	if (exotic)
		return 0;

	/* A key that is an index is stored as an element, not by the shape. */
	index = vm_value_is_int32(key);
	if (index)
		return 0;

	/* The general way reads the receiver's own property one depth further, which the look must leave room for. */
	if (realm->property_depth >= ACCESS_RECURSION_MAX - 1U)
		return 0;

	/* Succeeded: the shapes say it. */
	return 1;
}

/*
 * Looks for a key in the shapes of an object and its prototypes, neither
 * collecting nor running script.  For its own writable property slot is that
 * property's (ACCESS_SET_WRITE).  For a property to add, slot is the new one's
 * and after the shape with it when it was made before, NULL otherwise
 * (ACCESS_SET_ADD).  Anything else is the general way, from rest, the first
 * object of the chain that may have the key (ACCESS_SET_REST).
 */
static PORTABLE_NOINLINE enum access_set_way
access_set_look(
	struct vm_object *object,
	vm_key key,
	uint32_t *slot,
	struct vm_shape **after,
	struct vm_object **rest)
{
	struct vm_object *holder;
	uint32_t attributes;
	int exotic;
	int found;
	int plain;

	/* A made transition by the key starts only at a shape that lacks it (vm_shape_add), so the object's own shape is searched only without one. */
	*rest = object;
	*after = vm_shape_next(object->shape, key, VM_PROPERTY_DEFAULT);
	found = 0;
	if (*after == NULL)
		found = vm_shape_find(object->shape, key, slot, &attributes);

	/* Its own property takes the value only when it is writable data. */
	if (found) {
		if ((attributes & (VM_PROPERTY_ACCESSOR | VM_PROPERTY_WRITABLE)) != VM_PROPERTY_WRITABLE)
			return ACCESS_SET_REST;
		return ACCESS_SET_WRITE;
	}

	/* Walks the prototypes up to the first one that has the key. */
	for (holder = vm_object_prototype(object); holder != NULL; holder = vm_object_prototype(holder)) {
		/* An object whose properties are not all in its storage takes the rest of the assignment. */
		*rest = holder;
		plain = vm_cache_plain(holder);
		if (!plain)
			return ACCESS_SET_REST;
		exotic = access_set_exotic(holder);
		if (exotic)
			return ACCESS_SET_REST;

		/* A prototype without the key hands the assignment on. */
		found = vm_shape_find(holder->shape, key, slot, &attributes);
		if (!found)
			continue;

		/* An accessor or a read-only property decides the assignment; writable data lets the receiver have its own. */
		if ((attributes & (VM_PROPERTY_ACCESSOR | VM_PROPERTY_WRITABLE)) != VM_PROPERTY_WRITABLE)
			return ACCESS_SET_REST;
		break;
	}

	/* Succeeded: the object takes a new property, in the slot after those it has. */
	*slot = vm_shape_slot_count(object->shape);
	return ACCESS_SET_ADD;
}

/* Adds a named property by its name, with the object and the value in slots the collector knows. */
static PORTABLE_NOINLINE int
access_set_add(
	struct vm_realm *realm,
	vm_value object,
	vm_key key,
	vm_value value)
{
	size_t mark;
	int status;

	/* The caller's slots need not be ones the collector knows, so this function's own are. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &object);
	vm_pin_argument(realm->heap, &value);

	/* Makes the room and the shape, and stores the value. */
	status = vm_object_add_named(realm->heap, &object, key, &value, VM_PROPERTY_DEFAULT);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the property is there. */
	return 0;
}

/* Goes on with an assignment at a prototype of the receiver, the objects before which have no property of the key. */
static int
access_set_rest(
	struct vm_realm *realm,
	struct vm_object *rest,
	vm_key key,
	const vm_value *value,
	const vm_value *receiver,
	int *done)
{
	vm_value owner;
	size_t mark;
	int status;

	/* The prototype goes in a slot the collector knows. */
	mark = vm_pin_enter(realm->heap);
	owner = vm_value_cell(rest);
	vm_pin_argument(realm->heap, &owner);

	/* Its own [[Set]], with the original receiver. */
	status = vm_property_set_as(realm, &owner, key, value, receiver, done);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done says whether the receiver accepted the assignment. */
	return 0;
}

/* Applies ordinary receiver-aware Set without invoking a getter or losing the target descriptor snapshot. */
static int
access_set_receiver(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	const vm_value *receiver,
	int *done)
{
	struct vm_descriptor current;
	struct vm_descriptor change;
	struct vm_object *holder;
	vm_value owner;
	vm_value ignored;
	size_t mark;
	int present;
	int own;
	int is_object;
	int status;

	/* The holder whose descriptor is read is read again after each step, and a native descriptor may expose a transient accessor that no ordinary heap property owns. */
	mark = vm_pin_enter(realm->heap);
	owner = *object;
	vm_pin_argument(realm->heap, &owner);
	memset(&current, 0, sizeof(current));
	vm_pin_descriptor(realm->heap, &current);
	vm_pin_local(realm->heap, &ignored);

	/* What the walk says of the receiver's own property: not known, unless the walk starts at the receiver and passes no native view. */
	own = -1;
	is_object = vm_value_is_object(*receiver);
	if (is_object && vm_same_object(*receiver, owner))
		own = 1;

	/* Ordinary holders are walked without nesting; only an object with its own [[Set]] owns the rest of the assignment. */
	for (;;) {
		status = access_set_own_property(realm, &owner, key, &current, &present);
		if (status != 0)
			goto cleanup;
		holder = vm_object_of(owner);
		if (holder->native_operations != NULL)
			own = -1;
		if (present || holder->link.prototype == VM_VALUE_NULL)
			break;
		holder = vm_object_prototype(holder);
		owner = vm_value_cell(holder);

		/* The receiver has none of its own, for the walk goes on. */
		if (own > 0)
			own = 0;

		/* A Proxy or a TypedArray prototype answers with its own [[Set]] and the original receiver. */
		if (access_set_exotic(holder)) {
			status = vm_property_set_as(realm, &owner, key, value, receiver, done);
			goto cleanup;
		}
	}
	if (own > 0)
		own = present;
	if (!present) {
		/* At the chain's end, an absent property acts as a writable data property. */
		current.has = VM_HAS_VALUE | VM_HAS_WRITABLE;
		current.attributes = VM_PROPERTY_WRITABLE;
		current.value = VM_VALUE_UNDEFINED;
	}

	/* Data descriptors first decide writability, then whether the actual receiver can have properties. */
	if ((current.has & VM_HAS_VALUE) != 0U) {
		if ((current.attributes & VM_PROPERTY_WRITABLE) == 0U) {
			status = 0;
			goto cleanup;
		}

		/* A primitive receiver cannot accept an ordinary data property. */
		is_object = vm_value_is_object(*receiver);
		if (!is_object) {
			status = 0;
			goto cleanup;
		}

		/* Receiver reflection is a real internal operation and can run its own Proxy trap; the holder's descriptor has done its part.  The walk of the receiver's own chain has read it. */
		present = own;
		if (own < 0) {
			status = vm_get_own_property(realm, vm_object_of(*receiver), key, &current, &present);
			if (status != 0)
				goto cleanup;
		}
		if (present) {
			if ((current.has & VM_HAS_GET) != 0U || (current.attributes & VM_PROPERTY_WRITABLE) == 0U) {
				status = 0;
				goto cleanup;
			}
		}

		/* Existing writable data changes only its value; new receiver properties receive all default attributes. */
		memset(&change, 0, sizeof(change));
		change.has = VM_HAS_VALUE;
		change.value = *value;
		if (!present) {
			change.has |= VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
			change.attributes = VM_PROPERTY_DEFAULT;
		}

		/* Array receivers and Proxy receivers apply their actual DefineOwnProperty rules. */
		vm_pin_descriptor(realm->heap, &change);
		status = vm_property_define(realm, receiver, key, &change, done);
		goto cleanup;
	}

	/* Getter-only accessors refuse assignment without observing the receiver's descriptor. */
	if (current.setter == VM_VALUE_UNDEFINED) {
		status = 0;
		goto cleanup;
	}

	/* A setter receives exactly one original value and the original receiver; its return value is ignored. */
	status = vm_function_call(realm, &current.setter, receiver, value, 1, &ignored);
	if (status != 0)
		goto cleanup;
	*done = 1;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done preserves accepted assignment versus Boolean refusal. */
	return 0;
}

/* Executes Proxy Set while keeping original target, handler, value and receiver through revocation and collection. */
static int
access_proxy_set(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_key key,
	const vm_value *value,
	const vm_value *receiver,
	int *done)
{
	struct vm_descriptor current;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value produced;
	vm_value args[4];
	unsigned index;
	size_t mark;
	int is_symbol;
	int truth;
	int present;
	int same;
	int status;

	/* Snapshot target and handler before any script can revoke the Proxy; the value and the receiver are the caller's slots. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&current, 0, sizeof(current));
	vm_pin_descriptor(realm->heap, &current);
	for (index = 0; index < 4U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 4U);

	/* Revocation fails before consulting the handler. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot set a property of a revoked Proxy");
		goto cleanup;
	}

	/* GetMethod retrieves the current set trap and rejects noncallable values other than null or undefined. */
	method_key = vm_key_from_ascii(realm->heap, "set");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Fallback delegates with the original receiver rather than substituting the target. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_property_set_as(realm, &target, key, value, receiver, done);
		goto cleanup;
	}

	/* Preserve symbol identity while exposing internal integer keys as strings. */
	args[1] = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_value_to_string(realm, key, &args[1]);
		if (status != 0)
			goto cleanup;
	}

	/* The handler receives the target, normalized key, original value and original receiver as four arguments. */
	args[0] = target;
	args[2] = *value;
	args[3] = *receiver;
	status = vm_function_call(realm, &method, &handler, args, 4, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		status = 0;
		goto cleanup;
	}

	/* Truthy traps must respect the original target's own descriptor as observed after the trap. */
	status = vm_get_own_property(realm, vm_object_of(target), key, &current, &present);
	if (status != 0)
		goto cleanup;
	if (present && (current.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		if ((current.has & VM_HAS_VALUE) != 0U && (current.attributes & VM_PROPERTY_WRITABLE) == 0U) {
			same = vm_same_value(*value, current.value);
			if (!same) {
				status = vm_throw_type_error(realm, "Proxy set trap changed a fixed data property");
				goto cleanup;
			}
		}

		/* A fixed accessor without a setter cannot claim successful assignment. */
		if ((current.has & VM_HAS_SET) != 0U && current.setter == VM_VALUE_UNDEFINED) {
			status = vm_throw_type_error(realm, "Proxy set trap accepted a fixed setter-less property");
			goto cleanup;
		}
	}

	/* A truthy result passing the fixed-property invariants accepts the assignment. */
	*done = 1;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done distinguishes accepted assignment from a false trap result. */
	return 0;
}

/* Applies fixed-buffer integer-index Set while distinguishing conversion order for identical and different receivers. */
static int
access_set_typed(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const vm_value *value,
	const vm_value *receiver,
	int *done)
{
	struct vm_property property;
	struct vm_descriptor change;
	struct vm_object *target;
	double number;
	size_t mark;
	int canonical;
	int same;
	int present;
	int status;

	/* A fresh converted BigInt is the definition's value before native validity reads. */
	memset(&change, 0, sizeof(change));
	change.has = VM_HAS_VALUE;
	mark = vm_pin_enter(realm->heap);
	vm_pin_descriptor(realm->heap, &change);

	/* Any other key is an ordinary property's. */
	status = vm_canonical_numeric_index(key, &number, &canonical);
	if (status != 0)
		goto cleanup;
	if (!canonical) {
		status = access_set_receiver(realm, object, key, value, receiver, done);
		goto cleanup;
	}

	/* A real TypedArray exposes pure integer-index validity through its own native policy. */
	target = vm_object_of(*object);
	if (target->native_operations == NULL || target->native_operations->get_own == NULL) {
		status = EINVAL;
		goto cleanup;
	}

	/* Identical receivers convert first, even when the numeric index is invalid or out of range. */
	same = vm_same_value(*object, *receiver);
	if (same) {
		if ((target->flags & VM_OBJECT_TYPED_BIGINT) != 0U) {
			status = vm_to_bigint(realm, *value, &change.value);
			if (status != 0)
				goto cleanup;
		} else {
			status = vm_to_number(realm, *value, &number);
			if (status != 0)
				goto cleanup;
			change.value = vm_value_number(number);
		}

		/* The conversion may have run script: the array is taken out of its slot again. */
		target = vm_object_of(*object);
		present = target->native_operations->get_own(target, key, &property);
		if (present < 0) {
			status = -present;
			goto cleanup;
		}

		/* An invalid integer index ignores the already converted value and still reports true. */
		if (!present) {
			*done = 1;
			status = 0;
			goto cleanup;
		}

		/* Native Define stores only the normalized primitive; no user conversion can occur inside the callback. */
		status = vm_property_define(realm, object, key, &change, done);
		goto cleanup;
	}

	/* A distinct receiver checks integer-index validity before any value conversion. */
	present = target->native_operations->get_own(target, key, &property);
	if (present < 0) {
		status = -present;
		goto cleanup;
	}

	/* Invalid numeric keys accept assignment without consulting or creating a property on the receiver. */
	if (!present) {
		*done = 1;
		status = 0;
		goto cleanup;
	}

	/* Valid indices apply ordinary receiver reflection and definition to the original unconverted value. */
	status = access_set_receiver(realm, object, key, value, receiver, done);

cleanup:
	/* The array holds the converted value now, or has no use for it. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done distinguishes ordinary refusal from accepted integer-index assignment. */
	return 0;
}

/*
 * Converts fixed-buffer TypedArray descriptors in the realm before calling pure native storage policy.
 * The descriptor is the caller's variable, whose three values are pinned.
 */
static int
access_define_typed(
	struct vm_realm *realm,
	const vm_value *object,
	vm_key key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct vm_descriptor converted;
	struct vm_property property;
	struct vm_object *target;
	double number;
	size_t mark;
	int canonical;
	int present;
	int native_handled;
	int status;

	/* The converted value is this frame's until the array holds it. */
	*handled = 0;
	*done = 0;
	memset(&converted, 0, sizeof(converted));
	mark = vm_pin_enter(realm->heap);
	vm_pin_descriptor(realm->heap, &converted);

	/* Any other key is an ordinary property's. */
	status = vm_canonical_numeric_index(key, &number, &canonical);
	if (status != 0)
		goto cleanup;
	if (!canonical) {
		status = 0;
		goto cleanup;
	}

	/* Canonical numeric keys belong exclusively to integer-index policy, even when missing. */
	*handled = 1;
	target = vm_object_of(*object);
	if (target->native_operations == NULL ||
	    target->native_operations->get_own == NULL ||
	    target->native_operations->define == NULL) {
		status = EINVAL;
		goto cleanup;
	}

	/* Index validity is observed before flags or user value conversion. */
	present = target->native_operations->get_own(target, key, &property);
	if (present < 0) {
		status = -present;
		goto cleanup;
	}

	/* An initially invalid index refuses without observing the value's primitive conversion. */
	if (!present) {
		status = 0;
		goto cleanup;
	}

	/* Integer-index properties cannot become nonconfigurable or nonenumerable. */
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U && (descriptor->attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		status = 0;
		goto cleanup;
	}

	/* Enumerability has the same mandatory true attribute. */
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U && (descriptor->attributes & VM_PROPERTY_ENUMERABLE) == 0U) {
		status = 0;
		goto cleanup;
	}

	/* Accessor descriptors are never integer-index data properties. */
	if ((descriptor->has & (VM_HAS_GET | VM_HAS_SET)) != 0U) {
		status = 0;
		goto cleanup;
	}

	/* A writable:false claim is rejected before any value conversion. */
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U) {
		status = 0;
		goto cleanup;
	}

	/* An attribute-only descriptor needs no element conversion or native write. */
	if ((descriptor->has & VM_HAS_VALUE) == 0U) {
		*done = 1;
		status = 0;
		goto cleanup;
	}

	/* Copy only present metadata and initialize every payload before the conversion. */
	converted.has = descriptor->has;
	converted.value = VM_VALUE_UNDEFINED;
	converted.getter = VM_VALUE_UNDEFINED;
	converted.setter = VM_VALUE_UNDEFINED;
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U)
		converted.attributes |= descriptor->attributes & VM_PROPERTY_WRITABLE;
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U)
		converted.attributes |= descriptor->attributes & VM_PROPERTY_ENUMERABLE;
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U)
		converted.attributes |= descriptor->attributes & VM_PROPERTY_CONFIGURABLE;

	/* The value as the kind of number the array holds, which may run script. */
	target = vm_object_of(*object);
	if ((target->flags & VM_OBJECT_TYPED_BIGINT) != 0U) {
		status = vm_to_bigint(realm, descriptor->value, &converted.value);
		if (status != 0)
			goto cleanup;
	} else {
		status = vm_to_number(realm, descriptor->value, &number);
		if (status != 0)
			goto cleanup;
		converted.value = vm_value_number(number);
	}

	/* Heap policy receives NULL realm and normalized primitives, so it cannot execute user conversion. */
	native_handled = 0;
	target = vm_object_of(*object);
	status = target->native_operations->define(NULL, target, key, &converted, &native_handled, done);
	if (status != 0)
		goto cleanup;
	if (!native_handled) {
		status = EINVAL;
		goto cleanup;
	}

	/* A conversion-time invalidation makes SetElement a no-op after the original valid Define was accepted. */
	*done = 1;
	status = 0;

cleanup:
	/* The array holds the converted value now, or has no use for it. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: handled distinguishes integer-index policy from ordinary fallback and done preserves refusal. */
	return 0;
}

/* Runs one of the two extensibility operations within the depth of native operations. */
static int
access_extensibility(
	struct vm_realm *realm,
	struct vm_object *object,
	int prevent,
	int *result)
{
	int status;

	/* The object in use, for the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* A native operation nested too deep is an error of the script's. */
	*result = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* Every dispatch owns exactly one depth count until its normal or abrupt completion. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_extensibility(realm, (struct vm_proxy *)object, prevent, result);
	} else if (prevent) {
		status = vm_object_prevent_extensions(object, result);
	} else {
		status = 0;
		*result = 1;
		if ((object->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
			*result = 0;
	}

	/* The depth is the caller's again. */
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: the operation's own answer is in the result. */
	return 0;
}

/* Runs the two one-target extensibility traps with original participants and post-trap invariants. */
static int
access_proxy_extensibility(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	int prevent,
	int *result)
{
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value produced;
	const char *name;
	size_t mark;
	int truth;
	int target_extensible;
	int status;

	/* Reentrant revocation cannot discard either original protocol participant. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);

	/* Reject revocation before observing the current handler method. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot inspect extensibility of a revoked Proxy");
		goto cleanup;
	}

	/* Both operations use GetMethod, including null fallback and noncallable rejection. */
	name = "isExtensible";
	if (prevent)
		name = "preventExtensions";
	method_key = vm_key_from_ascii(realm->heap, name);
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* GetMethod may execute a getter that revokes the original record or collects its graph. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		if (prevent)
			status = vm_prevent_extensions(realm, vm_object_of(target), result);
		else
			status = vm_is_extensible(realm, vm_object_of(target), result);
		goto cleanup;
	}

	/* The trap receives the original target alone. */
	status = vm_function_call(realm, &method, &handler, &target, 1, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (prevent && !truth) {
		/* A refused prevention never queries or changes its target after the trap. */
		status = 0;
		goto cleanup;
	}

	/* Extensibility is observed after the trap's changes, using the target's actual internal method. */
	status = vm_is_extensible(realm, vm_object_of(target), &target_extensible);
	if (status != 0)
		goto cleanup;
	if (prevent) {
		if (target_extensible) {
			status = vm_throw_type_error(realm, "Proxy preventExtensions trap left its target extensible");
			goto cleanup;
		}
	} else if (truth != target_extensible) {
		status = vm_throw_type_error(realm, "Proxy isExtensible trap disagreed with its target");
		goto cleanup;
	}

	/* Only a completed invariant check publishes the trap's Boolean result. */
	*result = truth;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the result belongs to the completed extensibility operation. */
	return 0;
}

/* Executes a deletion trap without allowing it to conceal fixed or nonextensible target properties. */
static int
access_proxy_delete(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_key key,
	int *deleted)
{
	struct vm_descriptor current;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value args[2];
	vm_value produced;
	unsigned index;
	size_t mark;
	int is_symbol;
	int truth;
	int present;
	int extensible;
	int status;

	/* These snapshots survive reentrant revocation. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&current, 0, sizeof(current));
	vm_pin_descriptor(realm->heap, &current);
	for (index = 0; index < 2U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 2U);

	/* Revocation fails before any handler lookup or target observation. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot delete a property of a revoked Proxy");
		goto cleanup;
	}

	/* GetMethod preserves getter exceptions, null fallback and noncallable rejection. */
	method_key = vm_key_from_ascii(realm->heap, "deleteProperty");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* A missing current method forwards to the original target's actual internal deletion. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_delete_property(realm, vm_object_of(target), key, deleted);
		goto cleanup;
	}

	/* Convert the internal numeric representation of a property key. */
	args[1] = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_value_to_string(realm, key, &args[1]);
		if (status != 0)
			goto cleanup;
	}

	/* The handler receives exactly its original target and string-or-symbol key. */
	args[0] = target;
	status = vm_function_call(realm, &method, &handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		/* Refusal never observes the target after the trap. */
		status = 0;
		goto cleanup;
	}

	/* A trap may actually delete or reconfigure its target before this post-trap observation. */
	status = vm_get_own_property(realm, vm_object_of(target), key, &current, &present);
	if (status != 0)
		goto cleanup;
	if (!present) {
		*deleted = 1;
		status = 0;
		goto cleanup;
	}

	/* Only the descriptor's attributes are needed after this point, never one of its values. */
	if ((current.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		status = vm_throw_type_error(realm, "Proxy deleteProperty trap concealed a fixed own property");
		goto cleanup;
	}

	/* Existing configurable properties of a nonextensible target cannot be concealed either. */
	status = vm_is_extensible(realm, vm_object_of(target), &extensible);
	if (status != 0)
		goto cleanup;
	if (!extensible) {
		status = vm_throw_type_error(realm, "Proxy deleteProperty trap concealed a nonextensible target's own property");
		goto cleanup;
	}

	/* A configurable own property on an extensible target may legally remain despite a true trap result. */
	*deleted = 1;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: deleted reports the actual internal operation's Boolean. */
	return 0;
}

/* Sets an object's prototype when allowed (OrdinarySetPrototypeOf): not for a non-extensible object, and never into a cycle. */
static int
access_set_prototype(
	struct vm_heap *heap,
	struct vm_object *object,
	struct vm_object *prototype)
{
	struct vm_object *walk;
	int same;

	/* The same prototype is no change. */
	same = vm_same_object_at(vm_object_prototype(object), prototype);
	if (same)
		return 1;

	/* A non-extensible object keeps its prototype. */
	if ((object->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
		return 0;

	/* The object must not be on the new prototype's chain. */
	for (walk = prototype; walk != NULL; walk = vm_object_prototype(walk)) {
		walk = vm_object_now(walk);
		same = vm_same_object_at(walk, object);
		if (same)
			return 0;

		/* Ordinary cycle detection stops before any nonordinary GetPrototypeOf implementation. */
		if (walk->kind == VM_KIND_PROXY)
			break;
	}

	/* Succeeded: the ordinary object now uses its accepted prototype. */
	vm_object_put_prototype(heap, object, prototype);
	return 1;
}

/* Runs Proxy GetPrototypeOf while retaining fresh results through post-trap target observations. */
static int
access_proxy_get_prototype(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value *prototype)
{
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value produced;
	vm_value actual;
	size_t mark;
	int is_object;
	int extensible;
	int same;
	int status;

	/* Original participants remain snapshots even if method lookup revokes their Proxy. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	vm_pin_local(realm->heap, &actual);

	/* Reject revoked input before reading its handler. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot get the prototype of a revoked Proxy");
		goto cleanup;
	}

	/* Lookup follows the normal GetMethod rules, including null fallback and noncallable rejection. */
	method_key = vm_key_from_ascii(realm->heap, "getPrototypeOf");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* An absent trap forwards to the original target's actual internal method. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_get_prototype(realm, vm_object_of(target), prototype);
		goto cleanup;
	}

	/* The trap receives the original target alone. */
	status = vm_function_call(realm, &method, &handler, &target, 1, &produced);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(produced);
	if (!is_object && produced != VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Proxy getPrototypeOf trap must return an object or null");
		goto cleanup;
	}

	/* A target's own extensibility operation may execute script. */
	status = vm_is_extensible(realm, vm_object_of(target), &extensible);
	if (status != 0)
		goto cleanup;
	if (!extensible) {
		status = vm_get_prototype(realm, vm_object_of(target), &actual);
		if (status != 0)
			goto cleanup;
		same = vm_same_value(produced, actual);
		if (!same) {
			status = vm_throw_type_error(realm, "Proxy getPrototypeOf trap disagreed with its nonextensible target");
			goto cleanup;
		}
	}

	/* An extensible target permits any object or null; fixed targets require the identity already checked. */
	*prototype = produced;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the caller now owns the returned prototype value. */
	return 0;
}

/* Runs Proxy SetPrototypeOf with the requested prototype, which it keeps in a slot of its own. */
static int
access_proxy_set_prototype(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value prototype,
	int *done)
{
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value args[2];
	vm_value produced;
	vm_value actual;
	unsigned index;
	size_t mark;
	int truth;
	int extensible;
	int same;
	int status;

	/* Reentrant lookup or trap revocation cannot replace the original target or handler. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &prototype);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	vm_pin_local(realm->heap, &actual);
	for (index = 0; index < 2U; index++)
		args[index] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 2U);

	/* A revoked input fails before handler lookup. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot set the prototype of a revoked Proxy");
		goto cleanup;
	}

	/* GetMethod observes the current handler and handles null fallback. */
	method_key = vm_key_from_ascii(realm->heap, "setPrototypeOf");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Missing traps delegate the actual transition to the original target. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		if (prototype == VM_VALUE_NULL)
			status = vm_set_prototype(realm, vm_object_of(target), NULL, done);
		else
			status = vm_set_prototype(realm, vm_object_of(target), vm_object_of(prototype), done);
		goto cleanup;
	}

	/* The trap receives exactly the original target and requested object-or-null prototype. */
	args[0] = target;
	args[1] = prototype;
	status = vm_function_call(realm, &method, &handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		/* A refused transition never queries its target after the trap. */
		status = 0;
		goto cleanup;
	}

	/* Only nonextensible targets constrain a true trap result to the actual target prototype. */
	status = vm_is_extensible(realm, vm_object_of(target), &extensible);
	if (status != 0)
		goto cleanup;
	if (!extensible) {
		status = vm_get_prototype(realm, vm_object_of(target), &actual);
		if (status != 0)
			goto cleanup;
		same = vm_same_value(prototype, actual);
		if (!same) {
			status = vm_throw_type_error(realm, "Proxy setPrototypeOf trap disagreed with its nonextensible target");
			goto cleanup;
		}
	}

	/* A true result has passed the actual target's post-trap constraints. */
	*done = 1;
	status = 0;

cleanup:
	/* Nothing of the operation is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: done reports the accepted or refused transition. */
	return 0;
}

/*
 * Creates a property-key list from an array-like object without coercing
 * element values into keys.  The list is the caller's, whose keys the
 * collector finds.
 */
static int
access_property_key_list(
	struct vm_realm *realm,
	const vm_value *source,
	struct wb_vector *keys)
{
	vm_key length_key;
	vm_key index_key;
	vm_key key;
	vm_value value;
	double number;
	uint64_t length;
	uint64_t index;
	size_t mark;
	int is_object;
	int is_string;
	int is_symbol;
	int status;

	/* The length and each element are read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	is_object = vm_value_is_object(*source);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Proxy ownKeys trap must return an object");
		goto cleanup;
	}

	/* LengthOfArrayLike gets length once before applying ToLength's number conversion. */
	length_key = vm_key_from_ascii(realm->heap, "length");
	if (length_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The length's own valueOf callback may run script. */
	status = vm_property_get(realm, source, length_key, &value);
	if (status != 0)
		goto cleanup;
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		goto cleanup;

	/* NaN and nonpositive lengths produce an empty list, including negative zero and negative infinity. */
	length = 0;
	if (number == number && number > 0.0) {
		if (number >= 9007199254740991.0)
			length = (uint64_t)9007199254740991.0;
		else
			length = (uint64_t)floor(number);
	}

	/* Read each actual index in order; arbitrary large lengths remain lazy so the first abrupt getter still wins. */
	for (index = 0; index < length; index++) {
		if (index <= 2147483647U) {
			index_key = vm_value_int32((int32_t)index);
		} else {
			status = vm_to_key(realm, vm_value_number((double)index), &index_key);
			if (status != 0)
				goto cleanup;
		}

		/* Property-key lists permit only String or Symbol elements, with no object or numeric element coercion. */
		status = vm_property_get(realm, source, index_key, &value);
		if (status != 0)
			goto cleanup;
		is_string = vm_value_is_string(value);
		is_symbol = access_is_symbol(value);
		if (!is_string && !is_symbol) {
			status = vm_throw_type_error(realm, "Proxy ownKeys list elements must be strings or symbols");
			goto cleanup;
		}

		/* Only primitive strings are canonicalized into the VM's index-or-atom representation. */
		key = value;
		if (is_string) {
			status = vm_key_from_text(realm->heap, vm_text_of(value), &key);
			if (status != 0)
				goto cleanup;
		}

		/* The accumulated vector becomes the owner before the next getter may collect or delete earlier values. */
		status = wb_vector_push(keys, &key);
		if (status != 0)
			goto cleanup;
	}

	/* Every element was evaluated before the caller checks duplicate entries. */
	status = 0;

cleanup:
	/* Neither the length nor an element is read any more. */
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: keys preserves the original array-like order as canonical internal property keys. */
	return 0;
}

/* Executes Proxy OwnPropertyKeys with complete list evaluation and post-trap target key-set invariants. */
static int
access_proxy_own_keys(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	struct wb_vector *keys)
{
	struct wb_vector lists[ACCESS_OWN_LIST_COUNT];
	struct vm_descriptor descriptor;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_key method_key;
	vm_value produced;
	vm_key key;
	size_t item;
	unsigned index;
	size_t mark;
	int listed;
	int extensible;
	int found;
	int status;

	/* Original participants survive method lookup and trap revocation independently of the outer Proxy record. */
	target = proxy->target;
	handler = proxy->handler;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &target);
	vm_pin_argument(realm->heap, &handler);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &produced);
	memset(&descriptor, 0, sizeof(descriptor));
	vm_pin_descriptor(realm->heap, &descriptor);

	/* The accumulated keys live across later element getters and target policy collections. */
	wb_vector_init(&lists[ACCESS_OWN_TRAP_KEYS], sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &lists[ACCESS_OWN_TRAP_KEYS]);
	wb_vector_init(&lists[ACCESS_OWN_TARGET_KEYS], sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &lists[ACCESS_OWN_TARGET_KEYS]);
	wb_vector_init(&lists[ACCESS_OWN_FIXED_KEYS], sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &lists[ACCESS_OWN_FIXED_KEYS]);
	wb_vector_init(&lists[ACCESS_OWN_CONFIGURABLE_KEYS], sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &lists[ACCESS_OWN_CONFIGURABLE_KEYS]);

	/* Revocation fails before the current handler method is observed. */
	if (target == VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Cannot list the own keys of a revoked Proxy");
		goto cleanup;
	}

	/* GetMethod provides the usual dynamic getter, null fallback and noncallable checks. */
	method_key = vm_key_from_ascii(realm->heap, "ownKeys");
	if (method_key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Missing methods delegate to the original target's actual internal key operation. */
	status = vm_method_get(realm, &handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_own_property_keys(realm, vm_object_of(target), keys);
		goto cleanup;
	}

	/* The trap receives the original target alone, and returns an array-like list of keys. */
	status = vm_function_call(realm, &method, &handler, &target, 1, &produced);
	if (status != 0)
		goto cleanup;
	status = access_property_key_list(realm, &produced, &lists[ACCESS_OWN_TRAP_KEYS]);
	if (status != 0)
		goto cleanup;

	/* Duplicate rejection occurs only after the complete array-like list has been evaluated. */
	for (item = 0; item < lists[ACCESS_OWN_TRAP_KEYS].count; item++) {
		key = ((vm_value *)lists[ACCESS_OWN_TRAP_KEYS].items)[item];
		listed = access_key_listed(&lists[ACCESS_OWN_TRAP_KEYS], item, key);
		if (listed) {
			status = vm_throw_type_error(realm, "Proxy ownKeys trap returned duplicate keys");
			goto cleanup;
		}
	}

	/* Extensibility is snapshotted before the target key list, after all trap-result getters. */
	status = vm_is_extensible(realm, vm_object_of(target), &extensible);
	if (status != 0)
		goto cleanup;
	status = vm_own_property_keys(realm, vm_object_of(target), &lists[ACCESS_OWN_TARGET_KEYS]);
	if (status != 0)
		goto cleanup;

	/* Classify every target descriptor before checking any missing key, preserving abrupt-operation order. */
	for (item = 0; item < lists[ACCESS_OWN_TARGET_KEYS].count; item++) {
		key = ((vm_value *)lists[ACCESS_OWN_TARGET_KEYS].items)[item];
		status = vm_get_own_property(realm, vm_object_of(target), key, &descriptor, &found);
		if (status != 0)
			goto cleanup;
		key = ((vm_value *)lists[ACCESS_OWN_TARGET_KEYS].items)[item];
		if (found && (descriptor.attributes & VM_PROPERTY_CONFIGURABLE) == 0U)
			status = wb_vector_push(&lists[ACCESS_OWN_FIXED_KEYS], &key);
		else
			status = wb_vector_push(&lists[ACCESS_OWN_CONFIGURABLE_KEYS], &key);
		if (status != 0)
			goto cleanup;
	}

	/* Fixed keys are mandatory regardless of target extensibility. */
	for (item = 0; item < lists[ACCESS_OWN_FIXED_KEYS].count; item++) {
		key = ((vm_value *)lists[ACCESS_OWN_FIXED_KEYS].items)[item];
		listed = access_key_listed(&lists[ACCESS_OWN_TRAP_KEYS], lists[ACCESS_OWN_TRAP_KEYS].count, key);
		if (!listed) {
			status = vm_throw_type_error(realm, "Proxy ownKeys trap omitted a fixed target key");
			goto cleanup;
		}
	}

	/* A nonextensible target also requires every configurable key and forbids every extra key. */
	if (!extensible) {
		for (item = 0; item < lists[ACCESS_OWN_CONFIGURABLE_KEYS].count; item++) {
			key = ((vm_value *)lists[ACCESS_OWN_CONFIGURABLE_KEYS].items)[item];
			listed = access_key_listed(&lists[ACCESS_OWN_TRAP_KEYS], lists[ACCESS_OWN_TRAP_KEYS].count, key);
			if (!listed) {
				status = vm_throw_type_error(realm, "Proxy ownKeys trap omitted a nonextensible target key");
				goto cleanup;
			}
		}

		/* Both lists are unique and every target key was matched, so equal size excludes all extras. */
		if (lists[ACCESS_OWN_TRAP_KEYS].count != lists[ACCESS_OWN_TARGET_KEYS].count) {
			status = vm_throw_type_error(realm, "Proxy ownKeys trap added a key to a nonextensible target");
			goto cleanup;
		}
	}

	/* Preserve trap order when appending; no ordinary numeric-key sorting is applied to a Proxy list. */
	for (item = 0; item < lists[ACCESS_OWN_TRAP_KEYS].count; item++) {
		key = ((vm_value *)lists[ACCESS_OWN_TRAP_KEYS].items)[item];
		status = wb_vector_push(keys, &key);
		if (status != 0)
			goto cleanup;
	}

	/* Complete list and invariant checks supplied the successfully appended keys. */
	status = 0;

cleanup:
	/* The collector knows none of the lists before their storage is released. */
	vm_pin_leave(realm->heap, mark);
	for (index = 0; index < ACCESS_OWN_LIST_COUNT; index++)
		wb_vector_release(&lists[index]);
	if (status != 0)
		return status;

	/* Succeeded: the caller's list has the complete appended key sequence. */
	return 0;
}
