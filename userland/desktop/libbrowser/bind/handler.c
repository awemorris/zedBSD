/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Event handlers: the onclick-like attributes of HTMLElement, Document and
 * Window, and the content attributes (onclick="...") compiled into them,
 * which only HTML, SVG and MathML elements have.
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
 * The body element's handlers of the window's events (onload and the like)
 * are the window's.
 */

#include "bind/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/*
 * The event types whose handlers the interfaces have (the common part of
 * GlobalEventHandlers and WindowEventHandlers).  The table is constant for
 * the life of the program and ends with NULL.  The touch handlers are left
 * out until the engine fires a TouchEvent, so that a page which picks its
 * input path by testing for them (such as 'ontouchstart' in window) does
 * not wait for events that never come.
 */
static const char *const handler_types[] = {
	"abort", "blur", "change", "click", "contextmenu", "dblclick", "error", "focus", "input", "keydown",
	"keypress", "keyup", "load", "mousedown", "mouseenter", "mouseleave", "mousemove", "mouseout",
	"mouseover", "mouseup", "reset", "resize", "scroll", "select", "submit", "wheel",
	"beforeunload", "hashchange", "message", "pagehide", "pageshow", "popstate", "storage", "unload",
	"canplay", "durationchange", "ended", "loadeddata", "loadedmetadata", "pause", "play", "playing", "seeked",
	"seeking", "timeupdate",
	"auxclick", "beforeinput", "beforematch", "beforetoggle", "cancel", "canplaythrough", "close", "copy", "cut",
	"drag", "dragend", "dragenter", "dragleave", "dragover", "dragstart", "drop", "emptied", "formdata",
	"invalid", "loadstart", "paste",
	"progress", "ratechange", "scrollend", "securitypolicyviolation", "selectionchange", "selectstart",
	"slotchange", "stalled", "suspend", "toggle",
	"transitioncancel", "transitionend", "transitionrun", "transitionstart", "animationcancel", "animationend",
	"animationiteration", "animationstart", "volumechange", "waiting", "languagechange", "offline", "online",
	"rejectionhandled", "unhandledrejection", "afterprint", "beforeprint",
	"pointerdown", "pointermove", "pointerup", "pointercancel", "pointerover", "pointerout", "pointerenter",
	"pointerleave", "gotpointercapture", "lostpointercapture",
	NULL
};

/*
 * The event types whose handlers on the body element are the window's.
 * The table is constant for the life of the program and ends with NULL.
 */
static const char *const handler_window_types[] = {
	"beforeunload", "blur", "error", "focus", "hashchange", "load", "message", "pagehide", "pageshow",
	"popstate", "resize", "scroll", "storage", "unload",
	NULL
};

static int handler_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int handler_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int handler_define(struct bind_window *window, struct vm_object *prototype, const char *type);
static int handler_is_window_event(const struct vm_string *type);
static struct dom_element *handler_body(const struct bind_window *window);
static int handler_attribute_name(struct vm_realm *realm, const struct vm_string *type, struct vm_string **name);
static int handler_scope(struct bind_window *window, struct dom_element *element, struct vm_object **scope, struct vm_cell **root);
static int handler_compile(struct bind_window *window, struct dom_node *node, struct vm_string *type, const struct vm_string *source, vm_value *handler);

/*
 * Defines the event handler attributes (onclick and the like) on an
 * interface's prototype.
 */
int
bind_define_handlers(
	struct bind_window *window,
	struct vm_object *prototype)
{
	size_t index;
	int error;

