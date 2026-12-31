/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WeakRef and FinalizationRegistry.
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
 * A FinalizationRegistry's internal value is a cell that is never moved, its
 * state, with the records in memory of its own.  A record is two ephemerons
 * whose values are undefined, one with the target for its key and one with the
 * token, and what the registry holds for the cleanup function.  When the
 * collector empties a target, the state is told (registry_weed) and puts
 * itself among those that wait (vm_finalization_wait), which are roots.  No
 * script runs in the collection: the host calls js_finalization_run_covered
 * in a task of its own.
 *
 * The records with a token are in chains by the token's hash, for unregister.
 * A record is put in one when it is added, and stays in it when its token or
 * its target dies and when its place becomes free, for the collector, which
 * empties the token, does not know the chains: the token says whether a record
 * in a chain is one to be found.  An unregister that comes by takes the others
 * out, and the chains are made anew when the records move.
 *
 * The heap of vm/heap.c has no such ephemerons: there a reference and a
 * registry hold their targets, which the language allows, and no cleanup
 * function is called.
 */

#define VM_SLOT_API 1

#include "js/builtin.h"
#include "base/os-time.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The values of a record in a registry's pairs: the target, undefined, the token, undefined. */
#define REGISTRY_PAIRS		4U

/* Where a record's token is among them. */
#define REGISTRY_TOKEN		2U

/* The bytes of a record in the three arrays of a registry. */
#define REGISTRY_RECORD_BYTES	((REGISTRY_PAIRS + 1U) * sizeof(vm_value) + sizeof(struct registry_link))

/* The records a registry has room for once it is given the first; the room is always a power of two. */
#define REGISTRY_FIRST		8U

/* The most it has room for, whose places a link can name. */
#define REGISTRY_MOST		0x80000000U

/* The end of a chain of records. */
#define REGISTRY_NONE		0xffffffffU

/*
 * A record's place in the chains by which unregister finds the records of a
 * token.  There are as many chains as places, and the array of the links has
 * the first record of each as well: head is that of the chain whose number is
 * the index, and has nothing to do with the record there.
 */
struct registry_link {
	/* The hash of the record's token, as it was registered. */
	uint32_t hash;
	/* The next record of the chain the record is in. */
	uint32_t chain;
	/* The first record of the chain with this number. */
	uint32_t head;
};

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

/*
 * What a FinalizationRegistry's internal value is, its state.  It is never
 * moved, and lives as long as its object, and beyond it while it waits for its
 * calls.
 *
 * A record is one of three things, by its target and by what is held for it:
 * alive with both, dead without the target, its call still to come, and a
 * free place without either.  A token that died, or that was not given, is
 * one no unregister finds.
 */
