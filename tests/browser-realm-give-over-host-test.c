/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of vm_realm_give_over (libbrowser): the cell scripts hold as
 * a realm's global becomes a Proxy, keeping its identity, and a new cell takes
 * everything the global held.
 *
 *   browser-realm-give-over-host-test
 *
 * Run by tests/browser-realm-give-over-host-test.sh, which builds the engine
 * first and links this program with the engine's objects.  Prints one line per
 * failed check and a summary.
 *
 * The C stack is scanned while a case builds its heap and not while the cells
 * trade places, so that only the roots named here and the pins of the engine
 * keep and fix a cell then.  Every case runs with a realm the program owns and
 * again with a managed one, a cell of its heap, as a child frame's is.
 */

#include "vm/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most roots a case registers to fill its heap. */
#define FILL_ROOTS	400000

/* The heap's limit of the case that runs out of memory. */
#define SMALL_LIMIT	((size_t)24 * 1024 * 1024)

/* The most values a global's cell holds, its structure's own words among them. */
#define CELL_VALUES	256

/* The cells a case holds, each a root of its heap. */
struct cells {
	struct vm_cell *target;
	struct vm_cell *handler;
	struct vm_cell *proxy;
	struct vm_cell *global;
	struct vm_cell *fresh;
	struct vm_cell *realm;
};

static unsigned checks;
static unsigned failures;
static unsigned traps;
static int managed;
static struct vm_cell *fill[FILL_ROOTS];

/*
 * Counts a check and reports it when it fails.
 */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/*
 * Ends the program when the setting up of a case fails.
 */
static void
need(
	int ok,
	const char *what)
{
	if (ok)
		return;
	printf("FAIL (setup: %s)\n", what);
	exit(2);
}

/*
 * The "has" trap of the handler: counts the call and says the key is there.
 */
static int
trap_has(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	(void)realm;
	(void)this_value;
	(void)args;
	(void)count;
	traps++;
	*result = vm_value_boolean(1);
	return 0;
}

/*
 * The object a root holds.
 */
static struct vm_object *
object_of(
	struct vm_cell *cell)
{
	return (struct vm_object *)cell;
}

/*
 * Lets go of a case's realm and heap.  A managed realm is the heap's and goes
 * with it.
 */
static void
close_realm(
	struct vm_heap *heap,
	struct vm_realm *realm)
{
	if (!managed)
		vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/*
 * Makes a heap and a realm, scanning the C stack below base while they are made.
 */
static void
open_realm(
	size_t limit,
	int young,
	const void *base,
	struct vm_heap **heap,
	struct vm_realm **realm,
	struct cells *cells)
{
	int error;
	int set;

	/* Young cells are made only when the environment asks for them. */
	memset(cells, 0, sizeof(*cells));
	set = young && getenv("VM_GC_YOUNG") == NULL;
	if (set) {
		error = setenv("VM_GC_YOUNG", "64,16", 1);
		need(error == 0, "young cells");
	}
	error = vm_heap_create(heap, limit);
	need(error == 0, "heap");
	if (set)
		(void)unsetenv("VM_GC_YOUNG");
	vm_heap_set_stack_base(*heap, base);
	error = vm_heap_add_root(*heap, &cells->target);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->handler);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->proxy);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->global);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->fresh);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->realm);
	need(error == 0, "roots");
	if (managed) {
		error = vm_realm_create_managed(*heap, realm);
		need(error == 0, "managed realm");
		cells->realm = &(*realm)->cell;
	} else {
		error = vm_realm_create(*heap, realm);
		need(error == 0, "realm");
	}
	cells->global = &(*realm)->global->cell;
}

/*
 * Makes the Proxy the global is to become: a function as its target (so that
 * it can be called and constructed) and a handler with a "has" trap.
 */
static void
make_proxy(
	struct vm_realm *realm,
	struct cells *cells)
{
	vm_value value;
	vm_value key;
	int done;
	int error;

	error = vm_function_new_native(realm, "target", 0U, trap_has, &value);
	need(error == 0, "target");
	cells->target = vm_value_as_cell(value);
	error = vm_object_new(realm->heap, NULL, &value);
	need(error == 0, "handler");
	cells->handler = vm_value_as_cell(value);
	error = vm_function_new_native(realm, "has", 2U, trap_has, &value);
	need(error == 0, "trap");
	cells->fresh = vm_value_as_cell(value);
	key = vm_key_from_ascii(realm->heap, "has");
	error = vm_object_set(realm->heap, object_of(cells->handler), key, vm_value_cell(cells->fresh), &done);
	need(error == 0 && done, "trap property");
	cells->fresh = NULL;
	error = vm_proxy_new(realm, vm_value_cell(cells->target), vm_value_cell(cells->handler), &value);
	need(error == 0, "proxy");
	cells->proxy = vm_value_as_cell(value);
}

