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
 */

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

/* The four distinct key lists preserve evaluation order before any Proxy own-key invariant is checked. */
enum access_own_key_list {
	ACCESS_OWN_TRAP_KEYS,
	ACCESS_OWN_TARGET_KEYS,
	ACCESS_OWN_FIXED_KEYS,
	ACCESS_OWN_CONFIGURABLE_KEYS,
	ACCESS_OWN_LIST_COUNT
};

/*
 * One for-in iterator owns the current prototype level, its unprocessed own
 * keys and the names already seen.  Native vectors remain traced between
 * interpreter steps and are released with this private cell.
 */
struct access_for_in {
	struct vm_cell cell;
	vm_value object;
	struct wb_vector keys;
	struct wb_vector visited;
	size_t index;
	int loaded;
};

/* One native Get frame keeps its realm and input values alive without conservative stack scanning. */
struct access_read_roots {
	struct vm_realm *realm;
	vm_value base;
	vm_value key;
	vm_value receiver;
};

/* One native Set frame owns the original write value as well as all receiver-aware read inputs. */
struct access_write_roots {
	struct access_read_roots read;
	vm_value value;
};

/* One active descriptor operation owns its realm, source, flagged payloads and unpublished output object. */
struct access_descriptor_roots {
	struct vm_realm *realm;
	vm_value source;
	const struct vm_descriptor *descriptor;
	vm_value made;
};

static void access_for_in_trace(struct vm_heap *heap, struct vm_cell *cell);
static void access_for_in_finalize(struct vm_heap *heap, struct vm_cell *cell);
static int access_string_property(struct vm_realm *realm, struct vm_string *string, vm_value key, vm_value *result, int *found);
static int access_refuse(struct vm_realm *realm, int strict, const char *message);
static struct vm_object *access_primitive_prototype(struct vm_realm *realm, vm_value value);
static PORTABLE_NOINLINE struct vm_object *access_string_holder(struct vm_realm *realm, vm_value base, vm_value key);
static vm_value access_data_property(struct vm_object *object, vm_value key);
static int access_key_name(struct vm_realm *realm, vm_value key, struct wb_buffer *name, int *named);
static int access_error_name(struct vm_realm *realm, struct vm_object *error_object, struct wb_buffer *name);
static int access_constructor_name(struct vm_realm *realm, struct vm_function *constructor, struct wb_buffer *name, int *named);
static int access_function_text(struct vm_realm *realm, struct vm_function *function, struct wb_buffer *name);
static int access_append_units(const struct vm_string *string, uint32_t first, uint32_t end, struct wb_buffer *name);
static int access_set_primitive(struct vm_realm *realm, vm_value base, vm_value key, vm_value value, int strict);
static int access_wrap_string(struct vm_realm *realm, struct vm_object *wrapper, struct vm_string *string);
static int access_define_length(struct vm_realm *realm, struct vm_object *array, const struct vm_descriptor *current, const struct vm_descriptor *descriptor, int *done);
static void access_get_length_attributes(struct vm_object *array, vm_value length_key, uint32_t *attributes);

/* The cell type of for-in states: they hold their object and keys. */
static const struct vm_cell_type access_for_in_type = {
	"for-in", access_for_in_trace, access_for_in_finalize, VM_CELL_LAZY_SWEEP
};

static int access_key_listed(const struct wb_vector *keys, size_t count, vm_value key);
static int access_is_symbol(vm_value value);
static int access_instanceof(struct vm_realm *realm, vm_value value, vm_value constructor, vm_value *result);
static void access_keys_trace(struct vm_heap *heap, void *context);
static int access_property_key_list(struct vm_realm *realm, vm_value source, struct wb_vector *keys);
static int access_proxy_own_keys(struct vm_realm *realm, struct vm_proxy *proxy, struct wb_vector *keys);
static int access_set_prototype(struct vm_heap *heap, struct vm_object *object, struct vm_object *prototype);
static int access_proxy_get_prototype(struct vm_realm *realm, struct vm_proxy *proxy, vm_value *prototype);
static int access_proxy_set_prototype(struct vm_realm *realm, struct vm_proxy *proxy, vm_value prototype, int *done);
static int access_proxy_delete(struct vm_realm *realm, struct vm_proxy *proxy, vm_value key, int *deleted);
static int access_extensibility(struct vm_realm *realm, struct vm_object *object, int prevent, int *result);
static int access_proxy_extensibility(struct vm_realm *realm, struct vm_proxy *proxy, int prevent, int *result);
static int access_set_typed(struct vm_realm *realm, struct vm_object *object, vm_value key, vm_value value, vm_value receiver, int *done);
static int access_define_typed(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static void access_write_trace(struct vm_heap *heap, void *context);
static void access_descriptor_of(const struct vm_property *property, struct vm_descriptor *descriptor);
static int access_set_own_property(struct vm_realm *realm, struct vm_object *object, vm_value key, struct vm_descriptor *descriptor, int *found);
static int access_set_receiver(struct vm_realm *realm, struct vm_object *object, vm_value key, vm_value value, vm_value receiver, int *done);
static int access_set_exotic(const struct vm_object *object);
static int access_proxy_set(struct vm_realm *realm, struct vm_proxy *proxy, vm_value key, vm_value value, vm_value receiver, int *done);
static int access_proxy_define(struct vm_realm *realm, struct vm_proxy *proxy, vm_value key, const struct vm_descriptor *descriptor, int *done);
static int access_proxy_get_own(struct vm_realm *realm, struct vm_proxy *proxy, vm_value key, struct vm_descriptor *descriptor, int *found);
static int access_descriptor_compatible(int extensible, int found, const struct vm_descriptor *current, const struct vm_descriptor *descriptor);
static int access_descriptor_allowed(const struct vm_object *object, int found, const struct vm_descriptor *current, const struct vm_descriptor *descriptor);
static void access_descriptor_trace(struct vm_heap *heap, void *context);
static int access_descriptor_field(struct vm_realm *realm, vm_value object, unsigned which, uint32_t flag, struct vm_descriptor *descriptor, vm_value *value);
static int access_descriptor_put(struct vm_realm *realm, struct vm_object *object, unsigned which, vm_value value);
static void access_read_trace(struct vm_heap *heap, void *context);
static int access_get_receiver(struct vm_realm *realm, vm_value base, vm_value key, vm_value receiver, vm_value *result);
static int access_get_plain(vm_value base, vm_value key, vm_value *result);
static int access_has_property(struct vm_realm *realm, struct vm_object *object, vm_value key, int *found);
static int access_proxy_has(struct vm_realm *realm, struct vm_proxy *proxy, vm_value key, int *found);
static int access_proxy_get(struct vm_realm *realm, struct vm_proxy *proxy, vm_value key, vm_value receiver, vm_value *result);

/*
 * Appends actual own property keys through realm-aware Proxy handling with complete native ownership.
 */
int
vm_own_property_keys(
	struct vm_realm *realm,
	struct vm_object *object,
	struct wb_vector *keys)
{
	struct access_read_roots roots;
	size_t beginning;
	int status;

	/* Caller prefixes and managed input ownership both survive every trap, native callback and error allocation. */
	beginning = keys->count;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;
	status = vm_heap_add_tracer_fast(realm->heap, access_keys_trace, keys);
	if (status != 0) {
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
		return status;
	}

	/* Bound fallback recursion before any target operation while both input and prefix are rooted. */
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		vm_heap_remove_tracer_fast(realm->heap, access_keys_trace, keys);
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
		return status;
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
	vm_heap_remove_tracer_fast(realm->heap, access_keys_trace, keys);
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
	struct access_read_roots roots;
	int status;

	/* The managed owner and original input must survive all trap and depth-error allocations. */
	*prototype = VM_VALUE_NULL;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
		return status;
	}

	/* Ordinary prototype storage never invokes a native property callback or user script. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_get_prototype(realm, (struct vm_proxy *)object, prototype);
	} else {
		status = 0;
		if (object->prototype != NULL)
			*prototype = vm_value_cell(object->prototype);
	}

	/* Retire both native recursion depth and collector ownership on every completion path. */
	realm->property_depth--;
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
	struct access_read_roots roots;
	int status;

	/* A requested prototype may otherwise be owned only by the embedding call, even during method lookup. */
	*done = 0;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = VM_VALUE_NULL;
	if (prototype != NULL)
		roots.receiver = vm_value_cell(prototype);
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
		return status;
	}

	/* Proxy handling is realm-aware, while ordinary prototype policy remains a pure storage operation. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_set_prototype(realm, (struct vm_proxy *)object, roots.receiver, done);
	} else {
		status = 0;
		*done = access_set_prototype(realm->heap, object, prototype);
	}

	/* An abrupt trap cannot leak requested-prototype ownership or native recursion depth. */
	realm->property_depth--;
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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

	/* The shared realm frame owns both input lifetime and the finite native operation depth. */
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
	struct access_read_roots roots;
	struct vm_object *object;
	struct vm_proxy *proxy;
	int is_object;
	int status;

	/* Primitives never coerce, and ordinary array identity requires no allocation. */
	*is_array = 0;
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = (struct vm_object *)vm_value_as_cell(value);
	if (object->kind != VM_KIND_PROXY) {
		if ((object->flags & VM_OBJECT_ARRAY) != 0U)
			*is_array = 1;
		return 0;
	}

	/* A revoked-target error may collect both its managed realm and otherwise unowned original Proxy. */
	roots.realm = realm;
	roots.base = value;
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;

	/* Targets are existing objects fixed at allocation, so the chain cannot form a cycle. */
	while (object->kind == VM_KIND_PROXY) {
		proxy = (struct vm_proxy *)object;
		if (proxy->target == VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "Cannot determine array identity of a revoked Proxy");
			break;
		}

		/* Neither handler properties nor prototype access participates in IsArray. */
		object = (struct vm_object *)vm_value_as_cell(proxy->target);
	}

	/* Only a successfully reached target contributes its immutable array identity. */
	if (status == 0) {
		if ((object->flags & VM_OBJECT_ARRAY) != 0U)
			*is_array = 1;
	}

	/* Retire the native ownership frame before propagating an abrupt outcome. */
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;

	/* Succeeded: the original Proxy frame no longer owns any collector edge. */
	return 0;
}

/*
 * Gets a property of any value: an object's through its chain (calling an
 * accessor's getter), a string's length and characters; reading from
 * undefined or null throws.
 */
int
vm_get(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value *result)
{
	int status;

	/* Ordinary property access uses its base as the initial receiver. */
	status = vm_get_receiver(realm, base, key, base, result);
	if (status != 0)
		return status;

	/* Succeeded: the ordinary receiver convention is preserved. */
	return 0;
}

/*
 * Gets a property while retaining the receiver through prototypes and Proxy fallback.
 * Explicit roots support direct native callers and getter-driven collection.
 */
int
vm_get_receiver(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value receiver,
	vm_value *result)
{
	struct access_read_roots roots;
	int status;

	/* Count native property recursion independently of interpreter call frames. */
	*result = VM_VALUE_UNDEFINED;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* A data property of plain objects calls no script and allocates nothing, so it needs no tracer. */
	if (vm_value_is_object(base) && access_get_plain(base, key, result))
		return 0;

	/* This native frame owns one property-operation depth until it returns. */
	realm->property_depth++;

	/* One native tracer retains the complete input graph before a getter can collect. */
	roots.realm = realm;
	roots.base = base;
	roots.key = key;
	roots.receiver = receiver;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0) {
		/* No tracer was acquired, but this attempted property operation still owns one depth count. */
		realm->property_depth--;
		return status;
	}

	/* The original receiver remains rooted through every getter and nested fallback. */
	status = access_get_receiver(realm, base, key, receiver, result);
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);

	/* Retire the operation count on both normal and abrupt completion. */
	realm->property_depth--;
	if (status != 0)
		return status;

	/* Succeeded: the result belongs to the completed property access. */
	return 0;
}

/*
 * Tells whether an object stores its properties itself: neither a Proxy nor
 * an object with a native view of its properties answers for them.
 */
static int
access_cache_plain(
	const struct vm_object *object)
{
	/* The kind and the view are not part of the shape, so they are checked on every use. */
	if (object->kind == VM_KIND_PROXY || object->native_operations != NULL)
		return 0;

	/* A slot of a global object may hold a value made later, which only the general read makes. */
	if ((object->flags & VM_OBJECT_LAZY_SLOTS) != 0U)
		return 0;
	return 1;
}

/*
 * Tells whether a global object's own stored properties are what a read of
 * a string name finds: it is not a Proxy, and its native view, if any,
 * answers a name only when no stored property has it.
 */
static int
access_global_plain(
	const struct vm_object *global)
{
	if (global->kind == VM_KIND_PROXY)
		return 0;
	if (global->native_operations == NULL)
		return 1;
	return (global->flags & VM_OBJECT_STRINGS_ORDINARY_FIRST) != 0U;
}

/*
 * Tells whether a global name, or the name of a property read from a global
 * object, can be cached: a string that is not empty and not an array index
 * (an index may be in the elements, which no shape names).
 */
static int
access_global_key(
	vm_value key)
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
	function = (const struct vm_function *)vm_value_as_cell(getter);
	if (function->object.kind != VM_KIND_FUNCTION || (function->object.reserved & VM_FUNCTION_FIXED_VALUE) == 0U)
		return 0;

	/* The mark is a promise of a native function's: a bytecode function never keeps it. */
	if (function->code != NULL || function->native == NULL)
		return 0;
	if (function->realm == NULL || receiver != vm_value_cell(function->realm->global))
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
	vm_value key,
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
		if (!access_cache_plain(holder))
			return 0;
		if (level <= VM_INLINE_CACHE_DEPTH_MAX)
			chain[level] = holder;
		found = vm_shape_find(holder->shape, key, &slot, &attributes);
		if (found)
			break;
		holder = holder->prototype;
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
	*result = holder->slots[slot];

	/* A property beyond the cache's reach is read without being remembered. */
	if (cache == NULL || level > VM_INLINE_CACHE_DEPTH_MAX)
		return 1;
	cache->tag = offset + 1U;
	cache->slot = slot;
	cache->depth = level;
	cache->shapes[0] = object->shape;
	for (index = 1; index <= level; index++) {
		cache->objects[index - 1U] = chain[index];
		cache->shapes[index] = chain[index]->shape;
	}
	return 1;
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
	vm_value key)
{
	uint32_t index;

	/* Only a string below the depth limit, and a key it does not have itself. */
	if (!vm_value_is_string(base) || realm->property_depth >= ACCESS_RECURSION_MAX)
		return NULL;
	if (key == vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH) || vm_value_is_array_index(key, &index))
		return NULL;

	/* Its prototype (NULL before the built-ins are made). */
	return realm->intrinsics[VM_INTRINSIC_STRING_PROTOTYPE];
}