struct weak_registry {
	/* What the heap knows of it: the lists it is in, and the realm of its calls. */
	struct vm_finalization head;
	struct vm_heap *heap;
	/* The cleanup function. */
	vm_value cleanup;
	/* REGISTRY_PAIRS values a record. */
	vm_value *pairs;
	/* One value a record: what the cleanup function is given, and the empty value in a free place. */
	vm_value *held;
	/* One link a place there is room for. */
	struct registry_link *links;
	/* The places used, the free ones between them included, and those there is room for. */
	size_t count;
	size_t capacity;
	/* How many of the places used are free. */
	size_t free_places;
	/* How many records are dead, and a place no dead one is before. */
	size_t dead;
	size_t scan;
	/* What the heap was told of the arrays (vm_heap_external). */
	size_t tracked_bytes;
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

static void registry_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void registry_finalize(struct vm_heap *heap, struct vm_cell *cell);
#if VM_HEAP_NEW
static void registry_span(struct vm_cell *cell, struct vm_weak_span *span);
static void registry_weed(struct vm_cell *cell, size_t died);

/* What the heap asks of a registry's state: where the records' ephemerons are, and to look at those it has emptied. */
static const struct vm_weak_table_type registry_part = {
	registry_span, registry_weed
};

/* The type of a registry's state, which is not moved: C code and the heap's lists have its address. */
static const struct vm_cell_type registry_type = {
	"finalization registry", registry_visit, registry_finalize, VM_CELL_PRETENURE, NULL, NULL, &registry_part
};
#else
/* The type of a registry's state, which is not moved: C code and the heap's lists have its address. */
static const struct vm_cell_type registry_type = {
	"finalization registry", registry_visit, registry_finalize, VM_CELL_PRETENURE
};
#endif

static int weak_ref_install(struct vm_realm *realm);
static int weak_ref_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int weak_ref_deref(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_install(struct vm_realm *realm);
static int registry_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_register(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int registry_unregister(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct weak_registry *registry_of(vm_value value);
static int registry_make_room(struct weak_registry *registry);
static void registry_trim(struct weak_registry *registry);
static void registry_pack(struct weak_registry *registry);
static int registry_grow(struct weak_registry *registry);
static int registry_resize(struct weak_registry *registry, size_t capacity);
static void registry_chain_all(struct weak_registry *registry);
static void registry_chain(struct weak_registry *registry, size_t index);
static void registry_free_record(struct weak_registry *registry, size_t index);
static int registry_is_dead(const struct weak_registry *registry, size_t index);
static size_t registry_next_dead(struct weak_registry *registry);
static void registry_drop_dead(struct weak_registry *registry);
static int weak_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Installs WeakRef and FinalizationRegistry: each constructor with its
 * prototype.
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

	/* The registry of what to call for targets that died. */
	error = registry_install(realm);
	if (error != 0)
		return error;

	/* Succeeded: the scripts of the realm have both. */
	return 0;
}

/*
 * Calls the cleanup function of the first registry that waits for the realm,
 * for one after another of its records whose target died, until budget_us
 * microseconds have passed.  The records that are left wait again, behind the
 * other registries.
 *
 * Returns 0, VM_THROWN with the realm's exception set when a call threw (the
 * records left wait as well), or another error of the call.
 */
int
js_finalization_run_covered(
	struct vm_cover cover,
	struct vm_realm *realm,
	int64_t budget_us)
{
	struct vm_incumbent_saved saved;
	struct vm_finalization *waiting;
	struct weak_registry *registry;
	struct vm_realm *incumbent;
	struct vm_heap *heap;
	vm_value kept_registry;
	vm_value kept_realm;
	vm_value kept_incumbent;
	vm_value cleanup;
	vm_value held;
	vm_value ignored;
	uint64_t began;
	uint64_t spent;
	size_t index;
	size_t mark;
	int status;

	/* The one that has waited longest. */
	heap = realm->heap;
	waiting = vm_finalization_first(realm);
	if (waiting == NULL)
		return 0;

	/* Keeps in slots what is read after a call. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept_registry);
	vm_pin_local(heap, &kept_realm);
	vm_pin_local(heap, &kept_incumbent);
	vm_pin_local(heap, &cleanup);
	vm_pin_local(heap, &held);
	vm_pin_local(heap, &ignored);

	/* It waits no more, so from here on the slot alone keeps it. */
	registry = (struct weak_registry *)(void *)waiting;
	vm_keep(&kept_registry, registry);
	vm_finalization_rest(heap, waiting);

	/* So does the slot of the realm, when that is a cell. */
	if (realm->managed)
		vm_keep(&kept_realm, realm);

	/* Takes the dead records one by one; a call may add records, take them away, and replace the arrays. */
	began = wb_os_monotonic_ns();
	status = 0;
	for (;;) {
		/* None is left. */
		index = registry_next_dead(registry);
		if (index == registry->count)
			break;

		/* The record is gone before its call, so nothing the call does has it called again. */
		cleanup = registry->cleanup;
		held = registry->held[index];
		registry_free_record(registry, index);

		/* The script that made the registry is the incumbent of its calls, while its realm is there. */
		incumbent = registry->head.incumbent;
		kept_incumbent = VM_VALUE_EMPTY;
		if (incumbent != NULL && incumbent->managed)
			vm_keep(&kept_incumbent, incumbent);

		/* The call. */
		vm_incumbent_enter(heap, incumbent, &saved);
		status = vm_function_call_covered(cover, realm, &cleanup, &vm_undefined_slot, &held, 1, &ignored);
		vm_incumbent_leave(heap, &saved);

		/* The realm was retired in the call: its page is gone, and nothing more is called for it. */
		if (registry->head.realm == NULL) {
			registry_drop_dead(registry);
			break;
		}

		/* What the call threw ends the task. */
		if (status != 0)
			break;

		/* So does the end of its time. */
		spent = (wb_os_monotonic_ns() - began) / 1000U;
		if (spent >= (uint64_t)budget_us)
			break;
	}

	/* What is left waits for a task of its own; a collection in a call may have had the registry wait already. */
	if (registry->dead > 0U && !registry->head.waits)
		vm_finalization_wait(heap, &registry->head);
	else if (registry->dead == 0U && registry->head.waits)
		vm_finalization_rest(heap, &registry->head);

	/* The memory of the many that were called goes back; the places are not walked by every collection from here on. */
	registry_trim(registry);

	/* Reports why the task ended early. */
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the calls the time was enough for were made. */
	return vm_pin_return(heap, mark, 0);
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

/* Visits what a registry holds: the cleanup function, a value for each record, and the realms that are cells. */
static void
registry_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct weak_registry *registry;

	/* The realm was retired while calls were still to come: what they were to be given is held for nothing. */
	registry = (struct weak_registry *)(void *)cell;
	if (registry->head.realm == NULL && registry->dead > 0U)
		registry_drop_dead(registry);

	/* The function, and what it is given; a free place has the empty value. */
	vm_visit_value(visitor, &registry->cleanup);
	vm_visit_values(visitor, registry->held, registry->count);

#if !VM_HEAP_NEW
	/* This heap does not let go of a target or a token before the registry. */
	vm_visit_values(visitor, registry->pairs, registry->count * REGISTRY_PAIRS);
#endif

	/* The realm the function runs in. */
	if (registry->head.realm != NULL && registry->head.realm->managed)
		vm_visit_fixed(visitor, &registry->head.realm->cell);

	/* The one that is its calls' incumbent. */
	if (registry->head.incumbent != NULL && registry->head.incumbent->managed)
		vm_visit_fixed(visitor, &registry->head.incumbent->cell);
}

/* Frees the records with a registry's state; a collection does not call the cleanup function for them. */
static void
registry_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct weak_registry *registry;

	/* The heap's lists have it no more. */
	registry = (struct weak_registry *)(void *)cell;
	vm_finalization_remove(heap, &registry->head);

	/* The memory of the records, which the heap was told of. */
	free(registry->pairs);
	free(registry->held);
	free(registry->links);
	if (registry->tracked_bytes != 0U)
		vm_heap_external(heap, -(ptrdiff_t)registry->tracked_bytes);
}

#if VM_HEAP_NEW
/* Tells the heap where the records' ephemerons are: two a record, outside the cell. */
static void
registry_span(
	struct vm_cell *cell,
	struct vm_weak_span *span)
{
	struct weak_registry *registry;

	/* The targets and the tokens, by turns. */
	registry = (struct weak_registry *)(void *)cell;
	span->first = registry->pairs;
	span->stride = 2U;
	span->count = registry->count * (REGISTRY_PAIRS / 2U);
}

/*
 * Counts the records whose target is dead, and has the registry wait for its
 * calls when there is one.  It runs in a collection: it makes nothing, and
 * writes no value but the empty one.
 */
static void
registry_weed(
	struct vm_cell *cell,
	size_t died)
{
	struct weak_registry *registry;
	size_t index;
	int dead;

	UNUSED_PARAMETER(died);

	/* The page of the cleanup function is gone: nobody will call it. */
	registry = (struct weak_registry *)(void *)cell;
	if (registry->head.realm == NULL) {
		registry_drop_dead(registry);
		return;
	}

	/* Counts them all anew: died says neither which they are nor that they are targets. */
	registry->dead = 0;
	registry->scan = 0;
	for (index = 0; index < registry->count; index++) {
		dead = registry_is_dead(registry, index);
		if (dead)
			registry->dead++;
	}

	/* Only tokens died, whose records stay. */
	if (registry->dead == 0U)
		return;

	/* The registry stays until its calls were made, also when nothing else reaches it. */
	if (!registry->head.waits)
		vm_finalization_wait(registry->heap, &registry->head);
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

/* WeakRef() and FinalizationRegistry() without new: a TypeError. */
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

/* Installs FinalizationRegistry on the global object, with register and unregister on its prototype. */
static int
registry_install(
	struct vm_realm *realm)
{
	struct vm_function *constructor;
	vm_value prototype;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);

	/* The prototype, which the realm keeps for the registries its scripts make. */
	error = vm_object_new(realm->heap, realm->object_prototype, &prototype);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	realm->intrinsics[VM_INTRINSIC_FINALIZATION_REGISTRY_PROTOTYPE] = vm_object_of(prototype);

	/* The constructor. */
	error = js_builtin_constructor(realm, "FinalizationRegistry", 1, weak_call, registry_construct, vm_object_of(prototype), &constructor);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* What adds a record. */
	error = js_builtin_method(realm, vm_object_of(prototype), "register", 2, registry_register);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* What takes those of a token away. */
	error = js_builtin_method(realm, vm_object_of(prototype), "unregister", 1, registry_unregister);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The name Object.prototype.toString gives a registry. */
	error = js_builtin_tag(realm, vm_object_of(prototype), "FinalizationRegistry");
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: FinalizationRegistry is installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* new FinalizationRegistry(cleanup): a registry without records. */
static int
registry_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct weak_registry *registry;
	struct vm_object *prototype;
	struct vm_object *owner;
	struct vm_heap *heap;
	vm_value new_target;
	vm_value object;
	int callable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Read before any script runs. */
	heap = realm->heap;
	*result = VM_VALUE_UNDEFINED;
	new_target = realm->new_target;

	/* There is something to call. */
	callable = vm_value_is_callable(js_argument(args, count, 0));
	if (!callable) {
		status = vm_throw_type_error(realm, "FinalizationRegistry: the cleanup must be a function");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect (the caller has the arguments in slots). */
	vm_pin_local(heap, &object);

	/* The prototype of new.target, whose getter may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_FINALIZATION_REGISTRY_PROTOTYPE], &prototype);
	if (status != 0)
		return status;

	/* The object, which is no registry before it has its state. */
	status = vm_object_new(heap, prototype, &object);
	if (status != 0)
		return status;

	/* The state, among the heap's at once, for its finalize takes it from there: nothing below collects. */
	registry = vm_heap_alloc(heap, &registry_type, sizeof(*registry));
	if (registry == NULL)
		return ENOMEM;
	registry->heap = heap;
	vm_finalization_add(heap, &registry->head, js_argument(args, count, 0), realm);
	vm_write(heap, registry, &registry->cleanup, js_argument(args, count, 0));

	/* The object has it, and is a FinalizationRegistry from here on. */
	owner = vm_object_of(object);
	owner->kind = VM_KIND_FINALIZATION_REGISTRY;
	vm_write(heap, owner, &owner->internal, vm_value_cell(registry));

	/* Succeeded: the registry. */
	*result = object;
	return 0;
}

/*
 * FinalizationRegistry.prototype.register(target, held, token): a record of
 * the target, whose death has the cleanup function called with held.  It does
 * not keep the target for the job, unlike a WeakRef.
 */
static int
registry_register(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct weak_registry *registry;
	vm_value *pairs;
	size_t index;
	int holdable;
	int same;
	int error;
	int status;

	/* Only a registry has records. */
	*result = VM_VALUE_UNDEFINED;
	registry = registry_of(this_value);
	if (registry == NULL) {
		status = vm_throw_type_error(realm, "FinalizationRegistry.prototype.register: the receiver is not a FinalizationRegistry");
		return status;
	}

	/* Only what can die may be a target. */
	holdable = js_can_be_held_weakly(js_argument(args, count, 0));
	if (!holdable) {
		status = vm_throw_type_error(realm, "FinalizationRegistry.prototype.register: the target must be an object or a symbol that Symbol.for did not make");
		return status;
	}

	/* A target the registry holds would never die. */
	same = vm_same_value(js_argument(args, count, 0), js_argument(args, count, 1));
	if (same) {
		status = vm_throw_type_error(realm, "FinalizationRegistry.prototype.register: the target and the held value must differ");
		return status;
	}

	/* The token is held weakly too; undefined is none. */
	holdable = js_can_be_held_weakly(js_argument(args, count, 2));
	if (!holdable && js_argument(args, count, 2) != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "FinalizationRegistry.prototype.register: the token must be an object or a symbol that Symbol.for did not make");
		return status;
	}

	/* A place at the end. */
	error = registry_make_room(registry);
	if (error != 0)
		return error;

	/* The record: the target and the token as keys of undefined, and what is held. */
	index = registry->count;
	pairs = &registry->pairs[index * REGISTRY_PAIRS];
	pairs[1] = VM_VALUE_UNDEFINED;
	pairs[REGISTRY_TOKEN + 1U] = VM_VALUE_UNDEFINED;
	vm_write(realm->heap, registry, &pairs[0], js_argument(args, count, 0));
	vm_write(realm->heap, registry, &pairs[REGISTRY_TOKEN], js_argument(args, count, 2));
	vm_write(realm->heap, registry, &registry->held[index], js_argument(args, count, 1));
	registry->count++;

	/* An unregister finds it by its token. */
	if (js_argument(args, count, 2) != VM_VALUE_UNDEFINED) {
		registry->links[index].hash = js_collection_hash(realm->heap, js_argument(args, count, 2));
		registry_chain(registry, index);
	}

	/* Succeeded: the registry waits for the target's death. */
	return 0;
}

/*
 * FinalizationRegistry.prototype.unregister(token): takes the records of the
 * token away, those whose target died and whose call is still to come
 * included, and tells whether there was one.
 */
static int
registry_unregister(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct weak_registry *registry;
	vm_value token;
	vm_value own;
	uint32_t *link;
	uint32_t hash;
	size_t index;
	int holdable;
	int removed;
	int same;
	int status;

	/* Only a registry has records. */
	*result = VM_VALUE_UNDEFINED;
	registry = registry_of(this_value);
	if (registry == NULL) {
		status = vm_throw_type_error(realm, "FinalizationRegistry.prototype.unregister: the receiver is not a FinalizationRegistry");
		return status;
	}

	/* What cannot be a token has no record. */
	token = js_argument(args, count, 0);
	holdable = js_can_be_held_weakly(token);
	if (!holdable) {
		status = vm_throw_type_error(realm, "FinalizationRegistry.prototype.unregister: the token must be an object or a symbol that Symbol.for did not make");
		return status;
	}

	/* Before the first record there are no chains. */
	if (registry->capacity == 0U) {
		*result = VM_VALUE_FALSE;
		return 0;
	}

	/* Every record of the token, for each register call made one of its own; all are in one chain, and none of this collects. */
	removed = 0;
	hash = js_collection_hash(realm->heap, token);
	link = &registry->links[hash & (registry->capacity - 1U)].head;
	while (*link != REGISTRY_NONE) {
		index = *link;
		own = registry->pairs[index * REGISTRY_PAIRS + REGISTRY_TOKEN];

		/* One that no unregister finds any more leaves the chain. */
		if (own == VM_VALUE_EMPTY) {
			*link = registry->links[index].chain;
			continue;
		}

		/* One of another token stays. */
		same = 0;
		if (registry->links[index].hash == hash)
			same = vm_same_object(own, token);
		if (!same) {
			link = &registry->links[index].chain;
			continue;
		}

		/* One of this token is gone. */
		*link = registry->links[index].chain;
		registry_free_record(registry, index);
		removed = 1;
	}

	/* No call is left to wait for. */
	if (registry->dead == 0U && registry->head.waits)
		vm_finalization_rest(realm->heap, &registry->head);

	/* The places of the many that were taken away go back. */
	registry_trim(registry);

	/* Succeeded: whether there was a record. */
	*result = vm_value_boolean(removed);
	return 0;
}

/* Finds the state of a value that is a FinalizationRegistry, NULL for any other. */
static struct weak_registry *
registry_of(
	vm_value value)
{
	struct vm_object *object;
	int is_object;

	/* No object. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;

	/* An object of another kind. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_FINALIZATION_REGISTRY)
		return NULL;

	/* The state is never moved, and the object keeps it. */
	return (struct weak_registry *)(void *)vm_value_as_cell(object->internal);
}

/* Sees to it that a registry has a place after its last record: 0 or ENOMEM. */
static int
registry_make_room(
	struct weak_registry *registry)
{
	int error;

	/* There is one. */
	if (registry->count < registry->capacity)
		return 0;

	/* A quarter is enough for the walks to be few next to the records that are added. */
	if (registry->free_places > 0U && registry->free_places >= registry->capacity / 4U) {
		registry_pack(registry);
		registry_chain_all(registry);
		return 0;
	}

	/* Otherwise there are more places than before. */
	error = registry_grow(registry);
	if (error != 0)
		return error;

	/* Succeeded: the arrays have a place after the last record. */
	return 0;
}

/*
 * Gives back the room of a registry most of whose records are gone.  What it
 * keeps is at least half empty, so that neither a few more records nor a few
 * less have it change again.
 */
static void
registry_trim(
	struct weak_registry *registry)
{
	size_t capacity;
	size_t left;

	/* The first places stay, and so do those of which a quarter is taken. */
	left = registry->count - registry->free_places;
	if (registry->capacity <= REGISTRY_FIRST || left > registry->capacity / 4U)
		return;

	/* Twice the records that are left, and a power of two still. */
	capacity = registry->capacity;
	while (capacity > REGISTRY_FIRST && left <= capacity / 4U)
		capacity /= 2U;

	/* The records are within the new room before the rest goes; fewer places can always be had. */
	registry_pack(registry);
	(void)registry_resize(registry, capacity);
}

/*
 * Moves the records of a registry together, in their order.  The state has
 * every value it had, so no barrier is needed.  The chains are to be made
 * anew after this.
 */
static void
registry_pack(
	struct weak_registry *registry)
{
	size_t index;
	size_t used;

	/* Each record goes to the first place that is not taken. */
	used = 0;
	for (index = 0; index < registry->count; index++) {
		if (registry->held[index] == VM_VALUE_EMPTY)
			continue;

		/* A record that is not in its place yet; its new place is before the old one, so nothing is overwritten that is still to move. */
		if (used != index) {
			memcpy(&registry->pairs[used * REGISTRY_PAIRS], &registry->pairs[index * REGISTRY_PAIRS], REGISTRY_PAIRS * sizeof(vm_value));
			registry->held[used] = registry->held[index];
			registry->links[used].hash = registry->links[index].hash;
		}
		used++;
	}

	/* The dead ones have other places now. */
	registry->count = used;
	registry->free_places = 0;
	registry->scan = 0;
}

/* Gives a registry twice the places, or its first ones: 0 or ENOMEM. */
static int
registry_grow(
	struct weak_registry *registry)
{
	size_t capacity;
	int error;

	/* The number of places, which a link can name and whose bytes the heap can be told of. */
	capacity = REGISTRY_FIRST;
	if (registry->capacity > 0U) {
		if (registry->capacity >= REGISTRY_MOST || registry->capacity > (size_t)PTRDIFF_MAX / 2U / REGISTRY_RECORD_BYTES)
			return ENOMEM;
		capacity = registry->capacity * 2U;
	}

	/* The arrays. */
	error = registry_resize(registry, capacity);
	if (error != 0)
		return error;

	/* Succeeded: there is a place after the last record. */
	return 0;
}

/*
 * Gives a registry the places it is to have, a power of two and no fewer than
 * it uses, and makes the chains, of which there are as many, anew: 0 or
 * ENOMEM, which fewer places than before never report.  The state has every
 * value it had, so no barrier is needed.
 */
static int
registry_resize(
	struct weak_registry *registry,
	size_t capacity)
{
	struct registry_link *links;
	vm_value *pairs;
	vm_value *held;
	size_t bytes;
	int smaller;

	/* An array that cannot be made smaller stays as it is. */
	smaller = capacity < registry->capacity;

	/* The array of the pairs, which may be larger than the others until the next attempt when those fail. */
	pairs = realloc(registry->pairs, capacity * REGISTRY_PAIRS * sizeof(vm_value));
	if (pairs == NULL && !smaller)
		return ENOMEM;
	if (pairs != NULL)
		registry->pairs = pairs;

	/* The array of what is held. */
	held = realloc(registry->held, capacity * sizeof(vm_value));
	if (held == NULL && !smaller)
		return ENOMEM;
	if (held != NULL)
		registry->held = held;

	/* The array of the links, whose chains are those of the old number until they are made anew. */
	links = realloc(registry->links, capacity * sizeof(*links));
	if (links == NULL && !smaller)
		return ENOMEM;
	if (links != NULL)
		registry->links = links;

	/* The chains of the new number. */
	registry->capacity = capacity;
	registry_chain_all(registry);

	/* The heap collects by what its cells own outside it as well. */
	bytes = capacity * REGISTRY_RECORD_BYTES;
	vm_heap_external(registry->heap, (ptrdiff_t)bytes - (ptrdiff_t)registry->tracked_bytes);
	registry->tracked_bytes = bytes;

	/* Succeeded: the arrays have the places. */
	return 0;
}

/* Makes the chains of a registry anew, with the records that have a token. */
static void
registry_chain_all(
	struct weak_registry *registry)
{
	vm_value token;
	size_t index;

	/* No chain has a record. */
	for (index = 0; index < registry->capacity; index++)
		registry->links[index].head = REGISTRY_NONE;

	/* The hash of a token was kept with the record; one that died is looked for by nobody. */
	for (index = 0; index < registry->count; index++) {
		token = registry->pairs[index * REGISTRY_PAIRS + REGISTRY_TOKEN];
		if (token == VM_VALUE_EMPTY || token == VM_VALUE_UNDEFINED)
			continue;
		registry_chain(registry, index);
	}
}

/* Puts a record first in the chain of its token's hash. */
static void
registry_chain(
	struct weak_registry *registry,
	size_t index)
{
	uint32_t *head;

	/* The number of the chains is a power of two. */
	head = &registry->links[registry->links[index].hash & (registry->capacity - 1U)].head;
	registry->links[index].chain = *head;
	*head = (uint32_t)index;
}

/* Makes the place of a record free: it has no call to come any more. */
static void
registry_free_record(
	struct weak_registry *registry,
	size_t index)
{
	int dead;

	/* One fewer waits for its call. */
	dead = registry_is_dead(registry, index);
	if (dead)
		registry->dead--;

	/* The collector passes over a key that is the empty value, and so does unregister. */
	registry->pairs[index * REGISTRY_PAIRS] = VM_VALUE_EMPTY;
	registry->pairs[index * REGISTRY_PAIRS + REGISTRY_TOKEN] = VM_VALUE_EMPTY;
	registry->held[index] = VM_VALUE_EMPTY;
	registry->free_places++;
}

/* Tells whether a record's target died and its call is still to come. */
static int
registry_is_dead(
	const struct weak_registry *registry,
	size_t index)
{
	/* The target is there. */
	if (registry->pairs[index * REGISTRY_PAIRS] != VM_VALUE_EMPTY)
		return 0;

	/* A free place holds nothing. */
	if (registry->held[index] == VM_VALUE_EMPTY)
		return 0;

	/* What is held waits for the call. */
	return 1;
}

/* Finds the first dead record of a registry, the count of its places when there is none. */
static size_t
registry_next_dead(
	struct weak_registry *registry)
{
	int dead;

	/* None at all: the places need no look. */
	if (registry->dead == 0U)
		return registry->count;

	/* Goes on from where the last one was; a collection that empties more sets this back. */
	for (; registry->scan < registry->count; registry->scan++) {
		dead = registry_is_dead(registry, registry->scan);
		if (dead)
			break;
	}

	/* Where it is. */
	return registry->scan;
}

/* Frees the places of the dead records of a registry whose cleanup function is not to be called any more. */
static void
registry_drop_dead(
	struct weak_registry *registry)
{
	size_t index;
	int dead;

	/* What they hold may die now, and no unregister finds them. */
	for (index = 0; index < registry->count; index++) {
		dead = registry_is_dead(registry, index);
		if (dead)
			registry_free_record(registry, index);
	}

	/* None waits. */
	registry->dead = 0;
	registry->scan = 0;
}