	/* One accessor per type. */
	for (index = 0; handler_types[index] != NULL; index++) {
		error = handler_define(window, prototype, handler_types[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the handlers are defined. */
	return 0;
}

/* The element whose content attribute supplies a target's handler of a type (the body's for the window's), or NULL. */
static struct dom_element *
handler_source(
	struct bind_window *window,
	vm_value current,
	struct vm_string *type)
{
	struct dom_node *node;
	struct dom_element *element;
	struct dom_element *body;
	vm_value global;
	int window_event;

	/* The element whose attribute it would be: the target, or the body for the window. */
	element = NULL;
	window_event = handler_is_window_event(type);
	node = bind_node_of(current);
	global = vm_value_cell(window->realm->global);
	if (current == global && window_event) {
		element = handler_body(window);
	} else if (node != NULL && node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
	}

	/* The body's attributes of the window's events are not the body's own. */
	if (element != NULL && current != global && window_event) {
		body = handler_body(window);
		if (element == body)
			element = NULL;
	}

	/* Only HTML, SVG and MathML elements have event handler content attributes. */
	if (element != NULL &&
	    element->ns != DOM_NS_HTML &&
	    element->ns != DOM_NS_SVG &&
	    element->ns != DOM_NS_MATHML)
		element = NULL;
	return element;
}

/*
 * Finds a target's handler listener of a type; a content attribute the
 * parser set, which no listener stands for yet, becomes one (uncompiled)
 * at the place it has had since its element was made.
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
	element = handler_source(window, current, type);
	if (element == NULL)
		return 0;
	status = handler_attribute_name(window->realm, type, &name);
	if (status != 0)
		return status;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute == NULL)
		return 0;

	/* It goes before the listeners added after its element was made. */
	listener.type = type;
	listener.callback = VM_VALUE_NULL;
	listener.source = attribute->value;
	listener.capture = 0;
	listener.once = 0;
	listener.handler = 1;
	listener.inactive = 0;
	listener.generation = element->created;
	status = bind_listeners_of(window, current, 1, listeners);
	if (status != 0)
		return status;
	for (place = 0; place < (*listeners)->count; place++) {
		if ((*listeners)->items[place].generation > element->created)
			break;
	}
	status = bind_listeners_add(*listeners, &listener, place);
	if (status != 0)
		return status;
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
	struct vm_string *source)
{
	struct bind_listeners *listeners;
	struct bind_listener listener;
	int status;

	listener.type = type;
	listener.callback = callback;
	listener.source = source;
	listener.capture = 0;
	listener.once = 0;
	listener.handler = 1;
	listener.inactive = 0;
	listener.generation = window->document->generation;
	status = bind_listeners_of(window, current, 1, &listeners);
	if (status != 0)
		return status;
	return bind_listeners_add(listeners, &listener, listeners->count);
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
	int status;

	/* The handler listener, made from a parsed attribute when there is one. */
	status = handler_slot(window, current, type, &listeners, &index, &found);
	if (status == EINVAL)
		return 0;
	if (status != 0)
		return status;
	if (!found || listeners->items[index].source == NULL)
		return 0;

	/* Its text compiled (null when it does not compile, which keeps the place). */
	source = listeners->items[index].source;
	status = handler_compile(window, bind_node_of(current), type, source, &compiled);
	if (status != 0)
		return status;
	if (bind_listeners_find_handler(listeners, type, &index) && listeners->items[index].source == source) {
		listeners->items[index].callback = compiled;
		listeners->items[index].source = NULL;
	}
	return 0;
}

/* Tells which handler type a content attribute's name is (its index), or -1; nothing is allocated. */
int
bind_handler_attribute_type(
	const struct dom_element *element,
	const struct vm_string *name)
{
	size_t index;
	size_t at;
	size_t length;

	if (element->ns != DOM_NS_HTML && element->ns != DOM_NS_SVG && element->ns != DOM_NS_MATHML)
		return -1;
	if (name->length < 3U || vm_string_at(name, 0) != 'o' || vm_string_at(name, 1) != 'n')
		return -1;
	for (index = 0; handler_types[index] != NULL; index++) {
		length = strlen(handler_types[index]);
		if (name->length != length + 2U)
			continue;
		for (at = 0; at < length; at++) {
			if (vm_string_at(name, at + 2U) != (uint16_t)(unsigned char)handler_types[index][at])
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
	int found;
	int status;

	/* The type, and the target whose handler it is (the window for the body's window handlers). */
	type = vm_atom_from_ascii(window->realm->heap, handler_types[type_index]);
	if (type == NULL)
		return ENOMEM;
	if (handler_is_window_event(type) && element == handler_body(window)) {
		current = vm_value_cell(window->realm->global);
	} else {
		status = bind_wrap(window, &element->node, &current);
		if (status != 0)
			return status;
	}

	/* The attribute's name is made last: nothing allocates between it and its use. */
	status = handler_attribute_name(window->realm, type, &name);
	if (status != 0)
		return status;

	/* The handler listener as it was. */
	found = 0;
	status = bind_listeners_of(window, current, 0, &listeners);
	if (status != 0)
		return status;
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
		return 0;
	}

	/* A handler with a place keeps it and takes the text. */
	if (found && !listeners->items[index].inactive) {
		listeners->items[index].callback = VM_VALUE_NULL;
		listeners->items[index].source = attribute->value;
		return 0;
	}
	if (found)
		bind_listeners_remove(listeners, index);

	/* A parsed attribute keeps the place it has had since its element was made. */
	if (!found && existed) {
		status = handler_slot(window, current, type, &listeners, &index, &found);
		return status;
	}

	/* Otherwise the handler goes at the end. */
	return handler_append(window, current, type, VM_VALUE_NULL, attribute->value);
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
	struct bind_listeners *listeners;
	struct vm_string *type;
	vm_value target;
	size_t index;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The target (a plain call is the window's) and the type the accessor keeps. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	target = this_value;
	if (target == VM_VALUE_UNDEFINED || target == VM_VALUE_NULL)
		target = vm_value_cell(realm->global);
	type = (struct vm_string *)vm_value_as_cell(js_builtin_callee(realm)->data);

	/* A content attribute not compiled yet is compiled now. */
	status = bind_handler_prepare(window, target, type);
	if (status != 0)
		return status;

	/* The handler listener's callback. */
	status = bind_listeners_of(window, target, 0, &listeners);
	if (status == EINVAL) {
		status = bind_throw_illegal(realm);
		return status;
	} else if (status != 0 || listeners == NULL) {
		return status;
	}

	/* Finds the handler callback in this target's listener list. */
	found = bind_listeners_find_handler(listeners, type, &index);
	if (found)
		*result = listeners->items[index].callback;

	/* Succeeded: the handler (or null) is reported. */
	return 0;
}

/* Sets a target's handler of the accessor's type; a value that is not callable is null (onclick and the like). */
static int
handler_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_listeners *listeners;
	struct vm_string *type;
	vm_value target;
	vm_value value;
	size_t index;
	int callable;
	int found;
	int status;

	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	target = this_value;
	if (target == VM_VALUE_UNDEFINED || target == VM_VALUE_NULL)
		target = vm_value_cell(realm->global);
	type = (struct vm_string *)vm_value_as_cell(js_builtin_callee(realm)->data);

	value = js_argument(args, count, 0);
	callable = vm_value_is_callable(value);
	if (!callable)
		value = VM_VALUE_NULL;

	status = handler_slot(window, target, type, &listeners, &index, &found);
	if (status == EINVAL) {
		status = bind_throw_illegal(realm);
		return status;
	} else if (status != 0) {
		return status;
	}

	/* Null: no handler. */
	if (value == VM_VALUE_NULL) {
		if (found) {
			listeners->items[index].callback = VM_VALUE_NULL;
			listeners->items[index].source = NULL;
			listeners->items[index].inactive = 1;
		}
		return 0;
	}

	/* A handler with a place keeps it. */
	if (found && !listeners->items[index].inactive) {
		listeners->items[index].callback = value;
		listeners->items[index].source = NULL;
		return 0;
	}
	if (found)
		bind_listeners_remove(listeners, index);
	return handler_append(window, target, type, value, NULL);
}

/* Defines the accessor of one event handler (on and the type) whose functions keep the type's atom. */
static int
handler_define(
	struct bind_window *window,
	struct vm_object *prototype,
	const char *type)
{
	struct vm_realm *realm;
	struct vm_function *getter;
	struct vm_function *setter;
	struct vm_accessor *accessor;
	struct vm_string *atom;
	char name[64];
	vm_value key;
	int error;

	/* The type's atom, which the accessor's functions keep. */
	realm = window->realm;
	atom = vm_atom_from_ascii(realm->heap, type);
	if (atom == NULL)
		return ENOMEM;

	/* The getter. */
	snprintf(name, sizeof(name), "get on%s", type);
	getter = vm_function_create_native(realm, name, 0, handler_get);
	if (getter == NULL)
		return ENOMEM;
	getter->data = vm_value_cell(atom);

	/* The setter. */
	snprintf(name, sizeof(name), "set on%s", type);
	setter = vm_function_create_native(realm, name, 1, handler_set);
	if (setter == NULL)
		return ENOMEM;
	setter->data = vm_value_cell(atom);

	/* The accessor property, configurable and enumerable as WebIDL's attributes are. */
	accessor = vm_accessor_create(realm->heap, vm_value_cell(getter), vm_value_cell(setter));
	if (accessor == NULL)
		return ENOMEM;
	snprintf(name, sizeof(name), "on%s", type);
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_define(realm->heap, prototype, key, vm_value_cell(accessor),
	    VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return error;

	/* Succeeded: the handler's accessor is defined. */
	return 0;
}

/* Tells whether the body's handler of a type is the window's. */
static int
handler_is_window_event(
	const struct vm_string *type)
{
	size_t index;
	int same;

	/* One of the window's types. */
	for (index = 0; handler_window_types[index] != NULL; index++) {
		same = vm_string_equal_ascii(type, handler_window_types[index]);
		if (same)
			return 1;
	}

	/* Another type is the body's own. */
	return 0;
}

/* Finds the document's body element (the first <body> child of <html>), or NULL. */
static struct dom_element *
handler_body(
	const struct bind_window *window)
{
	struct dom_node *root;
	struct dom_node *child;
	int is_html;
	int is_body;

	/* The root element must be an HTML <html>. */
	for (root = window->document->node.first_child; root != NULL; root = root->next) {
		if (root->type == DOM_ELEMENT)
			break;
	}

	/* Rejects a document whose first element cannot contain the HTML body. */
	is_html = dom_element_is(root, DOM_NS_HTML, DOM_TAG_HTML);
	if (!is_html)
		return NULL;

	/* Its first <body> child. */
	for (child = root->first_child; child != NULL; child = child->next) {
		is_body = dom_element_is(child, DOM_NS_HTML, DOM_TAG_BODY);
		if (is_body)
			return (struct dom_element *)child;
	}

	/* The document has no body. */
	return NULL;
}

/* Makes the atom of a handler's content attribute: on and the type. */
static int
handler_attribute_name(
	struct vm_realm *realm,
	const struct vm_string *type,
	struct vm_string **name)
{
	struct wb_units units;
	int error;

	/* The units of on and the type. */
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

	/* Their atom. */
	*name = vm_atom_from_units(realm->heap, units.data, units.length);
	wb_units_release(&units);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the name is made. */
	return 0;
}

/*
 * Makes the scope of an element's handler: the element, its form owner
 * and its document, innermost first.  The array is rooted through root
 * from its creation (the caller removes the root; on failure it is
 * removed here).
 */
static int
handler_scope(
	struct bind_window *window,
	struct dom_element *element,
	struct vm_object **scope,
	struct vm_cell **root)
{
	struct dom_element *form;
	int status;

	/* The array is rooted before anything else allocates. */
	status = bind_array_create(window->realm, scope);
	if (status != 0)
		return status;
	*root = &(*scope)->cell;
	status = vm_heap_add_root(window->realm->heap, root);
	if (status != 0) {
		*root = NULL;
		return status;
	}

	/* The element, its form owner and its document. */
	status = bind_array_push_node(window, *scope, &element->node);
	if (status == 0) {
		form = dom_form_owner(element);
		if (form != NULL)
			status = bind_array_push_node(window, *scope, &form->node);
	}
	if (status == 0)
		status = bind_array_push_node(window, *scope, &element->node.document->node);
	if (status != 0) {
		vm_heap_remove_root(window->realm->heap, root);
		*root = NULL;
	}
	return status;
}

/*
 * Compiles a handler attribute's text into a function named for its
 * attribute, with the parameters of its target (the event; the window's
 * error handler has the five of its legacy form); null when it does not
 * compile (reported).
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
	struct vm_string *name;
	struct js_syntax_error syntax;
	struct wb_units units;
	struct wb_buffer line;
	struct vm_object *scope;
	struct vm_cell *scope_root;
	struct vm_function *function;
	struct vm_cell *function_root;
	struct vm_cell *metadata_root;
	vm_value metadata;
	unsigned how;
	size_t index;
	int status;

	/* The parameters the target's handler is called with. */
	parameters = "event";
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

	/* An element's handler looks names up in the element, its form owner and its document first. */
	scope = NULL;
	scope_root = NULL;
	how = 0;
	if (node != NULL && node->type == DOM_ELEMENT) {
		status = handler_scope(window, (struct dom_element *)node, &scope, &scope_root);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
		how = JS_PARSE_SCOPED;
	}

	/* The function belongs to the document's own script: its errors are the page's to see. */
	status = bind_inline_source(window, &metadata);
	if (status == 0) {
		metadata_root = vm_value_as_cell(metadata);
		status = vm_heap_add_root(window->realm->heap, &metadata_root);
	}
	if (status != 0) {
		if (scope_root != NULL)
			vm_heap_remove_root(window->realm->heap, &scope_root);
		wb_units_release(&units);
		return status;
	}

	/* The function, or the report of why it does not compile. */
	status = js_run_script_source(window->realm, units.data, units.length, how, metadata, handler, &syntax);
	vm_heap_remove_root(window->realm->heap, &metadata_root);
	wb_units_release(&units);
	if (status == 0 && vm_value_is_callable(*handler)) {
		function = (struct vm_function *)vm_value_as_cell(*handler);
		if (scope != NULL)
			function->scope = vm_value_cell(scope);

		/* The function keeps the attribute's name (rooted while the name is made). */
		function_root = &function->object.cell;
		status = vm_heap_add_root(window->realm->heap, &function_root);
		if (status == 0) {
			status = handler_attribute_name(window->realm, type, &name);
			if (status == 0)
				status = vm_set_function_name(window->realm, *handler, vm_value_cell(name), 0U);
			vm_heap_remove_root(window->realm->heap, &function_root);
		}
	}
	if (scope_root != NULL)
		vm_heap_remove_root(window->realm->heap, &scope_root);
	if (status == EINVAL) {
		*handler = VM_VALUE_NULL;
		wb_buffer_init(&line);
		status = wb_buffer_printf(&line, "Uncaught SyntaxError: %s (an event handler attribute)", syntax.message);
		if (status == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
		wb_buffer_release(&line);
		return 0;
	} else if (status == VM_THROWN) {
		/* An exception while making the function is reported too. */
		*handler = VM_VALUE_NULL;
		bind_report_exception(window, window->realm->exception);
		window->realm->exception = VM_VALUE_UNDEFINED;
		return 0;
	} else if (status != 0) {
		return status;
	}

	/* Succeeded: the handler is compiled. */
	return 0;
}