/*
 * Reads the own property of a global object that a property read's entry
 * (ACCESS_GET_DEPTH_GLOBAL_OWN) names, for an object of the entry's shape
 * whose stored properties are what a read finds (access_global_plain):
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
	value = object->slots[cache->slot];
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
	vm_value key,
	vm_value *result)
{
	uint32_t attributes;
	uint32_t slot;

	/* Only an object that the plain chains leave out, whose stored property is what a read of a string name finds. */
	if (cache == NULL || access_cache_plain(object) || !access_global_plain(object) || !access_global_key(key))
		return 0;

	/* Its own property: a value made later is made by the general read, after which the next read remembers it. */
	if (!vm_shape_find(object->shape, key, &slot, &attributes))
		return 0;
	if ((attributes & VM_PROPERTY_ACCESSOR) == 0U && vm_value_is_lazy(object->slots[slot]))
		return 0;
	cache->tag = offset + 1U;
	cache->slot = slot;
	cache->depth = ACCESS_GET_DEPTH_GLOBAL_OWN;
	cache->reserved = ACCESS_GET_GLOBAL_DATA;
	if ((attributes & VM_PROPERTY_ACCESSOR) != 0U)
		cache->reserved = ACCESS_GET_GLOBAL_ACCESSOR;
	cache->shapes[0] = object->shape;

	/* The value, as the next read of an object of this shape gives it. */
	return access_get_global_own(cache, object, receiver, result);
}

/*
 * Gets a property for the get_prop instruction at a word offset of a code
 * unit: the data property an earlier read found, when the receiver and the
 * prototypes it was found through still have the shapes it was found with
 * (for a string's key that is not its own, String.prototype stands for the
 * receiver), or the own data property or getter of a fixed value an earlier
 * read found on a global object of the receiver's shape; otherwise the
 * general read.
 */
int
vm_get_cached(
	struct vm_realm *realm,
	struct vm_code *code,
	uint32_t offset,
	vm_value base,
	vm_value key,
	vm_value *result)
{
	struct vm_inline_cache *cache;
	struct vm_object *object;
	struct vm_object *holder;
	uint32_t level;
	int status;

	/* Only objects have shapes, and a string's key read along String.prototype's chain; a property read at the native depth limit takes the general path to report it. */
	if (!vm_value_is_object(base) || realm->property_depth >= ACCESS_RECURSION_MAX) {
		object = access_string_holder(realm, base, key);
		if (object == NULL) {
			status = vm_get(realm, base, key, result);
			return status;
		}
	} else {
		object = (struct vm_object *)vm_value_as_cell(base);
	}
	cache = vm_code_cache(code, offset);

	/* The receiver of the shape the entry was made for. */
	if (cache != NULL && cache->tag == offset + 1U && object->shape == cache->shapes[0]) {
		if (cache->depth <= VM_INLINE_CACHE_DEPTH_MAX && access_cache_plain(object)) {
			/* Each prototype up to the one with the property is the cached one, of the cached shape. */
			holder = object;
			for (level = 0; level < cache->depth; level++) {
				holder = holder->prototype;
				if (holder != cache->objects[level] || holder->shape != cache->shapes[level + 1U] || !access_cache_plain(holder))
					goto miss;
			}

			/* The value in its slot. */
			*result = holder->slots[cache->slot];
			return 0;
		}

		/* A global object's own property; what this cannot read (a value made later, a getter to call) the general read reads. */
		if (cache->depth == ACCESS_GET_DEPTH_GLOBAL_OWN && access_global_plain(object)) {
			if (access_get_global_own(cache, object, base, result))
				return 0;
			status = vm_get(realm, base, key, result);
			return status;
		}
	}

miss:
	/* A plain chain is read, and remembered, with no tracer. */
	if (access_get_fill(cache, offset, object, key, result))
		return 0;

	/* A global object's own property is remembered, and read when it needs no call. */
	if (access_get_global_fill(cache, offset, object, base, key, result))
		return 0;

	/* A Proxy, a native view or an accessor is on the chain. */
	status = vm_get(realm, base, key, result);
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
	vm_value base,
	vm_value key,
	vm_value value,
	int strict)
{
	struct vm_inline_cache *cache;
	struct vm_object *object;
	uint32_t attributes;
	uint32_t index;
	uint32_t slot;
	int status;

	/* Only objects have shapes; a write at the native depth limit takes the general path to report it. */
	if (!vm_value_is_object(base) || realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_set(realm, base, key, value, strict);
		return status;
	}
	object = (struct vm_object *)vm_value_as_cell(base);
	cache = vm_code_cache(code, offset);

	/*
	 * The receiver of the shape the entry was made for.  An array's
	 * length and a typed array's elements have rules of their own.
	 */
	if (cache != NULL && cache->tag == offset + 1U && object->shape == cache->shapes[0] &&
	    access_cache_plain(object) && object->kind != VM_KIND_TYPED_ARRAY && (object->flags & VM_OBJECT_ARRAY) == 0U) {
		object->slots[cache->slot] = value;
		vm_heap_barrier_value(realm->heap, &object->cell, value);
		return 0;
	}

	/* The general assignment, which may run a setter or add the property. */
	status = vm_set(realm, base, key, value, strict);
	if (status != 0)
		return status;

	/* Remembers an own writable data property of an ordinary object (what is there after the write, whichever way it came). */
	if (cache == NULL || !access_cache_plain(object) || object->kind == VM_KIND_TYPED_ARRAY ||
	    (object->flags & VM_OBJECT_ARRAY) != 0U || vm_value_is_array_index(key, &index))
		return 0;
	if (!vm_shape_find(object->shape, key, &slot, &attributes))
		return 0;
	if ((attributes & (VM_PROPERTY_ACCESSOR | VM_PROPERTY_WRITABLE)) != VM_PROPERTY_WRITABLE)
		return 0;
	cache->tag = offset + 1U;
	cache->slot = slot;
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
	vm_value key,
	int for_write)
{
	struct vm_object *lexicals;
	struct vm_object *global;
	uint32_t attributes;
	uint32_t slot;

	lexicals = realm->lexicals;
	global = realm->global;
	if (!access_global_key(key))
		return NULL;

	/* A lexical binding: a declaration not yet run (empty) is for the general path to report. */
	if (vm_shape_find(lexicals->shape, key, &slot, &attributes)) {
		if (lexicals->slots[slot] == VM_VALUE_EMPTY)
			return NULL;
		if (for_write && (attributes & VM_PROPERTY_WRITABLE) == 0U)
			goto none;
		cache->tag = offset + 1U;
		cache->slot = slot;
		cache->depth = 1U;
		cache->shapes[0] = lexicals->shape;
		cache->reserved = 0;
		return &lexicals->slots[slot];
	}

	/* An own data property of a global object that stores its properties. */
	if (access_global_plain(global) && vm_shape_find(global->shape, key, &slot, &attributes) &&
	    (attributes & VM_PROPERTY_ACCESSOR) == 0U && (!for_write || (attributes & VM_PROPERTY_WRITABLE) != 0U)) {
		/* A value made later is made by the general read (a write may replace it); the next read remembers the slot. */
		if (!for_write && vm_value_is_lazy(global->slots[slot]))
			return NULL;
		cache->tag = offset + 1U;
		cache->slot = slot;
		cache->depth = 0;
		cache->shapes[0] = lexicals->shape;
		cache->shapes[1] = global->shape;
		cache->reserved = 0;
		return &global->slots[slot];
	}

	/* An own accessor of the global object, for a read: the instruction calls its getter. */
	if (!for_write && access_global_plain(global) && vm_shape_find(global->shape, key, &slot, &attributes) &&
	    (attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		cache->tag = offset + 1U;
		cache->slot = slot;
		cache->depth = ACCESS_GLOBAL_DEPTH_ACCESSOR;
		cache->shapes[0] = lexicals->shape;
		cache->shapes[1] = global->shape;
		cache->reserved = 0;
		return &global->slots[slot];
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
	const struct vm_accessor *accessor;

	accessor = (const struct vm_accessor *)vm_value_as_cell(accessor_value);
	if (accessor->getter == VM_VALUE_UNDEFINED) {
		*result = VM_VALUE_UNDEFINED;
		return 0;
	}
	if (access_fixed_getter(accessor->getter, vm_value_cell(realm->global), result))
		return 0;
	return vm_call(realm, accessor->getter, vm_value_cell(realm->global), NULL, 0, result);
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
	vm_value key,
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
		status = vm_get_global(realm, key, for_typeof, result);
		return status;
	}
	heap = realm->heap;
	lexicals = realm->lexicals;
	global = realm->global;

	/* The entry made for this instruction, while the lexicals have not changed. */
	if (cache->tag == offset + 1U && lexicals->shape == cache->shapes[0]) {
		if (cache->depth == 1U) {
			/* A binding not yet declared is the general path's error. */
			value = lexicals->slots[cache->slot];
			if (value != VM_VALUE_EMPTY) {
				heap->ic_global_counts[0]++;
				*result = value;
				return 0;
			}
		} else if (cache->depth == 0U && global->shape == cache->shapes[1] && access_global_plain(global) &&
		    !vm_value_is_lazy(global->slots[cache->slot])) {
			/*
			 * The entry is the code's, which every realm of the heap may run, and
			 * another realm's global object of the same shape may still hold a
			 * value made later in the slot: then the general read makes it.
			 */
			heap->ic_global_counts[0]++;
			*result = global->slots[cache->slot];
			return 0;
		} else if (cache->depth == ACCESS_GLOBAL_DEPTH_ACCESSOR && global->shape == cache->shapes[1] && access_global_plain(global)) {
			heap->ic_global_counts[0]++;
			status = access_global_getter(realm, global->slots[cache->slot], result);
			return status;
		}
	}

	/* An instruction that has found nothing to remember again and again stops looking. */
	if (access_global_given_up(cache, offset)) {
		heap->ic_global_counts[2]++;
		status = vm_get_global(realm, key, for_typeof, result);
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
	status = vm_get_global(realm, key, for_typeof, result);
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
	vm_value key,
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
			if (lexicals->slots[cache->slot] != VM_VALUE_EMPTY) {
				heap->ic_global_counts[0]++;
				lexicals->slots[cache->slot] = value;
				vm_heap_barrier_value(heap, &lexicals->cell, value);
				return 0;
			}
		} else if (cache->depth == 0U && global->shape == cache->shapes[1] && access_global_plain(global)) {
			heap->ic_global_counts[0]++;
			global->slots[cache->slot] = value;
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
vm_get_method(
	struct vm_realm *realm,
	vm_value value,
	vm_value key,
	vm_value *method)
{
	int callable;
	int status;

	/* The property. */
	*method = VM_VALUE_UNDEFINED;
	status = vm_get(realm, value, key, method);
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
 * Puts a property of any value as sloppy code does (a refused assignment
 * is ignored).
 */
int
vm_put(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value value)
{
	int status;

	/* The assignment without strict mode's errors. */
	status = vm_set(realm, base, key, value, 0);
	if (status != 0)
		return status;

	/* Succeeded: the value is put (or refused in silence). */
	return 0;
}

/*
 * Puts a property of any value by assignment: an object's through an
 * accessor's setter or into a data property; undefined and null throw.  A
 * refused assignment (a read-only property, an accessor without a setter,
 * an object that takes no new property, a primitive) is ignored, or a
 * TypeError in strict code.
 */
int
vm_set(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value value,
	int strict)
{
	struct access_write_roots roots;
	struct vm_object *object;
	int is_object;
	int done;
	int status;

	/* undefined and null have no properties. */
	if (base == VM_VALUE_UNDEFINED || base == VM_VALUE_NULL) {
		status = vm_throw_nullish_access(realm, base, key, 1);
		return status;
	}

	/* A primitive takes no property, but its prototype's setter is called with it. */
	is_object = vm_value_is_object(base);
	if (!is_object) {
		status = access_set_primitive(realm, base, key, value, strict);
		return status;
	}

	/* Every object uses its actual receiver-aware operation, including exotic prototypes of ordinary receivers. */
	object = (struct vm_object *)vm_value_as_cell(base);
	roots.read.realm = realm;
	roots.read.base = base;
	roots.read.key = key;
	roots.read.receiver = base;
	roots.value = value;
	status = vm_heap_add_tracer_fast(realm->heap, access_write_trace, &roots);
	if (status != 0)
		return status;
	status = vm_set_receiver(realm, object, key, value, base, &done);
	if (status != 0)
		goto cleanup;
	if (!done) {
		/* Keep native input ownership until any strict refusal exception has finished allocating. */
		if (object->kind == VM_KIND_PROXY)
			status = access_refuse(realm, strict, "Proxy set trap returned false");
		else
			status = access_refuse(realm, strict, "Cannot assign to read only property");
	}

cleanup:
	/* Accepted writes, sloppy refusals and abrupt operations all retire the outer assignment owner. */
	vm_heap_remove_tracer_fast(realm->heap, access_write_trace, &roots);
	if (status != 0)
		return status;

	/* Succeeded: the actual operation accepted the write, or sloppy code ignored its refusal. */
	return 0;
}

/*
 * Sets an object's property while preserving the original receiver and Boolean refusal.
 * Ordinary, array, Proxy and fixed-buffer TypedArray dispatch share explicit native input ownership.
 */
int
vm_set_receiver(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	vm_value value,
	vm_value receiver,
	int *done)
{
	struct access_write_roots roots;
	int status;

	/* Retain every input before either an exotic trap or ordinary descriptor callback can collect. */
	*done = 0;
	roots.read.realm = realm;
	roots.read.base = vm_value_cell(object);
	roots.read.key = key;
	roots.read.receiver = receiver;
	roots.value = value;
	status = vm_heap_add_tracer_fast(realm->heap, access_write_trace, &roots);
	if (status != 0)
		return status;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		vm_heap_remove_tracer_fast(realm->heap, access_write_trace, &roots);
		return status;
	}

	/* One native operation depth covers both Proxy and ordinary dispatch. */
	realm->property_depth++;
	if (!access_set_exotic(object)) {
		status = access_set_receiver(realm, object, key, value, receiver, done);
	} else if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_set(realm, (struct vm_proxy *)object, key, value, receiver, done);
	} else {
		status = access_set_typed(realm, object, key, value, receiver, done);
	}

	/* Neither a thrown trap nor a refused ordinary definition may leak depth or input ownership. */
	realm->property_depth--;
	vm_heap_remove_tracer_fast(realm->heap, access_write_trace, &roots);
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
	vm_value key,
	int *deleted)
{
	struct access_read_roots roots;
	int status;

	/* The input and managed owner must survive even a recursion-limit error allocation. */
	*deleted = 0;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = key;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
		return status;
	}

	/* The ordinary path retains its exact native policy and deletion semantics. */
	realm->property_depth++;
	if (object->kind == VM_KIND_PROXY)
		status = access_proxy_delete(realm, (struct vm_proxy *)object, key, deleted);
	else
		status = vm_object_delete(realm->heap, object, key, deleted);
	realm->property_depth--;
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
	vm_value key,
	int strict,
	vm_value *result)
{
	struct vm_object *object;
	struct vm_string *string;
	vm_value ignored;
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
			string = (struct vm_string *)vm_value_as_cell(base);
			status = access_string_property(realm, string, key, &ignored, &found);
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
	object = (struct vm_object *)vm_value_as_cell(base);
	status = vm_delete_property(realm, object, key, &deleted);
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
	struct access_read_roots roots;
	vm_value property_key;
	int is_object;
	int found;
	int status;

	/* Keep both language operands and their owner alive before property-key conversion can run script. */
	*result = VM_VALUE_FALSE;
	roots.realm = realm;
	roots.base = object;
	roots.key = key;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;

	/* The right operand must be an object before the left operand is converted. */
	is_object = vm_value_is_object(object);
	if (!is_object) {
		status = vm_throw_type_error(realm, "The right side of 'in' has to be an object, and it is a primitive value");
		goto cleanup;
	}

	/* A fresh symbol returned by conversion also belongs to the active native frame. */
	status = vm_to_key(realm, key, &property_key);
	if (status != 0)
		goto cleanup;
	roots.receiver = property_key;
	status = vm_has_property(realm, (struct vm_object *)vm_value_as_cell(object), property_key, &found);
	if (status != 0)
		goto cleanup;
	*result = vm_value_boolean(found);

cleanup:
	/* No tracer may outlive the operand slots it observes. */
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
	vm_value key,
	int *found)
{
	struct access_read_roots roots;
	int status;

	/* Bound native fallback recursion independently from interpreter call frames. */
	*found = 0;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* This HasProperty frame owns one recursion count until its normal or abrupt return. */
	realm->property_depth++;

	/* Property presence may invoke a Proxy trap that collects its own input graph. */
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = key;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0) {
		/* This attempted operation still owns its depth even when tracer registration failed. */
		realm->property_depth--;
		return status;
	}

	/* Run the actual ordinary or Proxy presence operation while its complete input graph is rooted. */
	status = access_has_property(realm, object, key, found);
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);

	/* Retire property-operation depth on both normal and abrupt completion. */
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
	struct access_read_roots roots;
	int status;

	/* Direct native calls retain both operands and the managed realm before any custom method lookup. */
	*result = VM_VALUE_FALSE;
	roots.realm = realm;
	roots.base = constructor;
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = value;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;

	/* Every constructor getter and custom hasInstance callback remains within this native ownership boundary. */
	status = access_instanceof(realm, value, constructor, result);
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
	struct access_read_roots roots;
	struct vm_cell *constructor_cell;
	struct vm_function *function;
	struct vm_cell *prototype_root;
	vm_value key;
	vm_value prototype;
	vm_value link;
	int callable;
	int is_object;
	int status;

	/* A non-callable has no instances; bound callables can delegate even for primitive values. */
	*result = VM_VALUE_FALSE;
	callable = vm_value_is_callable(constructor);
	if (!callable)
		return 0;

	/* A chain of bound callables recurses natively: a native nested too deep for the C stack is a stack overflow for the script. */
	status = vm_stack_check(realm);
	if (status != 0)
		return status;

	/* A managed caller, constructor and original value survive key allocation and constructor getters. */
	roots.realm = realm;
	roots.base = constructor;
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = value;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;
	prototype_root = NULL;
	status = vm_heap_add_root_fast(realm->heap, &prototype_root);
	if (status != 0) {
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
		return status;
	}

	/* BoundTargetFunction delegation precedes the primitive-value refusal and may use a custom hasInstance. */
	constructor_cell = vm_value_as_cell(constructor);
	if (constructor_cell->type == &vm_function_type) {
		function = (struct vm_function *)constructor_cell;
		if (function->bound_target != VM_VALUE_UNDEFINED) {
			status = vm_instanceof(realm, value, function->bound_target, result);
			goto cleanup;
		}
	}

	/* Only a non-bound callable with an object operand needs a prototype-chain walk. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = 0;
		goto cleanup;
	}

	/* The constructor's prototype is retrieved before any value-side prototype method is called. */
	key = vm_key_from_ascii(realm->heap, "prototype");
	if (key == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Preserve the property key through a getter that may allocate or collect. */
	roots.key = key;
	status = vm_get(realm, constructor, key, &prototype);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(prototype);
	if (!is_object) {
		status = vm_throw_type_error(realm, "instanceof cannot test against this function, as its prototype is not an object");
		goto cleanup;
	}

	/* The target prototype and the latest returned link remain independently owned through later traps. */
	prototype_root = vm_value_as_cell(prototype);
	while (roots.receiver != VM_VALUE_NULL) {
		status = vm_get_prototype(realm, (struct vm_object *)vm_value_as_cell(roots.receiver), &link);
		if (status != 0)
			goto cleanup;
		roots.receiver = link;
		if (link == prototype) {
			*result = VM_VALUE_TRUE;
			break;
		}
	}

	/* Reaching null without matching the prototype is a successful false result. */
	status = 0;

cleanup:
	/* Neither abrupt chain traversal nor invalid constructor output may leak native ownership. */
	vm_heap_remove_root_fast(realm->heap, &prototype_root);
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
vm_define_data(
	struct vm_realm *realm,
	vm_value object,
	vm_value key,
	vm_value value)
{
	struct vm_descriptor descriptor;
	struct vm_property property;
	struct vm_object *target;
	int found;
	int done;
	int status;

	/* An extensible ordinary object without native policy takes the property at once unless it has a fixed one of the key (an object literal always does). */
	target = (struct vm_object *)vm_value_as_cell(object);
	if (target->kind == VM_KIND_OBJECT &&
	    target->native_operations == NULL &&
	    (target->flags & (VM_OBJECT_NOT_EXTENSIBLE | VM_OBJECT_ARRAY)) == 0U) {
		found = vm_object_get_own_ordinary(target, key, &property);
		if (!found || (property.attributes & VM_PROPERTY_CONFIGURABLE) != 0U) {
			status = vm_object_define(realm->heap, target, key, value, VM_PROPERTY_DEFAULT);
			return status;
		}
	}

	/* Any other object (a class field's) takes it as the language defines one (CreateDataPropertyOrThrow). */
	descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
	descriptor.attributes = VM_PROPERTY_DEFAULT;
	descriptor.value = value;
	descriptor.getter = VM_VALUE_UNDEFINED;
	descriptor.setter = VM_VALUE_UNDEFINED;
	status = vm_define_own_property(realm, target, key, &descriptor, &done);
	if (status != 0)
		return status;
	if (!done) {
		status = vm_throw_define_refused(realm, target, key);
		return status;
	}

	/* Succeeded: the property is defined. */
	return 0;
}

/*
 * Tells whether an object takes a new data property the way an object
 * literal's does: an extensible ordinary object that is not an array and
 * has no native view (the objects vm_define_data defines on at once).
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
	vm_value key,
	vm_value value)
{
	struct vm_inline_cache *cache;
	struct vm_object *target;
	struct vm_shape *before;
	struct vm_shape *after;
	uint32_t attributes;
	uint32_t index;
	uint32_t slot;
	int status;

	/* Only a plain object can take the property by an entry. */
	target = (struct vm_object *)vm_value_as_cell(object);
	cache = vm_code_cache(code, offset);
	if (cache == NULL || !access_define_plain(target))
		goto general;

	/* An object of the shape the entry was made for (which has no such key): the shape that has it, with the value in the next slot.  No room for the slot leaves the object as it is and goes the general way.  The key is the instruction's constant, checked when the entry was made. */
	if (cache->tag == offset + 1U && target->shape == cache->shapes[0]) {
		if (vm_object_add_shaped(realm->heap, target, cache->shapes[1], cache->slot, value) == 0)
			return 0;
		goto general;
	}

	/* Only a key that names no array element is remembered. */
	if (!vm_value_is_string(key) || vm_value_is_array_index(key, &index))
		goto general;

	/* The general definition, which may allocate the shape (an object that has the key already lays out no further slot, so it is not remembered below). */
	before = target->shape;
	status = vm_define_data(realm, object, key, value);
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
	cache->slot = slot;
	cache->depth = 0;
	cache->reserved = 0;
	cache->shapes[0] = before;
	cache->shapes[1] = after;

	/* Succeeded: the next object of this shape takes the property by its slot. */
	return 0;

general:
	status = vm_define_data(realm, object, key, value);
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
	vm_value key,
	vm_value function,
	int setter)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	struct vm_object *target;
	struct vm_cell *accessor_root;
	vm_value getter_function;
	vm_value setter_function;
	int found;
	int status;

	/* The other half, from an own accessor already there. */
	target = (struct vm_object *)vm_value_as_cell(object);
	getter_function = VM_VALUE_UNDEFINED;
	setter_function = VM_VALUE_UNDEFINED;
	found = vm_object_get_own(target, key, &property);
	if (found < 0)
		return vm_lookup_status(found);

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found && (property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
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
	accessor = vm_accessor_create(realm->heap, getter_function, setter_function);
	if (accessor == NULL)
		return ENOMEM;

	/* The new pair is not owned by the literal until definition publishes it. */
	accessor_root = &accessor->cell;
	status = vm_heap_add_root_fast(realm->heap, &accessor_root);
	if (status != 0)
		return status;
	status = vm_object_define(realm->heap, target, key, vm_value_cell(accessor),
	    VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	vm_heap_remove_root_fast(realm->heap, &accessor_root);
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
	vm_value key,
	int for_typeof,
	vm_value *result)
{
	struct vm_property property;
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
	found = vm_object_find(realm->global, key, &property);
	if (found < 0)
		return vm_lookup_status(found);

	/* A missing descriptor follows the absence path after errors have been excluded. */
	if (!found) {
		if (for_typeof)
			return 0;
		status = vm_throw_not_defined(realm, key);
		return status;
	}

	/* The property's value (through a getter). */
	status = vm_get(realm, vm_value_cell(realm->global), key, result);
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
	vm_value key,
	vm_value value,
	int strict)
{
	struct vm_property property;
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
		*property.value = value;
		vm_heap_barrier_value(realm->heap, &property.holder->cell, value);
		return 0;
	}

	/* Strict code assigns only a variable that exists. */
	if (strict) {
		found = vm_object_find(realm->global, key, &property);
		if (found < 0)
			return vm_lookup_status(found);

		/* A missing descriptor follows the absence path after errors have been excluded. */
		if (!found) {
			status = vm_throw_not_defined(realm, key);
			return status;
		}
	}

	/* The assignment to the global object. */
	status = vm_set(realm, vm_value_cell(realm->global), key, value, strict);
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
	vm_value key)
{
	uint32_t attributes;
	int found;
	int status;

	/* A name the global object has keeps its value (one made later is not made: only whether it is there counts). */
	found = vm_object_get_own_attributes(realm->global, key, &attributes);
	if (found < 0)
		return vm_lookup_status(found);

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found)
		return 0;

	/* A new variable: writable and enumerable, not configurable. */
	status = vm_object_define(realm->heap, realm->global, key, VM_VALUE_UNDEFINED,
	    VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE);
	if (status == EPERM) {
		status = vm_throw_type_error(realm, "Cannot declare a global variable");
		return status;
	}

	/* Any other failure of the definition. */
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
	vm_value key,
	vm_value function)
{
	uint32_t attributes;
	uint32_t present;
	int found;
	int replaceable;
	int status;

	/* A property there already decides whether the declaration may replace it (by its attributes: one made later is not made). */
	attributes = VM_PROPERTY_WRITABLE | VM_PROPERTY_ENUMERABLE;
	found = vm_object_get_own_attributes(realm->global, key, &present);
	if (found < 0)
		return vm_lookup_status(found);

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found && (present & VM_PROPERTY_CONFIGURABLE) == 0U) {
		replaceable = 0;
		if ((present & VM_PROPERTY_ACCESSOR) == 0U &&
		    (present & VM_PROPERTY_WRITABLE) != 0U &&
		    (present & VM_PROPERTY_ENUMERABLE) != 0U)
			replaceable = 1;
		if (!replaceable) {
			status = vm_throw_type_error(realm, "Cannot redefine a global function");
			return status;
		}

		/* A variable of the script takes the function as its value. */
		attributes = present;
	}

	/* The property. */
	status = vm_object_define(realm->heap, realm->global, key, function, attributes);
	if (status == EPERM) {
		status = vm_throw_type_error(realm, "Cannot declare a global function");
		return status;
	}

	/* Any other failure of the definition. */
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
	vm_value key,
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
 */
