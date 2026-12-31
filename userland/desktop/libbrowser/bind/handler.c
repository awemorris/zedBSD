/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Event handlers: the onclick-like attributes of HTML, SVG and MathML
 * elements, the document, the window, and the body and frameset elements
 * (for the window), and the content attributes (onclick="...") compiled
 * into them, which only HTML, SVG and MathML elements have.
 *
 * A handler is one of its target's listeners, marked as the handler of
 * its type, placed where it was first set: setting it adds the listener
 * at the end.  The value of a content attribute enters a handler as
 * uncompiled text, which is compiled the first time the handler is
 * needed; the text of an attribute the parser set is placed among the
 * other listeners as if it had been added when its element was made.
 * Changing the attribute replaces the text and keeps the place; removing
 * the attribute, or setting the handler to null, takes the handler away,
 * and the next value is added at the end.
 * The body and frameset elements' handlers of the window's events (onload
 * and the like) are the window's.
 * A prototype's accessors are made when first read; the window's, on the
 * global object, are made with the window.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The sets of event handlers a type's handler belongs to. */
#define HANDLER_GLOBAL	0x1U	/* GlobalEventHandlers: elements, the document and the window */
#define HANDLER_ELEMENT	0x2U	/* DocumentAndElementEventHandlers: elements and the document */
#define HANDLER_WINDOW	0x4U	/* WindowEventHandlers: the window, and the body and frameset elements for it */
#define HANDLER_REFLECT	0x8U	/* the ones of GlobalEventHandlers the body and frameset elements have for the window */
#define HANDLER_DOCUMENT	0x10U	/* the document's own */
#define HANDLER_SHADOW	0x20U	/* ShadowRoot's own */

/*
 * An event type with a handler, and the sets it belongs to.
 */
struct handler_type {
	const char *name;
	unsigned sets;
};

/*
 * The event types whose handlers the interfaces have.  The table is
 * constant for the life of the program and ends with a NULL name.  A
 * handler's name, and its content attribute's, is on and the type in lower
 * case (onwebkittransitionend for webkitTransitionEnd).  The touch handlers
 * are left out until the engine fires a TouchEvent, so that a page which
 * picks its input path by testing for them (such as 'ontouchstart' in
 * window) does not wait for events that never come.
 */
static const struct handler_type handler_types[] = {
	{ "abort", HANDLER_GLOBAL }, { "blur", HANDLER_GLOBAL | HANDLER_REFLECT }, { "change", HANDLER_GLOBAL },
	{ "click", HANDLER_GLOBAL }, { "contextmenu", HANDLER_GLOBAL }, { "dblclick", HANDLER_GLOBAL },
	{ "error", HANDLER_GLOBAL | HANDLER_REFLECT }, { "focus", HANDLER_GLOBAL | HANDLER_REFLECT }, { "input", HANDLER_GLOBAL },
	{ "keydown", HANDLER_GLOBAL }, { "keypress", HANDLER_GLOBAL }, { "keyup", HANDLER_GLOBAL },
	{ "load", HANDLER_GLOBAL | HANDLER_REFLECT }, { "mousedown", HANDLER_GLOBAL }, { "mouseenter", HANDLER_GLOBAL },
	{ "mouseleave", HANDLER_GLOBAL }, { "mousemove", HANDLER_GLOBAL }, { "mouseout", HANDLER_GLOBAL },
	{ "mouseover", HANDLER_GLOBAL }, { "mouseup", HANDLER_GLOBAL }, { "mousewheel", HANDLER_GLOBAL },
	{ "reset", HANDLER_GLOBAL },
	{ "resize", HANDLER_GLOBAL | HANDLER_REFLECT }, { "scroll", HANDLER_GLOBAL | HANDLER_REFLECT }, { "select", HANDLER_GLOBAL },
	{ "submit", HANDLER_GLOBAL }, { "wheel", HANDLER_GLOBAL },
	{ "canplay", HANDLER_GLOBAL }, { "durationchange", HANDLER_GLOBAL }, { "ended", HANDLER_GLOBAL },
	{ "loadeddata", HANDLER_GLOBAL }, { "loadedmetadata", HANDLER_GLOBAL }, { "pause", HANDLER_GLOBAL },
	{ "play", HANDLER_GLOBAL }, { "playing", HANDLER_GLOBAL }, { "seeked", HANDLER_GLOBAL },
	{ "seeking", HANDLER_GLOBAL }, { "timeupdate", HANDLER_GLOBAL },
	{ "auxclick", HANDLER_GLOBAL }, { "beforeinput", HANDLER_GLOBAL }, { "beforematch", HANDLER_GLOBAL },
	{ "beforetoggle", HANDLER_GLOBAL }, { "cancel", HANDLER_GLOBAL }, { "canplaythrough", HANDLER_GLOBAL },
	{ "close", HANDLER_GLOBAL }, { "drag", HANDLER_GLOBAL }, { "dragend", HANDLER_GLOBAL },
	{ "dragenter", HANDLER_GLOBAL }, { "dragleave", HANDLER_GLOBAL }, { "dragover", HANDLER_GLOBAL },
	{ "dragstart", HANDLER_GLOBAL }, { "drop", HANDLER_GLOBAL }, { "emptied", HANDLER_GLOBAL },
	{ "formdata", HANDLER_GLOBAL }, { "invalid", HANDLER_GLOBAL }, { "loadstart", HANDLER_GLOBAL },
	{ "progress", HANDLER_GLOBAL }, { "ratechange", HANDLER_GLOBAL }, { "scrollend", HANDLER_GLOBAL },
	{ "securitypolicyviolation", HANDLER_GLOBAL }, { "selectionchange", HANDLER_GLOBAL }, { "selectstart", HANDLER_GLOBAL },
	{ "slotchange", HANDLER_GLOBAL | HANDLER_SHADOW }, { "stalled", HANDLER_GLOBAL }, { "suspend", HANDLER_GLOBAL },
	{ "toggle", HANDLER_GLOBAL }, { "transitioncancel", HANDLER_GLOBAL }, { "transitionend", HANDLER_GLOBAL },
	{ "transitionrun", HANDLER_GLOBAL }, { "transitionstart", HANDLER_GLOBAL }, { "animationcancel", HANDLER_GLOBAL },
	{ "animationend", HANDLER_GLOBAL }, { "animationiteration", HANDLER_GLOBAL }, { "animationstart", HANDLER_GLOBAL },
	{ "volumechange", HANDLER_GLOBAL }, { "waiting", HANDLER_GLOBAL },
	{ "webkitAnimationEnd", HANDLER_GLOBAL }, { "webkitAnimationIteration", HANDLER_GLOBAL }, { "webkitAnimationStart", HANDLER_GLOBAL },
	{ "webkitTransitionEnd", HANDLER_GLOBAL },
	{ "pointerdown", HANDLER_GLOBAL }, { "pointermove", HANDLER_GLOBAL }, { "pointerup", HANDLER_GLOBAL },
	{ "pointercancel", HANDLER_GLOBAL }, { "pointerover", HANDLER_GLOBAL }, { "pointerout", HANDLER_GLOBAL },
	{ "pointerenter", HANDLER_GLOBAL }, { "pointerleave", HANDLER_GLOBAL }, { "gotpointercapture", HANDLER_GLOBAL },
	{ "lostpointercapture", HANDLER_GLOBAL },
	{ "command", HANDLER_GLOBAL }, { "contentvisibilityautostatechange", HANDLER_GLOBAL }, { "contextlost", HANDLER_GLOBAL },
	{ "contextrestored", HANDLER_GLOBAL }, { "pointerrawupdate", HANDLER_GLOBAL },
	{ "copy", HANDLER_ELEMENT }, { "cut", HANDLER_ELEMENT }, { "paste", HANDLER_ELEMENT },
	{ "fullscreenchange", HANDLER_ELEMENT }, { "fullscreenerror", HANDLER_ELEMENT },
	{ "webkitfullscreenchange", HANDLER_ELEMENT }, { "webkitfullscreenerror", HANDLER_ELEMENT },
	{ "afterprint", HANDLER_WINDOW }, { "beforeprint", HANDLER_WINDOW }, { "beforeunload", HANDLER_WINDOW },
	{ "hashchange", HANDLER_WINDOW }, { "languagechange", HANDLER_WINDOW }, { "message", HANDLER_WINDOW },
	{ "messageerror", HANDLER_WINDOW }, { "offline", HANDLER_WINDOW }, { "online", HANDLER_WINDOW },
	{ "pagehide", HANDLER_WINDOW }, { "pagereveal", HANDLER_WINDOW }, { "pageshow", HANDLER_WINDOW },
	{ "pageswap", HANDLER_WINDOW }, { "popstate", HANDLER_WINDOW },
	{ "rejectionhandled", HANDLER_WINDOW }, { "storage", HANDLER_WINDOW }, { "unhandledrejection", HANDLER_WINDOW },
	{ "unload", HANDLER_WINDOW },
	{ "readystatechange", HANDLER_DOCUMENT }, { "visibilitychange", HANDLER_DOCUMENT },
	{ NULL, 0U }
};

