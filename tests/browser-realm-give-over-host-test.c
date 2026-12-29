/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of vm_realm_give_over, vm_realm_hand_on and
 * vm_object_stand_for (libbrowser): the cell scripts hold as a realm's global
 * becomes a Proxy or stands for another realm's global, keeping its identity,
 * and a new cell takes everything the global held.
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
#include "js/js.h"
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

/* The most units of a script a case runs. */
#define SCRIPT_MAX	2048

/* The cells a case holds, each a root of its heap. */
struct cells {
	struct vm_cell *target;
	struct vm_cell *handler;
	struct vm_cell *proxy;
	struct vm_cell *global;
	struct vm_cell *fresh;
	struct vm_cell *realm;
	struct vm_cell *watcher;
	struct vm_cell *window;
	struct vm_cell *third;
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
#if VM_HEAP_NEW
		error = setenv("VM_GC_YOUNG", "64,64", 1);
#else
		error = setenv("VM_GC_YOUNG", "64,16", 1);
#endif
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
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->watcher);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->window);
	error = error != 0 ? error : vm_heap_add_root(*heap, &cells->third);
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

#if !VM_HEAP_NEW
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
#endif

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

/*
 * Makes one more realm, a cell of the heap held by the root given, with the
 * language's builtins when it is to run scripts and with a property "tag" on
 * its global.
 */
static struct vm_realm *
open_window(
	struct vm_heap *heap,
	struct vm_cell **root,
	const char *tag,
	int scripts)
{
	struct vm_realm *realm;
	vm_value value;
	int done;
	int error;

	error = vm_realm_create_managed(heap, &realm);
	need(error == 0, "window realm");
	*root = &realm->cell;
	if (scripts) {
		error = js_install_builtins(realm);
		need(error == 0, "builtins");
	}
	error = vm_string_new_latin1(heap, (const unsigned char *)tag, strlen(tag), &value);
	need(error == 0, "tag string");
	error = vm_object_set(heap, realm->global, vm_key_from_ascii(heap, "tag"), value, &done);
	need(error == 0 && done, "tag");
	return realm;
}

/*
 * Gives a script realm a global name for a value.
 */
static void
name_value(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *name,
	vm_value value)
{
	int done;
	int error;

	error = vm_object_set(heap, realm->global, vm_key_from_ascii(heap, name), value, &done);
	need(error == 0 && done, "named value");
}

/*
 * Runs a script in a realm and tells whether its completion is the string
 * expected; a failing one is printed.
 */
static int
says(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *source,
	const char *expected)
{
	static uint16_t units[SCRIPT_MAX];
	struct js_syntax_error syntax;
	struct wb_buffer text;
	vm_value result;
	size_t length;
	size_t index;
	int status;
	int matches;

	length = strlen(source);
	need(length <= SCRIPT_MAX, "the script's length");
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)source[index];
	(void)vm_heap_task_begin(heap);
	status = js_run_script(realm, units, length, 0, &result, &syntax);
	vm_heap_task_end(heap);
	if (status != 0 || !vm_value_is_string(result)) {
		printf("script status %d\n", status);
		return 0;
	}
	matches = vm_string_equal_ascii((struct vm_string *)vm_value_as_cell(result), expected);
	if (!matches) {
		wb_buffer_init(&text);
		if (vm_string_to_utf8((struct vm_string *)vm_value_as_cell(result), &text) == 0)
			printf("answered \"%s\", expected \"%s\"\n", wb_buffer_string(&text), expected);
		wb_buffer_release(&text);
	}
	return matches;
}

/* The script that keeps a window in every way a page can, and warms loops that read and write through it. */
static const char *const keeping_script =
    "var m = new Map([[w, 1]]), wm = new WeakMap([[w, 2]]), child = Object.create(w);"
    "function read() { var s = ''; for (var i = 0; i < 4000; i++) s = w.tag + child.tag; return s; }"
    "function write(v) { for (var i = 0; i < 4000; i++) w.mark = v; }"
    "write('before'); read() + ',' + w.mark;";

/*
 * A window handed on, then handed on again, then turned into a Proxy: what the
 * scripts kept is the window of the last document each time.
 */
