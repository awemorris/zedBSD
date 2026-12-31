/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WeakRef.
 *
 * A WeakRef is an object of its kind whose internal value is a cell with one
 * ephemeron: the target is its key, and the value is always undefined.  The
 * collector that lets a weak collection's entries go empties the target of a
 * reference in the same way, so deref needs to know nothing of when that was.
 *
 * The job that makes a reference or reads one keeps the target until it ends
 * (vm_kept_add), so what a script sees does not depend on a collection in the
 * middle of it.
 *
 * The heap of vm/heap.c has no such ephemerons: there a reference holds its
 * target, which the language allows.
 */

#define VM_SLOT_API 1

#include "js/builtin.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/*
 * What a WeakRef's internal value is.  It lives as long as its object, may be
 * moved, and is never handed out.
 */
struct weak_ref_cell {
#if VM_HEAP_NEW
	/* The collector links the tables it has reached by this. */
	struct vm_weak_table table;
#else
	struct vm_cell cell;
#endif
	/* The empty value once the target died. */
	vm_value target;
	/* The ephemeron's value: always undefined, so that the target keeps nothing alive through it. */
	vm_value value;
	/* The job the target was last kept for (vm_kept_add). */
	uint64_t kept_epoch;
};

#if VM_HEAP_NEW
/* The ephemeron as the collector sees it: a key, and its value after that. */
_Static_assert(offsetof(struct weak_ref_cell, value) == offsetof(struct weak_ref_cell, target) + sizeof(vm_value), "the value follows the target");
#endif

static void weak_ref_visit(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void weak_ref_span(struct vm_cell *cell, struct vm_weak_span *span);
static void weak_ref_weed(struct vm_cell *cell, size_t died);

/* What the heap asks of a reference: where its one ephemeron is; a target that died leaves nothing to put right. */
static const struct vm_weak_table_type weak_ref_part = {
	weak_ref_span, weak_ref_weed
};

/* The type of a reference's cell: it has nothing but the ephemeron, which the heap comes to after all else. */
static const struct vm_cell_type weak_ref_type = {
	"weak reference", weak_ref_visit, NULL, 0U, NULL, NULL, &weak_ref_part
};
#else
/* The type of a reference's cell, which holds its target. */
static const struct vm_cell_type weak_ref_type = {
	"weak reference", weak_ref_visit, NULL, 0U
};
#endif

static int weak_ref_install(struct vm_realm *realm);
static int weak_ref_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int weak_ref_deref(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int weak_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Installs WeakRef: its constructor with its prototype.
 */
int
js_builtin_install_weakref(
	struct vm_realm *realm)
{
	int error;

	/* The reference to one target. */
	error = weak_ref_install(realm);
	if (error != 0)
		return error;

	/* Succeeded: the scripts of the realm have it. */
	return 0;
}

#if VM_HEAP_NEW
/* Visits nothing: a reference has no slot but those of its ephemeron. */
static void
weak_ref_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	UNUSED_PARAMETER(visitor);
	UNUSED_PARAMETER(cell);
}

/* Tells the heap where the one ephemeron is. */
static void
weak_ref_span(
	struct vm_cell *cell,
	struct vm_weak_span *span)
{
	struct weak_ref_cell *reference;

	/* The target of one that died is the empty value, which the heap passes over. */
	reference = (struct weak_ref_cell *)(void *)cell;
	span->first = &reference->target;
	span->stride = 2U;
	span->count = 1U;
}

/* Does nothing: that the target is empty says all there is to say. */
static void
weak_ref_weed(
	struct vm_cell *cell,
	size_t died)
{
	UNUSED_PARAMETER(cell);
	UNUSED_PARAMETER(died);
}
#else
/* Marks the target, which this heap does not let go of before the reference. */
static void
weak_ref_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct weak_ref_cell *reference;

	/* The one slot there is. */
	reference = (struct weak_ref_cell *)(void *)cell;
	vm_visit_value(visitor, &reference->target);
}
#endif