int
vm_define_global_lexical(
	struct vm_realm *realm,
	vm_value key,
	int is_const)
{
	struct vm_property property;
	uint32_t attributes;
	int found;
	int status;

	/* A name declared already. */
	found = vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (found) {
		status = vm_throw_redeclared(realm, key);
		return status;
	}

	/* A const is a property that cannot be written; a let one that can. */
	attributes = VM_PROPERTY_ENUMERABLE;
	if (!is_const)
		attributes |= VM_PROPERTY_WRITABLE;
	status = vm_object_define(realm->heap, realm->lexicals, key, VM_VALUE_EMPTY, attributes);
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
	vm_value key,
	vm_value value)
{
	struct vm_property property;
	int found;

	/* The record has the name, which the script's prologue declared. */
	found = vm_object_get_own_ordinary(realm->lexicals, key, &property);
	if (!found)
		return EINVAL;

	/* Succeeded: the binding has its value. */
	*property.value = value;
	vm_heap_barrier_value(realm->heap, &property.holder->cell, value);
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
	struct vm_cell *wrapper_root;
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

	/* The wrapper, from the primitive's prototype (Object.prototype before the built-ins). */
	prototype = access_primitive_prototype(realm, value);
	if (prototype == NULL)
		prototype = realm->object_prototype;
	wrapper = vm_object_create(realm->heap, prototype);
	if (wrapper == NULL)
		return ENOMEM;

	/* A primitive wrapper is detached while its indexed characters are built. */
	wrapper_root = &wrapper->cell;
	status = vm_heap_add_root_fast(realm->heap, &wrapper_root);
	if (status != 0)
		return status;
	wrapper->internal = value;
	vm_heap_barrier_value(realm->heap, &wrapper->cell, value);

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
		status = access_wrap_string(realm, wrapper, (struct vm_string *)vm_value_as_cell(value));
		if (status != 0) {
			vm_heap_remove_root_fast(realm->heap, &wrapper_root);
			return status;
		}
	} else if (vm_value_as_bigint(value) != NULL) {
		wrapper->kind = VM_KIND_BIGINT;
	} else {
		wrapper->kind = VM_KIND_SYMBOL;
	}

	/* Succeeded: the wrapper. */
	*object = vm_value_cell(wrapper);
	vm_heap_remove_root_fast(realm->heap, &wrapper_root);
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
		accessor = (struct vm_accessor *)vm_value_as_cell(*property->value);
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
 * one.
 */
int
vm_get_own_descriptor(
	struct vm_object *object,
	vm_value key,
	struct vm_descriptor *descriptor)
{
	struct vm_property property;
	int found;