static void
case_hand_on(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct vm_realm *watcher;
	struct vm_realm *window;
	struct vm_realm *third;
	struct cells cells;
	struct vm_property property;
	struct vm_object *old;
	int found;
	int error;

	open_realm(0U, 0, base, &heap, &realm, &cells);
	watcher = open_window(heap, &cells.watcher, "watcher", 1);
	window = open_window(heap, &cells.window, "new", 0);
	third = open_window(heap, &cells.third, "third", 0);
	name_value(heap, realm, "tag", vm_value_cell(vm_string_from_utf8(heap, "old", 3U)));
	name_value(heap, watcher, "w", vm_value_cell(realm->global));
	check(says(heap, watcher, keeping_script, "oldold,before"), "hand on: before");

	/* The new window takes the identity before any script names it. */
	vm_object_adopt_identity(heap, window->global, realm->global);
	old = realm->global;
	error = vm_realm_hand_on(realm, window->global);
	check(error == 0, "hand on: reports 0");
	check(realm->shown == vm_object_now(window->global), "hand on: the realm shows the window");
	check(realm->global != realm->shown && vm_object_now(old) == realm->shown, "hand on: the old cell stands for the window");
	name_value(heap, watcher, "n", vm_value_cell(window->global));
	check(says(heap, watcher,
	    "[w === n, m.get(n), m.get(w), wm.get(n), wm.get(w), Object.getPrototypeOf(child) === n, read(), (write('after'), n.mark)].join()",
	    "true,1,1,2,2,true,newnew,after"), "hand on: the window scripts kept is the new one");
	found = vm_object_get_own_ordinary(realm->global, vm_key_from_ascii(heap, "mark"), &property);
	check(found && vm_string_equal_ascii((struct vm_string *)vm_value_as_cell(*property.value), "before"), "hand on: the former realm's own global is as it was");

	/* A window handed on once more. */
	vm_object_adopt_identity(heap, third->global, window->global);
	error = vm_realm_hand_on(window, third->global);
	check(error == 0, "hand on twice: reports 0");
	name_value(heap, watcher, "t", vm_value_cell(third->global));
	check(says(heap, watcher,
	    "[w === t, n === t, m.get(t), wm.get(w), read(), (write('again'), t.mark)].join()",
	    "true,true,1,2,thirdthird,again"), "hand on twice: the last one");

	/* The last window becomes a Proxy, which everything kept follows. */
	make_proxy(watcher, &cells);
	error = vm_realm_give_over(third, vm_value_cell(cells.proxy));
	check(error == 0, "hand on then give over: reports 0");
	traps = 0U;
	check(says(heap, watcher, "['anything' in w, m.get(w), w === t, w === n].join()", "true,1,true,true"), "hand on then give over: the Proxy");
	check(traps != 0U, "hand on then give over: the handler's trap answered");
	vm_heap_collect(heap);
	check(says(heap, watcher, "['anything' in w, m.get(w), w === t, wm.get(n)].join()", "true,1,true,2"), "hand on then give over: after a collection");
	close_realm(heap, realm);
}

/*
 * A Proxy handed on to a plain window: the one a realm's window became, and
 * one made as any Proxy is.
 */
static void
case_stand_proxy(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct vm_realm *watcher;
	struct vm_realm *window;
	struct cells cells;
	int error;

	open_realm(0U, 0, base, &heap, &realm, &cells);
	watcher = open_window(heap, &cells.watcher, "watcher", 1);
	window = open_window(heap, &cells.window, "new", 0);
	make_proxy(watcher, &cells);
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	need(error == 0, "give over");
	name_value(heap, watcher, "w", vm_value_cell(realm->shown));
	name_value(heap, watcher, "n", vm_value_cell(window->global));
	check(says(heap, watcher, "var m = new Map([[w, 1]]); ['anything' in w, m.get(w)].join()", "true,1"), "stand: the Proxy before");

	vm_object_adopt_identity(heap, window->global, realm->shown);
	error = vm_object_stand_for(heap, realm->shown, window->global);
	check(error == 0, "stand: reports 0");
	traps = 0U;
	check(says(heap, watcher, "[w === n, m.get(n), 'anything' in w, w.tag].join()", "true,1,false,new"), "stand: the window stands for the Proxy");
	check(traps == 0U, "stand: the handler is gone");
	vm_heap_collect(heap);
	check(says(heap, watcher, "[w === n, m.get(w), w.tag].join()", "true,1,new"), "stand: after a collection");

	/* A Proxy nothing was turned into. */
	make_proxy(watcher, &cells);
	name_value(heap, watcher, "p", vm_value_cell(cells.proxy));
	check(says(heap, watcher, "var kept = [p]; String(p === n)", "false"), "stand: two objects before");
	error = vm_object_stand_for(heap, object_of(cells.proxy), window->global);
	check(error == 0, "stand: a made Proxy reports 0");
	check(says(heap, watcher, "[p === n, kept.indexOf(n), kept[0].tag].join()", "true,0,new"), "stand: what kept the Proxy has the window");
	close_realm(heap, realm);
}

/*
 * What is not handed on is left as it was.
 */
