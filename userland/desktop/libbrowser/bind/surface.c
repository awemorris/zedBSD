/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interfaces the global object holds without a page having used them.
 *
 * bind/surface.inc (written by tools/gen-surface.py from the tables of the
 * observed names and of what this browser does with them) lists the
 * interfaces, namespaces and aliases by a surface number, and every name of
 * the global object in the order a page sees them.  The window puts a value
 * made later (VM_VALUE_LAZY_TAG) in the global object's property of each name
 * at the time it is installed and orders the global object's names as the
 * table does; the realm's maker (surface_lazy_make) makes the interface object
 * and its prototype the first time the name is read, and the engine stores
 * them in the same property, so the property looks like any other from then on
 * (and from the start: its descriptor, its place in the order and its
 * enumeration are the ones of an ordinary property).
 *
 * The maker runs no script of a page and never reads or writes the global
 * object: what an interface's prototype and interface object inherit from is
 * taken from the window's own arrays, which the window filled before any page
 * script ran.  A page that deletes or replaces a name therefore changes
 * nothing the other interfaces and the wrapped objects inherit from.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "bind/webgl.h"
#include "bind/webgpu.h"
#include "base/thread.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "bind/surface.inc"

/* What the first lazy number of the table is: the realm's own built-ins take the numbers below it. */
#define SURFACE_LAZY_BASE JS_BUILTIN_LAZY_COUNT

_Static_assert(SURFACE_LAZY_BASE + SURFACE_INTERFACE_COUNT < BIND_LAZY_STYLE, "the surface table's numbers stay below the other tables'");

/* How many entries the window's parents array holds: the constructors and the prototypes of the globals, then the constructors of the window's interfaces. */
#define SURFACE_PARENT_COUNT (2 * SURFACE_GLOBAL_COUNT + BIND_INTERFACES)

/* The attributes of a new name of the global object: a function's, as the interfaces' are (writable and configurable, not enumerable). */
#define SURFACE_GLOBAL_ATTRIBUTES (VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE)

/*
 * Whether the interfaces of Web Audio are on the global object: they are only
 * when the environment variable BROWSER_WEBAUDIO is 1, since the script group
 * "web-audio" does not yet give all that a page that finds them expects.
 * Read once in the process, under surface_audio_once, and never changed.
 */
static struct wb_once surface_audio_once = WB_ONCE_INIT;
static int surface_audio_shown;

/* Whether the environment asks for the audio worklet's names too, read with the above. */
static int surface_worklet_shown;

/* The names of the audio worklet, which wait for their own environment variable as well. */
static const char *const surface_worklet_names[] = {
	"Worklet",
	"AudioWorklet",
	"AudioWorkletNode",
	"AudioParamMap"
};

/*
 * The names of Web Audio that the group "web-audio" does not give, and so are
 * not told by their group (the event is an event interface's); hidden with
 * the group's.
 */
static const char *const surface_audio_names[] = {
	"OfflineAudioCompletionEvent",
	"AudioProcessingEvent"
};