/* Installs WeakRef on the global object, with deref on its prototype. */
static int
weak_ref_install(
	struct vm_realm *realm)
{
	struct vm_function *constructor;
	vm_value prototype;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);

	/* The prototype, which the realm keeps for the references its scripts make. */
	error = vm_object_new(realm->heap, realm->object_prototype, &prototype);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_WEAK_REF_PROTOTYPE] = vm_object_of(prototype);

	/* The constructor. */
	error = js_builtin_constructor(realm, "WeakRef", 1, weak_call, weak_ref_construct, vm_object_of(prototype), &constructor);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Its one method. */
	error = js_builtin_method(realm, vm_object_of(prototype), "deref", 0, weak_ref_deref);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The name Object.prototype.toString gives a reference. */
	error = js_builtin_tag(realm, vm_object_of(prototype), "WeakRef");
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: WeakRef is installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* WeakRef() without new: a TypeError. */
static int
weak_call(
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

	/* The constructor makes nothing when it is only called. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_throw_type_error(realm, "Constructor requires 'new'");
	return status;
}

/* new WeakRef(target): a reference to the target, which the running job keeps. */
static int
weak_ref_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct weak_ref_cell *reference;
	struct vm_object *prototype;
	struct vm_object *owner;
	struct vm_heap *heap;
	vm_value new_target;
	vm_value object;
	int holdable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Read before any script runs. */
	heap = realm->heap;
	*result = VM_VALUE_UNDEFINED;
	new_target = realm->new_target;

	/* Only what can die may be referred to weakly. */
	holdable = js_can_be_held_weakly(js_argument(args, count, 0));
	if (!holdable) {
		status = vm_throw_type_error(realm, "WeakRef: the target must be an object or a symbol that Symbol.for did not make");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect (the caller has the arguments in slots). */
	vm_pin_local(heap, &object);

	/* The prototype of new.target, whose getter may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WEAK_REF_PROTOTYPE], &prototype);
	if (status != 0)
		return status;

	/* The object, which is no reference before it has its cell. */
	status = vm_object_new(heap, prototype, &object);
	if (status != 0)
		return status;

	/* The cell with the target: nothing below collects. */
	reference = vm_heap_alloc(heap, &weak_ref_type, sizeof(*reference));
	if (reference == NULL)
		return ENOMEM;
	reference->value = VM_VALUE_UNDEFINED;
	vm_write(heap, reference, &reference->target, js_argument(args, count, 0));

	/* The object has it, and is a WeakRef from here on. */
	owner = vm_object_of(object);
	owner->kind = VM_KIND_WEAK_REF;
	vm_write(heap, owner, &owner->internal, vm_value_cell(reference));

	/* The job that made the reference finds the target there until it ends. */
	status = vm_kept_add(heap, reference->target, &reference->kept_epoch);
	if (status != 0)
		return status;

	/* Succeeded: the reference. */
	*result = object;
	return 0;
}

/* WeakRef.prototype.deref(): the target, which the running job keeps from then on, or undefined once it died. */
static int
weak_ref_deref(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct weak_ref_cell *reference;
	struct vm_object *object;
	int is_object;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a WeakRef has a target. */
	*result = VM_VALUE_UNDEFINED;
	object = NULL;
	is_object = vm_value_is_object(this_value);
	if (is_object)
		object = vm_object_of(this_value);
	if (object == NULL || object->kind != VM_KIND_WEAK_REF) {
		status = vm_throw_type_error(realm, "WeakRef.prototype.deref: the receiver is not a WeakRef");
		return status;
	}

	/* A collection emptied it. */
	reference = (struct weak_ref_cell *)(void *)vm_value_as_cell(object->internal);
	if (reference->target == VM_VALUE_EMPTY)
		return 0;

	/* The script finds the same object there until its job ends, whatever collects meanwhile. */
	status = vm_kept_add(realm->heap, reference->target, &reference->kept_epoch);
	if (status != 0)
		return status;

	/* Succeeded: the object in use for the target. */
	*result = vm_value_newest(reference->target);
	return 0;
}