/*
 * Gives the global a property and an element, each a new object that carries
 * a mark and is held by the global alone.
 */
static void
fill_global(
	struct vm_realm *realm,
	struct cells *cells)
{
	vm_value key;
	vm_value value;
	int index;
	int done;
	int error;

	for (index = 0; index < 2; index++) {
		error = vm_object_new(realm->heap, NULL, &value);
		need(error == 0, "marked object");
		cells->fresh = vm_value_as_cell(value);
		key = vm_key_from_ascii(realm->heap, "mark");
		error = vm_object_set(realm->heap, object_of(cells->fresh), key, vm_value_int32(100 + index), &done);
		need(error == 0 && done, "mark");
		key = index == 0 ? vm_key_from_ascii(realm->heap, "given") : vm_value_int32(3);
		error = vm_object_set(realm->heap, realm->global, key, vm_value_cell(cells->fresh), &done);
		need(error == 0 && done, "global property");
		cells->fresh = NULL;
	}
}

/*
 * Whether the object holds under key an object marked with the number.
 */
static int
marked(
	struct vm_heap *heap,
	struct vm_object *holder,
	vm_value key,
	int32_t number)
{
	struct vm_property property;
	struct vm_object *object;
	vm_value name;
	int found;

	found = vm_object_get_own_ordinary(holder, key, &property);
	if (!found || !vm_value_is_object(*property.value))
		return 0;
	object = object_of(vm_value_as_cell(*property.value));
	name = vm_key_from_ascii(heap, "mark");
	found = vm_object_get_own_ordinary(object, name, &property);
	return found && vm_value_is_int32(*property.value) && vm_value_as_int32(*property.value) == number;
}

/*
 * What the new global takes and what the old cell turns into.
 */
static void
case_fields(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	struct vm_object *held;
	struct vm_object *taken;
	vm_value copy[CELL_VALUES];
	size_t bytes;
	int same;
	struct vm_proxy *turned;
	struct vm_proxy *model;
	vm_value value;
	int error;

	open_realm(0U, 0, base, &heap, &realm, &cells);
	make_proxy(realm, &cells);
	fill_global(realm, &cells);

	/* A Proxy of the same two, to say what a Proxy's cell reads as. */
	error = vm_proxy_new(realm, vm_value_cell(cells.target), vm_value_cell(cells.handler), &value);
	need(error == 0, "model proxy");
	cells.fresh = vm_value_as_cell(value);

	/* The global in use, which a property may have replaced, and all that its cell holds. */
	realm->global = vm_object_now(realm->global);
	cells.global = &realm->global->cell;
	bytes = realm->global->elements_at + (size_t)realm->global->element_capacity * sizeof(vm_value);
	need(bytes <= sizeof(copy), "the global's size");
	memcpy(copy, realm->global, bytes);
	held = (struct vm_object *)(void *)copy;

	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == 0, "fields: give over reports 0");
	taken = realm->global;
	check(&taken->cell != cells.global, "fields: the realm's global is a new cell");
	check(&realm->shown->cell == cells.global, "fields: the shown cell stays the old one");

	/* The new cell holds what the global held. */
	check(taken->cell.type == held->cell.type, "fields: the new global is an ordinary object");
	check(taken->shape == held->shape && taken->link.prototype == held->link.prototype, "fields: shape and prototype");
	check(taken->elements_at == held->elements_at && taken->length == held->length && taken->element_capacity == held->element_capacity, "fields: where the slots and the elements are");
	same = 0;
	if (taken->elements_at == held->elements_at && taken->element_capacity == held->element_capacity) {
		same = memcmp((const unsigned char *)taken + VM_SLOT_BASE(struct vm_object),
		    (const unsigned char *)held + VM_SLOT_BASE(struct vm_object),
		    bytes - VM_SLOT_BASE(struct vm_object)) == 0;
	}
	check(same, "fields: the values of the slots and the elements");
	check(taken->kind == held->kind && taken->reserved == held->reserved && taken->internal == held->internal, "fields: kind and internal");
	check(taken->native_operations == held->native_operations, "fields: native operations");
	check(taken->flags == held->flags, "fields: flags");
	check(marked(heap, taken, vm_key_from_ascii(heap, "given"), 100), "fields: the property is in the new global");
	check(marked(heap, taken, vm_value_int32(3), 101), "fields: the element is in the new global");

	/* The old cell reads as the model Proxy does. */
	turned = (struct vm_proxy *)cells.global;
	model = (struct vm_proxy *)cells.fresh;
	check(turned->object.cell.type == model->object.cell.type, "fields: the old cell is a Proxy");
	check(turned->object.shape == model->object.shape && turned->object.link.prototype == model->object.link.prototype, "fields: the Proxy's shape and prototype");
	check(turned->object.elements_at == model->object.elements_at, "fields: the Proxy's slots");
	check(turned->object.length == model->object.length && turned->object.element_capacity == model->object.element_capacity, "fields: the Proxy's elements");
	check(turned->object.kind == model->object.kind && turned->object.reserved == model->object.reserved && turned->object.internal == model->object.internal, "fields: the Proxy's kind and internal");
	check(turned->object.native_operations == model->object.native_operations, "fields: the Proxy's native operations");
	check(turned->object.flags == model->object.flags, "fields: the Proxy's flags");
	check(turned->target == model->target && turned->handler == model->handler, "fields: the Proxy's target and handler");
	check(turned->callable == model->callable && turned->constructor == model->constructor, "fields: the Proxy's call and construct");
	close_realm(heap, realm);
}