static int surface_lazy_make(struct vm_realm *realm, uint32_t number, vm_value *value);
static int surface_hidden(const struct surface_interface *entry);
static void surface_audio_read(void *argument);
static int surface_member_hidden(const struct surface_interface *entry, const struct surface_member *member);
static int surface_stub(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int surface_make(struct bind_window *window, uint32_t number, struct vm_object **object);
static int surface_make_interface(struct bind_window *window, const struct surface_interface *entry, struct vm_object **object);
static int surface_make_namespace(struct bind_window *window, const struct surface_interface *entry, struct vm_object **object);
static int surface_make_alias(struct bind_window *window, const struct surface_interface *entry, struct vm_object **object);
static int surface_parents_of(struct bind_window *window, const struct surface_interface *entry, struct vm_object **prototype, struct vm_object **constructor);
static int surface_define_members(struct vm_realm *realm, struct vm_object *target, const struct surface_interface *entry, int statics);
static int surface_define_member(struct vm_realm *realm, struct vm_object *target, const struct surface_interface *entry, const struct surface_member *member);
static int surface_define_operation(struct vm_realm *realm, struct vm_object *target, const struct surface_interface *entry, const struct surface_member *member);
static int surface_define_array_operation(struct vm_realm *realm, struct vm_object *target, const struct surface_member *member);
static int surface_define_attribute(struct vm_realm *realm, struct vm_object *target, const struct surface_interface *entry, const struct surface_member *member);
static uint32_t surface_member_data(const struct surface_interface *entry, const struct surface_member *member);
static void surface_function_data(vm_value function, uint32_t data);
static int surface_define_tag(struct vm_realm *realm, struct vm_object *object, const char *name);
static int surface_member_is_static(const struct surface_member *member);
static int surface_has_member(const struct surface_interface *entry, const char *name);
static int surface_global_value(struct vm_realm *realm, const char *name, struct vm_object **object);
static int surface_copy_parents(struct bind_window *window, const vm_value *constructors);
static int surface_copy_array_functions(struct bind_window *window);
static int surface_make_eager(struct bind_window *window);
static int surface_order_install(struct bind_window *window);

/*
 * Puts the names the table holds on the window's global object and gives its
 * names the observed order.
 *
 * Each name that is made later gets a value made later (the realm's maker is
 * this file's), each name the window makes at once is only moved.  The
 * parents the table names are copied before any script of a page ran.  This
 * is called once, at the end of the window's installation, after the prelude;
 * a page's own globals come after the ordered ones.  It returns 0, or ENOMEM
 * (the window is then destroyed by the caller, whose release frees what was
 * made).
 */
int
bind_surface_install(
	struct bind_window *window,
	const vm_value *constructors)
{
	struct vm_realm *realm;
	int error;

	/* Makes the arrays the window keeps of the table. */
	realm = window->realm;
	window->surface_objects = calloc(SURFACE_INTERFACE_COUNT, sizeof(*window->surface_objects));
	if (window->surface_objects == NULL)
		return ENOMEM;
	window->surface_parents = calloc(SURFACE_PARENT_COUNT, sizeof(*window->surface_parents));
	if (window->surface_parents == NULL)
		return ENOMEM;

	/* The groups' numbers start at 1, so the arrays have one slot more than there are groups. */
	window->surface_groups = calloc(SURFACE_GROUP_COUNT + 1U, sizeof(*window->surface_groups));
	if (window->surface_groups == NULL)
		return ENOMEM;
	window->surface_registries = calloc(SURFACE_GROUP_COUNT + 1U, sizeof(*window->surface_registries));
	if (window->surface_registries == NULL)
		return ENOMEM;

	/* Copies what the table's parents name, before a page can change it. */
	error = surface_copy_parents(window, constructors);
	if (error != 0)
		return error;

	/* And the array methods a value iterable takes, likewise. */
	error = surface_copy_array_functions(window);
	if (error != 0)
		return error;

	/* The global object may hold values made later from now on (the maker is the realm's already). */
	vm_object_now(realm->global)->flags |= VM_OBJECT_LAZY_SLOTS;

	/* Makes the names that are made at once (those of interfaces whose objects the window makes). */
	error = surface_make_eager(window);
	if (error != 0)
		return error;

	/* Gives the global object its names in the observed order, the made-later ones as values made later. */
	error = surface_order_install(window);
	if (error != 0)
		return error;

	/* Succeeded: the global object has the table's names. */
	return 0;
}

/*
 * Gives the realm this file's maker of values made later, which passes the
 * language's numbers and bind's other tables' on.  The window's
 * installation calls it before it gives any object a value made later.
 */
void
bind_surface_begin(
	struct vm_realm *realm)
{
	/* The language's own values made later are made through it too. */
	realm->lazy_make = surface_lazy_make;
}

/* Gives the surface number of an interface by its name; ENOENT when the table has none of that name. */
int
bind_surface_number(
	const char *name,
	uint32_t *number)
{
	uint32_t index;

	/* The table is short and the lookup is rare, so it is read in order. */
	for (index = 0; index < (uint32_t)SURFACE_INTERFACE_COUNT; index++) {
		if (strcmp(surface_interfaces[index].name, name) == 0) {
			*number = index;
			return 0;
		}
	}
	return ENOENT;
}

/*
 * Gives the surface number of the interface the SVG elements of a local name
 * have; ENOENT when the table gives them none (the binding's own interfaces
 * and the generic SVGElement are not in it).
 */
int
bind_surface_svg_element(
	const struct vm_string *local_name,
	uint32_t *number)
{
	uint32_t index;

	/* A name is told by its first unit before it is compared; the table is short. */
	if (local_name->length == 0)
		return ENOENT;
	for (index = 0; index < (uint32_t)SURFACE_SVG_TAG_COUNT; index++) {
		if (surface_svg_tags[index].name == NULL)
			break;
		if ((unsigned char)surface_svg_tags[index].name[0] != vm_string_at(local_name, 0))
			continue;
		if (vm_string_equal_ascii(local_name, surface_svg_tags[index].name)) {
			*number = surface_svg_tags[index].number;
			return 0;
		}
	}
	return ENOENT;
}

/*
 * Gives the binding's interface a surface interface inherits from: the first
 * of its parents (itself excluded) that is one of the binding's.  A document
 * of a factory keeps only the binding's prototypes, so its objects get this
 * one.
 */
int
bind_surface_bind_ancestor(
	uint32_t number,
	int *index)
{
	const struct surface_interface *entry;
	uint32_t count;

	/* Follows the parents; a table whose parents loop is refused by its generator, and the count keeps a fault from looping. */
	if (number >= (uint32_t)SURFACE_INTERFACE_COUNT)
		return EINVAL;
	entry = &surface_interfaces[number];
	for (count = 0; count < (uint32_t)SURFACE_INTERFACE_COUNT; count++) {
		if (entry->parent_kind == SURFACE_PARENT_BIND) {
			*index = entry->parent;
			return 0;
		}
		if (entry->parent_kind != SURFACE_PARENT_SURFACE)
			return EINVAL;
		entry = &surface_interfaces[entry->parent];
	}
	return EINVAL;
}

/*
 * Reads which member of which interface the running native of the table was
 * made for, from the data of its function (see surface.h); EINVAL when the
 * data names none.
 */
int
bind_surface_callee(
	const struct vm_realm *realm,
	uint32_t *number,
	uint32_t *index)
{
	const struct vm_function *callee;
	uint32_t data;

	/* The function the realm is running and the number it keeps. */
	callee = js_builtin_callee(realm);
	if (callee == NULL || !vm_value_is_int32(callee->data))
		return EINVAL;
	data = (uint32_t)vm_value_as_int32(callee->data);
	*number = data >> 16;
	*index = data & 0xffffU;
	if (*number >= (uint32_t)SURFACE_INTERFACE_COUNT)
		return EINVAL;

	/* Succeeded: the interface and the member are named. */
	return 0;
}

/* Gives the entry of a surface number, or NULL when the number is out of range. */
const struct surface_interface *
bind_surface_entry(
	uint32_t number)
{
	/* The table holds as many entries as its count. */
	if (number >= (uint32_t)SURFACE_INTERFACE_COUNT)
		return NULL;
	return &surface_interfaces[number];
}

/* Gives a member of an entry by its index among the entry's members, or NULL when the index is out of range. */
const struct surface_member *
bind_surface_entry_member(
	const struct surface_interface *entry,
	uint32_t index)
{
	/* The entry's members follow one another in the table. */
	if (index >= entry->member_count)
		return NULL;
	return &surface_members[entry->first_member + index];
}

/* Gives the name of a script group by its number, or NULL when the number is no group's. */
const char *
bind_surface_group_name(
	unsigned group)
{
	/* Number 0 is no group, and the groups follow it. */
	if (group == 0U)
		return NULL;
	if (group > (unsigned)SURFACE_GROUP_COUNT)
		return NULL;

	/* Succeeded: the group's name. */
	return surface_group_names[group];
}

/*
 * Gives the interface object of a surface number, making it and its parents
 * when it is not made yet.
 *
 * Nothing runs a script, and nothing is added to or taken from the global
 * object.  It returns 0, EINVAL (the number is out of range, or the table
 * names a parent that is not there) or ENOMEM.
 */
int
bind_surface_object(
	struct bind_window *window,
	uint32_t number,
	struct vm_object **object)
{
	struct vm_object *made;
	int error;

	/* Refuses a number the table does not have. */
	if (number >= (uint32_t)SURFACE_INTERFACE_COUNT)
		return EINVAL;
	if (window->surface_objects == NULL)
		return EINVAL;

	/* An object made before is the one every use gets. */
	if (window->surface_objects[number] != NULL) {
		*object = window->surface_objects[number];
		return 0;
	}

	/* Makes it. */
	made = NULL;
	error = surface_make(window, number, &made);
	if (error != 0)
		return error;

	/* Keeps it, so that every later use finds it again whatever the page does with the global object's name. */
	window->surface_objects[number] = made;
	*object = vm_object_now(made);

	/* Succeeded: the object is made. */
	return 0;
}

/*
 * Gives the prototype of the interface of a surface number, making the
 * interface when it is not made yet.
 *
 * A namespace has no prototype (EINVAL).  It returns 0, EINVAL or ENOMEM.
 */
int
bind_surface_prototype(
	struct bind_window *window,
	uint32_t number,
	struct vm_object **prototype)
{
	struct vm_object *constructor;
	struct vm_property property;
	vm_value key;
	int found;
	int error;

	/* Makes the interface object. */
	constructor = NULL;
	error = bind_surface_object(window, number, &constructor);
	if (error != 0)
		return error;

	/* A namespace object is no constructor. */
	if (surface_interfaces[number].type == SURFACE_NAMESPACE)
		return EINVAL;

	/* Reads the interface object's prototype, which no script can change (it is neither writable nor configurable). */
	key = vm_common_key_get(window->realm->heap, VM_COMMON_KEY_PROTOTYPE);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	found = vm_object_get_own_ordinary(constructor, key, &property);
	if (found <= 0)
		return EINVAL;
	if (!vm_value_is_object(*property.value))
		return EINVAL;
	*prototype = vm_object_of(*property.value);

	/* Succeeded: the prototype is the interface's. */
	return 0;
}

/*
 * Marks what the window keeps of the table's objects.
 *
 * The slots are visited, not marked by value, so that a collector that moves
 * cells finds them at their new addresses.
 */
void
bind_surface_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	size_t index;

	/* The interface objects made so far. */
	if (window->surface_objects != NULL) {
		for (index = 0; index < (size_t)SURFACE_INTERFACE_COUNT; index++)
			VM_HEAP_VISIT_FIELD(heap, window->surface_objects[index]);
	}

	/* The parents copied when the window was installed. */
	if (window->surface_parents != NULL) {
		for (index = 0; index < (size_t)SURFACE_PARENT_COUNT; index++)
			VM_HEAP_VISIT_FIELD(heap, window->surface_parents[index]);
	}

	/* The array methods of value iterables. */
	for (index = 0; index < sizeof(window->surface_array_functions) / sizeof(window->surface_array_functions[0]); index++)
		VM_HEAP_VISIT_FIELD(heap, window->surface_array_functions[index]);

	/* The script groups' objects and their values' records, up to and including the last group's number. */
	if (window->surface_groups != NULL) {
		for (index = 0; index <= (size_t)SURFACE_GROUP_COUNT; index++)
			VM_HEAP_VISIT_FIELD(heap, window->surface_groups[index]);
	}
	if (window->surface_registries != NULL) {
		for (index = 0; index <= (size_t)SURFACE_GROUP_COUNT; index++)
			VM_HEAP_VISIT_FIELD(heap, window->surface_registries[index]);
	}
}