/* The entries of the table before its NULL name. */
#define HANDLER_TYPE_COUNT	(sizeof(handler_types) / sizeof(handler_types[0]) - 1U)

/* A handler's number keeps its type's index in its low byte (the accessors' functions and the values made later). */
_Static_assert(HANDLER_TYPE_COUNT <= 256U, "a handler type's index fits a byte");

/* The handlers' numbers stay below the reflected members'. */
_Static_assert(BIND_LAZY_HANDLER + ((unsigned)BIND_INTERFACES << 8) <= BIND_LAZY_REFLECT, "the handlers' numbers stay below the reflected members'");

static int handler_target(struct vm_realm *realm, vm_value this_value, vm_value *target, size_t *type_index);
static int handler_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int handler_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int handler_define(struct bind_window *window, struct vm_object *prototype, int interface, size_t type_index);
static int handler_make(struct vm_realm *realm, int interface, size_t type_index, vm_value *value);
static int handler_key(struct vm_heap *heap, void *context, uint32_t index, vm_value *key);
static int handler_name_key(struct vm_heap *heap, size_t type_index, vm_value *key);
static unsigned handler_sets_of(const struct vm_string *type);
static unsigned handler_interface_sets(int interface);
static int handler_has_attributes(const struct dom_element *element);
static int handler_is_body(const struct dom_element *element);
static struct dom_element *handler_body(const struct bind_window *window);
static int handler_attribute_name(struct vm_heap *heap, const struct vm_string *type, struct vm_string **name);
static void handler_lower(char *text);
static uint16_t handler_lower_unit(uint16_t unit);
static int handler_standalone_changed(struct dom_element *element, struct vm_string *type, int existed);
static int handler_scope(struct bind_window *window, struct dom_element *element, vm_value *scope);
static int handler_compile(struct bind_window *window, struct dom_node *node, struct vm_string *type, const struct vm_string *source, vm_value *handler);
static int handler_policy(struct bind_window *window, struct dom_node *node, const struct vm_string *source, int *allowed);
static int handler_scripting(struct bind_window *window, vm_value current);

/*
 * Defines the event handler attributes (onclick and the like) an
 * interface has (a BIND_ index) on its prototype.  The window's are on the
 * global object and made at once; the others are made when first read
 * (bind_handler_lazy_make).
 */