/*
 * The identity stays with the old cell, and a cell without one gets none.
 */
static void
case_identity(
	int before,
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	uint32_t old;
	uint32_t kept;
	uint32_t given;
	int error;

	open_realm(0U, 0, base, &heap, &realm, &cells);
	make_proxy(realm, &cells);
	old = before ? vm_object_identity(heap, realm->global) : 0U;
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == 0, "identity: give over reports 0");
	check(realm->global->identity == 0U, "identity: the new global starts with none");
	if (before) {
		check(object_of(cells.global)->identity == old, "identity: the old cell keeps its own");
	} else {
		check(object_of(cells.global)->identity == 0U, "identity: the old cell still has none");
	}
	kept = vm_object_identity(heap, object_of(cells.global));
	given = vm_object_identity(heap, realm->global);
	check(kept != given, "identity: the two cells differ");
	if (before)
		check(kept == old, "identity: the old cell is found by the same one");
	close_realm(heap, realm);
}

/*
 * Only a Proxy, and only once.
 */
static void
case_refusals(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	struct vm_object *global;
	int error;

	open_realm(0U, 0, base, &heap, &realm, &cells);
	make_proxy(realm, &cells);
	global = realm->global;

	error = vm_realm_give_over(realm, vm_value_cell(cells.handler));
	check(error == EINVAL, "refusals: an ordinary object is EINVAL");
	error = vm_realm_give_over(realm, vm_value_int32(1));
	check(error == EINVAL, "refusals: a number is EINVAL");
	check(realm->global == global && realm->shown == global, "refusals: nothing changed");

	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == 0, "refusals: the Proxy is taken");
	global = realm->global;
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == EINVAL, "refusals: a second time is EINVAL");
	check(realm->global == global && &realm->shown->cell == cells.global, "refusals: nothing changed the second time");
	close_realm(heap, realm);
}

/*
 * Young cells that only the global held are kept through minor collections
 * once the new global holds them.
 */
static void
case_young(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	int error;

	open_realm(0U, 1, base, &heap, &realm, &cells);
	make_proxy(realm, &cells);

	/* The global has been through collections, so that it is old among young values. */
	vm_heap_collect(heap);
	fill_global(realm, &cells);
	vm_heap_set_stack_base(heap, NULL);

	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == 0, "young: give over reports 0");
	vm_heap_minor_collect(heap);
	vm_heap_minor_collect(heap);
	check(vm_heap_minor_collections(heap) != 0U, "young: minor collections ran");
	check(marked(heap, realm->global, vm_key_from_ascii(heap, "given"), 100), "young: the property's object lives");
	check(marked(heap, realm->global, vm_value_int32(3), 101), "young: the element's object lives");
	vm_heap_collect(heap);
	check(marked(heap, realm->global, vm_key_from_ascii(heap, "given"), 100), "young: and after a whole collection");
	close_realm(heap, realm);
}

/*
 * A young Proxy's target and handler, held by nothing but the old cell once it
 * has become the Proxy, live through minor collections.
 */
static void
case_young_proxy(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	vm_value key;
	int found;
	int error;

	open_realm(0U, 1, base, &heap, &realm, &cells);
	vm_heap_collect(heap);
	make_proxy(realm, &cells);
	key = vm_key_from_ascii(heap, "anything");
	vm_heap_set_stack_base(heap, NULL);
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == 0, "young proxy: give over reports 0");
	cells.target = NULL;
	cells.handler = NULL;
	cells.proxy = NULL;
	vm_heap_minor_collect(heap);
	vm_heap_minor_collect(heap);
	traps = 0U;
	found = 0;
	error = vm_has_property(realm, object_of(cells.global), key, &found);
	check(error == 0 && found && traps == 1U, "young proxy: the handler's trap answers");
	close_realm(heap, realm);
}

/*
 * The global is given over while the heap has stopped making young cells; when
 * they start again, what the two cells refer to from then on lives through
 * minor collections.
 */