	/* The own property. */
	memset(descriptor, 0, sizeof(*descriptor));
	found = vm_object_get_own(object, key, &property);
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
	vm_value key,
	struct vm_descriptor *descriptor,
	int *found)
{
	struct access_read_roots roots;
	int present;
	int status;

	/* No descriptor is published before a successful complete internal operation. */
	*found = 0;
	memset(descriptor, 0, sizeof(*descriptor));
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		return status;
	}

	/* Retain the owner and key before any trap, native hook or nested operation can collect. */
	realm->property_depth++;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = key;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0) {
		realm->property_depth--;
		return status;
	}

	/* Proxy lookup can run script; ordinary descriptors keep the original heap-only protocol. */
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_get_own(realm, (struct vm_proxy *)object, key, descriptor, found);
	} else {
		present = vm_get_own_descriptor(object, key, descriptor);
		status = 0;
		if (present < 0) {
			status = vm_lookup_status(present);
		} else {
			*found = present;
		}
	}

	/* Balance native depth and frame ownership on normal and abrupt returns. */
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
	vm_value key,
	uint32_t *attributes,
	int *found)
{
	struct access_read_roots roots;
	struct vm_descriptor descriptor;
	int present;
	int status;

	/* A Proxy's trap is the full operation. */
	*found = 0;
	*attributes = 0;
	if (object->kind == VM_KIND_PROXY) {
		status = vm_get_own_property(realm, object, key, &descriptor, found);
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

	/* The owner and key stay retained while a native hook allocates, as for the descriptor. */
	realm->property_depth++;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = key;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0) {
		realm->property_depth--;
		return status;
	}
	present = vm_object_get_own_attributes(object, key, attributes);
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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
 * and indices); done says whether it was allowed.
 */
int
vm_define_own_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	int status;
	int handled;

	/* Realm-aware Proxy definition owns its traps and leaves heap-only native policy unchanged. */
	if (object->kind == VM_KIND_PROXY) {
		status = access_proxy_define(realm, (struct vm_proxy *)object, key, descriptor, done);
		if (status != 0)
			return status;
		return 0;
	}

	/* TypedArray value conversion belongs to this realm layer before pure native policy. */
	if (object->kind == VM_KIND_TYPED_ARRAY) {
		status = access_define_typed(realm, object, key, descriptor, &handled, done);
		if (status != 0)
			return status;
		if (handled)
			return 0;
	}

	/* Native policy may reject or handle a descriptor before ordinary validation. */
	*done = 0;
	if (object->native_operations != NULL && object->native_operations->define != NULL) {
		handled = 0;
		status = object->native_operations->define(realm, object, key, descriptor, &handled, done);
		if (status != 0)
			return status;
		if (handled)
			return 0;
	}

	/* The ordinary definition. */
	status = vm_define_ordinary_property(realm, object, key, descriptor, done);
	return status;
}

/* ValidateAndApplyPropertyDescriptor on an object, without its exotic or native policy. */
int
vm_define_ordinary_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_descriptor current;
	struct vm_accessor *accessor;
	struct vm_cell *accessor_root;
	vm_value length_key;
	vm_value getter;
	vm_value setter;
	vm_value value;
	uint32_t attributes;
	uint32_t index;
	int found;
	int allowed;
	int is_index;
	int is_accessor;
	int is_array;
	int status;

	/* The property there now. */
	*done = 0;
	found = vm_get_own_descriptor(object, key, &current);
	if (found < 0)
		return vm_lookup_status(found);

	/* Array descriptor handling resolves the separate length metadata key. */
	length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);

	/* An array's length has rules of its own. */
	is_array = 0;
	if ((object->flags & VM_OBJECT_ARRAY) != 0U)
		is_array = 1;
	if (is_array && key == length_key) {
		status = access_define_length(realm, object, &current, descriptor, done);
		if (status != 0)
			return status;
		return 0;
	}

	/* An array takes no index past a length that cannot change. */
	is_index = vm_key_array_index(key, &index);
	if (is_array &&
	    is_index &&
	    !found &&
	    index >= object->length) {
		access_get_length_attributes(object, length_key, &attributes);
		if ((attributes & VM_PROPERTY_WRITABLE) == 0U)
			return 0;
	}

	/* Whether the change is allowed from what is there. */
	allowed = access_descriptor_allowed(object, found, &current, descriptor);
	if (!allowed)
		return 0;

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
		accessor = vm_accessor_create(realm->heap, getter, setter);
		if (accessor == NULL)
			return ENOMEM;

		/* The descriptor owns the pair only after the property is published. */
		accessor_root = &accessor->cell;
		status = vm_heap_add_root_fast(realm->heap, &accessor_root);
		if (status != 0)
			return status;
		status = vm_object_define(realm->heap, object, key, vm_value_cell(accessor), attributes | VM_PROPERTY_ACCESSOR);
		vm_heap_remove_root_fast(realm->heap, &accessor_root);
		if (status != 0)
			return status;
		*done = 1;
		return 0;
	}

	/* A data property: the value and writability given, or those it had. */
	value = VM_VALUE_UNDEFINED;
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
	if ((object->flags & VM_OBJECT_DEFAULT_NAME) != 0U && found && (current.has & VM_HAS_VALUE) != 0U &&
	    (descriptor->has & VM_HAS_VALUE) == 0U && attributes == current.attributes &&
	    key == vm_common_key(realm->heap, VM_COMMON_KEY_NAME)) {
		*done = 1;
		return 0;
	}
	status = vm_object_define(realm->heap, object, key, value, attributes);
	if (status != 0)
		return status;

	/* Succeeded: the property is defined. */
	*done = 1;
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
	struct vm_cell *roots[3];
	vm_value object;
	unsigned index;
	unsigned registered;
	int is_cell;
	int status;

	/* Direct native inputs and the managed caller survive boxing and iterator allocation. */
	memset(roots, 0, sizeof(roots));
	if (realm->managed)
		roots[0] = &realm->cell;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		roots[1] = vm_value_as_cell(value);
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup owns the slot only after root registration succeeds. */
		registered++;
	}

	/* Nullish loop heads are empty; every other primitive includes its boxed prototype chain. */
	object = VM_VALUE_NULL;
	if (value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
		status = vm_to_object(realm, value, &object);
		if (status != 0)
			goto cleanup;
		roots[1] = vm_value_as_cell(object);
	}

	/* Publish only a fully initialized private cell; property methods run when next first visits a level. */
	state = vm_heap_alloc(realm->heap, &access_for_in_type, sizeof(*state));
	if (state == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Both empty vectors are safe to trace and finalize before any user trap is invoked. */
	state->object = object;
	wb_vector_init(&state->keys, sizeof(vm_value));
	wb_vector_init(&state->visited, sizeof(vm_value));
	state->index = 0;
	state->loaded = 0;
	roots[2] = &state->cell;
	*iterator = vm_value_cell(state);

	/* Every acquired registration retires on success and all allocation failures. */
cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Report why boxing or state allocation could not finish. */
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
	uint32_t attributes;
	struct vm_string *string;
	struct vm_cell *roots[2];
	vm_value candidate;
	vm_value canonical;
	vm_value prototype;
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_symbol;
	int listed;
	int found;
	int status;

	/* Only the private iterator kind belongs in the bytecode's iterator register. */
	*done = 1;
	*key = VM_VALUE_UNDEFINED;
	is_cell = vm_value_is_cell(iterator);
	if (!is_cell)
		return EINVAL;
	state = (struct access_for_in *)vm_value_as_cell(iterator);
	if (state->cell.type != &access_for_in_type)
		return EINVAL;

	/* A bare native caller relies on this operation to retain its realm and all iterator-owned state. */
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &state->cell;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;

		/* Cleanup may retire this root only after acquisition succeeds. */
		registered++;
	}

	/* Finish one own-key list before obtaining the next actual prototype. */
	while (state->object != VM_VALUE_NULL) {
		if (!state->loaded) {
			/* A fresh level collects keys once, while the state tracer retains every appended entry. */
			wb_vector_clear(&state->keys);
			state->index = 0;
			status = vm_own_property_keys(realm, (struct vm_object *)vm_value_as_cell(state->object), &state->keys);
			vm_heap_barrier_owner(realm->heap, &state->cell);
			if (status != 0)
				goto cleanup;

			/* Subsequent next calls resume this snapshot rather than invoking OwnPropertyKeys again. */
			state->loaded = 1;
		}

		/* A processed present name shadows prototypes even when its descriptor is not enumerable. */
		while (state->index < state->keys.count) {
			candidate = *(vm_value *)wb_vector_at(&state->keys, state->index);
			state->index++;
			is_symbol = access_is_symbol(candidate);
			if (is_symbol)
				continue;

			/* Canonical property keys compare by value even when a trap returned a fresh non-atom string. */
			status = vm_to_key(realm, candidate, &canonical);
			if (status != 0)
				goto cleanup;
			listed = access_key_listed(&state->visited, state->visited.count, canonical);
			if (listed)
				continue;

			/* Absence does not mark a name visited, so a prototype may still supply that name. */
			status = vm_get_own_attributes(realm, (struct vm_object *)vm_value_as_cell(state->object), canonical, &attributes, &found);
			if (status != 0)
				goto cleanup;
			if (!found)
				continue;

			/* Native vector growth does not collect; only descriptor attributes remain relevant afterward. */
			status = wb_vector_push(&state->visited, &canonical);
			if (status != 0)
				goto cleanup;
			vm_heap_barrier_value(realm->heap, &state->cell, canonical);
			if ((attributes & VM_PROPERTY_ENUMERABLE) == 0U)
				continue;

			/* The yielded name is a string, while its canonical key remains owned by the visited list. */
			status = vm_to_string(realm, canonical, &string);
			if (status != 0)
				goto cleanup;
			*key = vm_value_cell(string);
			*done = 0;
			goto cleanup;
		}

		/* A fresh prototype result transfers directly to the traced current-level slot before another callback. */
		status = vm_get_prototype(realm, (struct vm_object *)vm_value_as_cell(state->object), &prototype);
		if (status != 0)
			goto cleanup;
		state->object = prototype;
		vm_heap_barrier_value(realm->heap, &state->cell, prototype);

		/* The completed level no longer owns remaining keys; the next iteration must load its successor. */
		wb_vector_clear(&state->keys);
		state->index = 0;
		state->loaded = 0;
	}

	/* Reaching null produces the done result without consulting another property method. */
	status = 0;

	/* Return values need no allocation after the realm and iterator registrations are retired. */
cleanup:
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve original property-method exceptions and native errno after cleanup. */
	if (status != 0)
		return status;

	/* Succeeded: key/done describe this one iterator step. */
	return 0;
}

/*
 * Converts a language object into a partial property descriptor in observable field order.
 * Native roots retain transient payloads before later getters or traps can collect.
 */
int
vm_to_property_descriptor(
	struct vm_realm *realm,
	vm_value value,
	struct vm_descriptor *descriptor)
{
	struct access_descriptor_roots roots;
	vm_value field;
	int callable;
	int is_object;
	int truth;
	int status;

	/* Initialize every output payload before its conversion tracer becomes visible. */
	memset(descriptor, 0, sizeof(*descriptor));
	descriptor->value = VM_VALUE_UNDEFINED;
	descriptor->getter = VM_VALUE_UNDEFINED;
	descriptor->setter = VM_VALUE_UNDEFINED;
	roots.realm = realm;
	roots.source = value;
	roots.descriptor = descriptor;
	roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &roots);
	if (status != 0)
		return status;

	/* Descriptor sources must be objects, including native Proxy values. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Property description must be an object");
		goto cleanup;
	}

	/* Convert enumerable before observing any later descriptor field. */
	field = VM_VALUE_FALSE;
	status = access_descriptor_field(realm, value, VM_COMMON_KEY_ENUMERABLE, VM_HAS_ENUMERABLE, descriptor, &field);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(field);
	if (truth)
		descriptor->attributes |= VM_PROPERTY_ENUMERABLE;

	/* Configurable follows enumerable and precedes the data value. */
	field = VM_VALUE_FALSE;
	status = access_descriptor_field(realm, value, VM_COMMON_KEY_CONFIGURABLE, VM_HAS_CONFIGURABLE, descriptor, &field);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(field);
	if (truth)
		descriptor->attributes |= VM_PROPERTY_CONFIGURABLE;

	/* The descriptor tracer retains a fresh value through every later getter. */
	status = access_descriptor_field(realm, value, VM_COMMON_KEY_VALUE, VM_HAS_VALUE, descriptor, &descriptor->value);
	if (status != 0)
		goto cleanup;

	/* Writable is converted before any accessor fields are inspected. */
	field = VM_VALUE_FALSE;
	status = access_descriptor_field(realm, value, VM_COMMON_KEY_WRITABLE, VM_HAS_WRITABLE, descriptor, &field);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(field);
	if (truth)
		descriptor->attributes |= VM_PROPERTY_WRITABLE;

	/* A bad getter fails immediately, before HasProperty or Get can inspect the setter. */
	status = access_descriptor_field(realm, value, VM_COMMON_KEY_GET, VM_HAS_GET, descriptor, &descriptor->getter);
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
	status = access_descriptor_field(realm, value, VM_COMMON_KEY_SET, VM_HAS_SET, descriptor, &descriptor->setter);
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
	vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &roots);
	if (status != 0)
		return status;

	/* Succeeded: the descriptor. */
	return 0;
}

/*
 * Makes an ordinary object containing exactly the present property-descriptor fields.
 * A missing descriptor is represented by undefined rather than an allocated object.
 */
int
vm_from_property_descriptor(
	struct vm_realm *realm,
	const struct vm_descriptor *descriptor,
	vm_value *result)
{
	struct access_descriptor_roots roots;
	struct vm_object *made;
	int truth;
	int status;

	/* Undefined has no fields to expose or managed inputs to retain. */
	*result = VM_VALUE_UNDEFINED;
	if (descriptor == NULL)
		return 0;

	/* Only fields marked present are traced, so absent C payload slots need not be initialized. */
	roots.realm = realm;
	roots.source = VM_VALUE_UNDEFINED;
	roots.descriptor = descriptor;
	roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &roots);
	if (status != 0)
		return status;

	/* The operation's realm supplies the new object's ordinary prototype. */
	made = vm_object_create(realm->heap, realm->object_prototype);
	if (made == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* The newborn must remain explicitly owned during every output-field allocation. */
	roots.made = vm_value_cell(made);

	/* A present value retains its identity rather than being cloned. */
	if ((descriptor->has & VM_HAS_VALUE) != 0U) {
		status = access_descriptor_put(realm, made, VM_COMMON_KEY_VALUE, descriptor->value);
		if (status != 0)
			goto cleanup;
	}

	/* Writable is omitted unless the input descriptor actually supplied that field. */
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U) {
		truth = 0;
		if ((descriptor->attributes & VM_PROPERTY_WRITABLE) != 0U)
			truth = 1;
		status = access_descriptor_put(realm, made, VM_COMMON_KEY_WRITABLE, vm_value_boolean(truth));
		if (status != 0)
			goto cleanup;
	}

	/* Accessor slots remain ordinary data fields on the representation object. */
	if ((descriptor->has & VM_HAS_GET) != 0U) {
		status = access_descriptor_put(realm, made, VM_COMMON_KEY_GET, descriptor->getter);
		if (status != 0)
			goto cleanup;
	}

	/* Setter presence is independent of the getter field. */
	if ((descriptor->has & VM_HAS_SET) != 0U) {
		status = access_descriptor_put(realm, made, VM_COMMON_KEY_SET, descriptor->setter);
		if (status != 0)
			goto cleanup;
	}

	/* Enumerable presence is independent of its Boolean value. */
	if ((descriptor->has & VM_HAS_ENUMERABLE) != 0U) {
		truth = 0;
		if ((descriptor->attributes & VM_PROPERTY_ENUMERABLE) != 0U)
			truth = 1;
		status = access_descriptor_put(realm, made, VM_COMMON_KEY_ENUMERABLE, vm_value_boolean(truth));
		if (status != 0)
			goto cleanup;
	}

	/* Configurable is likewise emitted only when present, in the standard final position. */
	if ((descriptor->has & VM_HAS_CONFIGURABLE) != 0U) {
		truth = 0;
		if ((descriptor->attributes & VM_PROPERTY_CONFIGURABLE) != 0U)
			truth = 1;
		status = access_descriptor_put(realm, made, VM_COMMON_KEY_CONFIGURABLE, vm_value_boolean(truth));
		if (status != 0)
			goto cleanup;
	}

	/* Publish the complete representation after all of its ordinary fields succeed. */
	*result = roots.made;
	status = 0;