int
bind_define_handlers(
	struct bind_window *window,
	struct vm_object *prototype,
	int interface)
{
	unsigned sets;
	size_t index;
	vm_value prototype_value;
	size_t mark;
	int error;

	/* A prototype takes its interface's sets' accessors at once. */
	sets = handler_interface_sets(interface);
	if (interface != BIND_WINDOW) {
		error = vm_object_add_lazy_accessors(window->realm->heap, prototype, window->realm, BIND_LAZY_HANDLER + ((uint32_t)interface << 8), (uint32_t)HANDLER_TYPE_COUNT,
		    handler_key, &sets, VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_ENUMERABLE);
		if (error != 0)
			return error;

		/* Succeeded: the handlers are on the prototype. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(window->realm->heap, &prototype_value);

	/* One accessor per type of the window's sets. */
	for (index = 0; handler_types[index].name != NULL; index++) {
		if ((handler_types[index].sets & sets) == 0U)
			continue;
		error = handler_define(window, vm_object_of(prototype_value), interface, index);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* Succeeded: the handlers are defined. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes the accessor of one event handler of a prototype when it is first
 * read: the number holds the interface above the type's index (as
 * bind_define_handlers gave it).  A number past the table makes none.
 */
int
bind_handler_lazy_make(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	int status;

	/* The accessor of the number's interface and type. */
	*value = VM_VALUE_UNDEFINED;
	if ((number & 0xFFU) >= HANDLER_TYPE_COUNT)
		return 0;
	status = handler_make(realm, (int)(number >> 8), number & 0xFFU, value);
	if (status != 0)
		return status;

	/* Succeeded: the accessor is made. */
	return 0;
}

/* The element whose content attributes supply a target's handlers (the body's for the window's), or NULL. */
static struct dom_element *
handler_source(
	struct bind_window *window,
	vm_value current)
{
	struct dom_node *node;
	struct dom_element *element;

	/* The window's come from the body element's attributes. */
	if (vm_same_object(current, vm_value_cell(window->realm->global)))
		return handler_body(window);

	/* Otherwise only an HTML, SVG or MathML element's own. */
	node = bind_node_of(current);
	if (node == NULL || node->type != DOM_ELEMENT)
		return NULL;
	element = (struct dom_element *)node;
	if (!handler_has_attributes(element))
		return NULL;
	return element;
}

/*
 * Tells whether a content attribute of the source element (the target's,
 * or the body's for the window) is the target's handler of a type.
 */
static int
handler_applies(
	struct bind_window *window,
	vm_value current,
	const struct dom_element *element,
	const struct vm_string *type)
{
	unsigned sets;

	/* The window's are the window's events. */
	sets = handler_sets_of(type);
	if (vm_same_object(current, vm_value_cell(window->realm->global)))
		return (sets & (HANDLER_WINDOW | HANDLER_REFLECT)) != 0U;

	/* An element's are of the element's sets, but the body and frameset elements' of the window's events are the window's. */
	if ((sets & (HANDLER_GLOBAL | HANDLER_ELEMENT)) == 0U)
		return 0;
	if ((sets & HANDLER_REFLECT) != 0U && handler_is_body(element))
		return 0;
	return 1;
}

/*
 * Finds a target's handler listener of a type; a content attribute the
 * parser set, which no listener stands for yet, becomes one (uncompiled)
 * at the place it has had since its element was made.  It is not passive:
 * the parser set the attribute before the element was in a document, where
 * the DOM's default passive value is false.
 */
static int
handler_slot(
	struct bind_window *window,
	vm_value current,
	struct vm_string *type,
	struct bind_listeners **listeners,
	size_t *index,
	int *found)
{
	struct bind_listener listener;
	struct dom_element *element;
	struct dom_attribute *attribute;
	struct vm_string *name;
	size_t place;
	int status;

	/* A listener that stands for the handler already. */
	*found = 0;
	status = bind_listeners_of(window, current, 0, listeners);
	if (status != 0)
		return status;
	if (*listeners != NULL && bind_listeners_find_handler(*listeners, type, index)) {
		*found = 1;
		return 0;
	}

	/* Otherwise the content attribute, if the target has one. */
	element = handler_source(window, current);
	if (element == NULL)
		return 0;
	status = handler_attribute_name(window->realm->heap, type, &name);
	if (status != 0)
		return status;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute == NULL)
		return 0;

	/* Only an attribute of a handler the target has (looked at last, as most targets have none). */
	if (!handler_applies(window, current, element, type))
		return 0;

	/* It goes before the listeners added after its element was made. */
	listener.type = type;
	listener.callback = VM_VALUE_NULL;
	listener.source = attribute->value;
	listener.capture = 0;
	listener.once = 0;
	listener.handler = 1;
	listener.inactive = 0;
	listener.passive = 0;
	listener.generation = element->created;
	listener.incumbent = NULL;
	listener.signal = NULL;
	status = bind_listeners_of(window, current, 1, listeners);
	if (status != 0)
		return status;
	for (place = 0; place < (*listeners)->count; place++) {
		if ((*listeners)->items[place].generation > element->created)
			break;
	}
	status = bind_listeners_add(window->realm->heap, *listeners, &listener, place);
	if (status != 0)
		return status;
	bind_scroll_watch(window, current, type);
	*index = place;
	*found = 1;
	return 0;
}

/* Adds an active handler listener at the end of a target's listeners. */
static int
handler_append(
	struct bind_window *window,
	vm_value current,
	struct vm_string *type,
	vm_value callback,
	struct vm_string *source,
	struct vm_realm *incumbent)
{
	struct bind_listeners *listeners;
	struct bind_listener listener;
	int status;

	listener.incumbent = incumbent;
	listener.type = type;
	listener.callback = callback;
	listener.source = source;
	listener.capture = 0;
	listener.once = 0;
	listener.handler = 1;
	listener.inactive = 0;
	listener.passive = bind_default_passive(window, current, type);
	listener.generation = window->document->generation;
	listener.signal = NULL;
	status = bind_listeners_of(window, current, 1, &listeners);
	if (status != 0)
		return status;
	status = bind_listeners_add(window->realm->heap, listeners, &listener, listeners->count);
	if (status == 0)
		bind_scroll_watch(window, current, type);
	return status;
}

/*
 * Tells whether a target's handler text may be compiled: the document
 * of its content attributes (the element's node document, or the
 * window's own) must have a window that is not retired, and that
 * window's frame, if any, must let scripts run.
 */
static int
handler_scripting(
	struct bind_window *window,
	vm_value current)
{
	struct bind_window *view;
	struct dom_node *node;

	/* The window's handlers are of its own document; a target that is not a node has no content attributes. */
	if (vm_same_object(current, vm_value_cell(window->realm->global))) {
		view = window->document->view;
	} else {
		node = bind_node_of(current);
		if (node == NULL)
			return 1;
		view = node->document->view;
	}

	/* A document without a window, or with a retired one, compiles no handler text. */
	if (view == NULL || view->detached)
		return 0;

	/* Nor does a document whose sandbox (its own or inherited) lacks allow-scripts. */
	if ((view->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* Succeeded: scripting is enabled for the document. */
	return 1;
}

/*
 * Makes a target's handler of a type current: an uncompiled content
 * attribute (one the parser set, or one changed since) is compiled now.
 */
int
bind_handler_prepare(
	struct bind_window *window,
	vm_value current,
	struct vm_string *type)
{
	struct bind_listeners *listeners;
	struct vm_string *source;
	vm_value compiled;
	size_t index;
	int found;
	size_t mark;
	int status;

	/* Scripting disabled: the text stays uncompiled, to be compiled once its element is in a document that runs scripts. */
	if (!handler_scripting(window, current))
		return 0;

	/* The handler listener, made from a parsed attribute when there is one. */
	status = handler_slot(window, current, type, &listeners, &index, &found);
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;
	if (!found || listeners->items[index].source == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &compiled);

	/* Its text compiled (null when it does not compile, which keeps the place). */
	source = listeners->items[index].source;
	status = handler_compile(window, bind_node_of(current), type, source, &compiled);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (bind_listeners_find_handler(listeners, type, &index) && listeners->items[index].source == source) {
		listeners->items[index].callback = compiled;
		listeners->items[index].source = NULL;
		listeners->items[index].incumbent = NULL;
		vm_heap_barrier_value(window->realm->heap, &listeners->cell, compiled);
	}
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Tells whether an element has a handler of a type in a content attribute
 * that no listener stands for yet (the parser set it: it becomes a listener
 * when the event first reaches the element), given its listeners and the
 * attribute's name (on and the type); nothing is allocated.
 */
int
bind_handler_attribute_pending(
	const struct dom_node *node,
	const struct bind_listeners *listeners,
	const struct vm_string *type,
	const struct vm_string *name)
{
	const struct dom_element *element;
	const struct dom_attribute *attribute;
	unsigned sets;
	size_t index;

	/* Only an element of the kinds with handler attributes, whose handler is not a listener yet. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (!handler_has_attributes(element))
		return 0;
	if (listeners != NULL && bind_listeners_find_handler(listeners, type, &index))
		return 0;

	/* The attribute, looked for first: most elements have none, and the types are a long table. */
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute == NULL)
		return 0;

	/* A handler of the element's own (a body's of the window's events is the window's). */
	sets = handler_sets_of(type);
	if ((sets & (HANDLER_GLOBAL | HANDLER_ELEMENT)) == 0U)
		return 0;
	if ((sets & HANDLER_REFLECT) != 0U && handler_is_body(element))
		return 0;

	/* The attribute is a handler nothing stands for yet. */
	return 1;
}

/* Tells which handler type a content attribute's name is (its index), or -1; nothing is allocated. */
int
bind_handler_attribute_type(
	const struct dom_element *element,
	const struct vm_string *name)
{
	unsigned sets;
	size_t index;
	size_t at;
	size_t length;

	/* The sets an element's content attributes are of: the window's too on the body and frameset elements. */
	if (!handler_has_attributes(element))
		return -1;
	sets = HANDLER_GLOBAL | HANDLER_ELEMENT;
	if (handler_is_body(element))
		sets |= HANDLER_WINDOW;
	if (name->length < 3U || vm_string_at(name, 0) != 'o' || vm_string_at(name, 1) != 'n')
		return -1;
	for (index = 0; handler_types[index].name != NULL; index++) {
		if ((handler_types[index].sets & sets) == 0U)
			continue;
		length = strlen(handler_types[index].name);
		if (name->length != length + 2U)
			continue;
		for (at = 0; at < length; at++) {
			if (vm_string_at(name, at + 2U) != handler_lower_unit((uint16_t)(unsigned char)handler_types[index].name[at]))
				break;
		}
		if (at == length)
			return (int)index;
	}
	return -1;
}

/*
 * Follows a change of an event handler content attribute: a new value
 * becomes the handler's uncompiled text (keeping its place, or at the end
 * when it had none), and taking the attribute away leaves no handler.
 * The window is NULL when the element's document has no active window.
 */
int
bind_handler_attribute_changed(
	struct bind_window *window,
	struct dom_element *element,
	int type_index,
	int existed)
{
	struct bind_listeners *listeners;
	struct dom_attribute *attribute;
	struct vm_string *type;
	struct vm_string *name;
	vm_value current;
	size_t index;
	int to_window;
	int found;
	size_t mark;
	int status;

	/* The type, and the target whose handler it is (the window for a body or frameset element's of its events). */
	type = vm_atom_from_ascii(element->node.document->heap, handler_types[type_index].name);
	if (type == NULL)
		return ENOMEM;
	to_window = (handler_types[type_index].sets & (HANDLER_WINDOW | HANDLER_REFLECT)) != 0U && handler_is_body(element);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(element->node.document->heap);
	vm_pin_local(element->node.document->heap, &current);

	/* Without an active window: no target for the window's, and the element's own change without one. */
	if (window == NULL) {
		if (to_window)
			return vm_pin_return(element->node.document->heap, mark, 0);
		status = handler_standalone_changed(element, type, existed);
		return vm_pin_return(element->node.document->heap, mark, status);
	}
	if (to_window) {
		current = vm_value_cell(window->realm->global);
	} else {
		status = bind_wrap(window, &element->node, &current);
		if (status != 0)
			return vm_pin_return(element->node.document->heap, mark, status);
	}

	/* The attribute's name is made last: nothing allocates between it and its use. */
	status = handler_attribute_name(window->realm->heap, type, &name);
	if (status != 0)
		return vm_pin_return(element->node.document->heap, mark, status);

	/* The handler listener as it was. */
	found = 0;
	status = bind_listeners_of(window, current, 0, &listeners);
	if (status != 0)
		return vm_pin_return(element->node.document->heap, mark, status);
	if (listeners != NULL)
		found = bind_listeners_find_handler(listeners, type, &index);
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);

	/* Taken away: no handler. */
	if (attribute == NULL) {
		if (found) {
			listeners->items[index].callback = VM_VALUE_NULL;
			listeners->items[index].source = NULL;
			listeners->items[index].inactive = 1;
		}
		return vm_pin_return(element->node.document->heap, mark, 0);
	}

	/* A handler with a place keeps it and takes the text. */
	if (found && !listeners->items[index].inactive) {
		listeners->items[index].callback = VM_VALUE_NULL;
		listeners->items[index].source = attribute->value;
		vm_heap_barrier(window->realm->heap, &listeners->cell, attribute->value);
		return vm_pin_return(element->node.document->heap, mark, 0);
	}
	if (found)
		bind_listeners_remove(listeners, index);

	/* A parsed attribute keeps the place it has had since its element was made (for the window, only the body's). */
	if (!found && existed && (!to_window || element == handler_body(window))) {
		status = handler_slot(window, current, type, &listeners, &index, &found);
		return vm_pin_return(element->node.document->heap, mark, status);
	}

	/* Otherwise the handler goes at the end. */
	status = handler_append(window, current, type, VM_VALUE_NULL, attribute->value, NULL);

	/* Gives the answer back. */
	return vm_pin_return(element->node.document->heap, mark, status);
}

/* Follows a change of an element's handler content attribute in a document without an active window. */
static int
handler_standalone_changed(
	struct dom_element *element,
	struct vm_string *type,
	int existed)
{
	struct bind_listeners *listeners;
	struct bind_listener listener;
	struct dom_attribute *attribute;
	struct vm_string *name;
	size_t index;
	int found;
	int status;

	/* The attribute's name. */
	status = handler_attribute_name(element->node.document->heap, type, &name);
	if (status != 0)
		return status;

	status = bind_node_listeners(&element->node, 0, &listeners);
	if (status != 0)
		return status;
	found = 0;
	if (listeners != NULL)
		found = bind_listeners_find_handler(listeners, type, &index);
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);

	if (attribute == NULL) {
		if (found) {
			listeners->items[index].callback = VM_VALUE_NULL;
			listeners->items[index].source = NULL;
			listeners->items[index].inactive = 1;
		}
		return 0;
	}
	if (found && !listeners->items[index].inactive) {
		listeners->items[index].callback = VM_VALUE_NULL;
		listeners->items[index].source = attribute->value;
		vm_heap_barrier(element->node.document->heap, &listeners->cell, attribute->value);
		return 0;
	}
	if (found)
		bind_listeners_remove(listeners, index);
	else if (existed)
		return 0;

	listener.type = type;
	listener.callback = VM_VALUE_NULL;
	listener.source = attribute->value;
	listener.capture = 0;
	listener.once = 0;
	listener.handler = 1;
	listener.inactive = 0;
	listener.passive = bind_node_default_passive(&element->node, type);
	listener.generation = element->node.document->generation;
	listener.incumbent = NULL;
	listener.signal = NULL;
	status = bind_node_listeners(&element->node, 1, &listeners);
	if (status != 0)
		return status;
	return bind_listeners_add(element->node.document->heap, listeners, &listener, listeners->count);
}

/*
 * Finds the accessor's interface and type, and the target of its handler:
 * the this value (the window for undefined or null), which must be an
 * object of the interface (a TypeError is thrown otherwise); a body or
 * frameset element's handlers are its window's, and *target is undefined
 * when its document is not the window's.
 */
static int
handler_target(
	struct vm_realm *realm,
	vm_value this_value,
	vm_value *target,
	size_t *type_index)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	int32_t data;
	int interface;
	int branded;
	int status;

	/* The interface and the type the accessor keeps. */
	window = bind_window_of(realm);
	data = vm_value_as_int32(js_builtin_callee(realm)->data);
	interface = (int)(data >> 8);
	*type_index = (size_t)(data & 0xff);

	/* The object, which must be of the interface. */
	*target = this_value;
	if (*target == VM_VALUE_UNDEFINED || *target == VM_VALUE_NULL)
		*target = vm_value_cell(realm->global);
	node = bind_node_of(*target);
	element = NULL;
	if (node != NULL && node->type == DOM_ELEMENT)
		element = (struct dom_element *)node;
	switch (interface) {
	case BIND_WINDOW:
		branded = vm_same_object(*target, vm_value_cell(realm->global));
		break;
	case BIND_DOCUMENT:
		branded = node != NULL && node->type == DOM_DOCUMENT;
		break;
	case BIND_HTML_ELEMENT:
		branded = element != NULL && element->ns == DOM_NS_HTML;
		break;
	case BIND_SVG_ELEMENT:
		branded = element != NULL && element->ns == DOM_NS_SVG;
		break;
	case BIND_MATHML_ELEMENT:
		branded = element != NULL && element->ns == DOM_NS_MATHML;
		break;
	case BIND_SHADOW_ROOT:
		branded = dom_shadow_of(node) != NULL;
		break;
	default:
		branded = element != NULL && element->ns == DOM_NS_HTML && bind_html_interface_of(element) == interface;
		break;
	}
	if (!branded) {
		status = bind_throw_illegal(realm);
		if (status != 0)
			return status;
		return EINVAL;
	}

	/* The body and frameset elements' are the window's, while their document is the window's. */
	if (interface == BIND_HTML_BODY_ELEMENT || interface == BIND_HTML_FRAME_SET_ELEMENT) {
		*target = VM_VALUE_UNDEFINED;
		if (element->node.document == window->document && !window->detached)
			*target = vm_value_cell(realm->global);
	}
	return 0;
}