/*
 * Frees what the window keeps of the table.  The realm keeps its maker, which
 * still makes the language's own built-ins and gives undefined for a name of
 * the table once the arrays are gone.
 *
 * The objects belong to the collector and are not touched.
 */
void
bind_surface_release(
	struct bind_window *window)
{
	/* The arrays. */
	free(window->surface_objects);
	window->surface_objects = NULL;
	free(window->surface_parents);
	window->surface_parents = NULL;
	free(window->surface_groups);
	window->surface_groups = NULL;
	free(window->surface_registries);
	window->surface_registries = NULL;
}

/*
 * The realm's maker: the numbers below the table's are the language's own
 * built-ins', which their maker makes; the style properties' and the event
 * handlers' accessors are their files' (they need only the realm, so they
 * are made after the window is gone too); the others are the table's.
 */
static int
surface_lazy_make(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	struct bind_window *window;
	struct vm_object *object;
	int error;

	/* The language's own built-ins. */
	if (number < SURFACE_LAZY_BASE) {
		error = js_builtin_lazy_make(realm, number, value);
		if (error != 0)
			return error;

		/* Succeeded: the built-in is made. */
		return 0;
	}

	/* The accessors of bind's other tables, the higher range first. */
	if (number >= BIND_LAZY_REFLECT) {
		error = bind_reflect_lazy_make(realm, number - BIND_LAZY_REFLECT, value);
		if (error != 0)
			return error;

		/* Succeeded: the reflected member's accessor is made. */
		return 0;
	}
	if (number >= BIND_LAZY_HANDLER) {
		error = bind_handler_lazy_make(realm, number - BIND_LAZY_HANDLER, value);
		if (error != 0)
			return error;

		/* Succeeded: the handler's accessor is made. */
		return 0;
	}
	if (number >= BIND_LAZY_STYLE) {
		error = bind_style_lazy_make(realm, number - BIND_LAZY_STYLE, value);
		if (error != 0)
			return error;

		/* Succeeded: the style property's accessor is made. */
		return 0;
	}

	/* A realm whose window is gone, or has let its table go, makes nothing. */
	window = bind_window_of(realm);
	if (window == NULL || window->surface_objects == NULL) {
		*value = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* The interface object of the number. */
	object = NULL;
	error = bind_surface_object(window, number - SURFACE_LAZY_BASE, &object);
	if (error != 0)
		return error;
	*value = vm_value_cell(object);

	/* Succeeded: the name's object is made. */
	return 0;
}

/* The one function every stub member is: it throws, as a member of an interface does when no object of the interface is its receiver. */
static int
surface_stub(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The error browsers throw for a receiver that is not of the interface. */
	*result = VM_VALUE_UNDEFINED;
	error = bind_throw_illegal(realm);

	/* Reports the throw. */
	return error;
}

/* Makes the object of a surface number: an interface object, a namespace object, or the object an alias names. */
static int
surface_make(
	struct bind_window *window,
	uint32_t number,
	struct vm_object **object)
{
	const struct surface_interface *entry;
	int error;

	/* Which kind of name it is. */
	entry = &surface_interfaces[number];
	switch (entry->type) {
	case SURFACE_INTERFACE:
		error = surface_make_interface(window, entry, object);
		break;
	case SURFACE_NAMESPACE:
		error = surface_make_namespace(window, entry, object);
		break;
	case SURFACE_ALIAS:
		error = surface_make_alias(window, entry, object);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the object is made. */
	return 0;
}

/* Makes an interface: its prototype with its members, its interface object (the constructor) with its own members, and the parents' links. */
static int
surface_make_interface(
	struct bind_window *window,
	const struct surface_interface *entry,
	struct vm_object **object)
{
	struct vm_realm *realm;
	struct vm_object *parent_prototype;
	struct vm_object *parent_constructor;
	vm_value parent;
	vm_value prototype;
	vm_value constructor;
	vm_native construct;
	vm_native call;
	struct vm_function *made;
	size_t mark;
	int error;

	/* Refuses what this file cannot make yet: objects of the interface that exist already. */
	if (entry->instances == SURFACE_INSTANCES_EXISTING)
		return EINVAL;

	/* What a call without new and one with new do, by how the interface is constructed. */
	call = bind_illegal_constructor;
	if (entry->construct == SURFACE_CONSTRUCT_ILLEGAL) {
		construct = bind_illegal_constructor;
	} else if (entry->construct == SURFACE_CONSTRUCT_EVENT) {
		construct = bind_surface_event_construct;
	} else if (entry->construct == SURFACE_CONSTRUCT_NATIVE) {
		construct = entry->construct_native;
	} else if (entry->construct == SURFACE_CONSTRUCT_SCRIPT) {
		construct = bind_surface_script_construct;
		call = bind_surface_script_plain_call;
	} else {
		return EINVAL;
	}
	if (construct == NULL)
		return EINVAL;

	/* What the prototype and the interface object inherit from. */
	parent_prototype = NULL;
	parent_constructor = NULL;
	error = surface_parents_of(window, entry, &parent_prototype, &parent_constructor);
	if (error != 0)
		return error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &constructor);
	vm_pin_local(window->realm->heap, &parent);
	vm_pin_local(window->realm->heap, &prototype);

	/* The prototype. */
	realm = window->realm;
	parent = vm_value_cell(parent_constructor);
	prototype = vm_value_cell(vm_object_create(realm->heap, parent_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);

	/* The interface object: calling it and new throw like a constructor that is refused does, unless the table gives a constructor. */
	error = js_builtin_function(realm, entry->name, entry->length, call, construct, &made);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	constructor = vm_value_cell(made);

	/* The constructors the events and the script groups share read which interface they make from the interface object. */
	if (entry->construct == SURFACE_CONSTRUCT_EVENT || entry->construct == SURFACE_CONSTRUCT_SCRIPT)
		surface_function_data(constructor, (uint32_t)(entry - surface_interfaces) << 16);

	/* Its prototype property, which no script can change. */
	error = js_builtin_value(realm, vm_object_of(constructor), "prototype", prototype, 0);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The prototype's members, then its constructor property (the observed order has it after them). */
	error = surface_define_members(realm, vm_object_of(prototype), entry, 0);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	error = js_builtin_value(realm, vm_object_of(prototype), "constructor", constructor, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Its class label. */
	error = surface_define_tag(realm, vm_object_of(prototype), entry->name);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The interface object's own members: its constants, static attributes and operations. */
	error = surface_define_members(realm, vm_object_of(constructor), entry, 1);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The interface object inherits from its parent's (Object.getPrototypeOf(PerformanceNavigationTiming) is PerformanceResourceTiming). */
	if (parent != VM_VALUE_EMPTY) {
		vm_object_put_prototype(realm->heap, vm_object_of(constructor), vm_object_of(parent));
	}

	/* Succeeded: the interface object is made. */
	*object = &vm_function_now(vm_function_of(constructor))->object;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes a namespace: an ordinary object with its operations, attributes and constants and its class label. */
static int
surface_make_namespace(
	struct bind_window *window,
	const struct surface_interface *entry,
	struct vm_object **object)
{
	struct vm_realm *realm;
	vm_value namespace_object;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &namespace_object);

	/* The object, which inherits from Object.prototype. */
	realm = window->realm;
	namespace_object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (namespace_object == VM_VALUE_EMPTY)
		return vm_pin_return(window->realm->heap, mark, ENOMEM);

	/* Its members, all of the namespace's own. */
	error = surface_define_members(realm, vm_object_of(namespace_object), entry, 1);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Its class label. */
	error = surface_define_tag(realm, vm_object_of(namespace_object), entry->name);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: the namespace object is made. */
	*object = vm_object_now(vm_object_of(namespace_object));
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Gives the object an alias names: the very object the interface it names is, as the window made it when a page could not have changed it. */
static int
surface_make_alias(
	struct bind_window *window,
	const struct surface_interface *entry,
	struct vm_object **object)
{
	struct vm_object *target;
	int error;

	/* What the name names, by where the table says it is. */
	target = NULL;
	switch (entry->parent_kind) {
	case SURFACE_PARENT_SURFACE:
		error = bind_surface_object(window, (uint32_t)entry->parent, &target);
		if (error != 0)
			return error;
		break;
	case SURFACE_PARENT_GLOBAL:
		target = window->surface_parents[entry->parent];
		break;
	case SURFACE_PARENT_BIND:
		target = window->surface_parents[2 * SURFACE_GLOBAL_COUNT + entry->parent];
		break;
	default:
		break;
	}

	/* A target that was not there when the window was installed is a fault of the table. */
	if (target == NULL)
		return EINVAL;

	/* Succeeded: the alias is its target. */
	*object = target;
	return 0;
}

/*
 * Finds what an interface's prototype and interface object inherit from: the
 * parent's prototype and the parent's constructor (NULL for the language's
 * own, Object.prototype and Function.prototype).
 */
static int
surface_parents_of(
	struct bind_window *window,
	const struct surface_interface *entry,
	struct vm_object **prototype,
	struct vm_object **constructor)
{
	struct vm_object *copied_constructor;
	struct vm_object *copied_prototype;
	int error;

	/* The parent by the kind the table gives. */
	switch (entry->parent_kind) {
	case SURFACE_PARENT_OBJECT:
		*prototype = window->realm->object_prototype;
		*constructor = NULL;
		break;
	case SURFACE_PARENT_BIND:
		*prototype = window->prototypes[entry->parent];
		*constructor = window->surface_parents[2 * SURFACE_GLOBAL_COUNT + entry->parent];
		break;
	case SURFACE_PARENT_SURFACE:
		/* Finding the prototype makes the interface object, which the window then keeps. */
		error = bind_surface_prototype(window, (uint32_t)entry->parent, prototype);
		if (error != 0)
			return error;
		*constructor = window->surface_objects[entry->parent];
		break;
	case SURFACE_PARENT_GLOBAL:
		copied_constructor = window->surface_parents[entry->parent];
		copied_prototype = window->surface_parents[SURFACE_GLOBAL_COUNT + entry->parent];
		*prototype = copied_prototype;
		*constructor = copied_constructor;
		break;
	default:
		return EINVAL;
	}

	/* A parent that was not there when the window was installed is a fault of the table. */
	if (*prototype == NULL)
		return EINVAL;

	/* Succeeded: the parents are found. */
	return 0;
}

/* Defines the members of an interface that are the prototype's (statics 0) or the interface object's (statics 1) on the object, in the table's order. */
static int
surface_define_members(
	struct vm_realm *realm,
	struct vm_object *target,
	const struct surface_interface *entry,
	int statics)
{
	const struct surface_member *member;
	uint32_t index;
	vm_value target_value;
	size_t mark;
	int hidden;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	target_value = vm_value_cell(target);
	vm_pin_argument(realm->heap, &target_value);

	/* Each member of the kind that belongs on the object. */
	for (index = 0; index < entry->member_count; index++) {
		member = &surface_members[entry->first_member + index];
		if (surface_member_is_static(member) != statics)
			continue;
		hidden = surface_member_hidden(entry, member);
		if (hidden)
			continue;
		error = surface_define_member(realm, vm_object_of(target_value), entry, member);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the members are defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Defines one member on the object by its kind. */
static int
surface_define_member(
	struct vm_realm *realm,
	struct vm_object *target,
	const struct surface_interface *entry,
	const struct surface_member *member)
{
	int error;

	/* A constant is enumerable and neither writable nor configurable; the other kinds have their own definitions. */
	switch (member->kind) {
	case SURFACE_CONSTANT:
	case SURFACE_STATIC_CONSTANT:
		error = js_builtin_value(realm, target, member->name, vm_value_number(member->constant), VM_PROPERTY_ENUMERABLE);
		break;
	case SURFACE_OPERATION:
	case SURFACE_STATIC_OPERATION:
		error = surface_define_operation(realm, target, entry, member);
		break;
	case SURFACE_ATTRIBUTE:
	case SURFACE_ATTRIBUTE_WRITABLE:
	case SURFACE_ATTRIBUTE_FORWARD:
	case SURFACE_STATIC_ATTRIBUTE:
		error = surface_define_attribute(realm, target, entry, member);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the member is defined. */
	return 0;
}

/* Defines an operation: a function that is writable, enumerable and configurable, or writable and configurable when it is keyed by a symbol. */
static int
surface_define_operation(
	struct vm_realm *realm,
	struct vm_object *target,
	const struct surface_interface *entry,
	const struct surface_member *member)
{
	struct vm_property property;
	struct vm_function *function;
	struct vm_object *same;
	const char *name;
	vm_native native;
	vm_value key;
	int symbol;
	vm_value target_value;
	size_t mark;
	int error;

	/* A value iterable's method is Array.prototype's own, which needs no data. */
	if (member->behavior == SURFACE_ARRAY) {
		error = surface_define_array_operation(realm, target, member);
		if (error != 0)
			return error;

		/* Succeeded: the operation is defined. */
		return 0;
	}

	/* What the operation calls: a stub throws, a native member calls its function, a script's member is forwarded to its group. */
	if (member->behavior == SURFACE_STUB)
		native = surface_stub;
	else if (member->behavior == SURFACE_NATIVE)
		native = member->getter;
	else if (member->kind == SURFACE_STATIC_OPERATION)
		native = bind_surface_script_static;
	else
		native = bind_surface_script_call;
	if (native == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	target_value = vm_value_cell(target);
	vm_pin_argument(realm->heap, &target_value);

	/* A member keyed by its name. */
	if (member->symbol == SURFACE_SYMBOL_NONE) {
		error = bind_define_operation(realm, vm_object_of(target_value), member->name, member->length, native);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);

		/* A native serves several members, told apart by what the function keeps. */
		if (member->behavior != SURFACE_STUB) {
			key = vm_key_from_ascii(realm->heap, member->name);
			if (key == VM_VALUE_EMPTY)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			if (vm_object_get_own_ordinary(vm_object_of(target_value), key, &property) <= 0)
				return vm_pin_return(realm->heap, mark, EINVAL);
			surface_function_data(*property.value, surface_member_data(entry, member));
		}

		/* Succeeded: the operation is defined. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/*
	 * A member keyed by a symbol.  Iteration's function is the same object as
	 * another: the realm's Array.prototype.values for an interface that
	 * iterates its indexed values (it has a length), else for one with
	 * entries, its entries when it has a get (a map-like or pair-iterable
	 * interface) and its values when it has none (a set-like one), else
	 * Array.prototype.values.  The table puts an interface's operations before
	 * its symbol-keyed members.  A new function is made only when there is
	 * none of these.
	 */
	name = "[Symbol.asyncIterator]";
	symbol = VM_SYMBOL_ASYNC_ITERATOR;
	same = NULL;
	if (member->symbol == SURFACE_SYMBOL_ITERATOR) {
		symbol = VM_SYMBOL_ITERATOR;
		name = "values";
		if (!surface_has_member(entry, "length") && surface_has_member(entry, "entries")) {
			if (surface_has_member(entry, "get"))
				name = "entries";
			key = vm_key_from_ascii(realm->heap, name);
			if (key == VM_VALUE_EMPTY)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			if (vm_object_get_own_ordinary(vm_object_of(target_value), key, &property) > 0 && vm_value_is_object(*property.value))
				same = vm_object_of(*property.value);
		} else {
			same = realm->intrinsics[VM_INTRINSIC_ARRAY_VALUES];
		}
	} else if (member->symbol != SURFACE_SYMBOL_ASYNC_ITERATOR) {
		return vm_pin_return(realm->heap, mark, EINVAL);
	}

	/* The function: the one found, or a new one. */
	if (same == NULL) {
		error = js_builtin_function(realm, name, member->length, native, NULL, &function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		if (member->behavior != SURFACE_STUB)
			surface_function_data(vm_value_cell(function), surface_member_data(entry, member));
		same = &function->object;
	}

	/* The property: writable and configurable, not enumerable. */
	key = vm_symbol_key(realm, symbol);
	error = vm_object_define(realm->heap, vm_object_of(target_value), key, vm_value_cell(same), JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the operation is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Defines an operation of a value iterable: the realm's own Array.prototype
 * function of its name (values and @@iterator are the same one), as it was
 * before any script.
 */
static int
surface_define_array_operation(
	struct vm_realm *realm,
	struct vm_object *target,
	const struct surface_member *member)
{
	struct bind_window *window;
	struct vm_object *function;
	vm_value target_value;
	vm_value key;
	uint32_t attributes;
	size_t mark;
	int error;

	/* The window that kept the functions. */
	window = bind_window_of(realm);
	if (window == NULL)
		return EINVAL;

	/* Keeps in a slot what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	target_value = vm_value_cell(target);
	vm_pin_argument(realm->heap, &target_value);

	/* The property's key: an operation's name, or iteration's symbol. */
	if (member->symbol == SURFACE_SYMBOL_NONE) {
		key = vm_key_from_ascii(realm->heap, member->name);
		if (key == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		attributes = JS_BUILTIN_METHOD | VM_PROPERTY_ENUMERABLE;
	} else {
		key = vm_symbol_key(realm, VM_SYMBOL_ITERATOR);
		attributes = JS_BUILTIN_METHOD;
	}

	/* The function of the member's name; iteration's is values. */
	function = NULL;
	if (member->symbol == SURFACE_SYMBOL_ITERATOR || strcmp(member->name, "values") == 0)
		function = realm->intrinsics[VM_INTRINSIC_ARRAY_VALUES];
	else if (strcmp(member->name, "entries") == 0)
		function = window->surface_array_functions[0];
	else if (strcmp(member->name, "keys") == 0)
		function = window->surface_array_functions[1];
	else if (strcmp(member->name, "forEach") == 0)
		function = window->surface_array_functions[2];
	if (function == NULL)
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* The property. */
	error = vm_object_define(realm->heap, vm_object_of(target_value), key, vm_value_cell(function), attributes);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the operation is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Defines an attribute: an accessor that is enumerable and configurable, with a setter when the attribute can be assigned (or forwards its assignment). */
static int
surface_define_attribute(
	struct vm_realm *realm,
	struct vm_object *target,
	const struct surface_interface *entry,
	const struct surface_member *member)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	vm_native getter;
	vm_native setter;
	vm_value key;
	vm_value target_value;
	size_t mark;
	int error;

	/* What the accessor calls. */
	getter = NULL;
	setter = NULL;
	if (member->behavior == SURFACE_STUB) {
		getter = surface_stub;
		if (member->kind == SURFACE_ATTRIBUTE_WRITABLE || member->kind == SURFACE_ATTRIBUTE_FORWARD)
			setter = surface_stub;
	} else if (member->behavior == SURFACE_NATIVE && member->kind != SURFACE_ATTRIBUTE_FORWARD) {
		getter = member->getter;
		setter = member->setter;
	} else if (member->behavior == SURFACE_SCRIPT && member->kind != SURFACE_ATTRIBUTE_FORWARD) {
		getter = bind_surface_script_get;
		if (member->kind == SURFACE_ATTRIBUTE_WRITABLE)
			setter = bind_surface_script_set;
	}
	if (getter == NULL)
		return EINVAL;
	if (member->symbol != SURFACE_SYMBOL_NONE)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	target_value = vm_value_cell(target);
	vm_pin_argument(realm->heap, &target_value);

	/* The accessor, whose functions are named "get NAME" and "set NAME". */
	error = js_builtin_accessor_flags(realm, vm_object_of(target_value), member->name, getter, setter, VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A native serves several members, told apart by what the functions keep. */
	if (member->behavior != SURFACE_STUB) {
		key = vm_key_from_ascii(realm->heap, member->name);
		if (key == VM_VALUE_EMPTY)
			return vm_pin_return(realm->heap, mark, ENOMEM);
		if (vm_object_get_own_ordinary(vm_object_of(target_value), key, &property) <= 0 || (property.attributes & VM_PROPERTY_ACCESSOR) == 0U)
			return vm_pin_return(realm->heap, mark, EINVAL);
		accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
		surface_function_data(accessor->getter, surface_member_data(entry, member));
		if (accessor->setter != VM_VALUE_UNDEFINED)
			surface_function_data(accessor->setter, surface_member_data(entry, member));
	}

	/* Succeeded: the attribute is defined. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The number a member's function keeps: the interface's surface number above the member's index among the interface's members. */
static uint32_t
surface_member_data(
	const struct surface_interface *entry,
	const struct surface_member *member)
{
	uint32_t number;
	uint32_t index;

	/* The two places in the table's arrays. */
	number = (uint32_t)(entry - surface_interfaces);
	index = (uint32_t)(member - &surface_members[entry->first_member]);
	return (number << 16) | index;
}

/* Keeps a number in the data of a function the table made; an int32 is no cell, so no barrier is needed. */
static void
surface_function_data(
	vm_value function,
	uint32_t data)
{
	struct vm_function *made;

	/* The function cell the value holds. */
	made = vm_function_of(function);
	made->data = vm_value_int32((int32_t)data);
}

/* Gives the object its class label (Object.prototype.toString says [object NAME]); the label is an atom, which lives as long as the heap. */
static int
surface_define_tag(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name)
{
	vm_value label;
	vm_value key;
	int error;

	/* The label and the well-known symbol that holds it. */
	label = vm_key_from_ascii(realm->heap, name);
	if (label == VM_VALUE_EMPTY)
		return ENOMEM;
	key = vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG);

	/* The property: configurable only. */
	error = vm_object_define(realm->heap, object, key, label, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return error;

	/* Succeeded: the label is defined. */
	return 0;
}

/* Tells whether a member is the interface object's (a static member or a constant of it) and not the prototype's. */
static int
surface_member_is_static(
	const struct surface_member *member)
{
	/* The static kinds. */
	if (member->kind == SURFACE_STATIC_ATTRIBUTE)
		return 1;
	if (member->kind == SURFACE_STATIC_OPERATION)
		return 1;
	if (member->kind == SURFACE_STATIC_CONSTANT)
		return 1;

	/* The prototype's. */
	return 0;
}

/* Tells whether the interface has a prototype member of a name. */
static int
surface_has_member(
	const struct surface_interface *entry,
	const char *name)
{
	const struct surface_member *member;
	uint32_t index;

	/* Each member of the prototype. */
	for (index = 0; index < entry->member_count; index++) {
		member = &surface_members[entry->first_member + index];
		if (surface_member_is_static(member))
			continue;
		if (strcmp(member->name, name) == 0)
			return 1;
	}

	/* None has it. */
	return 0;
}

/* Reads a global of the window as the window has it now, an object stored in an ordinary data property; NULL when there is no such object. */
static int
surface_global_value(
	struct vm_realm *realm,
	const char *name,
	struct vm_object **object)
{
	struct vm_property property;
	vm_value key;
	int found;

	/* The stored property, which no value made later takes the place of (the table's globals are the prelude's own). */
	*object = NULL;
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	found = vm_object_get_own_ordinary(realm->global, key, &property);
	if (found <= 0)
		return 0;
	if ((property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return 0;
	if (!vm_value_is_object(*property.value))
		return 0;
	*object = vm_object_of(*property.value);

	/* Succeeded: the object is found. */
	return 0;
}

/* Copies the objects the table's parents and aliases name: the globals of the prelude, with their prototypes, and the window's interface objects. */
static int
surface_copy_parents(
	struct bind_window *window,
	const vm_value *constructors)
{
	struct vm_realm *realm;
	struct vm_object **parents;
	struct vm_object *constructor;
	struct vm_property property;
	vm_value key;
	uint32_t index;
	int found;
	int error;

	/* The globals' constructors, then their prototypes (a function's prototype property is its own, which a page may reassign). */
	realm = window->realm;
	parents = window->surface_parents;
	key = vm_common_key_get(realm->heap, VM_COMMON_KEY_PROTOTYPE);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	for (index = 0; index < (uint32_t)SURFACE_GLOBAL_COUNT; index++) {
		constructor = NULL;
		error = surface_global_value(realm, surface_globals[index], &constructor);
		if (error != 0)
			return error;
		if (constructor == NULL)
			continue;
		found = vm_object_get_own_ordinary(constructor, key, &property);
		if (found <= 0 || !vm_value_is_object(*property.value))
			continue;
		parents[index] = constructor;
		parents[(uint32_t)SURFACE_GLOBAL_COUNT + index] = vm_object_of(*property.value);
	}

	/*
	 * The window's interface objects that a name of the table has as its
	 * parent or names as what it is.  Only parent_kind is read: an interface
	 * of existing objects whose existing_kind names a window's object must
	 * be copied here too when the table first has one.
	 */
	for (index = 0; index < (uint32_t)SURFACE_INTERFACE_COUNT; index++) {
		if (surface_interfaces[index].parent_kind != SURFACE_PARENT_BIND)
			continue;
		parents[2U * (uint32_t)SURFACE_GLOBAL_COUNT + (uint32_t)surface_interfaces[index].parent] =
		    vm_object_of(vm_object_elements(vm_object_of(*constructors))[surface_interfaces[index].parent]);
	}

	/* Succeeded: the parents are copied. */
	return 0;
}

/* Keeps Array.prototype's entries, keys and forEach as they are at the install, when no script has run. */
static int
surface_copy_array_functions(
	struct bind_window *window)
{
	static const char *const names[] = { "entries", "keys", "forEach" };
	struct vm_realm *realm;
	struct vm_property property;
	vm_value key;
	size_t index;
	int found;

	/* Each method, an own data property of Array.prototype. */
	realm = window->realm;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		key = vm_key_from_ascii(realm->heap, names[index]);
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		found = vm_object_get_own_ordinary(realm->array_prototype, key, &property);
		if (found <= 0 || !vm_value_is_object(*property.value))
			return EINVAL;
		window->surface_array_functions[index] = vm_object_of(*property.value);
	}

	/* Succeeded: the functions are kept. */
	return 0;
}

/* Makes the names the table makes at once and defines them on the global object (the interfaces the window makes at once need their descendants to be there). */
static int
surface_make_eager(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct vm_object *object;
	vm_value key;
	uint32_t index;
	int error;

	/* Each name of the eager mode. */
	realm = window->realm;
	for (index = 0; index < (uint32_t)SURFACE_INTERFACE_COUNT; index++) {
		if (surface_interfaces[index].mode != SURFACE_EAGER)
			continue;

		/* Makes the object, which the window keeps. */
		object = NULL;
		error = bind_surface_object(window, index, &object);
		if (error != 0)
			return error;

		/* Defines the global's property, writable and configurable as an interface object's is. */
		key = vm_key_from_ascii(realm->heap, surface_interfaces[index].name);
		if (key == VM_VALUE_EMPTY)
			return ENOMEM;
		error = vm_object_define(realm->heap, realm->global, key, vm_value_cell(object), SURFACE_GLOBAL_ATTRIBUTES);
		if (error != 0)
			return error;
	}

	/* Succeeded: the eager names are defined. */
	return 0;
}

/* Gives the global object's names the observed order, and adds the made-later names (a value made later each) where the order has them. */
static int
surface_order_install(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_key *keys;
	vm_value *fill;
	uint32_t *attributes;
	const struct surface_interface *entry;
	uint32_t index;
	int number;
	int hidden;
	int error;

	/* The three arrays the engine's ordering takes, in one allocation. */
	realm = window->realm;
	keys = malloc((size_t)SURFACE_ORDER_COUNT * (sizeof(*keys) + sizeof(*fill) + sizeof(*attributes)));
	if (keys == NULL)
		return ENOMEM;
	fill = keys + SURFACE_ORDER_COUNT;
	attributes = (uint32_t *)(void *)(fill + SURFACE_ORDER_COUNT);

	/* Each name in the observed order: its key, and the value a name that the global object lacks is added with. */
	for (index = 0; index < (uint32_t)SURFACE_ORDER_COUNT; index++) {
		keys[index] = vm_key_from_ascii(realm->heap, surface_order[index].name);
		if (keys[index] == VM_VALUE_EMPTY) {
			free(keys);
			return ENOMEM;
		}

		/* A name the window makes at once, or the table made at once, is only moved; a name made later is added as a value made later. */
		fill[index] = VM_VALUE_EMPTY;
		attributes[index] = SURFACE_GLOBAL_ATTRIBUTES;
		number = surface_order[index].number;
		if (number >= 0) {
			entry = &surface_interfaces[number];
			hidden = surface_hidden(entry);
			if (entry->mode == SURFACE_LAZY && !hidden)
				fill[index] = vm_value_lazy(SURFACE_LAZY_BASE + (uint32_t)number);
		}
	}

	/* Puts the global object's names in the order, which leaves what the table does not name where it was, after them. */
	error = vm_object_order_keys(realm->heap, realm->global, keys, fill, attributes, (uint32_t)SURFACE_ORDER_COUNT);
	free(keys);
	if (error != 0)
		return error;

	/* Succeeded: the global object's names are in the observed order. */
	return 0;
}

/* Whether a name of the table is kept off the global object for now: an interface of WebGL, WebGPU or Web Audio that is not shown. */
static int
surface_hidden(
	const struct surface_interface *entry)
{
	const char *group;
	size_t index;
	int audio;
	int differs;
	int shown;

	/* The names of WebGL wait for the environment variable (bind/webgl.c). */
	differs = strncmp(entry->name, "WebGL", 5);
	if (differs == 0) {
		shown = bind_webgl_shown();
		if (!shown)
			return 1;
	}

	/* The names of WebGPU too (bind/webgpu.c): three letters are compared first, as most names are none of them. */
	differs = strncmp(entry->name, "GPU", 3);
	if (differs == 0) {
		shown = bind_webgpu_shown();
		if (!shown)
			return 1;
	}

	/* An interface of the group "web-audio", or one of its names that no member of the group gives yet. */
	audio = 0;
	group = bind_surface_group_name(entry->group);
	if (group != NULL) {
		differs = strcmp(group, "web-audio");
		if (differs == 0)
			audio = 1;
	}
	for (index = 0; index < sizeof(surface_audio_names) / sizeof(surface_audio_names[0]); index++) {
		differs = strcmp(entry->name, surface_audio_names[index]);
		if (differs == 0)
			audio = 1;
	}

	/* The other names are always there. */
	if (!audio)
		return 0;

	/* The names of Web Audio wait for the environment variable. */
	wb_once_run(&surface_audio_once, surface_audio_read, NULL);
	if (!surface_audio_shown)
		return 1;

	/* Those of the audio worklet wait for theirs as well. */
	for (index = 0; index < sizeof(surface_worklet_names) / sizeof(surface_worklet_names[0]); index++) {
		differs = strcmp(entry->name, surface_worklet_names[index]);
		if (differs == 0 && !surface_worklet_shown)
			return 1;
	}

	/* Succeeded: the name is shown. */
	return 0;
}

/* Whether a member of an interface is not defined for now: a context's audioWorklet waits for the worklet's names. */
static int
surface_member_hidden(
	const struct surface_interface *entry,
	const struct surface_member *member)
{
	int differs;

	/* Every other member is defined. */
	differs = strcmp(member->name, "audioWorklet");
	if (differs != 0)
		return 0;
	differs = strcmp(entry->name, "BaseAudioContext");
	if (differs != 0)
		return 0;

	/* The worklet's environment variable shows it. */
	wb_once_run(&surface_audio_once, surface_audio_read, NULL);
	if (surface_worklet_shown)
		return 0;

	/* Succeeded: the member is hidden. */
	return 1;
}

/* Reads whether the environment asks for the interfaces of Web Audio. */
static void
surface_audio_read(
	void *argument)
{
	const char *value;
	int differs;

	UNUSED_PARAMETER(argument);

	/* BROWSER_AUDIOWORKLET=1 shows the audio worklet's names, among those of Web Audio. */
	value = getenv("BROWSER_AUDIOWORKLET");
	if (value != NULL) {
		differs = strcmp(value, "1");
		if (differs == 0)
			surface_worklet_shown = 1;
	}

	/* Only BROWSER_WEBAUDIO=1 shows them. */
	value = getenv("BROWSER_WEBAUDIO");
	if (value == NULL)
		return;
	differs = strcmp(value, "1");
	if (differs == 0)
		surface_audio_shown = 1;
}