cleanup:
	/* Neither the descriptor pointer nor the newborn object may escape this tracer's C frame. */
	vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &roots);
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

/* Marks what a for-in state holds: its object and its keys. */
static void
access_for_in_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct access_for_in *state;

	/* Current prototypes and initialized native key entries remain owned between interpreter steps. */
	state = (struct access_for_in *)cell;
	vm_heap_visit_value(heap, &state->object);
	access_keys_trace(heap, &state->keys);
	access_keys_trace(heap, &state->visited);
}

/* Frees a dead for-in state's keys. */
static void
access_for_in_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct access_for_in *state;

	UNUSED_PARAMETER(heap);

	/* Neither native vector outlives the private iterator cell which owns its storage. */
	state = (struct access_for_in *)cell;
	wb_vector_release(&state->keys);
	wb_vector_release(&state->visited);
}

/* Reads a string's own property: its length, or a character by index; found says whether it has the key. */
static int
access_string_property(
	struct vm_realm *realm,
	struct vm_string *string,
	vm_value key,
	vm_value *result,
	int *found)
{
	struct vm_string *character;
	vm_value length_key;
	uint32_t index;
	uint16_t unit;
	int is_index;

	/* The length (the heap's common key). */
	*found = 0;
	*result = VM_VALUE_UNDEFINED;
	length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);
	if (key == length_key) {
		*result = vm_value_int32((int32_t)string->length);
		*found = 1;
		return 0;
	}

	/* A character is a one-unit string. */
	is_index = vm_value_is_array_index(key, &index);
	if (is_index && index < string->length) {
		unit = vm_string_at(string, index);
		character = vm_string_from_unit(realm->heap, unit);
		if (character == NULL)
			return ENOMEM;
		*result = vm_value_cell(character);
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

/* Evaluate instanceof while the public wrapper owns both operands across all property methods. */
static int
access_instanceof(
	struct vm_realm *realm,
	vm_value value,
	vm_value constructor,
	vm_value *result)
{
	vm_value method;
	vm_value answer;
	vm_value builtin;
	int ordinary;
	int truth;
	int callable;
	int is_object;
	int status;

	/* An object's Symbol.hasInstance answers for it, unless it is Function.prototype's own. */
	*result = VM_VALUE_FALSE;
	is_object = vm_value_is_object(constructor);
	if (is_object) {
		status = vm_get_method(realm, constructor, vm_symbol_key(realm, VM_SYMBOL_HAS_INSTANCE), &method);
		if (status != 0)
			return status;
		ordinary = 0;
		if (realm->intrinsics[VM_INTRINSIC_HAS_INSTANCE] != NULL) {
			builtin = vm_value_cell(realm->intrinsics[VM_INTRINSIC_HAS_INSTANCE]);
			if (method == builtin)
				ordinary = 1;
		}

		/* A method of its own is called, its answer made a boolean. */
		if (method != VM_VALUE_UNDEFINED &&
		    !ordinary) {
			status = vm_call(realm, method, constructor, &value, 1, &answer);
			if (status != 0)
				return status;
			truth = vm_to_boolean(answer);
			*result = vm_value_boolean(truth);
			return 0;
		}
	}

	/* Otherwise only a callable right side answers instanceof. */
	callable = vm_value_is_callable(constructor);
	if (!callable) {
		status = vm_throw_type_error(realm, "The right side of 'instanceof' is not callable");
		return status;
	}

	/* The prototype chain answers. */
	status = vm_ordinary_has_instance(realm, constructor, value, result);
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
	vm_value key)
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
		return realm->intrinsics[VM_INTRINSIC_BOOLEAN_PROTOTYPE];

	/* A number. */
	is_number = vm_value_is_number(value);
	if (is_number)
		return realm->intrinsics[VM_INTRINSIC_NUMBER_PROTOTYPE];

	/* A string. */
	is_string = vm_value_is_string(value);
	if (is_string)
		return realm->intrinsics[VM_INTRINSIC_STRING_PROTOTYPE];

	/* A BigInt. */
	if (vm_value_as_bigint(value) != NULL)
		return realm->intrinsics[VM_INTRINSIC_BIGINT_PROTOTYPE];

	/* A symbol. */
	is_symbol = access_is_symbol(value);
	if (is_symbol)
		return realm->intrinsics[VM_INTRINSIC_SYMBOL_PROTOTYPE];

	/* undefined, null. */
	return NULL;
}

/* Assigns a property of a primitive: a setter on its prototype's chain is called with it; anything else is refused. */
static int
access_set_primitive(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value value,
	int strict)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	struct vm_object *prototype;
	vm_value ignored;
	int found;
	int status;

	/* A setter on the prototype's chain. */
	prototype = access_primitive_prototype(realm, base);
	found = 0;
	if (prototype != NULL) {
		found = vm_object_find(prototype, key, &property);
		if (found < 0)
			return vm_lookup_status(found);
	}

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found && (property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
		if (accessor->setter != VM_VALUE_UNDEFINED) {
			status = vm_call(realm, accessor->setter, base, &value, 1, &ignored);
			return status;
		}
	}

	/* Anything else: the primitive takes no property. */
	status = access_refuse(realm, strict, "Cannot create property on primitive value");
	return status;
}

/* Gives a String wrapper its characters (enumerable, read-only) and its length (read-only). */
static int
access_wrap_string(
	struct vm_realm *realm,
	struct vm_object *wrapper,
	struct vm_string *string)
{
	struct vm_string *character;
	vm_value key;
	uint32_t index;
	uint16_t unit;
	int status;

	/* Each character as an index property. */
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		character = vm_string_from_unit(realm->heap, unit);
		if (character == NULL)
			return ENOMEM;
		status = vm_object_define(realm->heap, wrapper, vm_value_int32((int32_t)index), vm_value_cell(character),
		    VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			return status;
	}

	/* The length. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_object_define(realm->heap, wrapper, key, vm_value_int32((int32_t)string->length), 0);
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
	struct vm_object *array,
	const struct vm_descriptor *current,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_descriptor rest;
	struct vm_descriptor latest;
	vm_value length_key;
	double number;
	uint32_t length;
	int refused;
	int found;
	int allowed;
	int status;

	/* The new length, when given: a whole number in uint32's range. */
	*done = 0;
	length_key = vm_common_key(realm->heap, VM_COMMON_KEY_LENGTH);
	rest = *descriptor;
	length = array->length;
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