/*
 * Gives a target's handler of a type as its on attribute reads it: the
 * callback of its handler listener (a content attribute not compiled yet is
 * compiled now), or null.  The caller keeps the target alive.
 */
int
bind_handler_value(
	struct bind_window *window,
	vm_value target,
	struct vm_string *type,
	vm_value *result)
{
	struct bind_listeners *listeners;
	struct vm_heap *heap;
	vm_value kept;
	size_t index;
	size_t mark;
	int found;
	int status;

	/* Keeps in a slot the target, read after calls that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	kept = target;
	vm_pin_argument(heap, &kept);

	/* A content attribute not compiled yet is compiled now. */
	*result = VM_VALUE_NULL;
	status = bind_handler_prepare(window, kept, type);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The handler listener's callback. */
	status = bind_listeners_of(window, kept, 0, &listeners);
	if (status != 0 || listeners == NULL)
		return vm_pin_return(heap, mark, status);
	found = bind_listeners_find_handler(listeners, type, &index);
	if (found)
		*result = listeners->items[index].callback;

	/* Succeeded: the handler (or null) is reported. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Sets a target's handler of a type as its on attribute does: a value that is
 * not an object is null (onclick and the like), and a handler set again keeps
 * its place among the listeners.  The caller keeps the target and the value
 * alive.
 */
int
bind_handler_put(
	struct bind_window *window,
	vm_value target,
	struct vm_string *type,
	vm_value value)
{
	struct bind_listeners *listeners;
	struct vm_heap *heap;
	vm_value kept;
	vm_value handler;
	size_t index;
	size_t mark;
	int found;
	int status;

	/* Keeps in slots the target and the value, read after calls that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	kept = target;
	handler = vm_value_is_object(value) ? value : VM_VALUE_NULL;
	vm_pin_argument(heap, &kept);
	vm_pin_argument(heap, &handler);

	/* The place of the handler among the target's listeners. */
	status = handler_slot(window, kept, type, &listeners, &index, &found);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Null: no handler. */
	if (handler == VM_VALUE_NULL) {
		if (found) {
			listeners->items[index].callback = VM_VALUE_NULL;
			listeners->items[index].source = NULL;
			listeners->items[index].inactive = 1;
		}
		return vm_pin_return(heap, mark, 0);
	}

	/* A handler with a place keeps it. */
	if (found && !listeners->items[index].inactive) {
		listeners->items[index].callback = handler;
		listeners->items[index].source = NULL;
		listeners->items[index].incumbent = vm_incumbent_realm(heap);
		vm_heap_barrier_value(heap, &listeners->cell, handler);
		vm_heap_barrier(heap, &listeners->cell, listeners->items[index].incumbent);
		return vm_pin_return(heap, mark, 0);
	}
	if (found)
		bind_listeners_remove(listeners, index);
	status = handler_append(window, kept, type, handler, NULL, vm_incumbent_realm(heap));

	/* Succeeded or not: the handler is appended. */
	return vm_pin_return(heap, mark, status);
}

/* Reports a target's handler of the accessor's type, or null (onclick and the like). */
static int
handler_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *type;
	vm_value target;
	size_t type_index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &target);

	/* The target, which must be of the accessor's interface. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	status = handler_target(realm, this_value, &target, &type_index);
	if (status != 0 || target == VM_VALUE_UNDEFINED)
		return status;
	type = vm_atom_from_ascii(realm->heap, handler_types[type_index].name);
	if (type == NULL)
		return ENOMEM;

	/* Its handler. */
	status = bind_handler_value(window, target, type, result);
	if (status != 0)
		return status;

	/* Succeeded: the handler (or null) is reported. */
	return 0;
}