static void
case_young_restart(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	vm_value key;
	vm_value value;
	int found;
	int done;
	int error;

	open_realm(0U, 1, base, &heap, &realm, &cells);
	vm_heap_collect(heap);
	make_proxy(realm, &cells);

	/* The stop, as the heap stops them itself, held past the next whole collection. */
	heap->young_off = 1;
	heap->young_retry = INT64_MAX;
	vm_heap_collect(heap);
	key = vm_key_from_ascii(heap, "anything");
	vm_heap_set_stack_base(heap, NULL);
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == 0, "young restart: give over reports 0");
	cells.target = NULL;
	cells.handler = NULL;
	cells.proxy = NULL;

	/* The start again, at the end of a whole collection. */
	heap->young_retry = 0;
	heap->young_from = 0U;
	vm_heap_collect(heap);
	check(heap->young_off == 0, "young restart: young cells are made again");
	error = vm_object_new(heap, NULL, &value);
	need(error == 0, "young value");
	cells.fresh = vm_value_as_cell(value);
	error = vm_object_set(heap, realm->global, vm_key_from_ascii(heap, "later"), value, &done);
	need(error == 0 && done, "later property");
	cells.fresh = NULL;
	vm_heap_minor_collect(heap);
	vm_heap_minor_collect(heap);
	traps = 0U;
	found = 0;
	error = vm_has_property(realm, object_of(cells.global), key, &found);
	check(error == 0 && found && traps == 1U, "young restart: the handler's trap answers");
	found = 0;
	error = vm_has_property(realm, realm->global, vm_key_from_ascii(heap, "later"), &found);
	check(error == 0 && found, "young restart: the later property lives");
	close_realm(heap, realm);
}

/*
 * A collection that moves cells at the allocation of the new global, with a
 * young Proxy: the old cell still gets the Proxy's handler and target.
 */
static void
case_moved(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	struct vm_proxy *turned;
	vm_value key;
	int found;
	int error;

	open_realm(0U, 1, base, &heap, &realm, &cells);
	make_proxy(realm, &cells);
	key = vm_key_from_ascii(heap, "anything");
	vm_heap_set_stack_base(heap, NULL);
	vm_heap_set_move_stress(heap, 1, 0U);
	vm_heap_set_stress(heap, 1);
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	vm_heap_set_stress(heap, 0);
	check(error == 0, "moved: give over reports 0");
	turned = (struct vm_proxy *)cells.global;
	check(turned->target == vm_value_cell(cells.target), "moved: the target");
	check(turned->handler == vm_value_cell(cells.handler), "moved: the handler");
	traps = 0U;
	found = 0;
	error = vm_has_property(realm, object_of(cells.global), key, &found);
	check(error == 0 && found && traps == 1U, "moved: the handler's trap answers");
	close_realm(heap, realm);
}

/*
 * No memory for the new global: the global and the Proxy stay as they were.
 */
static void
case_memory(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct cells cells;
	const struct vm_cell_type *ordinary;
	const struct vm_cell_type *proxy_type;
	vm_value value;
	int count;
	int error;

	open_realm(SMALL_LIMIT, 0, base, &heap, &realm, &cells);
	make_proxy(realm, &cells);
	ordinary = realm->global->cell.type;
	proxy_type = cells.proxy->type;

	/* Fills the heap with cells of the new global's size. */
	for (count = 0; count < FILL_ROOTS; count++) {
		error = vm_object_new(heap, NULL, &value);
		if (error != 0)
			break;
		fill[count] = vm_value_as_cell(value);
		error = vm_heap_add_root(heap, &fill[count]);
		need(error == 0, "fill root");
	}
	need(count < FILL_ROOTS, "the heap fills");
	vm_heap_set_stack_base(heap, NULL);

	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	check(error == ENOMEM, "memory: give over reports ENOMEM");
	/* The root slot follows the global, should a collection move it. */
	check(realm->global == object_of(cells.global) && realm->shown == realm->global, "memory: the realm keeps its global");
	check(realm->global->cell.type == ordinary && cells.proxy->type == proxy_type, "memory: neither cell changed");
	close_realm(heap, realm);
}

int
main(void)
{
	const void *base;

	/* The frame's own address: a sanitizer may move a local to a stack of its own, which is no stack base. */
	base = PORTABLE_FRAME_ADDRESS();

	/* A realm the program owns, then a managed one. */
	for (managed = 0; managed < 2; managed++) {
		case_fields(base);
		case_identity(1, base);
		case_identity(0, base);
		case_refusals(base);
		case_young(base);
		case_young_proxy(base);
		case_young_restart(base);
		case_moved(base);
		case_memory(base);
	}
	printf("%u checks, %u failed: %s\n", checks, failures, failures == 0U ? "PASS" : "FAIL");
	return failures == 0U ? 0 : 1;
}