		/* The value as the number it is. */
		rest.value = vm_value_number((double)length);
	}

	/* Conversion may change the array or make its length read-only; inspect the actual post-conversion descriptor. */
	found = vm_get_own_descriptor(array, length_key, &latest);
	if (found < 0)
		return vm_lookup_status(found);
	if (!found)
		return EINVAL;
	current = &latest;

	/* The change must be allowed as for any property, and a read-only length cannot change. */
	allowed = access_descriptor_allowed(array, 1, current, &rest);
	if (!allowed)
		return 0;
	if ((current->attributes & VM_PROPERTY_WRITABLE) == 0U && length != array->length)
		return 0;

	/* A partial shrink preserves higher deletions and reports Boolean refusal after applying requested writability. */
	refused = 0;
	if (length != array->length) {
		status = vm_array_set_length(realm->heap, array, length);
		if (status == EPERM)
			refused = 1;
		else if (status != 0)
			return status;
	}

	/* A length made read-only stays so. */
	if ((descriptor->has & VM_HAS_WRITABLE) != 0U && (descriptor->attributes & VM_PROPERTY_WRITABLE) == 0U) {
		status = vm_object_define(realm->heap, array, length_key, vm_value_number((double)array->length), 0);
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
	vm_value length_key,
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
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(key), name);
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
			status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(symbol->description), name);
		if (status == 0)
			status = wb_buffer_append_string(name, ")");
		*named = 1;
		return status;
	}
	is_object = vm_value_is_object(key);
	if (!is_object)
		return 0;
	object = (struct vm_object *)vm_value_as_cell(key);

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
		object = (struct vm_object *)vm_value_as_cell(value);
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
		if (to_string == error_to_string)
			error_like = 1;
	}
	if (error_like) {
		status = access_error_name(realm, object, name);
		*named = 1;
		return status;
	}

	/* Another object only when its toString is Object.prototype.toString. */
	if (realm->intrinsics[VM_INTRINSIC_OBJECT_TO_STRING] == NULL)
		return 0;
	if (to_string != vm_value_cell(realm->intrinsics[VM_INTRINSIC_OBJECT_TO_STRING]))
		return 0;

	/* Its constructor must be a function with a name: #<that name>. */
	value = access_data_property(object, vm_common_key(realm->heap, VM_COMMON_KEY_CONSTRUCTOR));
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;
	constructor_cell = vm_value_as_cell(value);
	if (constructor_cell->type != &vm_function_type)
		return 0;
	constructor = (struct vm_function *)constructor_cell;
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
	struct vm_string *own;
	const struct vm_cell *cell;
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
				next = (struct vm_function *)cell;
		}
		target = next;
		bound++;
	}

	/* The target's name: its code's, or a native function's property. */
	own = NULL;
	if (target != NULL && target->bound_target == VM_VALUE_UNDEFINED) {
		if (target->code != NULL)
			own = target->code->name;
		else
			own = vm_function_debug_name(realm->heap, target);
	}
	if (bound == 0U && (own == NULL || own->length == 0U))
		return 0;

	/* #<, each bound, the name and >. */
	status = wb_buffer_append_string(name, "#<");
	for (index = 0; status == 0 && index < bound; index++)
		status = wb_buffer_append_string(name, "bound ");
	if (status == 0 && own != NULL)
		status = vm_string_to_utf8(own, name);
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
	const struct vm_string *error_name;
	const struct vm_string *message;
	vm_value value;
	int is_string;
	int status;

	/* The name, when it is a string. */
	error_name = NULL;
	value = access_data_property(error_object, vm_common_key(realm->heap, VM_COMMON_KEY_NAME));
	is_string = vm_value_is_string(value);
	if (is_string)
		error_name = (const struct vm_string *)vm_value_as_cell(value);

	/* The message, when it is a string. */
	message = NULL;
	value = access_data_property(error_object, vm_key_from_ascii(realm->heap, "message"));
	is_string = vm_value_is_string(value);
	if (is_string)
		message = (const struct vm_string *)vm_value_as_cell(value);

	/* Both with ": " between them, or the one that is not empty. */
	status = 0;
	if (error_name != NULL && error_name->length != 0U) {
		status = vm_string_to_utf8(error_name, name);
		if (status == 0 && message != NULL && message->length != 0U)
			status = wb_buffer_append_string(name, ": ");
	}
	if (status == 0 && message != NULL)
		status = vm_string_to_utf8(message, name);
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
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), name);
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
	vm_value key)
{
	struct vm_property property;
	struct vm_object *holder;
	unsigned depth;
	int found;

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
		holder = holder->prototype;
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
 * so a collection cannot happen and no input needs a tracer.
 */
static int
access_get_plain(
	vm_value base,
	vm_value key,
	vm_value *result)
{
	struct vm_property property;
	struct vm_object *holder;
	int found;

	/* Each object of the chain, from the base. */
	holder = (struct vm_object *)vm_value_as_cell(base);
	while (holder != NULL) {
		/* A Proxy or a native view answers for itself; a global object's value made later is made by the general path. */
		if (holder->kind == VM_KIND_PROXY || holder->native_operations != NULL || (holder->flags & VM_OBJECT_LAZY_SLOTS) != 0U)
			return 0;

		/* The own property, or the prototype's. */
		found = vm_object_get_own_ordinary(holder, key, &property);
		if (!found) {
			holder = holder->prototype;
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

/* Looks up a value using the receiver established by the original access operation. */
static int
access_get_receiver(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value receiver,
	vm_value *result)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	struct vm_object *holder;
	int is_object;
	int is_string;
	int found;
	int ends;
	int status;

	/* undefined and null have no properties. */
	*result = VM_VALUE_UNDEFINED;
	if (base == VM_VALUE_UNDEFINED || base == VM_VALUE_NULL) {
		status = vm_throw_nullish_access(realm, base, key, 0);
		return status;
	}

	/* A string's own length and characters. */
	is_string = vm_value_is_string(base);
	if (is_string) {
		status = access_string_property(realm, (struct vm_string *)vm_value_as_cell(base), key, result, &found);
		if (status != 0)
			return status;
		if (found)
			return 0;
	}

	/* An object's chain, or a primitive's prototype's (the realm has none before its built-ins). */
	is_object = vm_value_is_object(base);
	holder = NULL;
	if (is_object) {
		holder = (struct vm_object *)vm_value_as_cell(base);
	} else {
		holder = access_primitive_prototype(realm, base);
	}

	/* Nothing to look in. */
	if (holder == NULL)
		return 0;

	/* Walk ordinary descriptors until a realm-aware Proxy needs its actual Get operation. */
	found = 0;
	while (holder != NULL) {
		if (holder->kind == VM_KIND_PROXY) {
			status = access_proxy_get(realm, (struct vm_proxy *)holder, key, receiver, result);
			if (status != 0)
				return status;

			/* Succeeded: a Proxy owns the rest of the property lookup. */
			return 0;
		}

		/* An ordinary or native own property; a value made later is made, which may run the built-ins written in the language (no page script) and collect. */
		found = vm_object_get_own(holder, key, &property);
		if (found < 0)
			return vm_lookup_status(found);
		if (found)
			break;

		/* A typed array answers canonical numeric keys itself: an invalid index is undefined, with no prototype lookup. */
		status = vm_object_lookup_ends(holder, key, &ends);
		if (status != 0)
			return status;
		if (ends)
			return 0;
		holder = holder->prototype;
	}

	/* A missing descriptor follows the absence path after errors have been excluded. */
	if (!found)
		return 0;

	/* A data property's value. */
	if ((property.attributes & VM_PROPERTY_ACCESSOR) == 0U) {
		*result = *property.value;
		return 0;
	}

	/* An accessor's getter, called with the original receiver as this (no getter reads undefined). */
	accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
	if (accessor->getter == VM_VALUE_UNDEFINED)
		return 0;
	if (access_fixed_getter(accessor->getter, receiver, result))
		return 0;
	status = vm_call(realm, accessor->getter, receiver, NULL, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the getter's result. */
	return 0;
}

/* Executes Proxy [[Get]] while preserving original protocol values through trap-driven revocation and collection. */
static int
access_proxy_get(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value key,
	vm_value receiver,
	vm_value *result)
{
	struct vm_cell *roots[8];
	struct vm_descriptor descriptor;
	struct vm_string *string;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value trap_key;
	vm_value args[3];
	vm_value produced;
	vm_value method_key;
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_symbol;
	int found;
	int equal;
	int status;

	/* Snapshot target and handler before any script can revoke the Proxy. */
	target = proxy->target;
	handler = proxy->handler;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &proxy->object.cell;
	roots[2] = NULL;
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[2] = vm_value_as_cell(target);
	roots[3] = NULL;
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[3] = vm_value_as_cell(handler);
	roots[4] = NULL;
	is_cell = vm_value_is_cell(receiver);
	if (is_cell)
		roots[4] = vm_value_as_cell(receiver);
	roots[5] = NULL;
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		roots[5] = vm_value_as_cell(key);
	roots[6] = NULL;
	roots[7] = NULL;
	registered = 0;
	for (index = 0; index < 8U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_get_receiver(realm, target, key, receiver, result);
		goto cleanup;
	}

	/* A trap getter may have returned a function retained only by this native frame. */
	roots[6] = vm_value_as_cell(method);
	trap_key = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_to_string(realm, key, &string);
		if (status != 0)
			goto cleanup;
		trap_key = vm_value_cell(string);
		roots[5] = &string->cell;
	}

	/* A property trap receives the actual target, a string or symbol key, and the original receiver. */
	args[0] = target;
	args[1] = trap_key;
	args[2] = receiver;
	status = vm_call(realm, method, handler, args, 3, &produced);
	if (status != 0)
		goto cleanup;
	is_cell = vm_value_is_cell(produced);
	if (is_cell)
		roots[7] = vm_value_as_cell(produced);

	/* Invariants use the original target even if the trap revoked its Proxy. */
	status = vm_get_own_property(realm, (struct vm_object *)vm_value_as_cell(target), key, &descriptor, &found);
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
	/* Keep no registrations referring to expired C stack slots. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve an abrupt outcome after releasing this frame's ownership. */
	if (status != 0)
		return status;

	/* Succeeded: the original receiver's read produced the validated value. */
	return 0;
}

/* Marks one active native property frame while a getter or Proxy trap runs the collector. */
static void
access_read_trace(
	struct vm_heap *heap,
	void *context)
{
	struct access_read_roots *roots;

	/* Managed realms need the same explicit ownership as the input and receiver values. */
	roots = context;
	if (roots->realm->managed)
		vm_heap_mark(heap, &roots->realm->cell);
	vm_heap_mark_value(heap, roots->base);
	vm_heap_mark_value(heap, roots->key);
	vm_heap_mark_value(heap, roots->receiver);
}

/* Walks ordinary own descriptors until a Proxy owns the rest of the HasProperty operation. */
static int
access_has_property(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	int *found)
{
	uint32_t attributes;
	int present;
	int ends;
	int status;

	/* Presence never invokes an ordinary accessor's getter. */
	*found = 0;
	while (object != NULL) {
		if (object->kind == VM_KIND_PROXY) {
			status = access_proxy_has(realm, (struct vm_proxy *)object, key, found);
			if (status != 0)
				return status;

			/* Succeeded: the Proxy supplies the remaining chain's answer. */
			return 0;
		}

		/* Ordinary native hooks report presence without running script; a value made later is not made. */
		present = vm_object_get_own_attributes(object, key, &attributes);
		if (present < 0)
			return -present;
		if (present) {
			*found = 1;
			return 0;
		}

		/* A typed array answers canonical numeric keys itself: an invalid index is absent, with no prototype lookup. */
		status = vm_object_lookup_ends(object, key, &ends);
		if (status != 0)
			return status;
		if (ends)
			return 0;

		/* A missing own descriptor continues on the ordinary prototype chain. */
		object = object->prototype;
	}

	/* Succeeded: no object on the chain supplies this property. */
	return 0;
}

/* Executes Proxy [[HasProperty]] without allowing traps to hide fixed or nonextensible own properties. */
static int
access_proxy_has(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value key,
	int *found)
{
	struct vm_cell *roots[6];
	struct vm_descriptor descriptor;
	struct vm_object *object;
	struct vm_string *string;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value trap_key;
	vm_value args[2];
	vm_value produced;
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_symbol;
	int present;
	int extensible;
	int truth;
	int status;

	/* Revocation during method lookup cannot retire the operation's original protocol participants. */
	*found = 0;
	target = proxy->target;
	handler = proxy->handler;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &proxy->object.cell;
	roots[2] = NULL;
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[2] = vm_value_as_cell(target);
	roots[3] = NULL;
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[3] = vm_value_as_cell(handler);
	roots[4] = NULL;
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		roots[4] = vm_value_as_cell(key);
	roots[5] = NULL;
	registered = 0;
	for (index = 0; index < 6U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_has_property(realm, (struct vm_object *)vm_value_as_cell(target), key, found);
		goto cleanup;
	}

	/* The trap may be a fresh function returned only to this native frame. */
	roots[5] = vm_value_as_cell(method);
	trap_key = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_to_string(realm, key, &string);
		if (status != 0)
			goto cleanup;
		trap_key = vm_value_cell(string);
		roots[4] = &string->cell;
	}

	/* Has receives exactly the actual target and a string-or-symbol property key. */
	args[0] = target;
	args[1] = trap_key;
	status = vm_call(realm, method, handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (truth) {
		*found = 1;
		status = 0;
		goto cleanup;
	}

	/* A false result inspects the original target after the trap's changes. */
	object = (struct vm_object *)vm_value_as_cell(target);
	status = vm_get_own_property(realm, object, key, &descriptor, &present);
	if (status != 0)
		goto cleanup;

	/* Only an existing own property constrains a false has result. */
	if (present) {
		if ((descriptor.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
			status = vm_throw_type_error(realm, "Proxy has trap hid a fixed own property");
			goto cleanup;
		}

		/* A nonextensible target also keeps its configurable own properties visible. */
		status = vm_is_extensible(realm, object, &extensible);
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
	/* Unregister only slots acquired before an allocation or trap failure. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Propagate the original failure after releasing this native frame's roots. */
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
	vm_value object,
	unsigned which,
	uint32_t flag,
	struct vm_descriptor *descriptor,
	vm_value *value)
{
	struct vm_object *holder;
	vm_value key;
	vm_value has;
	uint32_t slot;
	uint32_t attributes;
	int plain;
	int found;
	int status;

	/* The field's name, an atom made with the heap. */
	key = vm_common_key(realm->heap, which);

	/* Walks the chain while its objects store their own properties; the first object that does not, or an accessor, takes the general way below. */
	holder = (struct vm_object *)vm_value_as_cell(object);
	while (holder != NULL) {
		/* A Proxy, a native view or a value made later answers for itself, and so does a typed array. */
		plain = access_cache_plain(holder);
		if (!plain || holder->kind == VM_KIND_TYPED_ARRAY)
			break;

		/* The object's own property of the name, if it has one. */
		found = vm_shape_find(holder->shape, key, &slot, &attributes);
		if (found) {
			if ((attributes & VM_PROPERTY_ACCESSOR) != 0U)
				break;

			/* Succeeded: the descriptor has the data property's value. */
			*value = holder->slots[slot];
			descriptor->has |= flag;
			return 0;
		}

		/* The next object of the chain. */
		holder = holder->prototype;
	}

	/* Succeeded: no object of the whole chain has the field. */
	if (holder == NULL)
		return 0;

	/* Whether it has the field. */
	status = vm_in(realm, key, object, &has);
	if (status != 0)
		return status;
	if (has != VM_VALUE_TRUE)
		return 0;

	/* The field's value. */
	status = vm_get(realm, object, key, value);
	if (status != 0)
		return status;

	/* Succeeded: the descriptor has it. */
	descriptor->has |= flag;
	return 0;
}

/* Defines one ordinary data field while the surrounding descriptor frame owns both object and value. */
static int
access_descriptor_put(
	struct vm_realm *realm,
	struct vm_object *object,
	unsigned which,
	vm_value value)
{
	vm_value key;
	int status;

	/* Representation field names are ordinary interned string keys, made with the heap. */
	key = vm_common_key(realm->heap, which);
	status = vm_object_define(realm->heap, object, key, value, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the output field is writable, enumerable and configurable. */
	return 0;
}

/* Marks only descriptor payloads whose presence flags make their C slots meaningful. */
static void
access_descriptor_trace(
	struct vm_heap *heap,
	void *context)
{
	struct access_descriptor_roots *roots;
	const struct vm_descriptor *descriptor;

	/* The managed owner, input object and unpublished result belong to this conversion frame. */
	roots = context;
	if (roots->realm->managed)
		vm_heap_mark(heap, &roots->realm->cell);
	vm_heap_mark_value(heap, roots->source);
	vm_heap_mark_value(heap, roots->made);

	/* Undefined descriptors have no payload storage to inspect. */
	descriptor = roots->descriptor;
	if (descriptor == NULL)
		return;
	if ((descriptor->has & VM_HAS_VALUE) != 0U)
		vm_heap_mark_value(heap, descriptor->value);
	if ((descriptor->has & VM_HAS_GET) != 0U)
		vm_heap_mark_value(heap, descriptor->getter);
	if ((descriptor->has & VM_HAS_SET) != 0U)
		vm_heap_mark_value(heap, descriptor->setter);

	/* Succeeded: absent descriptor slots were never read as values. */
	return;
}

/* Executes Proxy own-descriptor lookup with snapshots taken before descriptor conversion can mutate the target. */
static int
access_proxy_get_own(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value key,
	struct vm_descriptor *descriptor,
	int *found)
{
	struct vm_cell *roots[8];
	struct access_descriptor_roots current_roots;
	struct access_descriptor_roots result_roots;
	struct vm_descriptor current;
	struct vm_object *target_object;
	struct vm_string *string;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value trap_key;
	vm_value produced;
	vm_value args[2];
	unsigned index;
	unsigned registered;
	int current_registered;
	int result_registered;
	int is_cell;
	int is_object;
	int is_symbol;
	int present;
	int extensible;
	int allowed;
	int status;

	/* Absent target descriptors have no payload slots for the snapshot tracer to inspect. */
	memset(&current, 0, sizeof(current));

	/* Preserve the original target and handler even if a getter or trap revokes the record. */
	target = proxy->target;
	handler = proxy->handler;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &proxy->object.cell;
	roots[2] = NULL;
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[2] = vm_value_as_cell(target);
	roots[3] = NULL;
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[3] = vm_value_as_cell(handler);
	roots[4] = NULL;
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		roots[4] = vm_value_as_cell(key);
	roots[5] = NULL;
	roots[6] = NULL;
	roots[7] = NULL;
	registered = 0;
	current_registered = 0;
	result_registered = 0;
	for (index = 0; index < 8U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_get_own_property(realm, (struct vm_object *)vm_value_as_cell(target), key, descriptor, found);
		goto cleanup;
	}

	/* Retain a fresh callable trap and turn internal integer indices into script-visible strings. */
	roots[5] = vm_value_as_cell(method);
	trap_key = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_to_string(realm, key, &string);
		if (status != 0)
			goto cleanup;
		trap_key = vm_value_cell(string);
		roots[6] = &string->cell;
	}

	/* The trap receives only the original target and normalized property key with handler as this. */
	args[0] = target;
	args[1] = trap_key;
	status = vm_call(realm, method, handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	is_cell = vm_value_is_cell(produced);
	if (is_cell)
		roots[7] = vm_value_as_cell(produced);
	is_object = vm_value_is_object(produced);
	if (!is_object && produced != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Proxy descriptor trap must return an object or undefined");
		goto cleanup;
	}

	/* Target observation precedes all getters on the returned descriptor object. */
	target_object = (struct vm_object *)vm_value_as_cell(target);
	status = vm_get_own_property(realm, target_object, key, &current, &present);
	if (status != 0)
		goto cleanup;
	/* Target extent callbacks may revoke or mutate its graph, so retain all flagged snapshot payloads first. */
	current_roots.realm = realm;
	current_roots.source = VM_VALUE_UNDEFINED;
	current_roots.descriptor = &current;
	current_roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &current_roots);
	if (status != 0)
		goto cleanup;
	current_registered = 1;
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
		status = vm_is_extensible(realm, target_object, &extensible);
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
	status = vm_is_extensible(realm, target_object, &extensible);
	if (status != 0)
		goto cleanup;

	/* The original trap output and every converted field survive descriptor getters independently. */
	result_roots.realm = realm;
	result_roots.source = produced;
	result_roots.descriptor = descriptor;
	result_roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &result_roots);
	if (status != 0)
		goto cleanup;
	result_registered = 1;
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
	/* Retire snapshot and output tracers before the stack descriptor storage leaves this frame. */
	if (result_registered)
		vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &result_roots);
	if (current_registered)
		vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &current_roots);
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve errors without publishing a partially checked descriptor. */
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
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *done)
{
	struct vm_cell *roots[8];
	struct access_descriptor_roots input_roots;
	struct access_descriptor_roots current_roots;
	struct vm_descriptor current;
	struct vm_object *target_object;
	struct vm_string *string;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value trap_key;
	vm_value representation;
	vm_value produced;
	vm_value args[3];
	unsigned index;
	unsigned registered;
	int input_registered;
	int current_registered;
	int depth_owned;
	int is_cell;
	int is_symbol;
	int truth;
	int present;
	int extensible;
	int setting_fixed;
	int allowed;
	int status;

	/* No absent target descriptor exposes uninitialized payloads to its eventual snapshot tracer. */
	memset(&current, 0, sizeof(current));

	/* Snapshot protocol participants and clear the Boolean output before any observable method read. */
	*done = 0;
	target = proxy->target;
	handler = proxy->handler;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &proxy->object.cell;
	roots[2] = NULL;
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[2] = vm_value_as_cell(target);
	roots[3] = NULL;
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[3] = vm_value_as_cell(handler);
	roots[4] = NULL;
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		roots[4] = vm_value_as_cell(key);
	roots[5] = NULL;
	roots[6] = NULL;
	roots[7] = NULL;
	registered = 0;
	input_registered = 0;
	current_registered = 0;
	depth_owned = 0;
	for (index = 0; index < 8U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Retain flagged original input values independently of the separately mutable trap argument object. */
	input_roots.realm = realm;
	input_roots.source = VM_VALUE_UNDEFINED;
	input_roots.descriptor = descriptor;
	input_roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &input_roots);
	if (status != 0)
		goto cleanup;
	input_registered = 1;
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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_define_own_property(realm, (struct vm_object *)vm_value_as_cell(target), key, descriptor, done);
		goto cleanup;
	}

	/* Retain a fresh method and normalize internal indices without altering symbol identity. */
	roots[5] = vm_value_as_cell(method);
	trap_key = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_to_string(realm, key, &string);
		if (status != 0)
			goto cleanup;
		trap_key = vm_value_cell(string);
		roots[6] = &string->cell;
	}

	/* A trap sees exactly the present descriptor fields as ordinary writable data properties. */
	status = vm_from_property_descriptor(realm, descriptor, &representation);
	if (status != 0)
		goto cleanup;
	roots[7] = vm_value_as_cell(representation);
	args[0] = target;
	args[1] = trap_key;
	args[2] = representation;
	status = vm_call(realm, method, handler, args, 3, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		status = 0;
		goto cleanup;
	}

	/* Successful traps are constrained by the original target's state after the trap has run. */
	target_object = (struct vm_object *)vm_value_as_cell(target);
	status = vm_get_own_property(realm, target_object, key, &current, &present);
	if (status != 0)
		goto cleanup;

	/* Extent traps may sever the target's last payload owner while compatibility still needs the original descriptor. */
	current_roots.realm = realm;
	current_roots.source = VM_VALUE_UNDEFINED;
	current_roots.descriptor = &current;
	current_roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &current_roots);
	if (status != 0)
		goto cleanup;
	current_registered = 1;
	status = vm_is_extensible(realm, target_object, &extensible);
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
	/* The original descriptor pointer and depth ownership end with this native frame. */
	if (depth_owned)
		realm->property_depth--;
	if (current_registered)
		vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &current_roots);
	if (input_registered)
		vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &input_roots);
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve errors without changing refusal into successful definition. */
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
	struct vm_object *object,
	vm_value key,
	struct vm_descriptor *descriptor,
	int *found)
{
	struct vm_property property;
	int present;
	int status;

	/* Objects without a native view, and Proxies, use the ordinary operation. */
	if (object->kind == VM_KIND_PROXY || object->native_operations == NULL || object->native_operations->get_own == NULL) {
		status = vm_get_own_property(realm, object, key, descriptor, found);
		return status;
	}

	/* The hook is called once: a named property is no own property for the assignment. */
	present = object->native_operations->get_own(object, key, &property);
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
	 * (a global object among them) are never made later.
	 */
	present = vm_object_get_own_ordinary(object, key, &property);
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

/* Applies ordinary receiver-aware Set without invoking a getter or losing the target descriptor snapshot. */
static int
access_set_receiver(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	vm_value value,
	vm_value receiver,
	int *done)
{
	struct access_descriptor_roots roots;
	struct vm_descriptor current;
	struct vm_descriptor existing;
	struct vm_descriptor change;
	struct vm_object *receiver_object;
	struct vm_object *holder;
	vm_value ignored;
	int present;
	int is_object;
	int status;

	/* A native descriptor may expose a transient accessor that no ordinary heap property owns. */
	memset(&current, 0, sizeof(current));
	roots.realm = realm;
	roots.source = VM_VALUE_UNDEFINED;
	roots.descriptor = &current;
	roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &roots);
	if (status != 0)
		return status;

	/* Ordinary holders are walked without nesting; only an object with its own [[Set]] owns the rest of the assignment. */
	holder = object;
	for (;;) {
		/* The holder whose descriptor is read stays owned by this frame while a native view allocates. */
		roots.source = vm_value_cell(holder);
		status = access_set_own_property(realm, holder, key, &current, &present);
		if (status != 0)
			goto cleanup;
		if (present || holder->prototype == NULL)
			break;
		holder = holder->prototype;

		/* A Proxy or a TypedArray prototype answers with its own [[Set]] and the original receiver. */
		if (access_set_exotic(holder)) {
			status = vm_set_receiver(realm, holder, key, value, receiver, done);
			goto cleanup;
		}
	}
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
		is_object = vm_value_is_object(receiver);
		if (!is_object) {
			status = 0;
			goto cleanup;
		}

		/* Receiver reflection is a real internal operation and can run its own Proxy trap. */
		receiver_object = (struct vm_object *)vm_value_as_cell(receiver);
		status = vm_get_own_property(realm, receiver_object, key, &existing, &present);
		if (status != 0)
			goto cleanup;
		if (present) {
			if ((existing.has & VM_HAS_GET) != 0U || (existing.attributes & VM_PROPERTY_WRITABLE) == 0U) {
				status = 0;
				goto cleanup;
			}
		}

		/* Existing writable data changes only its value; new receiver properties receive all default attributes. */
		memset(&change, 0, sizeof(change));
		change.has = VM_HAS_VALUE;
		change.value = value;
		if (!present) {
			change.has |= VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
			change.attributes = VM_PROPERTY_DEFAULT;
		}

		/* Array receivers and Proxy receivers apply their actual DefineOwnProperty rules. */
		status = vm_define_own_property(realm, receiver_object, key, &change, done);
		goto cleanup;
	}

	/* Getter-only accessors refuse assignment without observing the receiver's descriptor. */
	if (current.setter == VM_VALUE_UNDEFINED) {
		status = 0;
		goto cleanup;
	}

	/* A setter receives exactly one original value and the original receiver; its return value is ignored. */
	status = vm_call(realm, current.setter, receiver, &value, 1, &ignored);
	if (status != 0)
		goto cleanup;
	*done = 1;