/* Sets a target's handler of the accessor's type; a value that is not an object is null (onclick and the like). */
static int
handler_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *type;
	vm_value target;
	size_t type_index;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &target);

	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = handler_target(realm, this_value, &target, &type_index);
	if (status != 0 || target == VM_VALUE_UNDEFINED)
		return status;
	type = vm_atom_from_ascii(realm->heap, handler_types[type_index].name);
	if (type == NULL)
		return ENOMEM;

	/* The new handler. */
	status = bind_handler_put(window, target, type, js_argument(args, count, 0));
	if (status != 0)
		return status;

	/* Succeeded: the handler is set. */
	return 0;
}

/* Defines the accessor of one event handler (on and the type) on a target. */
static int
handler_define(
	struct bind_window *window,
	struct vm_object *prototype,
	int interface,
	size_t type_index)
{
	struct vm_realm *realm;
	vm_value accessor;
	vm_value key;
	vm_value prototype_value;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &accessor);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(window->realm->heap, &prototype_value);

	/* The accessor. */
	realm = window->realm;
	accessor = VM_VALUE_UNDEFINED;
	error = handler_make(realm, interface, type_index, &accessor);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* The accessor property, configurable and enumerable as WebIDL's attributes are. */
	error = handler_name_key(realm->heap, type_index, &key);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	error = vm_object_define(realm->heap, vm_object_of(prototype_value), key, accessor, VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: the handler's accessor is defined. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes the accessor of one event handler, whose functions keep the interface and the type's index. */
static int
handler_make(
	struct vm_realm *realm,
	int interface,
	size_t type_index,
	vm_value *value)
{
	vm_value getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	const char *type;
	char name[64];
	size_t mark;
	vm_value data;

	/* The interface and the type's index, which the accessor's functions keep. */
	type = handler_types[type_index].name;
	if (vm_atom_from_ascii(realm->heap, type) == NULL)
		return ENOMEM;
	data = vm_value_int32((int32_t)(((unsigned)interface << 8) | (unsigned)type_index));

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &getter);

	/* The getter. */
	snprintf(name, sizeof(name), "get on%s", type);
	handler_lower(name);
	getter = vm_value_cell(vm_function_create_native(realm, name, 0, handler_get));
	if (getter == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_function_of(getter)->data = data;

	/* The setter. */
	snprintf(name, sizeof(name), "set on%s", type);
	handler_lower(name);
	setter = vm_function_create_native(realm, name, 1, handler_set);
	if (setter == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	setter->data = data;

	/* The accessor cell of the two. */
	accessor = vm_accessor_create(realm->heap, getter, vm_value_cell(setter));
	if (accessor == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	*value = vm_value_cell(accessor);

	/* Succeeded: the accessor is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the key of the accessor of the type at an index, when the interface's sets have it (the context points to them). */
static int
handler_key(
	struct vm_heap *heap,
	void *context,
	uint32_t index,
	vm_value *key)
{
	const unsigned *sets;
	int error;

	/* A type of another set has no accessor here. */
	sets = context;
	*key = VM_VALUE_EMPTY;
	if ((handler_types[index].sets & *sets) == 0U)
		return 0;
	error = handler_name_key(heap, index, key);
	if (error != 0)
		return error;

	/* Succeeded: the key. */
	return 0;
}

/* Gives the key of a handler's property: on and the type in lower case. */
static int
handler_name_key(
	struct vm_heap *heap,
	size_t type_index,
	vm_value *key)
{
	char name[64];

	/* The name, as a property key. */
	snprintf(name, sizeof(name), "on%s", handler_types[type_index].name);
	handler_lower(name);
	*key = vm_key_from_ascii(heap, name);
	if (*key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* Succeeded: the key. */
	return 0;
}

/* Reports the sets a type's handler belongs to (none for a type without a handler). */
static unsigned
handler_sets_of(
	const struct vm_string *type)
{
	size_t index;

	for (index = 0; handler_types[index].name != NULL; index++) {
		if (vm_string_equal_ascii(type, handler_types[index].name))
			return handler_types[index].sets;
	}
	return 0U;
}

/* Reports the sets of handlers an interface (a BIND_ index) has. */
static unsigned
handler_interface_sets(
	int interface)
{
	switch (interface) {
	case BIND_WINDOW:
		return HANDLER_GLOBAL | HANDLER_WINDOW;
	case BIND_DOCUMENT:
		return HANDLER_GLOBAL | HANDLER_ELEMENT | HANDLER_DOCUMENT;
	case BIND_HTML_BODY_ELEMENT:
	case BIND_HTML_FRAME_SET_ELEMENT:
		return HANDLER_WINDOW | HANDLER_REFLECT;
	case BIND_SHADOW_ROOT:
		return HANDLER_SHADOW;
	default:
		return HANDLER_GLOBAL | HANDLER_ELEMENT;
	}
}

/* Tells whether an element has event handler content attributes: only HTML, SVG and MathML elements do. */
static int
handler_has_attributes(
	const struct dom_element *element)
{
	return element->ns == DOM_NS_HTML || element->ns == DOM_NS_SVG || element->ns == DOM_NS_MATHML;
}

/* Tells whether an element is a body or frameset element, whose handlers of the window's events are the window's. */
static int
handler_is_body(
	const struct dom_element *element)
{
	int interface;

	if (element->ns != DOM_NS_HTML)
		return 0;
	interface = bind_html_interface_of(element);
	return interface == BIND_HTML_BODY_ELEMENT || interface == BIND_HTML_FRAME_SET_ELEMENT;
}

/* Finds the document's body element (the first <body> or <frameset> child of <html>), or NULL. */
static struct dom_element *
handler_body(
	const struct bind_window *window)
{
	struct dom_node *root;
	struct dom_node *child;
	int is_html;

	/* The root element must be an HTML <html>. */
	for (root = window->document->node.first_child; root != NULL; root = root->next) {
		if (root->type == DOM_ELEMENT)
			break;
	}

	/* Rejects a document whose first element cannot contain the HTML body. */
	is_html = dom_element_is(root, DOM_NS_HTML, DOM_TAG_HTML);
	if (!is_html)
		return NULL;

	/* Its first <body> or <frameset> child. */
	for (child = root->first_child; child != NULL; child = child->next) {
		if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_BODY) || dom_element_is(child, DOM_NS_HTML, DOM_TAG_FRAMESET))
			return (struct dom_element *)child;
	}

	/* The document has no body. */
	return NULL;
}

/* Makes the atom of a handler's content attribute: on and the type in lower case. */
static int
handler_attribute_name(
	struct vm_heap *heap,
	const struct vm_string *type,
	struct vm_string **name)
{
	struct wb_units units;
	size_t at;
	int error;

	/* The units of on and the type, in lower case. */
	wb_units_init(&units);
	error = wb_units_append_code_point(&units, 'o');
	if (error == 0)
		error = wb_units_append_code_point(&units, 'n');
	if (error == 0)
		error = vm_string_append_units(type, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}
	for (at = 2; at < units.length; at++)
		units.data[at] = handler_lower_unit(units.data[at]);

	/* Their atom. */
	*name = vm_atom_from_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the name is made. */
	return 0;
}

/*
 * Makes the scope of an element's handler: the element, its form owner
 * and its document, innermost first.  scope is a slot of the caller's,
 * which keeps the array from its creation.
 */
static int
handler_scope(
	struct bind_window *window,
	struct dom_element *element,
	vm_value *scope)
{
	struct dom_element *form;
	struct vm_object *made;
	int status;

	/* The array is in the caller's slot before anything else allocates. */
	status = bind_array_create(window->realm, &made);
	if (status != 0)
		return status;
	*scope = vm_value_cell(made);

	/* The element, its form owner and its document. */
	status = bind_array_push_node(window, vm_object_of(*scope), &element->node);
	if (status == 0) {
		form = dom_form_owner(element);
		if (form != NULL)
			status = bind_array_push_node(window, vm_object_of(*scope), &form->node);
	}
	if (status == 0)
		status = bind_array_push_node(window, vm_object_of(*scope), &element->node.document->node);
	return status;
}

/*
 * Asks the content security policies of the document an event handler attribute belongs to whether its text may be
 * compiled (a handler is inline code, which 'unsafe-inline' or, with 'unsafe-hashes', a hash lets in).
 */
static int
handler_policy(
	struct bind_window *window,
	struct dom_node *node,
	const struct vm_string *source,
	int *allowed)
{
	struct bind_csp_request request;
	struct bind_window *view;
	struct wb_units text;
	int status;

	/* The window of the attribute's document (the window's own for a handler of the window). */
	*allowed = 1;
	view = window->document->view;
	if (node != NULL && node->document != NULL && node->document->view != NULL)
		view = node->document->view;
	if (view == NULL || view->csp_count == 0)
		return 0;

	/* The attribute's text is what a hash would be of. */
	wb_units_init(&text);
	status = vm_string_append_units(source, &text);
	if (status != 0) {
		wb_units_release(&text);
		return status;
	}
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_SCRIPT_ATTR;
	request.text = text.data;
	request.text_length = text.length;
	if (node != NULL && node->type == DOM_ELEMENT)
		request.element = (struct dom_element *)node;
	status = bind_csp_check(view, &request, allowed, NULL);
	wb_units_release(&text);
	return status;
}

/*
 * Compiles a handler attribute's text into a function named for its
 * attribute, with the parameters of its target (the event; the window's
 * error handler has the five of its legacy form); null when it does not
 * compile (reported).  handler is a slot of the caller's.
 */
static int
handler_compile(
	struct bind_window *window,
	struct dom_node *node,
	struct vm_string *type,
	const struct vm_string *source,
	vm_value *handler)
{
	static const char head[] = "(function (";
	static const char tail[] = ") {\n";
	static const char suffix[] = "\n})";
	const char *parameters;
	const char *error_name;
	struct vm_string *name;
	struct js_syntax_error syntax;
	struct wb_units units;
	struct wb_buffer line;
	struct vm_function *function;
	vm_value metadata;
	vm_value scope;
	unsigned how;
	size_t index;
	int is_svg;
	int allowed;
	size_t mark;
	int status;

	/* A policy may refuse inline handlers: the handler is then null (reported once, as the caller drops the text). */
	*handler = VM_VALUE_NULL;
	status = handler_policy(window, node, source, &allowed);
	if (status != 0)
		return status;
	if (!allowed)
		return 0;

	/* The parameters the target's handler is called with: an SVG element's names its event evt. */
	is_svg = node != NULL && node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG;
	parameters = "event";
	if (is_svg)
		parameters = "evt";
	if (node == NULL && vm_string_equal_ascii(type, "error"))
		parameters = "event, source, lineno, colno, error";

	/* The function's source: the attribute's text as its body. */
	*handler = VM_VALUE_NULL;
	wb_units_init(&units);
	status = 0;
	for (index = 0; status == 0 && head[index] != '\0'; index++)
		status = wb_units_append_code_point(&units, (unsigned char)head[index]);
	for (index = 0; status == 0 && parameters[index] != '\0'; index++)
		status = wb_units_append_code_point(&units, (unsigned char)parameters[index]);
	for (index = 0; status == 0 && tail[index] != '\0'; index++)
		status = wb_units_append_code_point(&units, (unsigned char)tail[index]);
	if (status == 0)
		status = vm_string_append_units(source, &units);
	for (index = 0; status == 0 && suffix[index] != '\0'; index++)
		status = wb_units_append_code_point(&units, (unsigned char)suffix[index]);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &metadata);
	vm_pin_local(window->realm->heap, &scope);

	/* An element's handler looks names up in the element, its form owner and its document first. */
	how = 0;
	if (node != NULL && node->type == DOM_ELEMENT) {
		status = handler_scope(window, (struct dom_element *)node, &scope);
		if (status != 0) {
			wb_units_release(&units);
			return vm_pin_return(window->realm->heap, mark, status);
		}
		how = JS_PARSE_SCOPED;
	}

	/* The function belongs to the document's own script: its errors are the page's to see. */
	status = bind_inline_source(window, &metadata);
	if (status != 0) {
		wb_units_release(&units);
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The function, or the report of why it does not compile. */
	status = js_run_script_source(window->realm, units.data, units.length, how, metadata, handler, &syntax);
	wb_units_release(&units);
	if (status == 0 && vm_value_is_callable(*handler)) {
		if (how == JS_PARSE_SCOPED) {
			function = vm_function_of(*handler);
			vm_write(window->realm->heap, function, &function->scope, scope);
		}

		/* The function keeps the attribute's name. */
		status = handler_attribute_name(window->realm->heap, type, &name);
		if (status == 0)
			status = vm_set_function_name(window->realm, *handler, vm_value_cell(name), 0U);
	}
	if (status == EINVAL) {
		*handler = VM_VALUE_NULL;

		/* A source that nests too deeply is a RangeError, as a script is told. */
		error_name = "SyntaxError";
		if (syntax.too_deep)
			error_name = "RangeError";

		/* Says it on the console, as a script's error is said. */
		wb_buffer_init(&line);
		status = wb_buffer_printf(&line, "Uncaught %s: %s (an event handler attribute)", error_name, syntax.message);
		if (status == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
		wb_buffer_release(&line);
		return vm_pin_return(window->realm->heap, mark, 0);
	} else if (status == VM_THROWN) {
		/* An exception while making the function is reported too. */
		*handler = VM_VALUE_NULL;
		bind_report_exception(window, window->realm->exception);
		window->realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(window->realm->heap, mark, 0);
	} else if (status != 0) {
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Succeeded: the handler is compiled. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Turns the ASCII capital letters of a handler's name into small ones, in place. */
static void
handler_lower(
	char *text)
{
	for (; *text != '\0'; text++)
		*text = (char)handler_lower_unit((uint16_t)(unsigned char)*text);
}

/* Reports a unit with an ASCII capital letter turned into its small one. */
static uint16_t
handler_lower_unit(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return (uint16_t)(unit - 'A' + 'a');
	return unit;
}

/*
 * Tells whether a window of a host's list that is live has something that
 * hears its beforeunload: a listener or a handler of its own, or the
 * attribute of its body, which no listener may stand for yet.
 */
int
bind_windows_hear_unload(
	struct bind_window *windows)
{
	const struct bind_listeners *listeners;
	const struct dom_element *body;
	const struct vm_string *source;
	struct bind_window *window;
	size_t index;
	int heard;

	for (window = windows; window != NULL; window = window->list_next) {
		if (window->detached || window->document == NULL)
			continue;

		/* The window's listeners. */
		listeners = (const struct bind_listeners *)window->listeners;
		for (index = 0; listeners != NULL && index < listeners->count; index++) {
			heard = vm_string_equal_ascii(listeners->items[index].type, "beforeunload");
			if (heard)
				return 1;
		}

		/* The body's attribute. */
		body = handler_body(window);
		source = NULL;
		if (body != NULL)
			source = dom_attribute_ascii(body, "onbeforeunload");
		if (source != NULL)
			return 1;
	}

	/* None hears it. */
	return 0;
}