static void
case_hand_refusals(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct vm_realm *window;
	struct vm_object *global;
	struct vm_object *array;
	struct cells cells;
	vm_value value;
	int error;

	open_realm(0U, 0, base, &heap, &realm, &cells);
	window = open_window(heap, &cells.window, "new", 0);
	error = vm_array_new(heap, NULL, &value);
	need(error == 0, "array");
	cells.fresh = vm_value_as_cell(value);
	array = object_of(cells.fresh);
	global = vm_object_now(realm->global);

	error = vm_realm_hand_on(realm, array);
	check(error == EINVAL, "hand refusals: an array window is EINVAL");
	error = vm_realm_hand_on(realm, global);
	check(error == EINVAL, "hand refusals: the realm's own window is EINVAL");
	check(vm_object_now(realm->global) == global && vm_object_now(realm->shown) == global, "hand refusals: nothing changed");
	error = vm_object_stand_for(heap, array, window->global);
	check(error == EINVAL && (array->cell.gc & VM_GC_STALE) == 0U, "hand refusals: an array stays");
	error = vm_object_stand_for(heap, global, global);
	check(error == 0 && (global->cell.gc & VM_GC_STALE) == 0U, "hand refusals: an object stands for itself already");

	make_proxy(realm, &cells);
	error = vm_realm_give_over(realm, vm_value_cell(cells.proxy));
	need(error == 0, "give over");
	error = vm_realm_hand_on(realm, window->global);
	check(error == EINVAL, "hand refusals: a window given over is EINVAL");
	check((vm_object_now(realm->shown)->cell.gc & VM_GC_STALE) == 0U, "hand refusals: the Proxy stays");
	close_realm(heap, realm);
}

/*
 * No memory for the new global: nothing changes.
 */
static void
case_hand_memory(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct vm_realm *window;
	struct cells cells;
	struct vm_object *global;
	vm_value value;
	int count;
	int error;

	open_realm(SMALL_LIMIT, 0, base, &heap, &realm, &cells);
	window = open_window(heap, &cells.window, "new", 0);
	global = vm_object_now(realm->global);
	cells.global = &global->cell;

	/*
	 * The stack is not read from here on, so that no cell the fill counted
	 * as taken comes free later.
	 */
	vm_heap_set_stack_base(heap, NULL);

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

	error = vm_realm_hand_on(realm, window->global);
	check(error == ENOMEM, "hand memory: reports ENOMEM");
	check(realm->global == object_of(cells.global) && realm->shown == realm->global, "hand memory: the realm keeps its global");
	check((realm->global->cell.gc & VM_GC_STALE) == 0U, "hand memory: the global is not stale");
	close_realm(heap, realm);
}

/*
 * Young cells that only the former global or the window held live through
 * minor collections once the window is handed on.
 */
static void
case_hand_young(
	const void *base)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct vm_realm *window;
	struct cells cells;
	vm_value value;
	int done;
	int error;

	open_realm(0U, 1, base, &heap, &realm, &cells);
	window = open_window(heap, &cells.window, "new", 0);

	/* The global has been through collections, so that it is old among young values. */
	vm_heap_collect(heap);
	fill_global(realm, &cells);
	vm_heap_set_stack_base(heap, NULL);

	error = vm_realm_hand_on(realm, window->global);
	check(error == 0, "hand young: reports 0");
	error = vm_object_new(heap, NULL, &value);
	need(error == 0, "young value");
	cells.fresh = vm_value_as_cell(value);
	error = vm_object_set(heap, window->global, vm_key_from_ascii(heap, "mark"), vm_value_int32(7), &done);
	need(error == 0 && done, "window mark");
	error = vm_object_set(heap, object_of(cells.fresh), vm_key_from_ascii(heap, "mark"), vm_value_int32(102), &done);
	need(error == 0 && done, "later mark");
	error = vm_object_set(heap, vm_object_now(object_of(cells.global)), vm_key_from_ascii(heap, "later"), vm_value_cell(cells.fresh), &done);
	need(error == 0 && done, "later property");
	cells.fresh = NULL;
	vm_heap_minor_collect(heap);
	vm_heap_minor_collect(heap);
	check(vm_heap_minor_collections(heap) != 0U, "hand young: minor collections ran");
	check(marked(heap, realm->global, vm_key_from_ascii(heap, "given"), 100), "hand young: the former global's property lives");
	check(marked(heap, realm->global, vm_value_int32(3), 101), "hand young: the former global's element lives");
	check(marked(heap, vm_object_now(object_of(cells.global)), vm_key_from_ascii(heap, "later"), 102), "hand young: what the old cell's holder stored lives");
	vm_heap_collect(heap);
	check(marked(heap, vm_object_now(object_of(cells.global)), vm_key_from_ascii(heap, "later"), 102), "hand young: and after a whole collection");
	check(vm_object_now(object_of(cells.global)) == vm_object_now(window->global), "hand young: the old cell stands for the window");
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
#if !VM_HEAP_NEW
		case_young_restart(base);
#endif
		case_moved(base);
		case_memory(base);
		case_hand_on(base);
		case_stand_proxy(base);
		case_hand_refusals(base);
		case_hand_young(base);
		case_hand_memory(base);
	}
	printf("%u checks, %u failed: %s\n", checks, failures, failures == 0U ? "PASS" : "FAIL");
	return failures == 0U ? 0 : 1;
}