cleanup:
	/* Retire the snapshot tracer before its descriptor storage leaves this native frame. */
	vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &roots);
	if (status != 0)
		return status;

	/* Succeeded: done preserves accepted assignment versus Boolean refusal. */
	return 0;
}

/* Marks the original write value together with the realm, base, key and receiver of its native frame. */
static void
access_write_trace(
	struct vm_heap *heap,
	void *context)
{
	struct access_write_roots *roots;

	/* Reuse the read-frame protocol for the shared input graph. */
	roots = context;
	access_read_trace(heap, &roots->read);
	vm_heap_mark_value(heap, roots->value);

	/* Succeeded: a sole write value remains live even after the script trap has returned. */
	return;
}

/* Executes Proxy Set while keeping original target, handler, value and receiver through revocation and collection. */
static int
access_proxy_set(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value key,
	vm_value value,
	vm_value receiver,
	int *done)
{
	struct vm_cell *roots[6];
	struct vm_descriptor current;
	struct vm_string *string;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value trap_key;
	vm_value produced;
	vm_value args[4];
	unsigned index;
	unsigned registered;
	int is_cell;
	int is_symbol;
	int truth;
	int present;
	int same;
	int status;

	/* The surrounding write frame retains key, value and receiver while this frame snapshots protocol participants. */
	target = proxy->target;
	handler = proxy->handler;
	roots[0] = NULL;
	if (realm->managed)
		roots[0] = &realm->cell;
	roots[1] = &proxy->object.cell;
	roots[2] = NULL;
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[2] = vm_value_as_cell(target);
	roots[3] = NULL;
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[3] = vm_value_as_cell(handler);
	roots[4] = NULL;
	roots[5] = NULL;
	registered = 0;
	for (index = 0; index < 6U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_set_receiver(realm, (struct vm_object *)vm_value_as_cell(target), key, value, receiver, done);
		goto cleanup;
	}

	/* Retain a fresh trap and preserve symbol identity while exposing internal integer keys as strings. */
	roots[4] = vm_value_as_cell(method);
	trap_key = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_to_string(realm, key, &string);
		if (status != 0)
			goto cleanup;
		trap_key = vm_value_cell(string);
		roots[5] = &string->cell;
	}

	/* The handler receives the target, normalized key, original value and original receiver as four arguments. */
	args[0] = target;
	args[1] = trap_key;
	args[2] = value;
	args[3] = receiver;
	status = vm_call(realm, method, handler, args, 4, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		status = 0;
		goto cleanup;
	}

	/* Truthy traps must respect the original target's own descriptor as observed after the trap. */
	status = vm_get_own_property(realm, (struct vm_object *)vm_value_as_cell(target), key, &current, &present);
	if (status != 0)
		goto cleanup;
	if (present && (current.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		if ((current.has & VM_HAS_VALUE) != 0U && (current.attributes & VM_PROPERTY_WRITABLE) == 0U) {
			same = vm_same_value(value, current.value);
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
	/* The surrounding write frame remains active until every original protocol snapshot has been retired. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve abrupt completion instead of reporting Boolean success. */
	if (status != 0)
		return status;

	/* Succeeded: done distinguishes accepted assignment from a false trap result. */
	return 0;
}

/* Applies fixed-buffer integer-index Set while distinguishing conversion order for identical and different receivers. */
static int
access_set_typed(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	vm_value value,
	vm_value receiver,
	int *done)
{
	struct vm_cell *converted_root;
	struct vm_property property;
	struct vm_descriptor change;
	vm_value converted;
	double number;
	int canonical;
	int same;
	int present;
	int is_cell;
	int status;

	/* The outer write frame owns original inputs; this slot owns a fresh converted BigInt before native validity reads. */
	converted_root = NULL;
	status = vm_heap_add_root_fast(realm->heap, &converted_root);
	if (status != 0)
		return status;
	status = vm_canonical_numeric_index(key, &number, &canonical);
	if (status != 0)
		goto cleanup;
	if (!canonical) {
		status = access_set_receiver(realm, object, key, value, receiver, done);
		goto cleanup;
	}

	/* A real TypedArray exposes pure integer-index validity through its own native policy. */
	if (object->native_operations == NULL || object->native_operations->get_own == NULL) {
		status = EINVAL;
		goto cleanup;
	}

	/* Identical receivers convert first, even when the numeric index is invalid or out of range. */
	same = vm_same_value(vm_value_cell(object), receiver);
	if (same) {
		converted = VM_VALUE_UNDEFINED;
		if ((object->flags & VM_OBJECT_TYPED_BIGINT) != 0U) {
			status = vm_to_bigint(realm, value, &converted);
			if (status != 0)
				goto cleanup;
		} else {
			status = vm_to_number(realm, value, &number);
			if (status != 0)
				goto cleanup;
			converted = vm_value_number(number);
		}

		/* Preserve the sole converted value through subsequent native collection and metadata observation. */
		is_cell = vm_value_is_cell(converted);
		if (is_cell)
			converted_root = vm_value_as_cell(converted);
		present = object->native_operations->get_own(object, key, &property);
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
		memset(&change, 0, sizeof(change));
		change.has = VM_HAS_VALUE;
		change.value = converted;
		status = vm_define_own_property(realm, object, key, &change, done);
		goto cleanup;
	}

	/* A distinct receiver checks integer-index validity before any value conversion. */
	present = object->native_operations->get_own(object, key, &property);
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
	/* The temporary conversion owner retires before the surrounding write frame. */
	vm_heap_remove_root_fast(realm->heap, &converted_root);
	if (status != 0)
		return status;

	/* Succeeded: done distinguishes ordinary refusal from accepted integer-index assignment. */
	return 0;
}

/* Converts fixed-buffer TypedArray descriptors in the realm before calling pure native storage policy. */
static int
access_define_typed(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	struct access_descriptor_roots input_roots;
	struct access_descriptor_roots converted_roots;
	struct vm_descriptor converted;
	struct vm_property property;
	struct vm_cell *key_root;
	double number;
	int input_registered;
	int converted_registered;
	int canonical;
	int present;
	int native_handled;
	int is_cell;
	int status;

	/* A direct native caller can supply a sole target, key or flagged payload with no embedding roots. */
	*handled = 0;
	*done = 0;
	input_registered = 0;
	converted_registered = 0;
	key_root = NULL;
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		key_root = vm_value_as_cell(key);
	status = vm_heap_add_root_fast(realm->heap, &key_root);
	if (status != 0)
		return status;
	input_roots.realm = realm;
	input_roots.source = vm_value_cell(object);
	input_roots.descriptor = descriptor;
	input_roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &input_roots);
	if (status != 0)
		goto cleanup;
	input_registered = 1;
	status = vm_canonical_numeric_index(key, &number, &canonical);
	if (status != 0)
		goto cleanup;
	if (!canonical) {
		status = 0;
		goto cleanup;
	}

	/* Canonical numeric keys belong exclusively to integer-index policy, even when missing. */
	*handled = 1;
	if (object->native_operations == NULL ||
	    object->native_operations->get_own == NULL ||
	    object->native_operations->define == NULL) {
		status = EINVAL;
		goto cleanup;
	}

	/* Index validity is observed before flags or user value conversion. */
	present = object->native_operations->get_own(object, key, &property);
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

	/* Copy only present metadata and initialize every payload before exposing the converted descriptor tracer. */
	memset(&converted, 0, sizeof(converted));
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
	converted_roots.realm = realm;
	converted_roots.source = VM_VALUE_UNDEFINED;
	converted_roots.descriptor = &converted;
	converted_roots.made = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_descriptor_trace, &converted_roots);
	if (status != 0)
		goto cleanup;
	converted_registered = 1;
	if ((object->flags & VM_OBJECT_TYPED_BIGINT) != 0U) {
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
	status = object->native_operations->define(NULL, object, key, &converted, &native_handled, done);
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
	/* Retire converted and original descriptor owners before their stack storage leaves this operation. */
	if (converted_registered)
		vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &converted_roots);
	if (input_registered)
		vm_heap_remove_tracer_fast(realm->heap, access_descriptor_trace, &input_roots);
	vm_heap_remove_root_fast(realm->heap, &key_root);
	if (status != 0)
		return status;

	/* Succeeded: handled distinguishes integer-index policy from ordinary fallback and done preserves refusal. */
	return 0;
}

/* Owns a realm and input across extensibility traps and script-free native policy collections. */
static int
access_extensibility(
	struct vm_realm *realm,
	struct vm_object *object,
	int prevent,
	int *result)
{
	struct access_read_roots roots;
	int status;

	/* Even a recursion-limit error may allocate while this frame is the only owner. */
	*result = 0;
	roots.realm = realm;
	roots.base = vm_value_cell(object);
	roots.key = VM_VALUE_UNDEFINED;
	roots.receiver = VM_VALUE_UNDEFINED;
	status = vm_heap_add_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;
	if (realm->property_depth >= ACCESS_RECURSION_MAX) {
		status = vm_throw_range_error(realm, "Maximum property recursion exceeded");
		vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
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

	/* Native callbacks never execute script; their collections still require this complete input frame. */
	realm->property_depth--;
	vm_heap_remove_tracer_fast(realm->heap, access_read_trace, &roots);
	if (status != 0)
		return status;

	/* Succeeded: both operation depth and collector ownership have returned to their caller's state. */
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
	struct vm_cell *roots[3];
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value produced;
	const char *name;
	unsigned registered;
	unsigned index;
	int is_cell;
	int truth;
	int target_extensible;
	int status;

	/* Reentrant revocation cannot discard either original protocol participant. */
	target = proxy->target;
	handler = proxy->handler;
	memset(roots, 0, sizeof(roots));
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[0] = vm_value_as_cell(target);
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[1] = vm_value_as_cell(handler);
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		if (prevent)
			status = vm_prevent_extensions(realm, (struct vm_object *)vm_value_as_cell(target), result);
		else
			status = vm_is_extensible(realm, (struct vm_object *)vm_value_as_cell(target), result);
		goto cleanup;
	}

	/* The trap can be fresh and otherwise owned only by this native call frame. */
	roots[2] = vm_value_as_cell(method);
	status = vm_call(realm, method, handler, &target, 1, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (prevent && !truth) {
		/* A refused prevention never queries or changes its target after the trap. */
		status = 0;
		goto cleanup;
	}

	/* Extensibility is observed after the trap's changes, using the target's actual internal method. */
	status = vm_is_extensible(realm, (struct vm_object *)vm_value_as_cell(target), &target_extensible);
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
	/* Release only acquired root registrations on every fallback, trap and error path. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve the original abrupt outcome after retiring snapshots and fresh method ownership. */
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
	vm_value key,
	int *deleted)
{
	struct vm_cell *roots[5];
	struct vm_descriptor current;
	struct vm_object *target_object;
	struct vm_string *string;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value trap_key;
	vm_value args[2];
	vm_value produced;
	unsigned registered;
	unsigned index;
	int is_cell;
	int is_symbol;
	int truth;
	int present;
	int extensible;
	int status;

	/* The outer operation owns realm and original input; these snapshots survive reentrant revocation. */
	target = proxy->target;
	handler = proxy->handler;
	memset(roots, 0, sizeof(roots));
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[0] = vm_value_as_cell(target);
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[1] = vm_value_as_cell(handler);
	is_cell = vm_value_is_cell(key);
	if (is_cell)
		roots[2] = vm_value_as_cell(key);
	registered = 0;
	for (index = 0; index < 5U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_delete_property(realm, (struct vm_object *)vm_value_as_cell(target), key, deleted);
		goto cleanup;
	}

	/* Retain a fresh method before converting the internal numeric representation of a property key. */
	roots[3] = vm_value_as_cell(method);
	trap_key = key;
	is_symbol = access_is_symbol(key);
	if (!is_symbol) {
		status = vm_to_string(realm, key, &string);
		if (status != 0)
			goto cleanup;
		trap_key = vm_value_cell(string);
		roots[4] = &string->cell;
	}

	/* The handler receives exactly its original target and string-or-symbol key. */
	args[0] = target;
	args[1] = trap_key;
	status = vm_call(realm, method, handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		/* Refusal never observes the target after the trap. */
		status = 0;
		goto cleanup;
	}

	/* A trap may actually delete or reconfigure its target before this post-trap observation. */
	target_object = (struct vm_object *)vm_value_as_cell(target);
	status = vm_get_own_property(realm, target_object, key, &current, &present);
	if (status != 0)
		goto cleanup;
	if (!present) {
		*deleted = 1;
		status = 0;
		goto cleanup;
	}

	/* Only the descriptor's scalar attributes are needed after this point, never any unrooted payload. */
	if ((current.attributes & VM_PROPERTY_CONFIGURABLE) == 0U) {
		status = vm_throw_type_error(realm, "Proxy deleteProperty trap concealed a fixed own property");
		goto cleanup;
	}

	/* Existing configurable properties of a nonextensible target cannot be concealed either. */
	status = vm_is_extensible(realm, target_object, &extensible);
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
	/* Retire only acquired snapshots and transient key/method roots on all completion paths. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve the original error after releasing the helper's ownership. */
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

	/* The same prototype is no change. */
	if (object->prototype == prototype)
		return 1;

	/* A non-extensible object keeps its prototype. */
	if ((object->flags & VM_OBJECT_NOT_EXTENSIBLE) != 0U)
		return 0;

	/* The object must not be on the new prototype's chain. */
	for (walk = prototype; walk != NULL; walk = walk->prototype) {
		if (walk == object)
			return 0;

		/* Ordinary cycle detection stops before any nonordinary GetPrototypeOf implementation. */
		if (walk->kind == VM_KIND_PROXY)
			break;
	}

	/* Succeeded: the ordinary object now uses its accepted prototype. */
	object->prototype = prototype;
	vm_heap_barrier(heap, &object->cell, prototype);
	return 1;
}

/* Runs Proxy GetPrototypeOf while retaining fresh results through post-trap target observations. */
static int
access_proxy_get_prototype(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value *prototype)
{
	struct vm_cell *roots[4];
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value produced;
	vm_value actual;
	unsigned registered;
	unsigned index;
	int is_cell;
	int is_object;
	int extensible;
	int same;
	int status;

	/* Original participants remain snapshots even if method lookup revokes their Proxy. */
	target = proxy->target;
	handler = proxy->handler;
	memset(roots, 0, sizeof(roots));
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[0] = vm_value_as_cell(target);
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[1] = vm_value_as_cell(handler);
	registered = 0;
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_get_prototype(realm, (struct vm_object *)vm_value_as_cell(target), prototype);
		goto cleanup;
	}

	/* Both fresh methods and their sole returned object need native frame ownership. */
	roots[2] = vm_value_as_cell(method);
	status = vm_call(realm, method, handler, &target, 1, &produced);
	if (status != 0)
		goto cleanup;
	is_object = vm_value_is_object(produced);
	if (!is_object && produced != VM_VALUE_NULL) {
		status = vm_throw_type_error(realm, "Proxy getPrototypeOf trap must return an object or null");
		goto cleanup;
	}

	/* A target's own extensibility operation may execute script, so retain the sole returned object. */
	if (is_object)
		roots[3] = vm_value_as_cell(produced);
	status = vm_is_extensible(realm, (struct vm_object *)vm_value_as_cell(target), &extensible);
	if (status != 0)
		goto cleanup;
	if (!extensible) {
		status = vm_get_prototype(realm, (struct vm_object *)vm_value_as_cell(target), &actual);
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
	/* Release only snapshots and results whose root registrations were acquired. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve a failed trap or invariant after retiring native ownership. */
	if (status != 0)
		return status;

	/* Succeeded: the caller now owns the returned prototype value. */
	return 0;
}

/* Runs Proxy SetPrototypeOf with the requested prototype rooted by its outer native operation frame. */
static int
access_proxy_set_prototype(
	struct vm_realm *realm,
	struct vm_proxy *proxy,
	vm_value prototype,
	int *done)
{
	struct vm_cell *roots[3];
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value args[2];
	vm_value produced;
	vm_value actual;
	unsigned registered;
	unsigned index;
	int is_cell;
	int truth;
	int extensible;
	int same;
	int status;

	/* Reentrant lookup or trap revocation cannot replace the original target or handler. */
	target = proxy->target;
	handler = proxy->handler;
	memset(roots, 0, sizeof(roots));
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[0] = vm_value_as_cell(target);
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[1] = vm_value_as_cell(handler);
	registered = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		if (prototype == VM_VALUE_NULL)
			status = vm_set_prototype(realm, (struct vm_object *)vm_value_as_cell(target), NULL, done);
		else
			status = vm_set_prototype(realm, (struct vm_object *)vm_value_as_cell(target), (struct vm_object *)vm_value_as_cell(prototype), done);
		goto cleanup;
	}

	/* The trap receives exactly the original target and requested object-or-null prototype. */
	roots[2] = vm_value_as_cell(method);
	args[0] = target;
	args[1] = prototype;
	status = vm_call(realm, method, handler, args, 2, &produced);
	if (status != 0)
		goto cleanup;
	truth = vm_to_boolean(produced);
	if (!truth) {
		/* A refused transition never queries its target after the trap. */
		status = 0;
		goto cleanup;
	}

	/* Only nonextensible targets constrain a true trap result to the actual target prototype. */
	status = vm_is_extensible(realm, (struct vm_object *)vm_value_as_cell(target), &extensible);
	if (status != 0)
		goto cleanup;
	if (!extensible) {
		status = vm_get_prototype(realm, (struct vm_object *)vm_value_as_cell(target), &actual);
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
	/* Retire every acquired snapshot and fresh method root regardless of outcome. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Preserve failures after releasing all helper ownership. */
	if (status != 0)
		return status;

	/* Succeeded: done reports the accepted or refused transition. */
	return 0;
}

/* Marks every meaningful key in a native vector, including existing output prefixes. */
static void
access_keys_trace(
	struct vm_heap *heap,
	void *context)
{
	struct wb_vector *keys;
	size_t index;

	/* Unused capacity holds no live values and must never become a collector edge. */
	keys = context;
	for (index = 0; index < keys->count; index++)
		vm_heap_mark_value(heap, ((vm_value *)keys->items)[index]);
}

/* Creates a property-key list from an array-like object without coercing element values into keys. */
static int
access_property_key_list(
	struct vm_realm *realm,
	vm_value source,
	struct wb_vector *keys)
{
	struct vm_cell *current_root;
	struct vm_string *string;
	vm_value length_key;
	vm_value index_key;
	vm_value value;
	vm_value key;
	double number;
	uint64_t length;
	uint64_t index;
	int is_cell;
	int is_object;
	int is_string;
	int is_symbol;
	int status;

	/* The caller retains source and the accumulated vector; this slot owns each fresh intermediate value. */
	current_root = NULL;
	status = vm_heap_add_root_fast(realm->heap, &current_root);
	if (status != 0)
		return status;
	is_object = vm_value_is_object(source);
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

	/* A fresh length object must survive its own valueOf callback and any collection it performs. */
	status = vm_get(realm, source, length_key, &value);
	if (status != 0)
		goto cleanup;
	is_cell = vm_value_is_cell(value);
	if (is_cell)
		current_root = vm_value_as_cell(value);
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		goto cleanup;
	current_root = NULL;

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
			status = vm_to_string(realm, vm_value_number((double)index), &string);
			if (status != 0)
				goto cleanup;
			current_root = &string->cell;
			status = vm_key_from_string(realm->heap, string, &index_key);
			if (status != 0)
				goto cleanup;
			current_root = NULL;
		}

		/* Property-key lists permit only String or Symbol elements, with no object or numeric element coercion. */
		status = vm_get(realm, source, index_key, &value);
		if (status != 0)
			goto cleanup;
		current_root = NULL;
		is_cell = vm_value_is_cell(value);
		if (is_cell)
			current_root = vm_value_as_cell(value);
		is_string = vm_value_is_string(value);
		is_symbol = access_is_symbol(value);
		if (!is_string && !is_symbol) {
			status = vm_throw_type_error(realm, "Proxy ownKeys list elements must be strings or symbols");
			goto cleanup;
		}

		/* Only primitive strings are canonicalized into the VM's index-or-atom representation. */
		key = value;
		if (is_string) {
			status = vm_key_from_string(realm->heap, (struct vm_string *)vm_value_as_cell(value), &key);
			if (status != 0)
				goto cleanup;
		}

		/* The accumulated vector becomes the owner before the next getter may collect or delete earlier values. */
		status = wb_vector_push(keys, &key);
		if (status != 0)
			goto cleanup;
		current_root = NULL;
	}

	/* Every element was evaluated before the caller checks duplicate entries. */
	status = 0;

cleanup:
	/* Neither a length object nor an element may remain retained after this list conversion frame ends. */
	vm_heap_remove_root_fast(realm->heap, &current_root);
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
	struct vm_cell *roots[4];
	struct wb_vector lists[ACCESS_OWN_LIST_COUNT];
	struct vm_descriptor descriptor;
	struct vm_object *target_object;
	vm_value target;
	vm_value handler;
	vm_value method;
	vm_value method_key;
	vm_value produced;
	vm_value key;
	size_t item;
	unsigned index;
	unsigned registered;
	unsigned traced;
	int is_cell;
	int listed;
	int extensible;
	int found;
	int status;

	/* Original participants survive method lookup and trap revocation independently of the outer Proxy record. */
	target = proxy->target;
	handler = proxy->handler;
	memset(roots, 0, sizeof(roots));
	is_cell = vm_value_is_cell(target);
	if (is_cell)
		roots[0] = vm_value_as_cell(target);
	is_cell = vm_value_is_cell(handler);
	if (is_cell)
		roots[1] = vm_value_as_cell(handler);
	registered = 0;
	traced = 0;
	for (index = 0; index < ACCESS_OWN_LIST_COUNT; index++)
		wb_vector_init(&lists[index], sizeof(vm_value));

	/* Every acquired root registration is retired even when a later registration fails. */
	for (index = 0; index < 4U; index++) {
		status = vm_heap_add_root_fast(realm->heap, &roots[index]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* Accumulated keys need native vector ownership across later element getters and target policy collections. */
	for (index = 0; index < ACCESS_OWN_LIST_COUNT; index++) {
		status = vm_heap_add_tracer_fast(realm->heap, access_keys_trace, &lists[index]);
		if (status != 0)
			goto cleanup;
		traced++;
	}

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
	status = vm_get_method(realm, handler, method_key, &method);
	if (status != 0)
		goto cleanup;
	if (method == VM_VALUE_UNDEFINED) {
		status = vm_own_property_keys(realm, (struct vm_object *)vm_value_as_cell(target), keys);
		goto cleanup;
	}

	/* Retain both a fresh trap and its otherwise unowned array-like result. */
	roots[2] = vm_value_as_cell(method);
	status = vm_call(realm, method, handler, &target, 1, &produced);
	if (status != 0)
		goto cleanup;
	is_cell = vm_value_is_cell(produced);
	if (is_cell)
		roots[3] = vm_value_as_cell(produced);
	status = access_property_key_list(realm, produced, &lists[ACCESS_OWN_TRAP_KEYS]);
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
	target_object = (struct vm_object *)vm_value_as_cell(target);
	status = vm_is_extensible(realm, target_object, &extensible);
	if (status != 0)
		goto cleanup;
	status = vm_own_property_keys(realm, target_object, &lists[ACCESS_OWN_TARGET_KEYS]);
	if (status != 0)
		goto cleanup;

	/* Classify every target descriptor before checking any missing key, preserving abrupt-operation order. */
	for (item = 0; item < lists[ACCESS_OWN_TARGET_KEYS].count; item++) {
		key = ((vm_value *)lists[ACCESS_OWN_TARGET_KEYS].items)[item];
		status = vm_get_own_property(realm, target_object, key, &descriptor, &found);
		if (status != 0)
			goto cleanup;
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
	/* Stop tracing vectors before releasing their C storage; unused capacity never retains cells. */
	while (traced != 0U) {
		traced--;
		vm_heap_remove_tracer_fast(realm->heap, access_keys_trace, &lists[traced]);
	}

	/* Every vector was initialized before any fallible registration or script operation. */
	for (index = 0; index < ACCESS_OWN_LIST_COUNT; index++)
		wb_vector_release(&lists[index]);

	/* Original participants and transient trap objects retire after all list storage. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}

	/* Propagate original errors after retiring snapshots, temporary lists and trap results. */
	if (status != 0)
		return status;

	/* Succeeded: the outer frame now owns the complete appended key sequence. */
	return 0;
}
